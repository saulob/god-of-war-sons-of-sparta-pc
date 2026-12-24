// Headless H.264 round trips on synthetic game-like frames: backend selection, capture size to access units, fragments,
// reassembly, decoding, key frame recovery after loss, resolution changes, in-place rate changes and measured latency.
// No window and no audio device; hardware backends use the GPU's codec engines only.
//   stream_codec_tests [--encoder auto|software|hardware|NAME] [--decoder auto|software|hardware]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "dcp_stream_codec.h"
#include "online/stream_decode.h"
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
    void Print(const char* what) const {
        std::printf("  %s ms: mean %.2f  p50 %.2f  p95 %.2f  p99 %.2f  max %.2f\n", what, Mean(), Percentile(0.50),
                    Percentile(0.95), Percentile(0.99), Max());
    }
};

static DcpStreamCodec::Preference ParsePreference(const std::string& text, std::string& only) {
    if (text == "software") return DcpStreamCodec::Preference::SoftwareOnly;
    if (text == "hardware") return DcpStreamCodec::Preference::HardwareOnly;
    if (text != "auto") only = text;
    return DcpStreamCodec::Preference::Automatic;
}

static void PrintAttempts(const char* what, const std::vector<DcpStreamCodec::Attempt>& attempts) {
    for (const auto& attempt : attempts) {
        std::printf("  %s try %-16s opened=%d working=%d delay=%d%s%s\n", what, attempt.name.c_str(), attempt.opened,
                    attempt.working, attempt.delay_frames, attempt.why.empty() ? "" : "  ", attempt.why.c_str());
    }
}

static std::vector<stream::AccessUnit> ToUnits(stream::VideoReassembler& receiver, const std::vector<DcpStreamCodec::EncodedPacket>& packets,
                                               uint16_t id, uint32_t& frame, int width, int height, double now, const std::vector<uint32_t>& lose = {},
                                               const std::vector<uint32_t>& nick = {}) {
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
        // A lost frame is one that lost more fragments than its parity covers; a nicked one loses a single fragment.
        const bool broken = std::find(lose.begin(), lose.end(), unit.frame) != lose.end();
        const bool nicked = std::find(nick.begin(), nick.end(), unit.frame) != nick.end();
        for (size_t i = 0; i < datagrams.size(); ++i) {
            const auto fragment = stream::DecodeVideo(datagrams[i].data(), datagrams[i].size());
            Check(fragment.has_value(), "a produced fragment decodes");
            if (nicked && i == 0) continue;
            if (broken && i <= fragment->parity) continue;
            receiver.Push(*fragment, now);
        }
        for (auto& done : receiver.TakeReady()) ready.push_back(std::move(done));
    }
    return ready;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string why;
    std::string encoder_mode = "auto", decoder_mode = "auto";
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string option = argv[i];
        if (option == "--encoder") encoder_mode = argv[i + 1];
        else if (option == "--decoder") decoder_mode = argv[i + 1];
    }
    std::string only, decoder_only;
    const auto encoder_preference = ParsePreference(encoder_mode, only);
    const auto decoder_preference = ParsePreference(decoder_mode, decoder_only);
    std::printf("encoder candidates in this FFmpeg:");
    for (const auto& name : DcpStreamCodec::EncoderCandidates()) std::printf(" %s", name.c_str());
    std::printf("\n");
    Check(!DcpStreamCodec::EncoderCandidates().empty(), "the pinned FFmpeg has H.264 encoders");
    Check(DcpStreamCodec::EncoderCandidates().back() == "libx264", "x264 is the last candidate on every platform");
    DcpStreamCodec::Encoder encoder;
    constexpr int kWidth = 1280, kHeight = 720, kFps = 60, kKbps = 6000;
    const bool opened = encoder.Open(kWidth, kHeight, kFps, kKbps, &why, encoder_preference, only);
    PrintAttempts("encoder", encoder.attempts());
    if (!opened) {
        // x264 is in every build: only a hardware-only run may find nothing on a machine without codec engines.
        Check(encoder_preference == DcpStreamCodec::Preference::HardwareOnly || !only.empty(), "x264 always starts");
        std::printf("[skip-encoder] no %s H.264 encoder started here: %s\n", encoder_mode.c_str(), why.c_str());
        return 3;
    }
    std::printf("encoder: %s (%s), %d frame(s) of delay at start\n", encoder.name().c_str(),
                encoder.hardware() ? "hardware" : "software", encoder.attempts().back().delay_frames);
    Check(encoder.attempts().back().delay_frames >= 0 &&
              encoder.attempts().back().delay_frames <= DcpStreamCodec::Encoder::kMaxDelayFrames,
          "the chosen encoder holds back at most two frames");
    Check(encoder_preference != DcpStreamCodec::Preference::SoftwareOnly || encoder.name() == "libx264", "software means x264");
    Check(encoder_preference != DcpStreamCodec::Preference::HardwareOnly || encoder.hardware(), "hardware means a GPU engine");
    DcpStreamCodec::Decoder decoder;
    const bool decoding = decoder.Open(&why, decoder_preference);
    PrintAttempts("decoder", decoder.attempts());
    if (!decoding && decoder_preference == DcpStreamCodec::Preference::HardwareOnly) {
        std::printf("[skip-decoder] no hardware H.264 decoder started here: %s\n", why.c_str());
        return 3;
    }
    Check(decoding, "the decoder opens");
    std::printf("decoder: %s\n", decoder.name().c_str());
    Check(decoder_preference != DcpStreamCodec::Preference::SoftwareOnly || !decoder.hardware(), "software decoding is honoured");

    {
        DcpStreamCodec::Encoder odd;
        Check(!odd.Open(1281, 720, 60, 6000, &why), "an odd size is refused");
        Check(!odd.Open(1280, 720, 0, 6000, &why), "an invalid frame rate is refused");
    }

    stream::VideoReassembler receiver(5);
    Stats encode_ms, decode_ms, size_bytes, pipeline_ms, error, convert_ms, upload_ms, codec_ms, decode_codec_ms,
        decode_download_ms, decode_convert_ms;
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
        upload_ms.Add(encoder.last_upload_ms());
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
                decode_download_ms.Add(decoder.last_download_ms());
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
    Check(first_output <= DcpStreamCodec::Encoder::kMaxDelayFrames, "the stream starts within two frames");
    Check(key_frames >= 2, "forced key frames are honoured");
    Check(displayed + 3 >= produced && displayed > 100, "every produced unit decodes to a picture");
    Check(error.Mean() < 8.0, "the decoded picture matches the source (colour, range and orientation)");
    const double kbps = double(total_bytes) * 8.0 / (double(kFrames) / double(kFps)) / 1000.0;
    std::printf("measured on this machine, %dx%d at %d fps, target %d kbit/s, %s -> %s\n", kWidth, kHeight, kFps, kKbps,
                encoder.name().c_str(), decoder.name().c_str());
    std::printf("  encoder delay: first output after %d input frames\n", first_output);
    encode_ms.Print("encode total     ");
    convert_ms.Print("  BGRA->NV12     ");
    upload_ms.Print("  NV12 upload    ");
    codec_ms.Print("  encoder        ");
    decode_ms.Print("decode total     ");
    decode_codec_ms.Print("  decoder        ");
    decode_download_ms.Print("  GPU download   ");
    decode_convert_ms.Print("  picture->BGRA  ");
    pipeline_ms.Print("encode+decode    ");
    std::printf("  access unit bytes: mean %.0f  p95 %.0f  max %.0f; bitrate %.0f kbit/s; key frames %llu\n", size_bytes.Mean(),
                size_bytes.Percentile(0.95), size_bytes.Max(), kbps, static_cast<unsigned long long>(key_frames));
    std::printf("  mean absolute colour error %.2f of 255\n", error.Mean());
    std::printf("  60 fps budget (16.7 ms) met at p95 by the encoder step: %s\n", encode_ms.Percentile(0.95) < 16.7 ? "yes" : "no");
    Check(encode_ms.Percentile(0.95) < 250.0, "the encoder is not stalled");

    // Rate change: NVENC and x264 take a new rate in the running session; the others are reopened by the stream.
    {
        const bool in_place = encoder.SetBitrate(kKbps / 3);
        std::printf("  rate change in place: %s\n", in_place ? "yes" : "no (the stream reopens this encoder)");
        Check(in_place == (encoder.name() == "h264_nvenc" || encoder.name() == "libx264"), "in-place rate changes match the backend");
        if (in_place) {
            uint64_t bytes = 0;
            for (int i = 0; i < 120; ++i) {
                const auto source = Scene(kWidth, kHeight, 600 + i);
                packets.clear();
                Check(encoder.Encode(source.data(), kWidth * 4, false, packets, &why), "encode after a rate change");
                if (i >= 60) for (const auto& packet : packets) bytes += packet.data.size();
            }
            const double lowered = double(bytes) * 8.0 / 1.0 / 1000.0;
            std::printf("  after the change: %.0f kbit/s (target %d)\n", lowered, kKbps / 3);
            Check(lowered < kKbps / 3 * 1.5, "the lower rate takes effect");
            Check(encoder.SetBitrate(kKbps), "the rate goes back up");
        }
    }

    // Packet loss: a whole key-less frame loses a fragment; the receiver asks, the encoder answers, the decoder resumes.
    {
        stream::VideoReassembler lossy(5);
        DcpStreamCodec::Decoder follower;
        Check(follower.Open(&why, decoder_preference), "a second decoder opens");
        stream::KeyFramePolicy policy;
        uint32_t frame = 0;
        uint64_t pictures = 0, bad_pictures = 0;
        int resumed_at = 0;
        double now = 0;
        for (int i = 0; i < 90; ++i) {
            now = i / 60.0;
            const auto source = Scene(kWidth, kHeight, 300 + i);
            packets.clear();
            stream::KeyReason reason;
            const bool key = policy.Take(now, &reason);
            Check(encoder.Encode(source.data(), kWidth * 4, key, packets, &why), "encode under loss");
            const std::vector<uint32_t> lose = i == 40 ? std::vector<uint32_t>{frame} : std::vector<uint32_t>{};
            const std::vector<uint32_t> nick = i == 20 ? std::vector<uint32_t>{frame} : std::vector<uint32_t>{};
            std::vector<stream::AccessUnit> units;
            if (!packets.empty()) units = ToUnits(lossy, packets, 3, frame, kWidth, kHeight, now, lose, nick);
            if (lossy.TakeKeyRequest(now)) policy.Request(stream::KeyReason::kLoss);
            for (const auto& unit : units) {
                DcpStreamCodec::DecodedPicture picture;
                if (follower.Decode(unit.data.data(), unit.data.size(), picture, &why)) {
                    ++pictures;
                    if (i > 40 && unit.key && !resumed_at) resumed_at = i;
                    if (MeanAbsoluteError(source, picture.bgra) > 20.0) ++bad_pictures;
                }
            }
        }
        Check(lossy.stats().frames_recovered >= 1, "a single lost fragment was rebuilt from parity");
        Check(lossy.stats().frames_lost >= 1, "a frame that lost more than its parity was noticed");
        Check(resumed_at > 0 && resumed_at < 55, "the stream resumed on a requested key frame, not on the next periodic one");
        Check(bad_pictures == 0, "no corrupted picture was ever delivered to the display");
        Check(pictures > 45, "most pictures still arrived");
        std::printf("  loss recovery: %llu pictures, %llu frames lost, %llu delta frames held back for the key frame\n",
                    static_cast<unsigned long long>(pictures), static_cast<unsigned long long>(lossy.stats().frames_lost),
                    static_cast<unsigned long long>(lossy.stats().frames_dropped_waiting_key));
    }

    // Resolution change: a new profile reopens the encoder on a new stream and the decoder follows at its key frame.
    {
        DcpStreamCodec::Encoder small;
        Check(small.Open(960, 540, 30, 1500, &why, encoder_preference, only), "a smaller profile opens");
        Check(small.name() == encoder.name(), "the smaller profile keeps the backend");
        DcpStreamCodec::Decoder next;
        Check(next.Open(&why, decoder_preference), "the decoder restarts for the new stream");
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

    // The default stream: the game's own 1080p at 60 fps and 20 Mbit/s, key frames included, framed with parity.
    {
        DcpStreamCodec::Encoder full;
        Check(full.Open(1920, 1080, 60, 20000, &why, encoder_preference, only), "the 1080p60 profile opens");
        DcpStreamCodec::Decoder full_decoder;
        Check(full_decoder.Open(&why, decoder_preference), "the decoder opens for 1080p");
        stream::VideoReassembler assembler(5);
        uint32_t frame = 0;
        uint64_t pictures = 0, keys = 0, compared = 0;
        double error_sum = 0;
        size_t largest = 0;
        std::vector<double> encode_ms;
        for (int i = 0; i < 120; ++i) {
            const auto source = Scene(1920, 1080, i);
            packets.clear();
            Check(full.Encode(source.data(), 1920 * 4, i % 60 == 0, packets, &why), "1080p encodes");
            encode_ms.push_back(full.last_convert_ms() + full.last_upload_ms() + full.last_codec_ms());
            for (const auto& packet : packets) {
                largest = std::max(largest, packet.data.size());
                keys += packet.key ? 1 : 0;
            }
            for (const auto& unit : ToUnits(assembler, packets, 6, frame, 1920, 1080, i / 60.0)) {
                DcpStreamCodec::DecodedPicture picture;
                if (!full_decoder.Decode(unit.data.data(), unit.data.size(), picture, &why)) continue;
                ++pictures;
                Check(picture.width == 1920 && picture.height == 1080, "the decoded picture is the game's 1080p");
                if (i >= 30) {
                    error_sum += MeanAbsoluteError(source, picture.bgra);
                    ++compared;
                }
            }
        }
        Check(pictures + 3 >= 120 && keys >= 2, "1080p60 decodes steadily and honours forced key frames");
        Check(compared > 0 && error_sum / double(compared) < 8.0, "1080p keeps the picture's colours and edges");
        Check(largest <= stream::kMaxFrameBytes, "the largest 1080p unit fits the framing");
        std::sort(encode_ms.begin(), encode_ms.end());
        std::printf("  1080p60 at 20 Mbit/s: encoder step p50 %.2f ms, p95 %.2f ms, largest unit %zu bytes, %llu pictures\n",
                    encode_ms[encode_ms.size() / 2], encode_ms[encode_ms.size() * 95 / 100], largest,
                    static_cast<unsigned long long>(pictures));
    }

    // The reported failure on the real codecs: the guest's decoder must never see a delta frame before its parameter sets.
    {
        DcpStreamCodec::Encoder live;
        Check(live.Open(kWidth, kHeight, kFps, kKbps, &why, encoder_preference, only), "an encoder opens for the start check");
        std::vector<stream::AccessUnit> units;
        uint32_t number = 0;
        auto encode = [&](int index, bool force) {
            const auto source = Scene(kWidth, kHeight, index);
            std::vector<DcpStreamCodec::EncodedPacket> out;
            Check(live.Encode(source.data(), kWidth * 4, force, out, &why), "the start check encodes");
            for (const auto& packet : out) {
                stream::AccessUnit unit;
                unit.stream = 1;
                unit.frame = number++;
                unit.key = packet.key;
                unit.data = packet.data;
                units.push_back(std::move(unit));
            }
        };
        constexpr int kKeyAsked = int(stream::kMaxDecodeBacklog) + 6;
        for (int i = 0; i < 52; ++i) encode(i, i == 0 || i == kKeyAsked);
        live.SetBitrate(kKbps / 2);
        for (int i = 0; i <= DcpStreamCodec::Encoder::kMaxDelayFrames; ++i) encode(52 + i, i == 0);
        int keys = 0;
        for (const auto& unit : units) {
            if (!unit.key) continue;
            ++keys;
            Check(stream::SelfContained(unit.data), "every key frame carries SPS and PPS ahead of its IDR slice");
        }
        Check(!units.empty() && units.front().key, "the first unit after the proof picture is a key frame");
        Check(keys >= 3, "and so is every requested one, also after a rate change");
        size_t second_key = 1;
        while (!units[second_key].key) ++second_key;
        Check(second_key > stream::kMaxDecodeBacklog, "the first chain is longer than the queue");

        DcpStreamCodec::Decoder cold;
        Check(cold.Open(&why, decoder_preference), "a cold decoder opens");
        DcpStreamCodec::DecodedPicture picture;
        const bool shown = cold.Decode(units[1].data.data(), units[1].data.size(), picture, &why);
        Check(!shown && !why.empty(), "reproduced: a delta frame fed without its key frame is a decoder error");

        DcpStreamCodec::Decoder decoder_under_test;
        Check(decoder_under_test.Open(&why, decoder_preference), "the guest's decoder opens late");
        stream::DecodeQueue queue;
        stream::DecoderGate gate;
        int pictures = 0, errors = 0;
        auto drain = [&] {
            stream::AccessUnit unit;
            while (queue.Pop(unit)) {
                if (!gate.Admit(unit)) continue;
                const bool out = decoder_under_test.Decode(unit.data.data(), unit.data.size(), picture, &why);
                if (!out && !why.empty()) ++errors;
                else gate.Fed(unit, out);
                if (out) ++pictures;
            }
        };
        for (size_t i = 0; i < second_key; ++i) queue.Push(units[i]);
        drain();
        Check(errors == 0 && pictures == 0, "after a backlog that cost the key frame nothing reaches the decoder");
        for (size_t i = second_key; i < units.size(); ++i) {
            queue.Push(units[i]);
            drain();
        }
        Check(errors == 0 && pictures >= int(units.size() - second_key) - 2, "the next key frame starts the picture with no error");
        Check(decoder_preference != DcpStreamCodec::Preference::HardwareOnly || decoder_under_test.hardware(),
              "and hardware decoding is kept");

        const bool hardware = decoder_under_test.hardware();
        const auto reopening = Clock::now();
        Check(decoder_under_test.Open(&why, decoder_preference), "the decoder opens again for a new stream");
        Check(decoder_under_test.Decode(units[0].data.data(), units[0].data.size(), picture, &why) || why.empty(), "and takes its key frame");
        std::printf("  decoder opened again and fed in %.0f ms\n", Millis(reopening, Clock::now()));
        Check(decoder_under_test.hardware() == hardware, "on the same kind of decoder");
        Check(decoder_under_test.Open(&why, DcpStreamCodec::Preference::SoftwareOnly) && !decoder_under_test.hardware(),
              "the software decoder replaces it when asked");
        Check(decoder_under_test.Decode(units[0].data.data(), units[0].data.size(), picture, &why) || why.empty(), "and decodes too");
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
    decoder.Close();
    {
        DcpStreamCodec::Encoder nothing;
        Check(!nothing.Open(kWidth, kHeight, kFps, kKbps, &why, DcpStreamCodec::Preference::Automatic, "h264_none"),
              "an unknown backend name opens nothing");
        Check(nothing.attempts().empty() && !why.empty(), "and says why");
    }
    // Sessions are released: many opens in a row neither leak engines nor fail (consecutive invitations).
    for (int i = 0; i < 4; ++i) {
        DcpStreamCodec::Encoder again;
        Check(again.Open(kWidth, kHeight, kFps, kKbps, &why, encoder_preference, only), "the encoder reopens");
        DcpStreamCodec::Decoder again_decoder;
        Check(again_decoder.Open(&why, decoder_preference), "the decoder reopens");
    }
    std::printf("stream codec: %d checks passed\n", checks);
    return 0;
}
