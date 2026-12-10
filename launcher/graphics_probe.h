// The Graphics card row's list and PLAY's view of Vulkan. Vulkan is asked by a headless child process that a worker
// thread waits for in short slices, so the window never waits for a driver and can always close. SDL-free, for headless
// tests.
#pragma once

#include <atomic>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "gpu_probe_answer.h"

namespace sos {

inline constexpr char kGpuProbeMarker[] = "gpu_probe.pending";
inline constexpr int kProbeAfterFrames = 3;
inline constexpr double kProbeAfterSeconds = 0.5;
inline constexpr int64_t kProbeTimeoutNs = 15'000'000'000;
inline constexpr int64_t kProbePollNs = 50'000'000;
inline constexpr int64_t kProbeKillWaitNs = 1'000'000'000;

inline bool GraphicsProbeDue(int frames_shown, double seconds_shown) {
    return frames_shown >= kProbeAfterFrames && seconds_shown >= kProbeAfterSeconds;
}

enum class ProbeEnd { kAnswered, kCancelled, kTimedOut, kCrashed, kNotStarted };

inline const char* ProbeEndName(ProbeEnd end) {
    switch (end) {
    case ProbeEnd::kAnswered: return "answered";
    case ProbeEnd::kCancelled: return "cancelled";
    case ProbeEnd::kTimedOut: return "timed_out";
    case ProbeEnd::kCrashed: return "crashed";
    case ProbeEnd::kNotStarted: return "not_started";
    }
    return "unknown";
}

struct GpuProbeOutcome {
    ProbeEnd end = ProbeEnd::kAnswered;
    gpu_probe::Answer answer;

    bool available() const { return end == ProbeEnd::kAnswered && answer.usable; }
};

// A probe without an answer is never a usable system.
inline GpuProbeOutcome Unanswered(ProbeEnd end) {
    GpuProbeOutcome outcome;
    outcome.end = end;
    outcome.answer.advice = "Update your graphics driver and try again.";
    switch (end) {
    case ProbeEnd::kTimedOut: outcome.answer.cause = "The graphics driver did not finish the compatibility check in time."; break;
    case ProbeEnd::kCrashed: outcome.answer.cause = "The graphics driver stopped during the compatibility check."; break;
    case ProbeEnd::kNotStarted:
        outcome.answer.cause = "The graphics compatibility check could not be started.";
        outcome.answer.advice = "Press PLAY to try again. If it keeps failing, check that security software allows this program.";
        break;
    default: outcome.answer.cause = "The graphics compatibility check did not finish."; break;
    }
    return outcome;
}

// The marker survives only a probe that did not come back; later starts then wait for PLAY to ask again.
inline bool ProbeInterrupted(const std::filesystem::path& marker) {
    std::error_code ec;
    return std::filesystem::exists(marker, ec);
}

inline GpuProbeOutcome ProbeWithMarker(const std::filesystem::path& marker, const std::atomic<bool>& cancel,
                                       const std::function<GpuProbeOutcome(const std::atomic<bool>&)>& probe) {
    {
        std::ofstream pending(marker, std::ios::binary | std::ios::trunc);
        pending << "graphics card detection started\n";
    }
    GpuProbeOutcome outcome = probe(cancel);
    if (outcome.end != ProbeEnd::kCrashed && outcome.end != ProbeEnd::kTimedOut) {
        std::error_code ec;
        std::filesystem::remove(marker, ec);
    }
    return outcome;
}

class ProbeProcess {
public:
    virtual ~ProbeProcess() = default;
    virtual bool Start() = 0;
    virtual std::optional<int> WaitExit(int64_t ns) = 0;  // its exit code once it ended, waiting at most `ns`
    virtual void Kill() = 0;
    virtual std::optional<gpu_probe::Answer> Result() = 0;
    virtual int64_t NowNs() = 0;
};

// Never waits longer than one poll after a cancel or the timeout, plus the kill wait.
inline GpuProbeOutcome RunProbeProcess(ProbeProcess& process, const std::atomic<bool>& cancel,
                                       int64_t timeout_ns = kProbeTimeoutNs) {
    if (cancel) return Unanswered(ProbeEnd::kCancelled);
    if (!process.Start()) return Unanswered(ProbeEnd::kNotStarted);
    const int64_t started = process.NowNs();
    for (;;) {
        if (const std::optional<int> code = process.WaitExit(kProbePollNs)) {
            if (*code == 0) {
                if (std::optional<gpu_probe::Answer> answer = process.Result()) {
                    return {ProbeEnd::kAnswered, std::move(*answer)};
                }
            }
            return Unanswered(ProbeEnd::kCrashed);
        }
        const bool cancelled = cancel;
        if (cancelled || process.NowNs() - started >= timeout_ns) {
            process.Kill();
            process.WaitExit(kProbeKillWaitNs);
            return Unanswered(cancelled ? ProbeEnd::kCancelled : ProbeEnd::kTimedOut);
        }
    }
}

// One probe at a time on a thread of its own: the UI thread starts it and collects the result, and Shutdown cancels it
// and waits for it. The probe touches no SDL or Dear ImGui state.
class GpuProbeTask {
public:
    using Probe = std::function<GpuProbeOutcome(const std::atomic<bool>&)>;

    GpuProbeTask() = default;
    ~GpuProbeTask() { Shutdown(); }
    GpuProbeTask(const GpuProbeTask&) = delete;
    GpuProbeTask& operator=(const GpuProbeTask&) = delete;

    // False while a probe runs or a result waits to be taken, and after Shutdown.
    bool Start(Probe probe) {
        std::lock_guard guard(lock_);
        if (running_ || finished_ || stopped_) return false;
        if (thread_.joinable()) thread_.join();
        running_ = true;
        thread_ = std::thread([this, probe = std::move(probe)] {
            GpuProbeOutcome outcome;
            try {
                outcome = probe(cancel_);
            } catch (const std::exception&) {
                outcome = Unanswered(ProbeEnd::kCrashed);
            }
            std::lock_guard done(lock_);
            if (!stopped_) finished_ = std::move(outcome);
            running_ = false;
        });
        return true;
    }

    std::optional<GpuProbeOutcome> Take() {
        std::lock_guard guard(lock_);
        if (stopped_ || !finished_) return std::nullopt;
        return std::exchange(finished_, std::nullopt);
    }

    // True when a probe was running and was cancelled.
    bool Shutdown() {
        bool cancelled = false;
        {
            std::lock_guard guard(lock_);
            stopped_ = true;
            cancelled = running_;
            cancel_ = true;
        }
        if (thread_.joinable()) thread_.join();
        std::lock_guard guard(lock_);
        finished_.reset();
        return cancelled;
    }

private:
    std::mutex lock_;
    std::thread thread_;
    std::atomic<bool> cancel_{false};
    bool running_ = false;
    bool stopped_ = false;
    std::optional<GpuProbeOutcome> finished_;
};

// What the launcher knows about the cards, on the UI thread. A usable answer is reused for the rest of the session; any
// other is asked again by the next PLAY, as the player may have fixed the driver.
class GraphicsCards {
public:
    enum class State { kNotAsked, kPending, kAvailable, kUnavailable };
    enum class Play { kReady, kWait, kRefuse };

    // An earlier probe did not come back: nothing is asked on its own, PLAY still asks.
    void SkipAutoProbe() { auto_probe_ = false; }

    void FrameShown(int frames_shown, double seconds_shown) {
        if (auto_probe_ && state_ == State::kNotAsked && GraphicsProbeDue(frames_shown, seconds_shown)) wanted_ = true;
    }

    // True once per wanted probe: the caller starts it now.
    bool Begin() {
        if (!wanted_ || state_ == State::kPending) return false;
        wanted_ = false;
        state_ = State::kPending;
        return true;
    }

    void Accept(GpuProbeOutcome outcome) {
        if (state_ != State::kPending) return;
        last_ = std::move(outcome);
        state_ = last_.available() ? State::kAvailable : State::kUnavailable;
    }

    // Ready only after a probe found Vulkan usable.
    Play CheckForPlay() {
        if (state_ == State::kAvailable) return Play::kReady;
        if (state_ != State::kPending) wanted_ = true;
        play_waiting_ = true;
        return Play::kWait;
    }

    // Once, after the probe a PLAY was waiting for ended.
    std::optional<Play> TakePlayAnswer() {
        if (!play_waiting_ || wanted_ || state_ == State::kPending) return std::nullopt;
        play_waiting_ = false;
        return state_ == State::kAvailable ? Play::kReady : Play::kRefuse;
    }

    State state() const { return state_; }
    bool auto_probe() const { return auto_probe_; }
    bool play_waiting() const { return play_waiting_; }
    const GpuProbeOutcome& last() const { return last_; }

private:
    State state_ = State::kNotAsked;
    bool auto_probe_ = true;
    bool wanted_ = false;
    bool play_waiting_ = false;
    GpuProbeOutcome last_;
};

// The English text of the Graphics card row when there is no card to choose; "" when there are cards.
inline const char* GraphicsCardsText(const GraphicsCards& cards) {
    switch (cards.state()) {
    case GraphicsCards::State::kNotAsked:
        return cards.auto_probe() ? "Detecting graphics cards..."
                                  : "Graphics card detection was skipped (it did not finish last time)";
    case GraphicsCards::State::kPending: return "Detecting graphics cards...";
    case GraphicsCards::State::kAvailable: return "";
    case GraphicsCards::State::kUnavailable: break;
    }
    switch (cards.last().end) {
    case ProbeEnd::kAnswered: return "No graphics card found";
    case ProbeEnd::kNotStarted: return "Graphics card detection could not be started; PLAY tries again";
    default: return "Graphics card detection did not finish";
    }
}

} // namespace sos
