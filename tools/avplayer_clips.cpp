// Writes the clips tools/avplayer_tests.cpp plays where no ffmpeg program exists: the pinned FFmpeg has the H.264 encoder
// but neither the MP4 muxer nor an AAC encoder, so the boxes are written here and the audio is silent AAC-LC.
//
//   avplayer_clips <folder>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
}

using Bytes = std::vector<uint8_t>;

static constexpr int kAudioRate = 48000;
static constexpr int kAudioSamples = 1024;
// AudioSpecificConfig and raw_data_block of AAC-LC mono: one channel element with no scale factor band, then the end.
static const Bytes kAudioConfig{0x11, 0x88};
static const Bytes kSilentFrame{0x00, 0x00, 0x00, 0x07};

struct Clip {
    const char* name;
    int width, height, rate, frames, gop, b_frames;
    bool audio, noise;
};

struct Sample {
    Bytes data;
    int64_t dts, pts;
    bool key;
    uint32_t offset = 0;
};

[[noreturn]] static void fail(const char* what) {
    std::fprintf(stderr, "avplayer_clips: %s\n", what);
    std::exit(1);
}

static void put32(Bytes& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(uint8_t(value >> shift));
}
static void put16(Bytes& out, uint32_t value) {
    out.push_back(uint8_t(value >> 8));
    out.push_back(uint8_t(value));
}
static void append(Bytes& out, const Bytes& more) { out.insert(out.end(), more.begin(), more.end()); }

static Bytes words(std::initializer_list<uint32_t> values) {
    Bytes out;
    for (const uint32_t value : values) put32(out, value);
    return out;
}

static Bytes box(const char* type, std::initializer_list<Bytes> parts) {
    Bytes out(8);
    std::memcpy(&out[4], type, 4);
    for (const Bytes& part : parts) append(out, part);
    const auto size = uint32_t(out.size());
    for (int i = 0; i < 4; ++i) out[i] = uint8_t(size >> (24 - 8 * i));
    return out;
}

static std::vector<Bytes> nal_units(const uint8_t* data, size_t size) {
    std::vector<size_t> starts;
    for (size_t i = 0; i + 3 <= size; ++i) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            starts.push_back(i + 3);
            i += 2;
        }
    }
    std::vector<Bytes> units;
    for (size_t n = 0; n < starts.size(); ++n) {
        size_t end = n + 1 < starts.size() ? starts[n + 1] - 3 : size;
        while (end > starts[n] && data[end - 1] == 0) --end;
        units.emplace_back(data + starts[n], data + end);
    }
    return units;
}

static void draw(AVFrame* frame, int index, bool noise) {
    static uint32_t random = 0x9e3779b9;
    for (int plane = 0; plane < 3; ++plane) {
        const int width = plane ? (frame->width + 1) / 2 : frame->width;
        const int height = plane ? (frame->height + 1) / 2 : frame->height;
        for (int y = 0; y < height; ++y) {
            uint8_t* row = frame->data[plane] + y * frame->linesize[plane];
            for (int x = 0; x < width; ++x) {
                int value = plane == 0 ? 32 + (x * 2 + y + index * 5) % 190 : 64 + (x + y * plane + index * 3) % 128;
                if (noise) {
                    random ^= random << 13;
                    random ^= random >> 17;
                    random ^= random << 5;
                    value = std::clamp(value + int(random % 81) - 40, 16, 235);
                }
                row[x] = uint8_t(value);
            }
        }
    }
}

struct Video {
    std::vector<Sample> samples;
    Bytes config;
    int64_t delay = 0;
};

static void receive(AVCodecContext* codec, AVPacket* packet, Video& video) {
    while (avcodec_receive_packet(codec, packet) == 0) {
        Sample sample{{}, packet->dts, packet->pts, (packet->flags & AV_PKT_FLAG_KEY) != 0};
        for (const Bytes& unit : nal_units(packet->data, size_t(packet->size))) {
            put32(sample.data, uint32_t(unit.size()));
            append(sample.data, unit);
        }
        video.samples.push_back(std::move(sample));
        av_packet_unref(packet);
    }
}

static Video encode(const Clip& clip) {
    const AVCodec* encoder = avcodec_find_encoder_by_name("libx264");
    AVCodecContext* codec = encoder ? avcodec_alloc_context3(encoder) : nullptr;
    if (!codec) fail("the pinned FFmpeg has no libx264");
    codec->width = clip.width;
    codec->height = clip.height;
    codec->pix_fmt = AV_PIX_FMT_YUV420P;
    codec->time_base = {1, clip.rate};
    codec->framerate = {clip.rate, 1};
    codec->gop_size = clip.gop;
    codec->max_b_frames = clip.b_frames;
    codec->thread_count = 2;
    codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (clip.noise) {
        codec->bit_rate = codec->rc_max_rate = 12'000'000;
        codec->rc_buffer_size = 12'000'000;
        av_opt_set(codec->priv_data, "preset", "ultrafast", 0);
    }
    if (avcodec_open2(codec, encoder, nullptr) < 0) fail("libx264 does not open");

    Video video;
    Bytes sps, pps;
    for (const Bytes& unit : nal_units(codec->extradata, size_t(codec->extradata_size))) {
        if ((unit[0] & 31) == 7) sps = unit;
        if ((unit[0] & 31) == 8) pps = unit;
    }
    if (sps.size() < 4 || pps.empty()) fail("no SPS or PPS");
    video.config = {1, sps[1], sps[2], sps[3], 0xff, 0xe1};
    put16(video.config, uint32_t(sps.size()));
    append(video.config, sps);
    video.config.push_back(1);
    put16(video.config, uint32_t(pps.size()));
    append(video.config, pps);

    AVFrame* frame = av_frame_alloc();
    AVPacket* packet = av_packet_alloc();
    frame->format = codec->pix_fmt;
    frame->width = clip.width;
    frame->height = clip.height;
    if (av_frame_get_buffer(frame, 0) < 0) fail("no frame buffer");
    for (int i = 0; i < clip.frames; ++i) {
        if (av_frame_make_writable(frame) < 0) fail("no writable frame");
        draw(frame, i, clip.noise);
        frame->pts = i;
        if (avcodec_send_frame(codec, frame) < 0) fail("a frame was not encoded");
        receive(codec, packet, video);
    }
    avcodec_send_frame(codec, nullptr);
    receive(codec, packet, video);
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&codec);
    if (int(video.samples.size()) != clip.frames) fail("the encoder lost frames");
    video.delay = -video.samples.front().dts;
    for (Sample& sample : video.samples) {
        sample.dts += video.delay;
        sample.pts += video.delay;
    }
    return video;
}

static const Bytes kMatrix = words({0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000});

static Bytes track(uint32_t id, uint32_t scale, uint32_t step, const std::vector<Sample>& samples, int64_t start, const Clip* clip, const Bytes& entry) {
    const auto count = uint32_t(samples.size());
    const uint32_t duration = count * step, movie_duration = uint32_t(uint64_t(duration) * 1000 / scale);
    Bytes sizes = words({0, 0, count}), offsets = words({0, count}), keys = words({0, 0}), composition = words({0, count});
    uint32_t key_count = 0;
    for (uint32_t i = 0; i < count; ++i) {
        put32(sizes, uint32_t(samples[i].data.size()));
        put32(offsets, samples[i].offset);
        put32(composition, 1);
        put32(composition, uint32_t(samples[i].pts - samples[i].dts) * step);
        if (samples[i].key) {
            put32(keys, i + 1);
            ++key_count;
        }
    }
    keys[7] = uint8_t(key_count);
    const Bytes table = box("stbl", {box("stsd", {words({0, 1}), entry}), box("stts", {words({0, 1, count, step})}),
                                     clip ? box("stss", {keys}) : Bytes{}, clip ? box("ctts", {composition}) : Bytes{},
                                     box("stsc", {words({0, 1, 1, 1, 1})}), box("stsz", {sizes}), box("stco", {offsets})});
    const Bytes header = clip ? box("vmhd", {words({1, 0, 0})}) : box("smhd", {words({0, 0})});
    const Bytes data = box("dinf", {box("dref", {words({0, 1}), box("url ", {words({1})})})});
    const char* kind = clip ? "vide" : "soun";
    Bytes handler = words({0, 0});
    handler.insert(handler.end(), kind, kind + 4);
    handler.resize(handler.size() + 13);
    const Bytes media = box("mdia", {box("mdhd", {words({0, 0, 0, scale, duration, 0x55c40000})}), box("hdlr", {handler}),
                                     box("minf", {header, data, table})});
    return box("trak", {box("tkhd", {words({3, 0, 0, id, 0, movie_duration, 0, 0, 0, clip ? 0u : 0x01000000u}), kMatrix,
                                     words({clip ? uint32_t(clip->width) << 16 : 0u, clip ? uint32_t(clip->height) << 16 : 0u})}),
                        box("edts", {box("elst", {words({0, 1, movie_duration, uint32_t(start * step), 0x10000})})}), media});
}

static Bytes video_entry(const Clip& clip, const Bytes& config) {
    Bytes fields = words({0, 1, 0, 0, 0, 0});
    put16(fields, uint32_t(clip.width));
    put16(fields, uint32_t(clip.height));
    append(fields, words({0x480000, 0x480000, 0}));
    put16(fields, 1);
    fields.resize(fields.size() + 32);
    append(fields, words({0x0018ffff}));
    return box("avc1", {fields, box("avcC", {config})});
}

static Bytes audio_entry() {
    const auto descriptor = [](uint8_t tag, Bytes body) {
        body.insert(body.begin(), {tag, uint8_t(body.size())});
        return body;
    };
    Bytes config{0x40, 0x15, 0, 0, 0};
    append(config, words({2000, 2000}));
    append(config, descriptor(5, kAudioConfig));
    Bytes stream{0, 2, 0};
    append(stream, descriptor(4, config));
    append(stream, descriptor(6, {2}));
    return box("mp4a", {words({0, 1, 0, 0, 0x10010, 0, uint32_t(kAudioRate) << 16}), box("esds", {words({0}), descriptor(3, stream)})});
}

static void write_clip(const std::string& folder, const Clip& clip) {
    Video video = encode(clip);
    std::vector<Sample> audio;
    if (clip.audio) {
        const int64_t count = int64_t(clip.frames) * kAudioRate / clip.rate / kAudioSamples;
        for (int64_t i = 0; i < count; ++i) audio.push_back({kSilentFrame, i, i, true});
    }
    const Bytes type = box("ftyp", {{'i', 's', 'o', 'm', 0, 0, 2, 0, 'i', 's', 'o', 'm', 'a', 'v', 'c', '1'}});
    Bytes payload;
    const auto store = [&](Sample& sample) {
        sample.offset = uint32_t(type.size() + 8 + payload.size());
        append(payload, sample.data);
    };
    size_t next = 0;
    for (Sample& sample : video.samples) {
        while (next < audio.size() && audio[next].dts * kAudioSamples * clip.rate < sample.dts * kAudioRate) store(audio[next++]);
        store(sample);
    }
    while (next < audio.size()) store(audio[next++]);

    const uint32_t step = 512, duration = uint32_t(int64_t(clip.frames) * 1000 / clip.rate);
    Bytes movie_header = words({0, 0, 0, 1000, duration, 0x10000, 0x01000000, 0, 0});
    append(movie_header, kMatrix);
    append(movie_header, words({0, 0, 0, 0, 0, 0, 3}));
    const Bytes movie = box("moov", {box("mvhd", {movie_header}),
                                     track(1, uint32_t(clip.rate) * step, step, video.samples, video.delay, &clip, video_entry(clip, video.config)),
                                     clip.audio ? track(2, kAudioRate, kAudioSamples, audio, 0, nullptr, audio_entry()) : Bytes{}});
    const std::string path = folder + "/" + clip.name;
    FILE* file = std::fopen(path.c_str(), "wb");
    bool written = file != nullptr;
    for (const Bytes& part : {type, box("mdat", {payload}), movie})
        written = written && std::fwrite(part.data(), 1, part.size(), file) == part.size();
    if (!file || std::fclose(file) != 0 || !written) fail("a clip was not written");
    std::printf("  %s: %zu bytes\n", clip.name, payload.size());
}

int main(int argc, char** argv) {
    if (argc != 2) fail("usage: avplayer_clips <folder>");
    av_log_set_level(AV_LOG_ERROR);
    // The shapes tools/test_avplayer.ps1 gives its clips: B-frames, sizes off the guest alignment, larger than FFmpeg's
    // probe buffer, and the intro's 60 fps with audio.
    for (const Clip& clip : {Clip{"tiny.mp4", 128, 96, 15, 30, 15, 3, true, false}, Clip{"video.mp4", 128, 96, 15, 30, 15, 2, false, false},
                             Clip{"odd.mp4", 136, 90, 15, 15, 15, 3, false, false}, Clip{"long.mp4", 640, 360, 30, 90, 30, 0, true, true},
                             Clip{"queue.mp4", 128, 96, 60, 480, 60, 3, true, false}})
        write_clip(argv[1], clip);
    return 0;
}
