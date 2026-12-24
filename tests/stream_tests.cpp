#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "dcp_stream.h"
#include "dcp_stream_capture.h"
#include "online/stream_audio.h"
#include "online/stream_decode.h"
#include "online/stream_liveness.h"
#include "online/stream_playout.h"
#include "online/stream_protocol.h"
#include "online/stream_rate.h"
#include "online/stream_video.h"
#include "stream_drain.h"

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
    video.index = 3;
    video.count = 4;
    video.parity = 1;
    video.tail = 500;
    video.key = true;
    video.width = 1280;
    video.height = 720;
    video.capture_ms = 123456;
    video.payload = Bytes(500, 7);
    auto bytes = stream::Encode(video);
    stream::DecodeError error = stream::DecodeError::kBadValue;
    const auto back = stream::DecodeVideo(bytes.data(), bytes.size(), &error);
    Check(back && error == stream::DecodeError::kNone && back->payload == video.payload && back->key && back->frame == 77 &&
              back->capture_ms == 123456 && back->count == 4 && back->parity == 1 && back->tail == 500 && back->width == 1280,
          "video fragment round trip");
    Check(bytes.size() == stream::kVideoHeaderBytes + 500, "the video header is 31 bytes");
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
    video.count = 1;
    video.parity = 1;
    video.tail = 100;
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
    video.count = 1;
    video.parity = 200;
    outside = stream::Encode(video);
    Check(!stream::DecodeVideo(outside.data(), outside.size(), &error), "more parity than a frame can carry");
    video.parity = 1;
    video.tail = 0;
    outside = stream::Encode(video);
    Check(!stream::DecodeVideo(outside.data(), outside.size(), &error), "a frame without a last fragment length");
    video.tail = 101;
    outside = stream::Encode(video);
    Check(!stream::DecodeVideo(outside.data(), outside.size(), &error), "a last fragment that is not the length it declares");
    video.tail = 100;
    video.index = 1;
    video.payload = Bytes(50, 1);
    outside = stream::Encode(video);
    Check(!stream::DecodeVideo(outside.data(), outside.size(), &error), "a parity fragment shorter than the others");
    video.index = 0;
    video.payload = Bytes(100, 1);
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
    Check(stream::Packetize(1, Unit(1, true, stream::kMaxFrameBytes), out) &&
              out.size() == stream::kMaxDataFragments + stream::ParityFor(stream::kMaxDataFragments) && out.size() <= stream::kMaxFragments,
          "the largest unit is exactly the data fragment limit plus its parity");
    Check(stream::Packetize(1, Unit(1, true, 1), out) && out.size() == 2, "a one byte unit is one fragment and its parity");
    Check(stream::Packetize(1, Unit(1, true, stream::kMaxVideoPayload), out) && out.size() == 2, "a full payload is one fragment and its parity");
    Check(stream::Packetize(1, Unit(1, true, stream::kMaxVideoPayload + 1), out) && out.size() == 3, "one byte more is two and one parity");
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
    Check(receiver.TakeReady().size() == 1 && !receiver.needs_key(), "one lost fragment is rebuilt from parity and costs nothing");
    Feed(receiver, Unit(4, false, 3000), 0.048, {0, 1});
    Feed(receiver, Unit(5, false, 3000), 0.06);
    const auto after_loss = receiver.TakeReady();
    Check(after_loss.empty(), "a frame after a lost one never reaches the decoder");
    Check(receiver.needs_key() && receiver.stats().frames_lost >= 1, "the loss is recorded");
    Check(receiver.TakeKeyRequest(0.05), "one key frame request goes out");
    Check(!receiver.TakeKeyRequest(0.1), "requests are spaced");
    Check(receiver.TakeKeyRequest(0.05 + stream::kKeyRequestGapSeconds + 0.001), "and repeated while the key frame is missing");
    Feed(receiver, Unit(6, false, 3000), 0.07);
    Check(receiver.TakeReady().empty(), "delta frames keep waiting for the key frame");
    Check(receiver.stats().frames_dropped_waiting_key >= 2, "they are counted");
    Feed(receiver, Unit(7, true, 7000), 0.09);
    const auto repaired = receiver.TakeReady();
    Check(repaired.size() == 1 && repaired[0].key && !receiver.needs_key(), "the key frame resumes the stream");
    Feed(receiver, Unit(8, false, 900), 0.1);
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
    Feed(receiver, Unit(2, false, 5000), 0.1, {0, 1});
    receiver.Tick(0.1 + stream::kFrameAssemblySeconds + 0.01);
    Check(receiver.needs_key() && receiver.stats().frames_lost == 1, "a partial frame that stalls is dropped");
    Feed(receiver, Unit(3, true, 4000), 0.5);
    Check(receiver.TakeReady().size() == 1, "and the next key frame recovers");
}

static void TestPendingBound() {
    stream::VideoReassembler receiver(9);
    Feed(receiver, Unit(1, true, 4000), 0.0);
    receiver.TakeReady();
    for (uint32_t frame = 2; frame < 40; ++frame) Feed(receiver, Unit(frame, false, 5000), 0.0, {0, 1});
    Check(receiver.stats().frames_lost >= 30, "unfinished frames are dropped, never accumulated");
    Feed(receiver, Unit(40, true, 4000), 0.0);
    Check(receiver.TakeReady().size() == 1, "the receiver recovers after a flood of partial frames");
}

static void TestOldestFrameArrivesWhenPendingIsFull() {
    stream::VideoReassembler receiver(9);
    Feed(receiver, Unit(1, true, 4000), 0.0);
    receiver.TakeReady();
    for (uint32_t frame = 12; frame < 12 + stream::kMaxPendingFrames; ++frame) Feed(receiver, Unit(frame, false, 5000), 0.0, {0, 1});
    Feed(receiver, Unit(10, false, 5000), 0.0, {0, 1});
    Feed(receiver, Unit(40, true, 4000), 0.0);
    Check(receiver.TakeReady().size() == 1, "an older frame arriving while the pending list is full is dropped, not read after erase");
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
    Check(std::fabs((video_due - audio_due) - 0.030) < 1e-9, "a sound is queued one device latency before its picture shows");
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
    Check(calm.delay() <= 0.020 + 1e-9 && calm.delay() >= 0.004 - 1e-9, "a calm path brings the delay down to one frame of margin");

    // Jitter that ends: covered at once while it lasts, then the delay falls back to the calm floor.
    stream::Playout<int> burst;
    double t = 200.0;
    uint32_t c = 0;
    for (int i = 0; i < 600; ++i, c += 16) {
        const double arrival = 200.0 + c / 1000.0 + (i >= 200 && i < 260 && i % 3 == 0 ? 0.050 : 0.0);
        t = std::max(t, arrival);
        burst.PushVideo(c, i, arrival);
        burst.PopVideo(t);
        if (i == 259) Check(burst.delay() >= 0.050, "a burst of 50 ms lateness is covered while it lasts");
    }
    for (int i = 600; i < 2600; ++i, c += 16) {
        const double arrival = 200.0 + c / 1000.0;
        burst.PushVideo(c, i, arrival);
        burst.PopVideo(arrival + 0.2);
    }
    Check(burst.delay() <= 0.020 + 1e-9, "after the burst the delay returns to the calm floor");
}

constexpr double kCutAt = 6.25;

struct Drain {
    double delay = 0;
    size_t queued = 0, dropped = 0, left = 0;
    double last_after = 0;
    bool ordered = true;
    int on_screen = -1;
    std::vector<ShownPicture> shown;
};

// The guest over a virtual clock: 60 captures and 60 polls a second, one stall every half second, nothing after the cut.
static Drain RunCut(double stall, double poll_phase) {
    constexpr double kFrame = 1.0 / 60.0, kTransit = 0.012;
    std::vector<double> arrivals;
    for (int i = 0; i * kFrame < kCutAt; ++i) {
        const double arrival = std::max(arrivals.empty() ? 0.0 : arrivals.back(),
                                        i * kFrame + kTransit + (i % 30 == 29 ? stall : 0.0));
        if (arrival >= kCutAt) break;
        arrivals.push_back(arrival);
    }
    stream::Playout<int> playout;
    Drain drain;
    size_t next = 0;
    uint64_t dropped_before = 0;
    int last = -1;
    bool cut = false;
    for (double poll = poll_phase; poll < kCutAt + 1.5; poll += kFrame) {
        for (; next < arrivals.size() && arrivals[next] <= poll; ++next) {
            playout.PushVideo(uint32_t(double(next) * kFrame * 1000.0), int(next), arrivals[next]);
        }
        const auto& stats = playout.stats();
        if (!cut && poll >= kCutAt) {
            cut = true;
            drain.delay = playout.delay();
            drain.queued = playout.queued_video();
            drain.on_screen = last;
            dropped_before = stats.video_skipped + stats.video_too_late;
        }
        if (const auto picture = playout.PopVideo(poll)) {
            drain.ordered = drain.ordered && *picture > last;
            last = *picture;
            if (cut) {
                drain.shown.push_back({*picture * kFrame, poll, *picture});
                drain.last_after = poll - kCutAt;
            }
        }
    }
    drain.dropped = size_t(playout.stats().video_skipped + playout.stats().video_too_late - dropped_before);
    drain.left = playout.queued_video();
    return drain;
}

static void TestPlayoutDrainsAfterCut() {
    const stream::PlayoutConfig config;
    for (const double stall : {0.0, 0.040, 0.200}) {
        size_t fewest = 100, most = 0;
        double delay = 0;
        for (int phase = 0; phase < 8; ++phase) {
            const Drain drain = RunCut(stall, phase / 480.0);
            Check(drain.delay <= config.max_delay + 1e-9 && drain.queued <= size_t(std::ceil(drain.delay * 60.0)) + 1,
                  "the buffer holds at most one delay of pictures, plus the one due since the last poll");
            Check(drain.ordered && drain.shown.size() + drain.dropped == drain.queued && drain.left == 0,
                  "after a cut only the buffered pictures show, each once and in order, and the buffer ends empty");
            Check(drain.last_after <= drain.delay + 1.0 / 60.0, "the last of them shows within one delay of the cut");
            Check(!DrainViolation(drain.shown, kCutAt, drain.on_screen), "a real playout drain meets the engine's rules");
            fewest = std::min(fewest, drain.shown.size());
            most = std::max(most, drain.shown.size());
            delay = drain.delay;
        }
        std::printf("  cut after %.0f ms stalls: %.0f ms delay, %zu to %zu buffered pictures shown\n", stall * 1000.0,
                    delay * 1000.0, fewest, most);
        if (stall > config.max_delay) Check(fewest >= 10, "a saturated delay legitimately drains ten pictures or more");
    }
    stream::Playout<int> left;
    left.PushVideo(0, 1, 10.0);
    left.Clear();
    Check(left.queued_video() == 0 && !left.PopVideo(10.05).has_value(), "ending the session drops what is still buffered");

    const double limit = config.max_delay + config.max_late;
    const auto rejects = [](std::vector<ShownPicture> drained) { return DrainViolation(drained, 10.0, 100) != nullptr; };
    Check(std::fabs(limit - 0.410) < 1e-9, "the drain limit is the playout's longest delay plus its latest accepted picture");
    Check(!rejects({}) && !rejects({{9.99, 10.03, 101}, {9.995, 10.05, 102}}), "pictures held at the cut are accepted");
    Check(!rejects({{10.0 - limit + 0.001, 10.0 + limit - 0.001, 101}}), "up to the limit itself");
    Check(rejects({{10.001, 10.05, 101}}), "a picture captured after the cut is refused");
    Check(rejects({{10.0 - limit - 0.001, 10.01, 101}}), "a picture older than the limit is refused");
    Check(rejects({{9.99, 10.0 + limit + 0.001, 101}}), "a picture that shows after the deadline is refused");
    Check(rejects({{9.99, 10.03, 100}}), "the picture already on screen counted again is refused");
    Check(rejects({{9.99, 10.03, 101}, {9.99, 10.05, 101}}), "and so is one shown twice");
}

static void TestSilenceTimeouts() {
    Check(stream::GuestWatching(100.0, 106.0) && !stream::GuestWatching(100.0, 106.001) && !stream::GuestWatching(0, 1.0),
          "the host captures for a guest heard in the last six seconds only");
    Check(!stream::GuestGiveUp(false, true, 90.0, 100.0, 108.0), "eight silent seconds are still waited out");
    const char* lost = stream::GuestGiveUp(false, true, 90.0, 100.0, 108.001);
    Check(lost && std::string(lost) == "the host stopped streaming", "past them the watching guest gives the stream up");
    Check(!stream::GuestGiveUp(true, false, 100.0, 0, 115.0) && stream::GuestGiveUp(true, false, 100.0, 0, 115.001) &&
              stream::GuestGiveUp(true, false, 100.0, 110.0, 115.001),
          "a stream that never shows a picture ends after fifteen seconds");
    Check(!stream::GuestGiveUp(false, false, 0, 100.0, 200.0), "an ended stream does not end again");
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
    const stream::CongestionControl fresh;
    Check(fresh.kbps() == stream::kStartKbps && stream::kStartKbps == 20000, "the start is 20 Mbit/s");
    const auto start = stream::ProfileFor(fresh.kbps(), stream::kMaxStreamWidth, stream::kMaxStreamHeight, nullptr, 1920, 1080);
    Check(start.width == 1920 && start.height == 1080 && start.fps == 60 && start.tier == 3, "and a healthy path starts at 1080p60");
    stream::CongestionControl control(6000);
    stream::Report lossy = Clean(5000);
    lossy.lost = 20;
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
    const auto full = stream::ProfileFor(20000, 1920, 1080, nullptr, 1920, 1080);
    Check(full.width == 1920 && full.height == 1080 && full.fps == 60 && full.tier == 3, "a healthy path streams the game's own 1080p at 60 fps");
    const auto wide = stream::ProfileFor(20000, 1920, 1080, nullptr, 2560, 1080);
    Check(wide.width == 1920 && wide.height == 810 && wide.width % 2 == 0 && wide.height % 2 == 0,
          "an ultrawide game keeps its aspect ratio: no bars are sent inside the video");
    const auto huge = stream::ProfileFor(20000, 1920, 1080, nullptr, 3840, 2160);
    Check(huge.width == 1920 && huge.height == 1080, "a larger source is reduced once, to the box");
    const auto small_source = stream::ProfileFor(20000, 1920, 1080, nullptr, 1280, 720);
    Check(small_source.width == 1280 && small_source.height == 720, "a smaller source is never enlarged");
    const auto guest_limited = stream::ProfileFor(20000, 1280, 720, nullptr, 1920, 1080);
    Check(guest_limited.width == 1280 && guest_limited.height == 720, "the guest's own limit is honoured");
    const auto held = stream::ProfileFor(8000, 1920, 1080, &full, 1920, 1080);
    Check(held.tier == 3 && held.width == 1920, "1080p is held down to 7 Mbit/s");
    const auto dropped = stream::ProfileFor(6500, 1920, 1080, &full, 1920, 1080);
    Check(dropped.tier == 2 && dropped.width == 1280 && dropped.height == 720 && dropped.fps == 60, "720p60 is the fallback");
    Check(stream::ProfileFor(10000, 1920, 1080, &dropped, 1920, 1080).tier == 2, "and 1080p needs headroom to come back");
    Check(stream::ProfileFor(11500, 1920, 1080, &dropped, 1920, 1080).tier == 3, "which 11 Mbit/s gives");
    stream::AccessUnit largest;
    largest.width = 1920;
    largest.height = 1080;
    largest.key = true;
    largest.data.assign(size_t(stream::kMaxKbps) * 1000 / 8 / 60 * 2 * 5 / 4, 0x5a);
    std::vector<std::vector<uint8_t>> datagrams;
    Check(stream::Packetize(1, largest, datagrams), "the largest key frame the rate control allows is framed");
    const auto framing = stream::DecodeVideo(datagrams[0].data(), datagrams[0].size());
    Check(framing && framing->count <= stream::kMaxDataFragments && size_t(framing->count) + framing->parity <= stream::fec::kMaxShards,
          "its data and parity shards fit one Reed-Solomon block");
    const auto halved = stream::ProfileFor(2400, 1280, 720);
    Check(halved.fps == 30 && stream::ProfileFor(2800, 1280, 720, &halved).fps == 30,
          "a stream at 30 fps stays there until there is real headroom");
    Check(stream::ProfileFor(3300, 1280, 720, &halved).fps == 60, "and returns to 60 fps with it");
    Check(stream::ProfileFor(2800, 1280, 720).fps == 60, "a fresh stream at that rate starts at 60 fps");
    const auto shrunk = stream::ProfileFor(1500, 1280, 720);
    Check(shrunk.width == 960 && stream::ProfileFor(2000, 1280, 720, &shrunk).width == 960 &&
              stream::ProfileFor(2400, 1280, 720, &shrunk).width == 1280,
          "a smaller picture also needs headroom to grow back");
}

static void TestPacer() {
    stream::Pacer pacer;
    pacer.SetRate(6000);
    double now = 0.0, last = 0.0;
    for (int i = 0; i < 50; ++i) last = pacer.Schedule(now, 1200);
    const double seconds = 50.0 * 1200.0 / (6000.0 * 1000.0 / 8.0 * 1.5 * 1.2);
    Check(std::fabs(last - seconds) < seconds * 0.1, "a key frame train is spread at 1.5 times the rate, parity included");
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
    policy.Request(stream::KeyReason::kLoss);
    policy.Sent(0.6);
    Check(!policy.Take(0.9), "a key frame the encoder made by itself answers what was asked before it");
    policy = stream::KeyFramePolicy{};
    policy.Take(0.31);
    Check(policy.Take(0.31 + stream::KeyFramePolicy::kIntervalSeconds + 0.01), "a periodic key frame repairs silent damage");
}


static uint32_t Rng(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state >> 8;
}

static void TestFecArithmetic() {
    namespace fec = sos::online::stream::fec;
    Check(fec::detail::Mul(0x80, 2) == 0x1d && fec::detail::Mul(0x53, 1) == 0x53 && fec::detail::Mul(0, 7) == 0,
          "GF(256) with the polynomial 0x11d");
    bool inverses = true;
    for (unsigned a = 1; a < 256; ++a) inverses = inverses && fec::detail::Mul(uint8_t(a), fec::detail::Inv(uint8_t(a))) == 1;
    Check(inverses, "every non-zero element has an inverse");

    constexpr size_t kSize = 37;
    auto make = [&](size_t data, size_t parity, uint32_t seed) {
        std::vector<std::vector<uint8_t>> shards(data, std::vector<uint8_t>(kSize));
        uint32_t state = seed;
        for (auto& shard : shards) {
            for (auto& byte : shard) byte = uint8_t(Rng(state));
        }
        std::vector<std::vector<uint8_t>> redundancy;
        Check(fec::Encode(shards, parity, kSize, redundancy) && redundancy.size() == parity, "parity is produced");
        std::vector<std::vector<uint8_t>> all = shards;
        all.insert(all.end(), redundancy.begin(), redundancy.end());
        return std::make_pair(shards, all);
    };

    // Every way of losing up to `parity` of the shards of a small frame is repaired; one more is not.
    for (size_t data : {1u, 2u, 5u}) {
        const size_t parity = 3;
        const auto [original, all] = make(data, parity, uint32_t(data));
        const size_t total = data + parity;
        bool repaired = true, refused = true;
        for (uint32_t mask = 0; mask < (1u << total); ++mask) {
            size_t lost = 0;
            for (size_t i = 0; i < total; ++i) lost += (mask >> i) & 1u;
            auto shards = all;
            for (size_t i = 0; i < total; ++i) {
                if ((mask >> i) & 1u) shards[i].clear();
            }
            size_t data_lost = 0;
            for (size_t i = 0; i < data; ++i) data_lost += shards[i].empty();
            const bool ok = fec::Reconstruct(shards, data, kSize);
            if (total - lost >= data) {
                repaired = repaired && ok;
                for (size_t i = 0; ok && i < data; ++i) repaired = repaired && shards[i] == original[i];
            } else if (data_lost > 0) {
                refused = refused && !ok;
            }
        }
        Check(repaired, "any loss within the parity is repaired byte for byte");
        Check(refused, "a loss beyond the parity is refused, never guessed");
    }

    // The largest frame: 200 data and 40 parity shards.
    {
        const auto [original, all] = make(200, 40, 99);
        uint32_t state = 5;
        auto shards = all;
        size_t lost = 0;
        while (lost < 40) {
            const size_t pick = Rng(state) % shards.size();
            if (!shards[pick].empty()) {
                shards[pick].clear();
                ++lost;
            }
        }
        Check(fec::Reconstruct(shards, 200, kSize), "40 of 240 shards lost is repaired");
        bool same = true;
        for (size_t i = 0; i < 200; ++i) same = same && shards[i] == original[i];
        Check(same, "the largest frame comes back byte for byte");
        auto too_many = all;
        for (size_t i = 0; i < 41; ++i) too_many[i].clear();
        Check(!fec::Reconstruct(too_many, 200, kSize), "41 data shards lost with 40 parity is refused");
    }
    std::vector<std::vector<uint8_t>> out;
    Check(!fec::Encode({}, 1, kSize, out) && !fec::Encode(std::vector<std::vector<uint8_t>>(250, std::vector<uint8_t>(kSize)), 10, kSize, out),
          "empty and oversized frames are not encoded");
}

static void TestParityFragments() {
    Check(stream::ParityFor(1) == 1 && stream::ParityFor(5) == 1 && stream::ParityFor(6) == 2 && stream::ParityFor(10) == 2 &&
              stream::ParityFor(200) == 40,
          "a fifth of the data fragments, at least one");
    for (size_t size : {size_t(1), stream::kMaxVideoPayload, stream::kMaxVideoPayload + 1, size_t(9000), size_t(60000)}) {
        const auto unit = Unit(5, true, size);
        const size_t data = (size + stream::kMaxVideoPayload - 1) / stream::kMaxVideoPayload;
        const auto fragments = Fragments(unit);
        Check(fragments.size() == data + stream::ParityFor(data), "data and parity fragments are sent");
        const size_t parity = stream::ParityFor(data);
        // Drop the first `parity` data fragments, then one more.
        stream::VideoReassembler within(9);
        for (const auto& fragment : fragments) {
            if (fragment.index >= std::min(parity, data)) within.Push(fragment, 0.0);
        }
        const size_t dropped = std::min(parity, data);
        const auto ready = within.TakeReady();
        if (dropped == parity) {
            Check(ready.size() == 1 && ready[0].data == unit.data && within.stats().frames_recovered == 1, "a frame that lost its parity count is rebuilt");
            Check(!within.needs_key() && within.stats().frames_lost == 0, "and costs no key frame");
        }
        if (data > parity) {
            stream::VideoReassembler beyond(9);
            for (const auto& fragment : fragments) {
                if (fragment.index > parity) beyond.Push(fragment, 0.0);
            }
            Check(beyond.TakeReady().empty(), "one fragment more than the parity cannot be rebuilt");
        }
    }
    stream::VideoReassembler whole(9);
    Feed(whole, Unit(1, true, 9000), 0.0);
    Check(whole.TakeReady().size() == 1 && whole.stats().fragments_redundant > 0 && whole.stats().frames_late == 0,
          "the parity that follows a whole frame is redundant, not late");
}

struct LossRun {
    size_t frames = 0, delivered = 0, tail_delivered = 0, tail_frames = 0;
    uint64_t fragments = 0, missing = 0, frames_lost = 0, recovered = 0;
};

// Sends `seconds` of 60 fps video through a path that drops fragments at random (`loss_percent`, then none after
// `clean_after` frames); the guest asks for a key frame when it needs one and the host honours it as the policy allows.
static LossRun Simulate(unsigned loss_percent, bool parity, size_t frame_bytes, size_t frames, size_t clean_after, uint32_t seed) {
    LossRun run;
    stream::VideoReassembler receiver(9);
    stream::KeyFramePolicy policy;
    uint32_t state = seed;
    constexpr size_t kRoundTripFrames = 4;
    size_t request_at = size_t(-1);
    for (size_t n = 0; n < frames; ++n) {
        const double now = double(n) / 60.0;
        if (n == request_at) policy.Request(stream::KeyReason::kLoss);
        stream::KeyReason reason;
        const bool key = policy.Take(now, &reason);
        const auto unit = Unit(uint32_t(n), key, key ? frame_bytes * 3 : frame_bytes);
        std::vector<std::vector<uint8_t>> datagrams;
        stream::Packetize(9, unit, datagrams);
        const size_t data = (unit.data.size() + stream::kMaxVideoPayload - 1) / stream::kMaxVideoPayload;
        for (size_t i = 0; i < datagrams.size(); ++i) {
            if (!parity && i >= data) continue;
            if (n < clean_after && Rng(state) % 100 < loss_percent) continue;
            receiver.Push(*stream::DecodeVideo(datagrams[i].data(), datagrams[i].size()), now);
        }
        receiver.Tick(now);
        const size_t got = receiver.TakeReady().size();
        ++run.frames;
        run.delivered += got;
        if (n + 60 >= frames) {
            ++run.tail_frames;
            run.tail_delivered += got;
        }
        if (receiver.TakeKeyRequest(now)) request_at = n + kRoundTripFrames;
    }
    receiver.Tick(double(frames) / 60.0 + 1.0);
    run.fragments = receiver.stats().fragments;
    run.missing = receiver.stats().fragments_missing;
    run.frames_lost = receiver.stats().frames_lost;
    run.recovered = receiver.stats().frames_recovered;
    return run;
}

static void TestLossRecovery() {
    constexpr size_t kFrames = 600;  // ten seconds, loss for the first eight
    const LossRun with = Simulate(5, true, 11000, kFrames, 480, 7);
    const LossRun without = Simulate(5, false, 11000, kFrames, 480, 7);
    std::printf("  5%% fragment loss over 8 s of 60 fps: %zu of %zu frames shown with parity (%llu rebuilt, %llu lost), %zu without\n",
                with.delivered, with.frames, static_cast<unsigned long long>(with.recovered),
                static_cast<unsigned long long>(with.frames_lost), without.delivered);
    Check(with.delivered * 100 >= with.frames * 90, "with parity 90 percent of the frames survive 5 percent random loss");
    Check(with.recovered > 0, "some of them were rebuilt from parity");
    Check(without.delivered * 100 <= with.delivered * 70, "the same loss without parity breaks most of the stream");
    Check(with.tail_delivered == with.tail_frames, "after the path normalises every frame is shown again");
    Check(without.tail_delivered >= without.tail_frames - 20, "even the unprotected stream recovers once the loss ends");

    // What a report says: loss counted in fragments, not frames.
    const double fragment_loss = double(with.missing) / double(with.fragments + with.missing);
    Check(fragment_loss > 0.03 && fragment_loss < 0.08, "the measured fragment loss is about the 5 percent the path drops");
    const LossRun heavy = Simulate(15, true, 11000, kFrames, 480, 3);
    Check(heavy.delivered * 100 >= heavy.frames * 25 && heavy.tail_delivered == heavy.tail_frames,
          "15 percent loss, beyond what the parity absorbs, still shows a stream and recovers afterwards");
    const LossRun full_hd = Simulate(5, true, 41000, kFrames, 480, 5);
    Check(full_hd.delivered * 100 >= full_hd.frames * 90 && full_hd.tail_delivered == full_hd.tail_frames,
          "1080p frames at 20 Mbit/s, key frames included, survive 5 percent loss and recover");
    const LossRun clean = Simulate(0, true, 11000, 120, 120, 1);
    Check(clean.delivered == clean.frames && clean.missing == 0 && clean.frames_lost == 0, "no loss, no missing fragments");
}

static void TestLossReportsDoNotCutTheRate() {
    stream::CongestionControl control(6000);
    stream::Report five = Clean(6000);
    five.received = 190;
    five.lost = 10;
    for (int i = 0; i < 20; ++i) control.OnReport(five, 10.0 + i * 0.25);
    Check(control.kbps() == 6000, "5 percent loss, which the parity absorbs, neither cuts nor raises the rate");
    stream::Report ten_plus = Clean(6000);
    ten_plus.received = 170;
    ten_plus.lost = 30;
    for (int i = 0; i < 4; ++i) control.OnReport(ten_plus, 40.0 + i * 0.25);
    Check(control.kbps() == 4500, "15 percent loss, sustained, cuts the rate");
    stream::Report clean = Clean(4500);
    stream::CongestionControl burst(6000);
    stream::Report burst_report = Clean(6000);
    burst_report.received = 110;
    burst_report.lost = 21;
    for (int i = 0; i < 8; ++i) burst.OnReport(five, 10.0 + i * 0.25);
    Check(!burst.OnReport(burst_report, 12.0) && burst.kbps() == 6000,
          "one bad report among 5 percent ones is bad luck, not congestion");
    for (int i = 0; i < 4; ++i) burst.OnReport(burst_report, 12.25 + i * 0.25);
    Check(burst.kbps() < 6000, "the same loss sustained for a second is");
    stream::CongestionControl outage(6000);
    stream::Report cut_path = Clean(0);
    cut_path.received = 70;
    cut_path.lost = 700;
    for (int i = 0; i < 8; ++i) outage.OnReport(five, 10.0 + i * 0.25);
    Check(outage.OnReport(cut_path, 12.0) && outage.kbps() == 4500, "a path that stopped carrying anything is cut at once");
    stream::CongestionControl after(6000);
    after.OnReport(ten_plus, 10.0);
    for (int i = 0; i < 4; ++i) after.OnReport(five, 11.0 + i * 0.25);
    for (int i = 0; i < 40; ++i) after.OnReport(clean, 20.0 + i * 0.25);
    Check(after.kbps() > 4500, "a clean path is probed upward again after the loss");
}


static std::string ReadSource(const char* relative) {
    std::ifstream in(std::string(SOS_SOURCE_ROOT) + "/" + relative, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

static void TestCaptureSizeIgnoresTheWindow() {
    using DcpStreamCapture::CaptureExtent;
    using DcpStreamCapture::Extent;
    Check(CaptureExtent(1920, 1080) == Extent{1920, 1080}, "a 1080p profile captures 1080p");
    Check(CaptureExtent(959, 539) == Extent{958, 538}, "the capture has even sides");
    Check(CaptureExtent(10, 10) == Extent{64, 64} && CaptureExtent(9000, 9000) == Extent{3840, 2160}, "and stays inside its limits");

    auto profile = stream::ProfileFor(20000, stream::kMaxStreamWidth, stream::kMaxStreamHeight, nullptr, 1920, 1080);
    Check(CaptureExtent(profile.width, profile.height) == Extent{1920, 1080} && profile.fps == 60 && profile.tier == 3,
          "a 1080p game at a healthy rate is captured and streamed at 1080p60");
    for (int resize = 0; resize < 6; ++resize) {
        const auto again = stream::ProfileFor(20000, stream::kMaxStreamWidth, stream::kMaxStreamHeight, &profile, 1920, 1080);
        Check(again == profile, "the profile is a function of the game image and the rate: nothing else reopens the encoder");
        profile = again;
    }
    const auto small_game = stream::ProfileFor(20000, stream::kMaxStreamWidth, stream::kMaxStreamHeight, nullptr, 1280, 720);
    Check(CaptureExtent(small_game.width, small_game.height) == Extent{1280, 720}, "a 720p game is not enlarged to 1080p");
}

static void TestCaptureSlots() {
    DcpStreamCapture::SlotRing<3> ring;
    size_t a = ring.Acquire();
    Check(a == 0, "the first capture takes the first slot");
    ring.Begin(a);
    ring.Submitted(a, 10);
    size_t b = ring.Acquire();
    Check(b == 1, "a recording slot is not taken again");
    ring.Begin(b);
    ring.Submitted(b, 11);
    size_t c = ring.Acquire();
    ring.Begin(c);
    Check(ring.Acquire() == DcpStreamCapture::SlotRing<3>::kNone, "with every slot busy a frame is not captured");
    Check(ring.NewestTick() == 11, "the newest submitted tick is what a teardown waits for");

    std::vector<size_t> taken;
    Check(ring.Harvest([](uint64_t tick) { return tick <= 10; }, [&](size_t i) { taken.push_back(i); }) == 1 && taken == std::vector<size_t>{0},
          "a slot the GPU has not finished is not read");
    Check(ring.Acquire() == 0, "and a harvested slot is free again");
    ring.Begin(0);
    ring.Submitted(0, 12);
    ring.Submitted(c, 13);
    taken.clear();
    Check(ring.Harvest([](uint64_t) { return true; }, [&](size_t i) { taken.push_back(i); }) == 3 && taken == std::vector<size_t>{1, 0, 2},
          "every finished capture is handed over, oldest first: a late GPU never merges two captures");
    Check(ring.Harvest([](uint64_t) { return true; }, [](size_t) {}) == 0, "and none twice");
    ring.Begin(1);
    Check(ring.Harvest([](uint64_t) { return true; }, [](size_t) {}) == 0, "a recording that was not submitted yet is never read");
    ring.Abandon(1);
    Check(ring.Acquire() == 0 && ring.NewestTick() == 0, "an abandoned recording frees its slot");
}

static void TestGuestPresentsWithoutFlip() {
    Check(DcpStream::PresentsWithoutFlip(true, true), "a live guest presents at its own vblank when its game does not flip");
    Check(!DcpStream::PresentsWithoutFlip(true, false), "nothing is redrawn without a stream");
    Check(!DcpStream::PresentsWithoutFlip(false, true), "nor before the video port is open");
}

static void TestCeilingOfTheRate() {
    stream::CongestionControl healthy;
    for (int i = 0; i < 2000; ++i) healthy.OnReport(Clean(uint16_t(std::min<uint32_t>(healthy.kbps(), 65000))), 20.0 + i * 0.25);
    Check(healthy.kbps() == stream::kStartKbps, "a healthy path is never pushed above the 20 Mbit/s start");
    stream::CongestionControl cut(stream::kStartKbps);
    stream::Report lossy = Clean(15000);
    lossy.lost = 40;
    cut.OnReport(lossy, 10.0);
    Check(cut.kbps() < stream::kStartKbps, "loss still cuts it");
    for (int i = 0; i < 2000; ++i) cut.OnReport(Clean(uint16_t(std::min<uint32_t>(cut.kbps(), 65000))), 20.0 + i * 0.25);
    Check(cut.kbps() == stream::kStartKbps, "and it comes back to the start, no further");
    stream::CongestionControl chosen(30000);
    for (int i = 0; i < 2000; ++i) chosen.OnReport(Clean(uint16_t(std::min<uint32_t>(chosen.kbps(), 65000))), 20.0 + i * 0.25);
    Check(chosen.kbps() == 30000, "a rate chosen above the start is the ceiling itself");
}

static void TestPresenterSources() {
    const std::string presenter = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    const size_t prepare = presenter.find("Frame* Presenter::PrepareFrame(");
    const size_t blank = presenter.find("Frame* Presenter::PrepareBlankFrame(");
    const size_t present = presenter.find("void Presenter::Present(Frame* frame");
    Check(prepare != std::string::npos && blank != std::string::npos && present != std::string::npos && prepare < blank && blank < present,
          "the presenter keeps its frame functions");
    const size_t note = presenter.find("DcpStream::HostNoteSource(image_size.width, image_size.height)", prepare);
    const size_t begin = presenter.find("stream_capture.Begin(", prepare);
    const size_t draw = presenter.find("pp_pass.Render(cmdbuf, image_view, image_size, capture_frame", prepare);
    const size_t window_passes = presenter.find("fsr_pass.Render(", prepare);
    Check(note < blank && begin < blank && draw < blank, "the stream is sized and captured from the game's image when the frame is prepared");
    Check(begin < draw && draw < window_passes, "the capture takes the game's image before any pass at the window's size");
    Check(presenter.find("stream_capture", present) == std::string::npos && presenter.find("HostNoteSource", present) == std::string::npos,
          "presenting a frame, which is where the window's size and the overlay enter, takes no part in the capture");
    Check(presenter.find("DcpOverlay", prepare) >= blank, "no overlay or notice is drawn while the frame is prepared");
    Check(presenter.find("stream_capture.Harvest(draw_scheduler") != std::string::npos &&
              presenter.find("stream_capture.Submitted(frame->ready_tick)") != std::string::npos,
          "the capture is read back on the scheduler that recorded it, without waiting");

    const std::string driver = ReadSource("gpu/shadps4/core/libraries/videoout/driver.cpp");
    const size_t without_flip = driver.find("DcpStream::PresentsWithoutFlip(main_port.is_open, DcpStream::GuestLive())");
    Check(without_flip != std::string::npos && driver.find("DrawLastFrame();", without_flip) - without_flip < 140,
          "a vblank without a local flip presents the host's picture for a live guest");
}

// Annex B NAL units of the given types, each with two payload bytes.
static std::vector<uint8_t> Nals(std::initializer_list<int> types) {
    std::vector<uint8_t> data;
    for (const int type : types) data.insert(data.end(), {0, 0, 0, 1, uint8_t(0x60 | type), 0x88, 0x11});
    return data;
}

static stream::AccessUnit Picture(uint32_t frame, bool key, uint16_t id = 1) {
    auto unit = Unit(frame, key, 1, 0, id);
    unit.data = key ? Nals({7, 8, 5}) : Nals({1});
    return unit;
}

// What FFmpeg's H.264 decoder does with the order it is fed: a slice before any PPS, or after a missing reference, fails.
struct OrderedDecoder {
    bool parameters = false;
    uint32_t last = 0;
    int pictures = 0, missing_parameters = 0, broken_chain = 0;
    bool Decode(const stream::AccessUnit& unit) {
        if (stream::SelfContained(unit.data)) parameters = true;
        else if (!parameters) return ++missing_parameters, false;
        else if (unit.frame != last + 1) return ++broken_chain, false;
        last = unit.frame;
        ++pictures;
        return true;
    }
};

static void TestSelfContained() {
    Check(stream::SelfContained(Nals({7, 8, 5})) && stream::SelfContained(Nals({9, 7, 8, 6, 5})), "SPS, PPS and IDR stand alone");
    Check(!stream::SelfContained(Nals({5})) && !stream::SelfContained(Nals({7, 5})) && !stream::SelfContained(Nals({8, 5})),
          "an IDR without both parameter sets does not");
    Check(!stream::SelfContained(Nals({5, 7, 8})), "parameter sets behind the slice come too late");
    Check(!stream::SelfContained(Nals({7, 8, 1})) && !stream::SelfContained({}), "nor does a delta frame or nothing");
}

// The reported failure: the decoder was still opening while the key frame and what followed it arrived.
static void TestDecoderStartBacklog() {
    const uint32_t kArrived = uint32_t(stream::kMaxDecodeBacklog) + 3;
    {
        std::deque<stream::AccessUnit> trimmed;
        for (uint32_t frame = 0; frame < kArrived; ++frame) {
            trimmed.push_back(Picture(frame, frame == 0));
            while (trimmed.size() > stream::kMaxDecodeBacklog) trimmed.pop_front();
        }
        OrderedDecoder decoder;
        for (const auto& unit : trimmed) decoder.Decode(unit);
        Check(decoder.missing_parameters >= stream::kMaxDecoderFailures && decoder.pictures == 0,
              "reproduced: dropping only the oldest feeds a decoder with no PPS often enough to condemn it");
    }
    stream::VideoReassembler receiver(9);
    stream::DecodeQueue queue;
    stream::DecoderGate gate;
    OrderedDecoder decoder;
    bool asked = false;
    auto arrive = [&](const stream::AccessUnit& unit, double now) {
        Feed(receiver, unit, now);
        for (auto& ready : receiver.TakeReady()) {
            if (!queue.Push(std::move(ready))) {
                receiver.DecoderFailed();
                asked = true;
            }
        }
    };
    int rejected = 0;
    auto drain = [&] {
        stream::AccessUnit unit;
        while (queue.Pop(unit)) {
            if (!gate.Admit(unit)) {
                ++rejected;
                continue;
            }
            const bool shown = decoder.Decode(unit);
            Check(shown, "an admitted unit always decodes");
            gate.Fed(unit, shown);
        }
    };
    for (uint32_t frame = 0; frame < kArrived; ++frame) arrive(Picture(frame, frame == 0), 0.001 * frame);
    Check(asked && receiver.needs_key() && queue.empty(), "the whole backlog goes and a key frame is asked for");
    drain();
    Check(decoder.missing_parameters == 0 && decoder.broken_chain == 0, "the decoder never sees a frame it cannot follow");
    Check(receiver.TakeKeyRequest(1.0), "the request goes out");
    arrive(Picture(kArrived, true), 1.0);
    for (uint32_t i = 1; i <= 5; ++i) arrive(Picture(kArrived + i, false), 1.0 + 0.016 * i);
    drain();
    Check(decoder.pictures == 6 && decoder.missing_parameters == 0 && decoder.broken_chain == 0 && rejected == 0,
          "the next key frame starts the picture, with no decoder error at all");

    stream::DecodeQueue full;
    for (uint32_t frame = 0; frame < stream::kMaxDecodeBacklog; ++frame) Check(full.Push(Picture(frame, false)), "up to the bound");
    Check(full.Push(Picture(99, true)) && full.size() == 1 && full.HasKey(), "a key frame arriving at a full queue replaces the backlog");
}

// A GPU decoder that starts in a third of a second at 60 fps: a host that cannot send another key frame at once must not be
// asked for one.
static void TestSlowDecoderStartKeepsTheChain() {
    stream::DecodeQueue queue;
    stream::DecoderGate gate;
    OrderedDecoder decoder;
    constexpr uint32_t kWaiting = 21;
    for (uint32_t frame = 0; frame < kWaiting; ++frame) Check(queue.Push(Picture(frame, frame == 0)), "350 ms of frames wait for the decoder");
    stream::AccessUnit unit;
    while (queue.Pop(unit)) {
        Check(gate.Admit(unit), "every one is still decodable");
        gate.Fed(unit, decoder.Decode(unit));
    }
    Check(decoder.pictures == int(kWaiting), "and no picture is lost");
    const stream::PlayoutConfig playout;
    Check(double(stream::kMaxDecodeBacklog) / 60.0 <= playout.max_delay + playout.max_late, "nothing waits longer than it could be shown");
}

static void TestDecoderFailuresAreTheDecodersOwn() {
    stream::DecoderGate gate;
    Check(!gate.Admit(Picture(5, false)), "a fresh decoder takes no delta frame");
    auto bare = Picture(5, true);
    bare.data = Nals({5});
    Check(!gate.Admit(bare), "nor a key frame without parameter sets: incomplete start, not a fault");
    Check(gate.Admit(Picture(5, true)), "it takes a self-contained key frame");
    gate.Fed(Picture(5, true), true);
    Check(gate.Admit(Picture(6, false)) && !gate.Admit(Picture(7, false)), "then only the next frame");
    Check(!gate.Admit(Picture(6, false, 2)), "and nothing of another stream's chain");
    Check(gate.Admit(bare), "a running decoder keeps its parameter sets");
    gate.Reset();
    Check(!gate.Admit(Picture(6, false)) && !gate.Admit(bare), "a replaced decoder holds nothing");

    stream::DecoderGate dead;
    Check(!dead.Failed() && !dead.Failed() && dead.Failed(), "a decoder failing whole key frames is replaced after three");

    stream::DecoderGate half;
    int replaced_after = 0;
    for (uint32_t round = 0; round < 6 && !replaced_after; ++round) {
        const auto key = Picture(round * 10, true);
        Check(half.Admit(key), "the key frame is admitted again after an error");
        half.Fed(key, true);
        Check(half.Admit(Picture(round * 10 + 1, false)), "so is its delta");
        if (half.Failed()) replaced_after = int(round) + 1;
        else Check(!half.Admit(Picture(round * 10 + 2, false)), "nothing follows a failed frame");
    }
    Check(replaced_after == stream::kMaxDecoderFailures, "key frames alone do not excuse a decoder that fails every delta");

    stream::DecoderGate flaky;
    for (uint32_t round = 0; round < 10; ++round) {
        const auto key = Picture(round * 10, true);
        flaky.Fed(key, true);
        flaky.Fed(Picture(round * 10 + 1, false), true);
        Check(!flaky.Failed(), "an occasional error between good frames never condemns the decoder");
    }
}

struct SenderRun {
    size_t overflows = 0;
    size_t deepest = 0;
    size_t largest_batch = 0;
    double mbps = 0;
};

// The host's send path on a virtual clock: 4 s of 20 Mbit/s at 60 fps, a double-sized key frame every second. Every wake
// is `late` seconds after what was asked, rounded up to `tick` when the system has one.
static SenderRun RunSender(double late, double tick) {
    constexpr double kPeriod = 1.0 / 60.0;
    constexpr int kFrames = 240;
    const size_t delta_bytes = stream::kStartKbps * 1000 / 8 / 60;
    std::vector<std::vector<uint8_t>> delta, key;
    Check(stream::Packetize(1, Unit(1, false, delta_bytes), delta) && stream::Packetize(1, Unit(2, true, delta_bytes * 2), key),
          "the rate's own frames are framed");
    stream::Pacer pacer;
    pacer.SetRate(stream::kStartKbps);
    std::deque<int> queue;
    SenderRun run;
    double now = 0, bits = 0, batch_time = -1;
    size_t batch = 0;
    int produced = 0;
    auto arrive = [&](double until) {
        while (produced < kFrames && produced * kPeriod <= until) {
            if (!stream::OfferFrame(queue, produced % 60 == 0 ? 1 : 0)) ++run.overflows;
            run.deepest = std::max(run.deepest, queue.size());
            ++produced;
        }
    };
    auto wait_until = [&](double when) {
        if (when - now <= stream::kPacerMinWaitSeconds) return;
        double woke = when + late;
        if (tick > 0) woke = std::ceil(woke / tick) * tick;
        arrive(woke);
        now = woke;
    };
    auto send = [&](const std::vector<uint8_t>& datagram) {
        bits += double(datagram.size()) * 8.0;
        batch = now == batch_time ? batch + 1 : 1;
        batch_time = now;
        run.largest_batch = std::max(run.largest_batch, batch);
    };
    while (produced < kFrames || !queue.empty()) {
        arrive(now);
        if (queue.empty()) {
            now = produced * kPeriod;
            continue;
        }
        const int kind = queue.front();
        queue.pop_front();
        stream::SendPaced(pacer, kind ? key : delta, [&] { return now; }, wait_until, send);
    }
    run.mbps = bits / std::max(now, kFrames * kPeriod) / 1e6;
    return run;
}

static void TestSenderPacing() {
    for (const double late : {0.0, 0.0006, 0.002}) {
        const SenderRun run = RunSender(late, 0);
        std::printf("  paced 20 Mbit/s, wake %.1f ms late: %.1f Mbit/s of datagrams, deepest queue %zu, largest batch %zu, overflows %zu\n",
                    late * 1000.0, run.mbps, run.deepest, run.largest_batch, run.overflows);
        Check(run.overflows == 0, "a sender woken within the pacer's burst never drops its own frames");
        Check(run.deepest < stream::kMaxQueuedFrames, "and its queue stays inside the bound");
        Check(run.mbps > 24.5 && run.mbps < 26.0, "the whole 20 Mbit/s leaves, with parity and headers");
        Check(run.largest_batch <= 10, "a key frame leaves in batches of about 2 ms of pacing, never as a wall");
    }
    const SenderRun slow = RunSender(0.006, 0);
    std::printf("  paced 20 Mbit/s, wake 6.0 ms late: %.1f Mbit/s, overflows %zu (beyond what the pacer absorbs)\n", slow.mbps, slow.overflows);
    const SenderRun ticked = RunSender(0, 0.015625);
    std::printf("  paced 20 Mbit/s, 15.6 ms system tick: %.1f Mbit/s, overflows %zu\n", ticked.mbps, ticked.overflows);
    Check(ticked.overflows > 20 && ticked.mbps < 12.0, "reproduced: waiting on the 15.6 ms tick makes the sender drop its own frames");
}

static void TestGuestWiring() {
    const std::string engine = ReadSource("gpu/shim/dcp_stream.cpp");
    const size_t loop = engine.find("void DecodeLoop()");
    const size_t open = engine.find("decoder.Open(&why, preference)", loop);
    const size_t ready = engine.find("decoder_ready_ = true;", loop);
    const size_t admit = engine.find("gate.Admit(unit)", loop);
    const size_t decode = engine.find("decoder.Decode(", loop);
    Check(loop != std::string::npos && open < ready && ready < admit && admit < decode,
          "the decoder is open before it is announced, and every unit passes the gate before it");
    Check(engine.find("ready_to_decode && now >= next_hello") != std::string::npos &&
              engine.find("ready_to_decode && reassembler_->TakeKeyRequest(now)") != std::string::npos,
          "the host hears nothing, so sends nothing, until the decoder is ready");
    Check(engine.find("stream::DecodeQueue decode_queue_;") != std::string::npos && engine.find("stream::OfferFrame(outgoing_") != std::string::npos &&
              engine.find("stream::SendPaced(pacer_") != std::string::npos,
          "the engine uses the queue and the sender these checks run");
    Check(engine.find("stream::GuestGiveUp(") != std::string::npos && engine.find("stream::GuestWatching(guest_seen_, now)") != std::string::npos,
          "the engine takes its silence timeouts from the checked functions");
}

int main() {
    TestSelfContained();
    TestDecoderStartBacklog();
    TestSlowDecoderStartKeepsTheChain();
    TestDecoderFailuresAreTheDecodersOwn();
    TestSenderPacing();
    TestGuestWiring();
    TestProtocolRoundTrips();
    TestMalformedDatagrams();
    TestPacketizeLimits();
    TestFecArithmetic();
    TestParityFragments();
    TestReassemblyInOrder();
    TestFragmentOrderAndDuplicates();
    TestLossRecovery();
    TestLossAndKeyFrameRecovery();
    TestWholeFrameLoss();
    TestAssemblyTimeout();
    TestPendingBound();
    TestOldestFrameArrivesWhenPendingIsFull();
    TestReadyBound();
    TestStreamAndSessionChanges();
    TestPlayoutSynchronisation();
    TestPlayoutNeverAccumulatesLatency();
    TestPlayoutDelayAdapts();
    TestPlayoutDrainsAfterCut();
    TestSilenceTimeouts();
    TestAudioMixer();
    TestToStereo();
    TestCongestionControl();
    TestLossReportsDoNotCutTheRate();
    TestProfiles();
    TestPacer();
    TestKeyFramePolicy();
    TestCaptureSizeIgnoresTheWindow();
    TestCaptureSlots();
    TestGuestPresentsWithoutFlip();
    TestCeilingOfTheRate();
    TestPresenterSources();
    std::printf("stream: %d checks passed\n", checks);
    return 0;
}
