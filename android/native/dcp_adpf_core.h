// SPDX-License-Identifier: GPL-2.0-or-later
// Android Dynamic Performance Framework sessions, platform-neutral so the host tests drive them with a mock API.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace dcp::adpf {

enum class Group : int { Tick = 0, Frame = 1 };
// Unknown until the platform answers the first createSession; libandroid having the functions proves nothing.
enum class Support : int { Unknown = 0, Yes, NoDevice };
inline constexpr int kGroups = 2;
inline constexpr int kMinApiLevel = 33;

struct Api {
    virtual ~Api() = default;
    virtual bool Available() const = 0;
    // The platform's preferred report period; zero or less when its Power HAL announces no hint sessions.
    virtual int64_t PreferredRateNs() const = 0;
    virtual void* Create(const int32_t* tids, size_t count, int64_t target_ns) = 0;
    virtual void Close(void* session) = 0;
    virtual bool UpdateTarget(void* session, int64_t target_ns) = 0;
    virtual bool ReportActual(void* session, int64_t actual_ns) = 0;
    // False when the platform cannot change a session's threads (API 33); the session is recreated instead.
    virtual bool SetThreads(void* session, const int32_t* tids, size_t count) = 0;
};

struct Clock {
    virtual ~Clock() = default;
    // CPU time the thread has run, or -1 once it is gone.
    virtual int64_t ThreadCpuNs(int32_t tid) = 0;
};

inline constexpr size_t kDescribeSize = 1024;

using LogFn = void (*)(const char* line);

inline constexpr int64_t kTickNs = 16'683'350;  // one PS4 vblank (59.94 Hz), the game's 60 FPS tick
inline constexpr int64_t kMinTargetNs = 4'000'000;
inline constexpr int64_t kMaxTargetNs = 34'000'000;
inline constexpr int64_t kIdleGapNs = 200'000'000;
inline constexpr int64_t kThreadApplyNs = 1'000'000'000;
inline constexpr int64_t kTargetApplyNs = 1'000'000'000;
inline constexpr size_t kMaxThreadsPerGroup = 16;
inline constexpr int64_t kCreateRetryNs = 2'000'000'000;
inline constexpr int kMaxCreateFailures = 3;
// A changed thread set earns a refused group another attempt, up to this many refusals in a run.
inline constexpr int kMaxRefusals = 8;
inline constexpr int kMaxCallFailures = 3;
// Without a session to feed, the work is only sampled for the log.
inline constexpr int64_t kSampleEveryNs = 1'000'000'000;
inline constexpr int kMaxLoggedEvents = 24;
inline constexpr char kFallback[] = "Android's default CPU scheduling";

// The diagnosis switch that turns the hints off, or nullptr: they are on unless one of them is 0.
inline const char* DisabledBy(const char* environment, const char* property) {
    const auto off = [](const char* value) { return value && std::strcmp(value, "0") == 0; };
    return off(environment) ? "off for diagnosis (SOS_ADPF=0)" : off(property) ? "off for diagnosis (debug.sos.adpf=0)" : nullptr;
}

class Controller {
public:
    // Ends every session and forgets the previous run except whether the app is in the background.
    void Configure(Api* api, Clock* clock, LogFn log, const char* disabled_by, int api_level) {
        CloseAll("configure");
        const bool background = background_;
        *this = Controller{};
        background_ = background;
        api_ = api;
        clock_ = clock;
        log_ = log;
        configured_ = true;
        disabled_by_ = disabled_by;
        api_level_ = api_level;
        available_ = api && api_level >= kMinApiLevel && api->Available();
        preferred_rate_ns_ = available_ ? api->PreferredRateNs() : 0;
        Log("performance hints: automatic, enabled=%d available=%d android_api=%d preferred_rate_ns=%lld", Enabled(), available_,
            api_level_, static_cast<long long>(preferred_rate_ns_));
        if (!Enabled() || !available_) Log("performance hints: %s; the game uses %s", Status(), kFallback);
    }

    void AddThread(Group group, int32_t tid) {
        if (tid <= 0) return;
        RemoveThread(tid);
        auto& state = groups_[Index(group)];
        if (state.threads.size() >= kMaxThreadsPerGroup) {
            ++dropped_threads_;
            return;
        }
        state.threads.push_back({tid, -1});
        state.most_threads = std::max(state.most_threads, state.threads.size());
        state.dirty = true;
    }

    void RemoveThread(int32_t tid) {
        for (int g = 0; g < kGroups; ++g) RemoveThread(static_cast<Group>(g), tid);
    }

    void RemoveThread(Group which, int32_t tid) {
        auto& group = groups_[Index(which)];
        const auto it = std::find_if(group.threads.begin(), group.threads.end(), [&](const Thread& t) { return t.tid == tid; });
        if (it == group.threads.end()) return;
        group.threads.erase(it);
        group.dirty = true;
    }

    void SetBackground(bool background) {
        if (background == background_) return;
        background_ = background;
        if (background) CloseAll("background");
        ResetBaselines();
    }

    // Once per presented frame: CPU time is read per thread, so waits on VSync, the GPU or I/O never count as work.
    void OnFlip(int64_t now_ns) {
        if (!configured_ || ended_ || background_) return;
        const bool hinting = Hinting();
        if (!hinting && now_ns < next_sample_ns_) return;
        const int64_t interval = last_flip_ns_ ? now_ns - last_flip_ns_ : 0;
        last_flip_ns_ = now_ns;
        if (interval <= 0 || interval > kIdleGapNs) {
            ResetBaselines();
            last_flip_ns_ = now_ns;
            return;
        }
        flip_ema_ns_ = flip_ema_ns_ ? (flip_ema_ns_ * 7 + interval) / 8 : interval;
        for (int g = 0; g < kGroups; ++g) Drive(static_cast<Group>(g), interval, now_ns);
        if (!hinting && ++sampled_flips_ >= 2) {
            next_sample_ns_ = now_ns + kSampleEveryNs;
            ResetBaselines();
        }
    }

    // A flip that arrives later opens nothing; the next Configure starts over.
    void Shutdown() {
        CloseAll("shutdown");
        ended_ = true;
    }

    bool Enabled() const { return configured_ && !disabled_by_; }
    bool Available() const { return available_; }
    bool Active() const { return Enabled() && available_ && !background_ && !ended_; }
    bool HasSession(Group group) const { return groups_[Index(group)].session != nullptr; }
    size_t ThreadCount(Group group) const { return groups_[Index(group)].threads.size(); }
    int64_t Target(Group group) const { return groups_[Index(group)].target_ns; }
    int Reports(Group group) const { return groups_[Index(group)].reports; }
    int SessionsCreated() const { return sessions_created_; }
    int TargetChanges() const { return target_changes_; }
    int Errors() const { return errors_; }
    Support DeviceSupport() const { return support_; }
    int OpenSessions() const { return HasSession(Group::Tick) + HasSession(Group::Frame); }
    // CPU work per target period, measured with or without a session.
    int64_t AverageWork(Group group) const {
        const GroupState& state = groups_[Index(group)];
        return state.work_samples ? state.work_total_ns / state.work_samples : 0;
    }

    const char* Status() const {
        if (!configured_) return "not started";
        if (disabled_by_) return disabled_by_;
        if (!available_) return UnavailableReason();
        if (support_ == Support::NoDevice) return "not supported by this device (its Power HAL has no hint sessions)";
        if (background_) return "paused in the background";
        if (OpenSessions()) return "active";
        if (support_ == Support::Yes) return "supported, no session open";
        return errors_ ? "createSession refused" : "no session tried yet";
    }

    const char* SupportName() const {
        if (support_ == Support::Yes) return "yes";
        return !available_ || support_ == Support::NoDevice ? "no" : "unknown";
    }

    std::string Describe() const {
        char text[kDescribeSize];
        std::snprintf(text, sizeof(text),
                      "android_performance_hints: enabled=%d available=%d support=%s active=%d status=\"%s\" android_api=%d "
                      "preferred_rate_ns=%lld threads tick=%zu/%zu frame=%zu/%zu dropped=%zu target_ms tick=%.2f frame=%.2f "
                      "work_ms tick=%.2f (max %.2f) frame=%.2f (max %.2f) reports tick=%d frame=%d open=%d sessions=%d "
                      "target_changes=%d errors=%d last_error=\"%s\" fallback=\"%s\"",
                      Enabled(), available_, SupportName(), OpenSessions() != 0, Status(), api_level_,
                      static_cast<long long>(preferred_rate_ns_), ThreadCount(Group::Tick), groups_[0].most_threads,
                      ThreadCount(Group::Frame), groups_[1].most_threads,
                      dropped_threads_, WantedTarget(Group::Tick) / 1e6, flip_ema_ns_ ? WantedTarget(Group::Frame) / 1e6 : 0.0,
                      AverageWork(Group::Tick) / 1e6, groups_[0].work_peak_ns / 1e6, AverageWork(Group::Frame) / 1e6,
                      groups_[1].work_peak_ns / 1e6, Reports(Group::Tick), Reports(Group::Frame), OpenSessions(), sessions_created_,
                      target_changes_, errors_, last_error_, OpenSessions() ? "none" : kFallback);
        return text;
    }

private:
    struct Thread {
        int32_t tid;
        int64_t last_cpu_ns;
    };
    struct GroupState {
        std::vector<Thread> threads;
        void* session = nullptr;
        int64_t target_ns = 0;
        int64_t last_target_change_ns = 0;
        int64_t last_thread_apply_ns = 0;
        int64_t last_create_ns = 0;
        int create_failures = 0;
        int refusals = 0;
        int report_failures = 0;
        int update_failures = 0;
        int reports = 0;
        int64_t work_total_ns = 0;
        int64_t work_peak_ns = 0;
        int64_t work_samples = 0;
        size_t most_threads = 0;
        bool dirty = false;
    };

    static int Index(Group group) { return static_cast<int>(group); }

    const char* UnavailableReason() const {
        return api_level_ < kMinApiLevel ? "needs Android 13 (API 33)" : "libandroid gives no APerformanceHint manager";
    }

    bool MayOpen(const GroupState& state) const {
        return support_ != Support::NoDevice && state.refusals < kMaxRefusals &&
               (state.create_failures < kMaxCreateFailures || state.dirty);
    }

    bool Hinting() const {
        return Active() && std::any_of(groups_, groups_ + kGroups, [&](const GroupState& g) { return g.session || MayOpen(g); });
    }

    int64_t WantedTarget(Group group) const {
        if (group == Group::Tick) return kTickNs;
        return std::clamp(flip_ema_ns_, kMinTargetNs, kMaxTargetNs);
    }

    void Drive(Group group, int64_t interval, int64_t now_ns) {
        GroupState& state = groups_[Index(group)];
        // The busiest thread is the critical path; summing would count parallel work twice.
        int64_t busiest = -1;
        bool lost = false;
        for (auto it = state.threads.begin(); it != state.threads.end();) {
            const int64_t cpu = clock_->ThreadCpuNs(it->tid);
            if (cpu < 0) {
                it = state.threads.erase(it);
                lost = true;
                continue;
            }
            if (it->last_cpu_ns >= 0 && cpu >= it->last_cpu_ns) busiest = std::max(busiest, cpu - it->last_cpu_ns);
            it->last_cpu_ns = cpu;
            ++it;
        }
        if (lost) state.dirty = true;
        if (state.threads.empty()) {
            Close(state, group, "no threads");
            return;
        }
        // A flip may cover part of a tick or several ticks (native high refresh); count work per target period.
        const int64_t period = group == Group::Tick ? kTickNs : interval;
        const int64_t actual = busiest > 0 ? std::max<int64_t>(busiest * period / interval, 1) : 0;
        if (actual) {
            state.work_total_ns += actual;
            state.work_peak_ns = std::max(state.work_peak_ns, actual);
            ++state.work_samples;
        }
        if (!state.session) {
            if (Active()) Open(state, group, now_ns);
            return;
        }
        if (state.dirty && now_ns - state.last_thread_apply_ns >= kThreadApplyNs) ApplyThreads(state, group, now_ns);
        if (!state.session) return;
        const int64_t wanted = WantedTarget(group);
        if (state.update_failures < kMaxCallFailures && now_ns - state.last_target_change_ns >= kTargetApplyNs &&
            Differs(wanted, state.target_ns)) {
            if (api_->UpdateTarget(state.session, wanted)) {
                ++target_changes_;
                Log("performance hints: %s target %.2f ms", Name(group), wanted / 1e6);
                state.target_ns = wanted;
                state.update_failures = 0;
            } else {
                ++state.update_failures;
                Error(group, "updateTargetWorkDuration failed");
            }
            state.last_target_change_ns = now_ns;
        }
        if (!actual) return;
        if (api_->ReportActual(state.session, actual)) {
            ++state.reports;
            state.report_failures = 0;
            return;
        }
        Error(group, "reportActualWorkDuration failed");
        if (++state.report_failures < kMaxCallFailures) return;
        Close(state, group, "it takes no reports");
        ++state.refusals;
        ++state.create_failures;
        state.last_create_ns = now_ns;
    }

    static bool Differs(int64_t a, int64_t b) { return (a > b ? a - b : b - a) * 10 > b; }

    void Open(GroupState& state, Group group, int64_t now_ns) {
        if (!MayOpen(state)) return;
        if (state.create_failures && now_ns - state.last_create_ns < kCreateRetryNs) return;
        std::vector<int32_t> tids = Tids(state);
        const int64_t target = WantedTarget(group);
        state.last_create_ns = now_ns;
        state.session = api_->Create(tids.data(), tids.size(), target);
        state.last_thread_apply_ns = now_ns;
        state.last_target_change_ns = now_ns;
        state.dirty = false;
        if (!state.session) {
            if (preferred_rate_ns_ <= 0 && support_ == Support::Unknown) {
                support_ = Support::NoDevice;
                Log("performance hints: not supported by this device: its Power HAL announces no hint sessions (preferred rate %lld ns) "
                    "and createSession gave none; the game runs without them",
                    static_cast<long long>(preferred_rate_ns_));
                return;
            }
            ++state.create_failures;
            ++state.refusals;
            ++errors_;
            last_error_ = "createSession refused";
            Log("performance hints: %s createSession refused, attempt %d%s: threads %s (alive in this process), target %lld ns, "
                "preferred rate %lld ns",
                Name(group), state.refusals, state.create_failures >= kMaxCreateFailures ? ", waiting for a thread change" : "",
                ListOf(tids).c_str(), static_cast<long long>(target), static_cast<long long>(preferred_rate_ns_));
            return;
        }
        support_ = Support::Yes;
        state.create_failures = 0;
        state.report_failures = 0;
        state.update_failures = 0;
        state.target_ns = target;
        ++sessions_created_;
        Log("performance hints: %s session opened, %zu thread(s) %s, target %.2f ms", Name(group), tids.size(),
            ListOf(tids).c_str(), target / 1e6);
    }

    void ApplyThreads(GroupState& state, Group group, int64_t now_ns) {
        std::vector<int32_t> tids = Tids(state);
        state.dirty = false;
        state.last_thread_apply_ns = now_ns;
        if (api_->SetThreads(state.session, tids.data(), tids.size())) {
            Log("performance hints: %s session now has %zu thread(s) %s", Name(group), tids.size(), ListOf(tids).c_str());
            return;
        }
        Close(state, group, "thread set changed");
        Open(state, group, now_ns);
    }

    void Close(GroupState& state, Group group, const char* reason) {
        if (!state.session) return;
        api_->Close(state.session);
        state.session = nullptr;
        state.target_ns = 0;
        Log("performance hints: %s session closed (%s)", Name(group), reason);
    }

    void CloseAll(const char* reason) {
        for (int g = 0; g < kGroups; ++g) Close(groups_[g], static_cast<Group>(g), reason);
    }

    void ResetBaselines() {
        last_flip_ns_ = 0;
        sampled_flips_ = 0;
        for (auto& group : groups_)
            for (auto& thread : group.threads) thread.last_cpu_ns = -1;
    }

    static std::vector<int32_t> Tids(const GroupState& state) {
        std::vector<int32_t> tids;
        tids.reserve(state.threads.size());
        for (const auto& thread : state.threads) tids.push_back(thread.tid);
        return tids;
    }

    static std::string ListOf(const std::vector<int32_t>& tids) {
        std::string list;
        for (const int32_t tid : tids) list += (list.empty() ? "" : ",") + std::to_string(tid);
        return list;
    }

    static const char* Name(Group group) { return group == Group::Tick ? "tick" : "frame"; }

    void Error(Group group, const char* what) {
        ++errors_;
        last_error_ = what;
        Log("performance hints: %s %s", Name(group), what);
    }

    template <typename... Args>
    void Log(const char* format, Args... args) {
        if (!log_ || logged_ >= kMaxLoggedEvents) return;
        char line[384];
        if constexpr (sizeof...(Args) == 0) {
            std::snprintf(line, sizeof(line), "%s", format);
        } else {
            std::snprintf(line, sizeof(line), format, args...);
        }
        log_(line);
        if (++logged_ == kMaxLoggedEvents) log_("performance hints: further events are not logged");
    }

    Api* api_ = nullptr;
    Clock* clock_ = nullptr;
    LogFn log_ = nullptr;
    GroupState groups_[kGroups];
    int64_t last_flip_ns_ = 0;
    int64_t flip_ema_ns_ = 0;
    int64_t next_sample_ns_ = 0;
    int64_t preferred_rate_ns_ = 0;
    Support support_ = Support::Unknown;
    int api_level_ = 0;
    int sessions_created_ = 0;
    int target_changes_ = 0;
    int errors_ = 0;
    int logged_ = 0;
    int sampled_flips_ = 0;
    const char* disabled_by_ = nullptr;
    const char* last_error_ = "none";
    size_t dropped_threads_ = 0;
    bool configured_ = false;
    bool available_ = false;
    bool background_ = false;
    bool ended_ = false;
};

} // namespace dcp::adpf
