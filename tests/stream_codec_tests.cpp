// Headless H.264 round trips on synthetic game-like frames: capture size to access units, fragments, reassembly, decoding,
// key frame recovery after loss, resolution changes and measured latency. No window, no GPU, no audio device.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "dcp_stream_codec.h"
#include "online/stream_rate.h"
#include "online/stream_video.h"

namespace stream = sos::online::stream;
using Clock = std::chrono::steady_clock;

static int checks = 0;
static void Check(bool value, const char* what) {
    ++checks;
    if (!value) {
        std::fprintf(stderr, "FAIL %s\n", what);
        std::fflush(stderr);
        std::_Exit(1);
    }
}

static double Millis(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<double, std::milli>(to - from).count();
}

// A gradient sky, a moving ground, two moving sprites and a block of fine detail: smooth, hard-edged and noisy areas.
static std::vector<uint8_t> Scene(int width, int height, int frame) {
    std::vector<uint8_t> bgra(size_t(width) * size_t(height) * 4);
    unsigned noise = 12345u + unsigned(frame) * 2654435761u;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            uint8_t* p = &bgra[(size_t(y) * size_t(width) + size_t(x)) * 4];
            int b = 60 + y * 120 / height, g = 90 + y * 80 / height, r = 140 + x * 60 / width;
            if (y > height * 3 / 4) {
                const int stripe = ((x + frame * 6) / 48) & 1;
                b = stripe ? 40 : 60;
                g = stripe ? 70 : 90;
                r = stripe ? 50 : 80;
            }
            const int sx = (frame * 9) % (width - 120), sy = height / 2 + int(40.0 * std::sin(frame * 0.1));
            if (x >= sx && x < sx + 100 && y >= sy && y < sy + 140) {
                b = 30;
                g = 40;
                r = 220;
            }
            const int ox = width - 200 - (frame * 5) % (width - 400), oy = height / 4;
            if ((x - ox) * (x - ox) + (y - oy) * (y - oy) < 60 * 60) {
                b = 200;
                g = 220;
                r = 230;
            }
            if (x > width / 10 && x < width / 10 + 160 && y > 40 && y < 120) {
                noise = noise * 1664525u + 1013904223u;
                const int v = int(noise >> 24);
                b = g = r = v;
            }
            p[0] = uint8_t(b);
            p[1] = uint8_t(g);
            p[2] = uint8_t(r);
            p[3] = 255;
        }
    }
    return bgra;
}

static double MeanAbsoluteError(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    double sum = 0;
    size_t count = 0;
    for (size_t i = 0; i + 3 < a.size() && i < b.size(); i += 4) {
        for (int c = 0; c < 3; ++c) sum += std::fabs(double(a[i + size_t(c)]) - double(b[i + size_t(c)]));
        count += 3;
    }
    return count ? sum / double(count) : 255.0;
}

struct Stats {
    std::vector<double> values;
    void Add(double v) { values.push_back(v); }
    double Mean() const {
        double s = 0;
        for (double v : values) s += v;
        return values.empty() ? 0 : s / double(values.size());
    }
    double Percentile(double p) const {
        if (values.empty()) return 0;
        auto sorted = values;
        std::sort(sorted.begin(), sorted.end());
        return sorted[std::min(sorted.size() - 1, size_t(p * double(sorted.size())))];
    }
    double Max() const { return values.empty() ? 0 : *std::max_element(values.begin(), values.end()); }
};

static std::vector<stream::AccessUnit> ToUnits(stream::VideoReassembler& receiver, const std::vector<DcpStreamCodec::EncodedPacket>& packets,
                                               uint16_t id, uint32_t& frame, int width, int height, double now, const std::vector<uint32_t>& lose = {}) {
    std::vector<stream::AccessUnit> ready;
    for (const auto& packet : packets) {
        stream::AccessUnit unit;
        unit.stream = id;
        unit.frame = frame++;
        unit.key = packet.key;
        unit.width = uint16_t(width);
        unit.height = uint16_t(height);
        unit.capture_ms = uint32_t(now * 1000.0);
        unit.data = packet.data;
        std::vector<std::vector<uint8_t>> datagrams;
        Check(stream::Packetize(5, unit, datagrams), "the encoder output is framed");
        if (std::find(lose.begin(), lose.end(), unit.frame) != lose.end()) {
            for (size_t i = 1; i < datagrams.size(); ++i) receiver.Push(*stream::DecodeVideo(datagrams[i].data(), datagrams[i].size()), now);
            continue;
        }
        for (const auto& datagram : datagrams) {
            const auto fragment = stream::DecodeVideo(datagram.data(), datagram.size());
            Check(fragment.has_value(), "a produced fragment decodes");
            receiver.Push(*fragment, now);
        }
        for (auto& done : receiver.TakeReady()) ready.push_back(std::move(done));
    }
    return ready;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string why;
    const bool software = argc > 1 && std::string(argv[1]) == "--software";
    DcpStreamCodec::Encoder encoder;
    constexpr int kWidth = 1280, kHeight = 720, kFps = 60, kKbps = 6000;
    if (!encoder.Open(kWidth, kHeight, kFps, kKbps, &why, software ? DcpStreamCodec::Preference::SoftwareOnly : DcpStreamCodec::Preference::Automatic)) {
        std::printf("[skip-encoder] no H.264 encoder can start in this FFmpeg: %s\n", why.c_str());
        return 3;
    }
    std::printf("encoder: %s\n", encoder.name().c_str());
    DcpStreamCodec::Decoder decoder;
    Check(decoder.Open(&why), "the decoder opens");

    {
        DcpStreamCodec::Encoder odd;
        Check(!odd.Open(1281, 720, 60, 6000, &why), "an odd size is refused");
        Check(!odd.Open(1280, 720, 0, 6000, &why), "an invalid frame rate is refused");
    }

    stream::VideoReassembler receiver(5);
    Stats encode_ms, decode_ms, size_bytes, pipeline_ms, error, convert_ms, codec_ms, decode_codec_ms, decode_convert_ms;
    std::vector<DcpStreamCodec::EncodedPacket> packets;
    uint32_t frame_number = 0;
    uint64_t total_bytes = 0, produced = 0, key_frames = 0, displayed = 0;
    int first_output = -1;
    std::vector<uint8_t> source_for_error;
    const int kFrames = 240;
    for (int i = 0; i < kFrames; ++i) {
        const auto source = Scene(kWidth, kHeight, i);
        packets.clear();
        const bool force = i == 0 || i == 120;
        const auto t0 = Clock::now();
        Check(encoder.Encode(source.data(), kWidth * 4, force, packets, &why), "a frame encodes");
        const auto t1 = Clock::now();
        encode_ms.Add(Millis(t0, t1));
        convert_ms.Add(encoder.last_convert_ms());
        codec_ms.Add(encoder.last_codec_ms());
        if (!packets.empty() && first_output < 0) first_output = i;
        const auto units = ToUnits(receiver, packets, 1, frame_number, kWidth, kHeight, i / 60.0);
        for (const auto& packet : packets) {
            total_bytes += packet.data.size();
            ++produced;
            key_frames += packet.key ? 1 : 0;
            size_bytes.Add(double(packet.data.size()));
        }
        for (const auto& unit : units) {
            DcpStreamCodec::DecodedPicture picture;
            const auto d0 = Clock::now();
            const bool shown = decoder.Decode(unit.data.data(), unit.data.size(), picture, &why);
            const auto d1 = Clock::now();
            Check(shown || why.empty(), "a unit decodes without error");
            if (shown) {
                decode_ms.Add(Millis(d0, d1));
                decode_codec_ms.Add(decoder.last_codec_ms());
                decode_convert_ms.Add(decoder.last_convert_ms());
                pipeline_ms.Add(Millis(t0, d1));
                ++displayed;
                Check(picture.width == kWidth && picture.height == kHeight, "the picture has the captured size");
                if (i >= 30) error.Add(MeanAbsoluteError(source, picture.bgra));
                if (i == 100) source_for_error = picture.bgra;
            }
        }
    }
    Check(first_output >= 0, "the encoder produced output");
    Check(key_frames >= 2, "forced key frames are honoured");
    Check(displayed + 3 >= produced && displayed > 100, "every produced unit decodes to a picture");
    Check(error.Mean() < 8.0, "the decoded picture matches the source (colour, range and orientation)");
    const double kbps = double(total_bytes) * 8.0 / (double(kFrames) / double(kFps)) / 1000.0;
    std::printf("measured on this machine, %dx%d at %d fps, target %d kbit/s, %s\n", kWidth, kHeight, kFps, kKbps, encoder.name().c_str());
    std::printf("  encoder delay: first output after %d input frames\n", first_output);
    std::printf("  encode   ms: mean %.2f  p95 %.2f  max %.2f\n", encode_ms.Mean(), encode_ms.Percentile(0.95), encode_ms.Max());
    std::printf("    of which BGRA->NV12 mean %.2f  p95 %.2f; the encoder itself mean %.2f  p95 %.2f\n", convert_ms.Mean(), convert_ms.Percentile(0.95), codec_ms.Mean(), codec_ms.Percentile(0.95));
    std::printf("  decode   ms: mean %.2f  p95 %.2f  max %.2f\n", decode_ms.Mean(), decode_ms.Percentile(0.95), decode_ms.Max());
    std::printf("    of which the decoder itself mean %.2f  p95 %.2f; picture to BGRA mean %.2f  p95 %.2f\n", decode_codec_ms.Mean(), decode_codec_ms.Percentile(0.95), decode_convert_ms.Mean(), decode_convert_ms.Percentile(0.95));
    std::printf("  encode+decode per frame ms: mean %.2f  p95 %.2f\n", pipeline_ms.Mean(), pipeline_ms.Percentile(0.95));
    std::printf("  access unit bytes: mean %.0f  p95 %.0f  max %.0f; bitrate %.0f kbit/s; key frames %llu\n", size_bytes.Mean(),
                size_bytes.Percentile(0.95), size_bytes.Max(), kbps, static_cast<unsigned long long>(key_frames));
    std::printf("  mean absolute colour error %.2f of 255\n", error.Mean());
    std::printf("  60 fps budget (16.7 ms) met at p95 by the encoder step: %s\n", encode_ms.Percentile(0.95) < 16.7 ? "yes" : "no");
    Check(encode_ms.Percentile(0.95) < 250.0, "the encoder is not stalled");

    // Packet loss: a whole key-less frame loses a fragment; the receiver asks, the encoder answers, the decoder resumes.
    {
        stream::VideoReassembler lossy(5);
        DcpStreamCodec::Decoder follower;
        Check(follower.Open(&why), "a second decoder opens");
        stream::KeyFramePolicy policy;
        uint32_t frame = 0;
        uint64_t pictures = 0, bad_pictures = 0;
        bool resumed_on_key = false;
        double now = 0;
        for (int i = 0; i < 90; ++i) {
            now = i / 60.0;
            const auto source = Scene(kWidth, kHeight, 300 + i);
            packets.clear();
            stream::KeyReason reason;
            const bool key = policy.Take(now, &reason);
            Check(encoder.Encode(source.data(), kWidth * 4, key, packets, &why), "encode under loss");
            const std::vector<uint32_t> lose = i == 40 ? std::vector<uint32_t>{frame} : std::vector<uint32_t>{};
            std::vector<stream::AccessUnit> units;
            if (!packets.empty()) units = ToUnits(lossy, packets, 3, frame, kWidth, kHeight, now, lose);
            if (lossy.TakeKeyRequest(now)) policy.Request(stream::KeyReason::kLoss);
            for (const auto& unit : units) {
                DcpStreamCodec::DecodedPicture picture;
                if (follower.Decode(unit.data.data(), unit.data.size(), picture, &why)) {
                    ++pictures;
                    if (i > 40 && unit.key) resumed_on_key = true;
                    if (MeanAbsoluteError(source, picture.bgra) > 20.0) ++bad_pictures;
                }
            }
        }
        Check(lossy.stats().frames_lost >= 1, "the lost fragment was noticed");
        Check(resumed_on_key, "the stream resumed on a requested key frame");
        Check(bad_pictures == 0, "no corrupted picture was ever delivered to the display");
        Check(pictures > 45, "most pictures still arrived");
        std::printf("  loss recovery: %llu pictures, %llu frames lost, %llu delta frames held back for the key frame\n",
                    static_cast<unsigned long long>(pictures), static_cast<unsigned long long>(lossy.stats().frames_lost),
                    static_cast<unsigned long long>(lossy.stats().frames_dropped_waiting_key));
    }

    // Resolution change: a new profile reopens the encoder on a new stream and the decoder follows at its key frame.
    {
        DcpStreamCodec::Encoder small;
        Check(small.Open(960, 540, 30, 1500, &why), "a smaller profile opens");
        DcpStreamCodec::Decoder next;
        Check(next.Open(&why), "the decoder restarts for the new stream");
        stream::VideoReassembler fresh(5);
        uint32_t frame = 0;
        bool seen = false;
        for (int i = 0; i < 40 && !seen; ++i) {
            const auto source = Scene(960, 540, i);
            packets.clear();
            Check(small.Encode(source.data(), 960 * 4, i == 0, packets, &why), "the small profile encodes");
            for (const auto& unit : ToUnits(fresh, packets, 4, frame, 960, 540, i / 30.0)) {
                DcpStreamCodec::DecodedPicture picture;
                if (next.Decode(unit.data.data(), unit.data.size(), picture, &why)) {
                    Check(picture.width == 960 && picture.height == 540, "the new stream has its own size");
                    seen = true;
                    break;
                }
            }
        }
        Check(seen, "the new stream shows a picture");
    }

    // Garbage never crashes the decoder, and the next key frame still works.
    {
        DcpStreamCodec::DecodedPicture picture;
        std::vector<uint8_t> junk(2000);
        for (size_t i = 0; i < junk.size(); ++i) junk[i] = uint8_t(i * 7 + 3);
        decoder.Decode(junk.data(), junk.size(), picture, &why);
        decoder.Reset();
        const auto source = Scene(kWidth, kHeight, 500);
        packets.clear();
        Check(encoder.Encode(source.data(), kWidth * 4, true, packets, &why), "encode a recovery key frame");
        bool recovered = false;
        for (const auto& packet : packets) recovered |= decoder.Decode(packet.data.data(), packet.data.size(), picture, &why);
        for (int i = 0; i < 40 && !recovered; ++i) {
            packets.clear();
            encoder.Encode(source.data(), kWidth * 4, false, packets, &why);
            for (const auto& packet : packets) recovered |= decoder.Decode(packet.data.data(), packet.data.size(), picture, &why);
        }
        Check(recovered, "a key frame after garbage decodes");
    }

    encoder.Close();
    Check(!encoder.is_open(), "the encoder closes");
    std::printf("stream codec: %d checks passed\n", checks);
    return 0;
}
