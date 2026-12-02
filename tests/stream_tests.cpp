#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "online/stream_audio.h"
#include "online/stream_playout.h"
#include "online/stream_protocol.h"
#include "online/stream_rate.h"
#include "online/stream_video.h"

namespace stream = sos::online::stream;

static int checks = 0;
static void Check(bool value, const char* what) {
    ++checks;
    if (!value) {
        std::fprintf(stderr, "FAIL %s\n", what);
        std::exit(1);
    }
}

static std::vector<uint8_t> Bytes(size_t size, uint8_t seed) {
    std::vector<uint8_t> data(size);
    for (size_t i = 0; i < size; ++i) data[i] = uint8_t(seed + i * 31);
    return data;
}

static stream::AccessUnit Unit(uint32_t frame, bool key, size_t size, uint32_t capture_ms = 0, uint16_t id = 1) {
    stream::AccessUnit unit;
    unit.stream = id;
    unit.frame = frame;
    unit.key = key;
    unit.width = 1280;
    unit.height = 720;
    unit.capture_ms = capture_ms ? capture_ms : frame * 16;
    unit.data = Bytes(size, uint8_t(frame));
    return unit;
}

static std::vector<stream::VideoFragment> Fragments(const stream::AccessUnit& unit, uint32_t session = 9) {
    std::vector<std::vector<uint8_t>> datagrams;
    Check(stream::Packetize(session, unit, datagrams), "an access unit is framed");
    std::vector<stream::VideoFragment> out;
    for (const auto& datagram : datagrams) {
        Check(datagram.size() <= stream::kMaxDatagram, "every datagram fits one UDP packet");
        const auto fragment = stream::DecodeVideo(datagram.data(), datagram.size());
        Check(fragment.has_value(), "a fragment decodes");
        out.push_back(*fragment);
    }
    return out;
}

static void TestProtocolRoundTrips() {
    stream::VideoFragment video;
    video.session = 3;
    video.stream = 2;
    video.frame = 77;
    video.index = 1;
    video.count = 4;
    video.key = true;
    video.width = 1280;
    video.height = 720;
    video.capture_ms = 123456;
    video.payload = Bytes(500, 7);
    auto bytes = stream::Encode(video);
    stream::DecodeError error = stream::DecodeError::kBadValue;
    const auto back = stream::DecodeVideo(bytes.data(), bytes.size(), &error);
    Check(back && error == stream::DecodeError::kNone && back->payload == video.payload && back->key && back->frame == 77 &&
              back->capture_ms == 123456 && back->count == 4 && back->width == 1280,
          "video fragment round trip");
    Check(bytes.size() == stream::kVideoHeaderBytes + 500, "the video header is 28 bytes");
    Check(stream::TypeOf(bytes.data(), bytes.size()) == stream::PacketType::kVideo, "type detection");

    stream::AudioChunk audio;
    audio.session = 3;
    audio.seq = 9;
    audio.capture_ms = 4000;
    audio.frames = 256;
    audio.samples.assign(512, 0);
    for (size_t i = 0; i < audio.samples.size(); ++i) audio.samples[i] = int16_t(int(i) * 50 - 12000);
    bytes = stream::Encode(audio);
    const auto audio_back = stream::DecodeAudio(bytes.data(), bytes.size());
    Check(audio_back && audio_back->samples == audio.samples && audio_back->seq == 9 && bytes.size() <= stream::kMaxDatagram,
          "audio chunk round trip");
    Check(bytes.size() == stream::kAudioHeaderBytes + 1024, "a 256-frame stereo chunk is 1044 bytes");

    stream::KeyRequest request{3, 2, stream::KeyReason::kDecoderError};
    bytes = stream::Encode(request);
    const auto request_back = stream::DecodeKeyRequest(bytes.data(), bytes.size());
    Check(request_back && request_back->reason == stream::KeyReason::kDecoderError && request_back->stream == 2,
          "key request round trip");

    stream::Report report{3, 2, 500, 120, 3, 1, 40, 5800, 59};
    bytes = stream::Encode(report);
    const auto report_back = stream::DecodeReport(bytes.data(), bytes.size());
    Check(report_back && report_back->lost == 3 && report_back->recv_kbps == 5800 && report_back->decoded_fps == 59,
          "report round trip");

    stream::Hello hello{3, 1920, 1080, 60, true};
    bytes = stream::Encode(hello);
    const auto hello_back = stream::DecodeHello(bytes.data(), bytes.size());
    Check(hello_back && hello_back->width == 1920 && hello_back->streaming, "hello round trip");
}

static void TestMalformedDatagrams() {
    stream::VideoFragment video;
    video.session = 1;
    video.count = 2;
    video.index = 0;
    video.width = 1280;
    video.height = 720;
    video.payload = Bytes(100, 1);
    const auto good = stream::Encode(video);
    stream::DecodeError error = stream::DecodeError::kNone;
    Check(!stream::DecodeVideo(good.data(), 10, &error) && error == stream::DecodeError::kTruncated, "truncated video");
    auto bad = good;
    bad[0] = 'X';
    Check(!stream::DecodeVideo(bad.data(), bad.size(), &error) && error == stream::DecodeError::kBadMagic, "bad magic");
    bad = good;
    bad[2] = 9;
    Check(!stream::DecodeVideo(bad.data(), bad.size(), &error) && error == stream::DecodeError::kBadVersion, "bad version");
    bad = good;
    bad[3] = 4;
    Check(!stream::DecodeVideo(bad.data(), bad.size(), &error) && error == stream::DecodeError::kBadType, "wrong type");
    Check(!stream::TypeOf(bad.data(), 2), "type of a stub");
    std::vector<uint8_t> big(stream::kMaxDatagram + 1, 0);
    std::memcpy(big.data(), good.data(), stream::kVideoHeaderBytes);
    Check(!stream::DecodeVideo(big.data(), big.size(), &error) && error == stream::DecodeError::kOversized, "oversized");
    video.index = 2;
    auto outside = stream::Encode(video);
    Check(!stream::DecodeVideo(outside.data(), outside.size(), &error), "fragment index outside its frame");
    video.index = 0;
    video.count = 0;
    outside = stream::Encode(video);
    Check(!stream::DecodeVideo(outside.data(), outside.size(), &error), "a frame without fragments");
    video.count = 300;
    outside = stream::Encode(video);
    Check(!stream::DecodeVideo(outside.data(), outside.size(), &error), "more fragments than the protocol allows");
    video.count = 2;
    video.width = 10;
    outside = stream::Encode(video);
    Check(!stream::DecodeVideo(outside.data(), outside.size(), &error), "a tiny picture");
    video.width = 5000;
    outside = stream::Encode(video);
    Check(!stream::DecodeVideo(outside.data(), outside.size(), &error), "an absurd picture");
    video.width = 1280;
    video.payload.clear();
    outside = stream::Encode(video);
    Check(!stream::DecodeVideo(outside.data(), outside.size(), &error), "an empty fragment");
    auto flags = good;
    flags[18] = 2;
    Check(!stream::DecodeVideo(flags.data(), flags.size(), &error), "unknown flags");
    auto codec = good;
    codec[19] = 9;
    Check(!stream::DecodeVideo(codec.data(), codec.size(), &error), "unknown codec");

    stream::AudioChunk audio;
    audio.frames = 100;
    audio.samples.assign(200, 1);
    auto chunk = stream::Encode(audio);
    chunk.pop_back();
    Check(!stream::DecodeAudio(chunk.data(), chunk.size(), &error), "audio with a missing sample");
    audio.frames = 300;
    audio.samples.assign(600, 1);
    chunk = stream::Encode(audio);
    Check(!stream::DecodeAudio(chunk.data(), chunk.size(), &error), "audio chunk beyond 256 frames");
    stream::Hello hello{1, 1280, 720, 0, false};
    auto bytes = stream::Encode(hello);
    Check(!stream::DecodeHello(bytes.data(), bytes.size(), &error), "a hello asking for 0 fps");
    stream::KeyRequest request{1, 1, stream::KeyReason::kLoss};
    bytes = stream::Encode(request);
    bytes.push_back(0);
    Check(!stream::DecodeKeyRequest(bytes.data(), bytes.size(), &error), "a key request with trailing bytes");
}

static void TestPacketizeLimits() {
    std::vector<std::vector<uint8_t>> out;
    Check(!stream::Packetize(1, Unit(1, true, 0), out), "an empty unit is not framed");
    Check(!stream::Packetize(1, Unit(1, true, stream::kMaxFrameBytes + 1), out), "an oversized unit is not framed");
    auto tiny = Unit(1, true, 100);
    tiny.width = 8;
    Check(!stream::Packetize(1, tiny, out), "an invalid picture size is not framed");
    Check(stream::Packetize(1, Unit(1, true, stream::kMaxFrameBytes), out) && out.size() == stream::kMaxFragments,
          "the largest unit is exactly the fragment limit");
    Check(stream::Packetize(1, Unit(1, true, 1), out) && out.size() == 1, "a one byte unit is one fragment");
    Check(stream::Packetize(1, Unit(1, true, stream::kMaxVideoPayload), out) && out.size() == 1, "a full payload is one fragment");
    Check(stream::Packetize(1, Unit(1, true, stream::kMaxVideoPayload + 1), out) && out.size() == 2, "one byte more is two");
}

static void Feed(stream::VideoReassembler& receiver, const stream::AccessUnit& unit, double now, const std::vector<size_t>& skip = {}) {
    for (const auto& fragment : Fragments(unit)) {
        if (std::find(skip.begin(), skip.end(), size_t(fragment.index)) != skip.end()) continue;
        receiver.Push(fragment, now);
    }
}

static void TestReassemblyInOrder() {
    stream::VideoReassembler receiver(9);
    const auto key = Unit(10, true, 9000);
    Feed(receiver, key, 1.0);
    auto ready = receiver.TakeReady();
    Check(ready.size() == 1 && ready[0].data == key.data && ready[0].key && ready[0].capture_ms == key.capture_ms,
          "a key frame is reassembled byte for byte");
    Check(!receiver.needs_key(), "the key frame repairs the start");
    uint32_t expected = 11;
    for (uint32_t frame = 11; frame < 40; ++frame) {
        Feed(receiver, Unit(frame, false, 800 + frame * 40), 1.0 + frame * 0.016);
        for (const auto& unit : receiver.TakeReady()) Check(unit.frame == expected++, "frames come out in order");
    }
    Check(expected == 40, "every delta frame arrives");
    Check(receiver.stats().frames_lost == 0, "nothing was lost");
}

static void TestFragmentOrderAndDuplicates() {
    stream::VideoReassembler receiver(9);
    Feed(receiver, Unit(1, true, 500), 0.0);
    receiver.TakeReady();
    const auto unit = Unit(2, false, 5000);
    auto fragments = Fragments(unit);
    std::reverse(fragments.begin(), fragments.end());
    for (const auto& fragment : fragments) {
        receiver.Push(fragment, 0.1);
        receiver.Push(fragment, 0.1);
    }
    const auto ready = receiver.TakeReady();
    Check(ready.size() == 1 && ready[0].data == unit.data, "reversed and duplicated fragments reassemble once");
    Check(receiver.stats().frames_lost == 0, "reordering inside a frame is not loss");
}

static void TestLossAndKeyFrameRecovery() {
    stream::VideoReassembler receiver(9);
    Feed(receiver, Unit(1, true, 4000), 0.0);
    Feed(receiver, Unit(2, false, 3000), 0.016);
    Check(receiver.TakeReady().size() == 2, "start of stream");
    Check(!receiver.TakeKeyRequest(0.02), "no request while the chain is intact");
    Feed(receiver, Unit(3, false, 3000), 0.032, {1});
    Feed(receiver, Unit(4, false, 3000), 0.048);
    const auto after_loss = receiver.TakeReady();
    Check(after_loss.empty(), "a frame after a lost one never reaches the decoder");
    Check(receiver.needs_key() && receiver.stats().frames_lost >= 1, "the loss is recorded");
    Check(receiver.TakeKeyRequest(0.05), "one key frame request goes out");
    Check(!receiver.TakeKeyRequest(0.1), "requests are spaced");
    Check(receiver.TakeKeyRequest(0.05 + stream::kKeyRequestGapSeconds + 0.001), "and repeated while the key frame is missing");
    Feed(receiver, Unit(5, false, 3000), 0.07);
    Check(receiver.TakeReady().empty(), "delta frames keep waiting for the key frame");
    Check(receiver.stats().frames_dropped_waiting_key >= 2, "they are counted");
    Feed(receiver, Unit(6, true, 7000), 0.09);
    const auto repaired = receiver.TakeReady();
    Check(repaired.size() == 1 && repaired[0].key && !receiver.needs_key(), "the key frame resumes the stream");
    Feed(receiver, Unit(7, false, 900), 0.1);
    Check(receiver.TakeReady().size() == 1, "delta frames follow again");
}

static void TestWholeFrameLoss() {
    stream::VideoReassembler receiver(9);
    Feed(receiver, Unit(1, true, 4000), 0.0);
    receiver.TakeReady();
    Feed(receiver, Unit(3, false, 800), 0.03);
    Check(receiver.TakeReady().empty() && receiver.needs_key() && receiver.stats().frames_lost == 1,
          "a frame that never arrived breaks the chain");
}

static void TestAssemblyTimeout() {
    stream::VideoReassembler receiver(9);
    Feed(receiver, Unit(1, true, 4000), 0.0);
    receiver.TakeReady();
    Feed(receiver, Unit(2, false, 5000), 0.1, {0});
    receiver.Tick(0.1 + stream::kFrameAssemblySeconds + 0.01);
    Check(receiver.needs_key() && receiver.stats().frames_lost == 1, "a partial frame that stalls is dropped");
    Feed(receiver, Unit(3, true, 4000), 0.5);
    Check(receiver.TakeReady().size() == 1, "and the next key frame recovers");
}

static void TestPendingBound() {
    stream::VideoReassembler receiver(9);
    Feed(receiver, Unit(1, true, 4000), 0.0);
    receiver.TakeReady();
    for (uint32_t frame = 2; frame < 40; ++frame) Feed(receiver, Unit(frame, false, 5000), 0.0, {0});
    Check(receiver.stats().frames_lost >= 30, "unfinished frames are dropped, never accumulated");
    Feed(receiver, Unit(40, true, 4000), 0.0);
    Check(receiver.TakeReady().size() == 1, "the receiver recovers after a flood of partial frames");
}

static void TestReadyBound() {
    stream::VideoReassembler receiver(9);
    Feed(receiver, Unit(1, true, 1000), 0.0);
    for (uint32_t frame = 2; frame < 30; ++frame) Feed(receiver, Unit(frame, false, 500), 0.0);
    Check(receiver.TakeReady().size() <= stream::kMaxReadyFrames, "a decoder that does not keep up never holds more than the bound");
    Check(receiver.needs_key(), "and asks for a key frame after what it dropped");
}

static void TestStreamAndSessionChanges() {
    stream::VideoReassembler receiver(9);
    Feed(receiver, Unit(100, true, 4000, 0, 1), 0.0);
    receiver.TakeReady();
    Feed(receiver, Unit(101, false, 800, 0, 1), 0.016);
    Check(receiver.TakeReady().size() == 1, "stream 1 plays");
    Feed(receiver, Unit(1, true, 6000, 0, 2), 0.1);
    const auto restarted = receiver.TakeReady();
    Check(restarted.size() == 1 && restarted[0].stream == 2 && receiver.stream() == 2, "a new stream (resolution change) restarts at its key frame");
    Feed(receiver, Unit(102, false, 800, 0, 1), 0.12);
    Check(receiver.TakeReady().empty(), "datagrams of the retired stream are ignored");
    for (const auto& fragment : Fragments(Unit(3, true, 600, 0, 2), 77)) receiver.Push(fragment, 0.2);
    Check(receiver.TakeReady().empty() && receiver.stats().rejected > 0, "another session's video is refused");
    stream::VideoReassembler fresh(9);
    Feed(fresh, Unit(5, false, 800, 0, 1), 0.0);
    Check(fresh.TakeReady().empty() && fresh.needs_key(), "a stream that starts on a delta frame waits for a key frame");
    stream::VideoReassembler wrap(9);
    Feed(wrap, Unit(0xfffffffeu, true, 600), 0.0);
    Feed(wrap, Unit(0xffffffffu, false, 600), 0.01);
    Feed(wrap, Unit(0, false, 600), 0.02);
    Check(wrap.TakeReady().size() == 3 && wrap.stats().frames_lost == 0, "frame numbers wrap");
    receiver.DecoderFailed();
    Check(receiver.needs_key(), "a decoder error asks for a key frame");
}

static stream::AudioChunk Chunk(uint32_t capture_ms, uint32_t seq = 1) {
    stream::AudioChunk chunk;
    chunk.session = 9;
    chunk.seq = seq;
    chunk.capture_ms = capture_ms;
    chunk.frames = 256;
    chunk.samples.assign(512, 100);
    return chunk;
}

static void TestPlayoutSynchronisation() {
    stream::Playout<int> playout;
    const double offset = 1000.0;
    playout.PushVideo(1000, 1, offset + 1.000 + 0.004);
    playout.PushAudio(Chunk(1000), offset + 1.000 + 0.002);
    const double audio_due = *playout.DueAudio(1000);
    const double video_due = *playout.DueVideo(1000);
    Check(std::fabs((video_due - audio_due) - 0.030) < 1e-9, "a picture waits for the audio device latency of its sound");
    Check(!playout.PopVideo(video_due - 0.001).has_value(), "nothing is shown before its time");
    Check(playout.PopAudio(audio_due - 0.001).empty(), "nothing is played before its time");
    Check(playout.PopAudio(audio_due + 0.001).size() == 1, "the sound plays at its time");
    const auto shown = playout.PopVideo(video_due + 0.001);
    Check(shown && *shown == 1, "the picture shows at its time");
    Check(playout.queued_video() == 0 && playout.queued_audio() == 0, "queues are empty afterwards");
}

static void TestPlayoutNeverAccumulatesLatency() {
    stream::Playout<int> playout;
    double now = 50.0;
    for (int i = 0; i < 30; ++i) playout.PushVideo(uint32_t(i * 16), i, now);
    Check(playout.queued_video() <= 12 && playout.stats().video_overflow >= 18, "the picture queue is bounded");
    now += 2.0;
    const auto shown = playout.PopVideo(now);
    Check(!shown || *shown >= 18, "only the newest pictures can show");
    stream::Playout<int> late;
    late.PushVideo(0, 1, 10.0);
    late.PushVideo(16, 2, 10.016);
    Check(!late.PopVideo(11.0).has_value() && late.stats().video_too_late == 2, "pictures far past their time are dropped, not shown");
    for (uint32_t i = 0; i < 200; ++i) late.PushAudio(Chunk(i * 5, i + 1), 10.0 + i * 0.005);
    Check(late.queued_audio() <= 48 && late.stats().audio_overflow >= 150, "the audio queue is bounded to a quarter of a second");
    const auto played = late.PopAudio(20.0);
    Check(played.empty() && late.stats().audio_too_late > 0, "audio that is overdue is dropped");

    stream::Playout<int> skip;
    skip.PushVideo(0, 1, 5.0);
    skip.PushVideo(16, 2, 5.016);
    skip.PushVideo(32, 3, 5.032);
    const auto newest = skip.PopVideo(5.0 + 0.2);
    Check(newest && *newest == 3 && skip.stats().video_skipped == 2, "a slow presenter shows the newest picture and skips the rest");
}

static void TestPlayoutDelayAdapts() {
    stream::Playout<int> playout;
    const double start = playout.delay();
    double now = 100.0;
    uint32_t capture = 0;
    for (int i = 0; i < 400; ++i) {
        // Jitter: every other picture arrives 120 ms late.
        const double arrival = 100.0 + capture / 1000.0 + (i % 2 ? 0.120 : 0.0);
        now = std::max(now, arrival);
        playout.PushVideo(capture, i, arrival);
        capture += 16;
        playout.PopVideo(now);
    }
    Check(playout.delay() > start, "jitter raises the playout delay");
    Check(playout.delay() <= 0.160 + 1e-9, "and it stays bounded");
    stream::Playout<int> calm;
    for (int i = 0; i < 1000; ++i) {
        const double arrival = 10.0 + i * 0.016;
        calm.PushVideo(uint32_t(i * 16), i, arrival);
        calm.PopVideo(arrival + 0.2);
    }
    Check(calm.delay() <= 0.060 && calm.delay() >= 0.040 - 1e-9, "a calm path never grows the delay");
}

static void TestAudioMixer() {
    stream::AudioMixer mixer;
    stream::AudioMixer::Sink out;
    std::vector<int16_t> main(512), music(512);
    for (size_t i = 0; i < 512; ++i) {
        main[i] = int16_t(1000);
        music[i] = int16_t(200);
    }
    mixer.Add(stream::PortRole::kMain, main.data(), 256, 1.000, out);
    Check(out.empty(), "a period is held until the next one starts");
    mixer.Add(stream::PortRole::kMusic, music.data(), 256, 1.001, out);
    mixer.Add(stream::PortRole::kMain, main.data(), 256, 1.00533, out);
    Check(out.size() == 1 && out[0].frames == 256 && out[0].samples[0] == 1200 && out[0].samples[511] == 1200,
          "music queued for a period is mixed into it");
    Check(out[0].capture_ms == 1000, "the chunk carries the host time of its period");
    mixer.Add(stream::PortRole::kMain, main.data(), 256, 1.0107, out);
    Check(out.size() == 2 && out[1].samples[0] == 1000 && out[1].seq == 2, "a period without music is the main port alone");

    std::vector<int16_t> loud(512, 30000), loud2(512, 30000);
    stream::AudioMixer clip;
    stream::AudioMixer::Sink clipped;
    clip.Add(stream::PortRole::kMain, loud.data(), 256, 0.0, clipped);
    clip.Add(stream::PortRole::kMusic, loud2.data(), 256, 0.0, clipped);
    clip.Add(stream::PortRole::kMain, loud.data(), 256, 0.005, clipped);
    Check(clipped.size() == 1 && clipped[0].samples[0] == 32767, "the mix clips instead of wrapping");

    stream::AudioMixer big;
    stream::AudioMixer::Sink split;
    std::vector<int16_t> long_buffer(2048 * 2, 5);
    big.Add(stream::PortRole::kMain, long_buffer.data(), 2048, 2.0, split);
    big.Finish(split);
    Check(split.size() == 8 && split[1].capture_ms == uint32_t((2.0 + 256.0 / 48000.0) * 1000.0),
          "a long port buffer is cut into 256-frame chunks that keep their own times");
    for (const auto& chunk : split) {
        const auto bytes = stream::Encode(chunk);
        Check(bytes.size() <= stream::kMaxDatagram && stream::DecodeAudio(bytes.data(), bytes.size()), "chunks fit datagrams");
    }

    stream::AudioMixer music_only;
    stream::AudioMixer::Sink none;
    for (int i = 0; i < 400; ++i) music_only.Add(stream::PortRole::kMusic, music.data(), 256, 0.0, none);
    music_only.Add(stream::PortRole::kMain, main.data(), 256, 0.0, none);
    music_only.Finish(none);
    Check(none.size() == 1, "music alone never produces chunks or grows without bound");
}

static void TestToStereo() {
    std::vector<int16_t> mono = {16384, -16384};
    std::vector<int16_t> out;
    stream::ToStereoS16(mono.data(), 2, 1, false, out);
    Check(out.size() == 4 && out[0] == out[1] && out[0] > 16000 && out[2] == out[3], "mono is duplicated");
    std::vector<float> floats = {0.5f, -0.5f};
    stream::ToStereoS16(floats.data(), 1, 2, true, out);
    Check(out[0] > 16000 && out[1] < -16000, "float stereo is converted");
    std::vector<int16_t> surround(8, 0);
    surround[0] = 8000;
    surround[1] = 8000;
    surround[2] = 16000;
    surround[3] = 30000;
    stream::ToStereoS16(surround.data(), 1, 8, false, out);
    const float expected = (8000 + 0.70710678f * 16000) / 32768.0f * 32767.0f;
    Check(std::fabs(float(out[0]) - expected) < 2.0f && out[0] == out[1], "7.1 keeps the fronts, folds the centre at -3 dB and drops the LFE");
    std::vector<float> hot = {4.0f, -4.0f};
    stream::ToStereoS16(hot.data(), 1, 2, true, out);
    Check(out[0] == 32767 && out[1] == -32767, "hot float samples clip");
}

static stream::Report Clean(uint16_t kbps) {
    return {1, 1, 1, 100, 0, 0, 20, kbps, 60};
}

static void TestCongestionControl() {
    stream::CongestionControl control;
    Check(control.kbps() == stream::kStartKbps, "the practical start is 720p60 at 6 Mbit/s");
    stream::Report lossy = Clean(5000);
    lossy.lost = 10;
    Check(control.OnReport(lossy, 10.0) && control.kbps() == 4500, "loss cuts the rate by a quarter");
    Check(!control.OnReport(lossy, 10.5) && control.kbps() == 4500, "cuts are spaced");
    Check(control.OnReport(lossy, 11.2) && control.kbps() == 3375, "and repeat while the loss lasts");
    stream::Report queue = Clean(3000);
    queue.queue_ms = 300;
    control.OnReport(queue, 13.0);
    Check(control.kbps() < 3375, "a growing receive queue is congestion too");
    for (int i = 0; i < 400; ++i) control.OnReport(Clean(uint16_t(control.kbps())), 20.0 + i * 0.25);
    Check(control.kbps() > 8000 && control.kbps() <= stream::kMaxKbps, "a clean path is probed upward, to a ceiling");
    stream::CongestionControl floor_control(2000);
    for (int i = 0; i < 40; ++i) floor_control.OnReport(lossy, 5.0 + i * 2.0);
    Check(floor_control.kbps() == stream::kMinKbps, "the rate has a floor");
    stream::CongestionControl starved(6000);
    for (int i = 0; i < 40; ++i) starved.OnReport(Clean(1000), 5.0 + i * 0.25);
    Check(starved.kbps() == 6000, "no probing while the path does not carry what is sent");
    stream::CongestionControl refused(6000);
    Check(refused.OnSendFailure(1.0) && refused.kbps() == 4500, "a refused datagram means the path is full");
}

static void TestProfiles() {
    const auto high = stream::ProfileFor(6000, 1920, 1080);
    Check(high.width == 1280 && high.height == 720 && high.fps == 60, "720p60 at full rate");
    const auto mid = stream::ProfileFor(2000, 1920, 1080);
    Check(mid.width == 1280 && mid.height == 720 && mid.fps == 30, "30 fps under pressure");
    const auto low = stream::ProfileFor(1200, 1920, 1080);
    Check(low.width == 960 && low.height == 540 && low.fps == 30 && low.width % 2 == 0 && low.height % 2 == 0,
          "smaller pictures at the floor, always even");
    const auto small = stream::ProfileFor(6000, 800, 600);
    Check(small.width == 800 && small.height == 600, "a small canvas is never enlarged");
    Check(stream::ProfileFor(99999, 1280, 720).kbps == stream::kMaxKbps, "the rate is clamped");
}

static void TestPacer() {
    stream::Pacer pacer;
    pacer.SetRate(6000);
    double now = 0.0, last = 0.0;
    for (int i = 0; i < 50; ++i) last = pacer.Schedule(now, 1200);
    const double seconds = 50.0 * 1200.0 / (6000.0 * 1000.0 / 8.0 * 1.5);
    Check(std::fabs(last - seconds) < seconds * 0.1, "a key frame train is spread at 1.5 times the rate");
    Check(pacer.Schedule(100.0, 1200) == 100.0, "an idle pacer sends at once");
    stream::Pacer slow;
    slow.SetRate(1200);
    double a = slow.Schedule(1.0, 1200), b = slow.Schedule(1.0, 1200);
    Check(b > a, "later datagrams wait for earlier ones");
}

static void TestKeyFramePolicy() {
    stream::KeyFramePolicy policy;
    stream::KeyReason reason = stream::KeyReason::kLoss;
    Check(policy.Take(0.0, &reason) && reason == stream::KeyReason::kStart, "the first frame is a key frame");
    Check(!policy.Take(0.1), "then delta frames");
    policy.Request(stream::KeyReason::kDecoderError);
    Check(!policy.Take(0.15), "requests are spaced");
    Check(policy.Take(0.31, &reason) && reason == stream::KeyReason::kDecoderError, "a request is honoured once");
    Check(!policy.Take(0.5), "and not again");
    Check(policy.Take(0.31 + stream::KeyFramePolicy::kIntervalSeconds + 0.01), "a periodic key frame repairs silent damage");
}

int main() {
    TestProtocolRoundTrips();
    TestMalformedDatagrams();
    TestPacketizeLimits();
    TestReassemblyInOrder();
    TestFragmentOrderAndDuplicates();
    TestLossAndKeyFrameRecovery();
    TestWholeFrameLoss();
    TestAssemblyTimeout();
    TestPendingBound();
    TestReadyBound();
    TestStreamAndSessionChanges();
    TestPlayoutSynchronisation();
    TestPlayoutNeverAccumulatesLatency();
    TestPlayoutDelayAdapts();
    TestAudioMixer();
    TestToStereo();
    TestCongestionControl();
    TestProfiles();
    TestPacer();
    TestKeyFramePolicy();
    std::printf("stream: %d checks passed\n", checks);
    return 0;
}
