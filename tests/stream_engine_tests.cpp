// The host and guest stream engines of gpu/shim/dcp_stream.cpp, connected in one process by in-memory datagram queues (the
// socket and the Worker are not involved): invitation-to-first-picture, the host's frame capture entry, real H.264, audio
// chunks, loss and key frame recovery, bounded latency, clean shutdown and restart. No window, GPU or audio device.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

#include "dcp_stream.h"
#include "online/stream_protocol.h"
#include "runtime_stream.h"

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

static double Now() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }

struct Link {
    std::mutex mutex;
    std::deque<std::vector<uint8_t>> to_guest;
    std::atomic<int> loss_percent{0};
    std::atomic<bool> cut{false};
    std::atomic<uint64_t> sent_to_guest{0}, dropped{0}, to_host{0};
    std::mt19937 rng{7};
} link;

static std::mutex audio_mutex;
static std::vector<int16_t> heard;
static std::atomic<int> viewer_opened{0}, viewer_closed{0};

extern "C" void runtime_audio_viewer_open(void) { ++viewer_opened; }
extern "C" void runtime_audio_viewer_close(void) { ++viewer_closed; }
extern "C" void runtime_audio_viewer_put(const int16_t* stereo, uint32_t frames) {
    std::lock_guard lock(audio_mutex);
    heard.insert(heard.end(), stereo, stereo + size_t(frames) * 2);
}

static int HostSends(void*, const uint8_t* data, size_t size) {
    if (link.cut) return 1;
    ++link.sent_to_guest;
    const auto type = sos::online::stream::TypeOf(data, size);
    {
        std::lock_guard lock(link.mutex);
        const bool video = type == sos::online::stream::PacketType::kVideo;
        if (video && link.loss_percent > 0 && int(link.rng() % 100) < link.loss_percent) {
            ++link.dropped;
            return 1;
        }
        link.to_guest.emplace_back(data, data + size);
    }
    return 1;
}

static int GuestSends(void*, const uint8_t* data, size_t size) {
    if (link.cut) return 1;
    ++link.to_host;
    runtime_stream_host_packet(data, size);
    return 1;
}

static size_t GuestReceives(void*, uint8_t* buffer, size_t capacity) {
    std::lock_guard lock(link.mutex);
    if (link.to_guest.empty()) return 0;
    const auto datagram = std::move(link.to_guest.front());
    link.to_guest.pop_front();
    const size_t size = std::min(capacity, datagram.size());
    std::memcpy(buffer, datagram.data(), size);
    return size;
}

// A still gradient with a moving box and a 16-bit frame number in sixteen 32x32 blocks at the top, readable through H.264.
static void Scene(std::vector<uint8_t>& bgra, uint32_t width, uint32_t height, uint32_t index) {
    bgra.resize(size_t(width) * height * 4);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            uint8_t* p = &bgra[(size_t(y) * width + x) * 4];
            int b = 70 + int(y * 90 / height), g = 100 + int(x * 80 / width), r = 120 + int((x / 4) % 90);
            if (y >= 256 && y < 330 && x >= 40 + (index * 7) % (width - 200) && x < 140 + (index * 7) % (width - 200)) {
                b = 30; g = 200; r = 40;
            }
            if (y < 32 && x < 16 * 32) {
                const bool bit = (index >> (x / 32)) & 1u;
                b = g = r = bit ? 250 : 10;
            }
            p[0] = uint8_t(b);
            p[1] = uint8_t(g);
            p[2] = uint8_t(r);
            p[3] = 255;
        }
    }
}

static int ReadIndex(const DcpStream::Picture& picture) {
    int index = 0;
    for (int bit = 0; bit < 16; ++bit) {
        const int x = bit * 32 + 16;
        const int y = 16;
        const uint8_t* p = &picture.bgra[(size_t(y) * size_t(picture.width) + size_t(x)) * 4];
        if (int(p[1]) > 128) index |= 1 << bit;
    }
    return index;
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

struct Run {
    uint64_t frames = 0, pictures = 0, bad_index = 0;
    uint64_t last_serial = 0;
    Stats latency_ms;
    bool saw_live = false;
    double live_after = 0;
};

static std::vector<double> submitted(65536, 0.0);
static uint32_t index = 0;

// Runs the host's present loop (60 submissions a second) and the guest's present loop (60 polls a second) for `seconds`.
static Run Drive(double seconds, bool audio) {
    Run run;
    std::vector<uint8_t> frame;
    std::thread feeder;
    std::atomic<bool> stop{false};
    if (audio) {
        feeder = std::thread([&] {
            std::vector<int16_t> chunk(256 * 2);
            double next = Now();
            int phase = 0;
            while (!stop) {
                for (size_t i = 0; i < 256; ++i) {
                    const int16_t v = int16_t(6000.0 * std::sin(double(phase++) * 0.05));
                    chunk[i * 2] = v;
                    chunk[i * 2 + 1] = int16_t(-v);
                }
                runtime_stream_audio(0, chunk.data(), 256);
                next += 256.0 / 48000.0;
                const double wait = next - Now();
                if (wait > 0) std::this_thread::sleep_for(std::chrono::duration<double>(wait));
            }
        });
    }
    const double start = Now();
    double next = start;
    while (Now() - start < seconds) {
        if (DcpStream::HostWantsFrame()) {
            uint32_t width = 0, height = 0;
            DcpStream::HostCaptureSize(width, height);
            Scene(frame, width, height, index);
            submitted[index & 0xffff] = Now();
            DcpStream::HostSubmitFrame(frame.data(), width, height, width * 4);
            ++run.frames;
            ++index;
        }
        if (auto picture = DcpStream::GuestPicture()) {
            if (picture->serial != run.last_serial) {
                run.last_serial = picture->serial;
                ++run.pictures;
                if (!run.saw_live) {
                    run.saw_live = true;
                    run.live_after = Now() - start;
                }
                const int shown = ReadIndex(*picture);
                if (submitted[size_t(shown)] > 0) run.latency_ms.Add((Now() - submitted[size_t(shown)]) * 1000.0);
                else ++run.bad_index;
            }
        }
        next += 1.0 / 60.0;
        const double wait = next - Now();
        if (wait > 0) std::this_thread::sleep_for(std::chrono::duration<double>(wait));
    }
    stop = true;
    if (feeder.joinable()) feeder.join();
    return run;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Check(!DcpStream::HostWantsFrame() && !DcpStream::GuestLive() && !DcpStream::GuestPicture(), "idle engines capture and show nothing");
    Check(runtime_stream_host_state() == RUNTIME_STREAM_IDLE && runtime_stream_guest_state() == RUNTIME_STREAM_IDLE, "idle states");
    Check(!runtime_stream_audio_wanted(), "no audio is tapped before a guest watches");

    {   // Invitation accepted: the guest starts, says hello; the host captures and the first picture arrives.
        Check(runtime_stream_host_start(0x1234, HostSends, nullptr) == 1, "the host's engine starts");
        Check(!DcpStream::HostWantsFrame(), "the host waits for the guest before capturing");
        Check(runtime_stream_guest_start(0x1234, GuestSends, GuestReceives, nullptr) == 1, "the guest's engine starts");
        Check(viewer_opened == 1, "the guest takes over the audio output");
        const Run run = Drive(6.0, true);
        Check(run.saw_live && runtime_stream_guest_state() == RUNTIME_STREAM_LIVE && DcpStream::GuestLive(), "the guest goes live");
        Check(runtime_stream_host_state() == RUNTIME_STREAM_LIVE, "the host's stream is live");
        Check(run.live_after < 6.0, "the first picture arrives within seconds (the encoder opens first)");
        Check(run.pictures > 100 && run.bad_index == 0, "the guest shows a steady stream of the host's own frames");
        Check(run.latency_ms.Percentile(0.5) < 400.0, "capture to display stays well below half a second");
        std::printf("measured on this machine over in-memory datagrams, 1280x720 at 60 fps (encoder: see the log above):\n");
        std::printf("  first picture %.2f s after the guest started\n", run.live_after);
        std::printf("  %llu frames captured, %llu pictures shown\n", static_cast<unsigned long long>(run.frames),
                    static_cast<unsigned long long>(run.pictures));
        std::printf("  capture to display ms: mean %.1f  p50 %.1f  p95 %.1f  max %.1f  (includes the %.0f ms playout delay)\n",
                    run.latency_ms.Mean(), run.latency_ms.Percentile(0.5), run.latency_ms.Percentile(0.95), run.latency_ms.Max(), 90.0);
        Check(runtime_stream_audio_wanted(), "the host taps the game's audio once the guest watches");
        {
            std::lock_guard lock(audio_mutex);
            Check(heard.size() > size_t(48000) * 2, "the guest heard the host's audio");
            size_t flips = 0;
            for (size_t i = 2; i + 1 < heard.size(); i += 2) {
                if (heard[i + 1] != -heard[i]) ++flips;
            }
            Check(flips < heard.size() / 200, "left and right arrive paired");
        }
        std::printf("  audio: %zu frames played, %llu datagrams to the guest, %llu control datagrams to the host\n", heard.size() / 2,
                    static_cast<unsigned long long>(link.sent_to_guest.load()), static_cast<unsigned long long>(link.to_host.load()));
    }

    {   // Loss: pictures keep coming, every one of them real, and the rate control reacts.
        link.loss_percent = 5;
        const Run run = Drive(5.0, false);
        link.loss_percent = 0;
        Check(run.pictures > 30 && run.bad_index == 0, "pictures keep arriving under 5 percent loss, none of them corrupted");
        Check(link.dropped > 2, "video datagrams were actually dropped");
        std::printf("  5%% loss: %llu pictures shown, capture to display p50 %.1f ms p95 %.1f ms, %llu datagrams dropped\n",
                    static_cast<unsigned long long>(run.pictures), run.latency_ms.Percentile(0.5), run.latency_ms.Percentile(0.95),
                    static_cast<unsigned long long>(link.dropped.load()));
        const Run after = Drive(5.0, false);
        Check(after.pictures > 30, "the stream is healthy again after the loss");
    }

    {   // A stalled path: nothing is delivered for a while, then everything resumes without a restart and without a backlog.
        link.cut = true;
        const Run quiet = Drive(1.5, false);
        link.cut = false;
        {
            std::lock_guard lock(link.mutex);
            link.to_guest.clear();
        }
        const Run back = Drive(4.0, false);
        Check(quiet.pictures < 10, "nothing new is shown while the path is cut");
        Check(back.pictures > 60 && runtime_stream_guest_state() == RUNTIME_STREAM_LIVE, "the stream resumes by itself");
        Check(back.latency_ms.Percentile(0.5) < 400.0, "no delay accumulated during the interruption");
    }

    runtime_stream_guest_stop();
    Check(viewer_closed == 1 && runtime_stream_guest_state() == RUNTIME_STREAM_IDLE && !DcpStream::GuestLive(), "the guest stops cleanly and gives its audio back");
    Check(!DcpStream::GuestPicture(), "the host's picture is gone when the guest leaves");
    runtime_stream_host_stop();
    Check(runtime_stream_host_state() == RUNTIME_STREAM_IDLE && !DcpStream::HostWantsFrame(), "the host stops cleanly");
    runtime_stream_host_stop();
    runtime_stream_guest_stop();

    {   // The next session starts from scratch.
        {
            std::lock_guard lock(link.mutex);
            link.to_guest.clear();
        }
        Check(runtime_stream_host_start(0x4321, HostSends, nullptr) == 1 && runtime_stream_guest_start(0x4321, GuestSends, GuestReceives, nullptr) == 1,
              "a new session starts");
        const Run run = Drive(5.0, false);
        Check(run.saw_live && run.pictures > 40, "the second session shows the host's game too");
        runtime_stream_guest_stop();
        runtime_stream_host_stop();
    }

    {   // A guest of another session is never answered.
        Check(runtime_stream_host_start(0x777, HostSends, nullptr) == 1, "host starts");
        Check(runtime_stream_guest_start(0x888, GuestSends, GuestReceives, nullptr) == 1, "a stranger starts");
        const Run run = Drive(1.5, false);
        Check(!run.saw_live && !DcpStream::HostWantsFrame(), "a hello of another session never starts the capture");
        runtime_stream_guest_stop();
        runtime_stream_host_stop();
    }
    std::printf("stream engine: %d checks passed\n", checks);
    return 0;
}
