// Delivery of Pit runs and trophies to the Leaderboards (pit_telemetry.h): a small file-backed queue and a worker thread
// that sends it to the lobby's `pit.report` over its own sign-in (presence false: never online, no room, no lobby
// listing). The game thread only appends to an in-memory inbox.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "net/json.h"
#include "pit_telemetry.h"

namespace sos::pit_telemetry {

using net::Json;

inline constexpr char kQueueFile[] = "pit_telemetry.dat";
inline constexpr size_t kQueueMax = 200;
inline constexpr size_t kBatchMax = 20;
// Under the lobby's EVENT_MAX_AGE_MS (14 days), so a result the lobby deduplicates is never refused as too old instead.
inline constexpr uint64_t kMaxAgeMs = 13ull * 24 * 3600 * 1000;
inline constexpr uint64_t kRetryFirstMs = 30'000;
inline constexpr uint64_t kRetryMaxMs = 30 * 60'000;

Json RunJson(const PitTelemetryRun& run, const std::string& version);
Json OpenRunJson(const PitTelemetryRun& run, const std::string& version);
// `grade` is the trophy service's (0 unknown, 1 Platinum .. 4 Bronze); `trophies` the set's count.
Json TrophyJson(const std::string& id, const std::string& np, int trophy, int grade, int integrity, unsigned attempt_flags,
                const std::string& version);
Json TrophySetJson(const std::string& id, const std::string& np, int trophies, int integrity, const std::string& version);
std::string NewEventId();

// What the player agreed to when a result was recorded, stamped on it: Online Play on, the Leaderboards notice confirmed
// and Leaderboard Participation on. A result recorded without it is never published later.
struct Consent {
    bool publish = false;
};
void Stamp(Json& event, const Consent& consent);
// The event as `consent` still allows it, or false when nothing is left to send.
bool Narrow(Json& event, const Consent& consent);

// What is waiting: results to deliver, and the open record of a run in progress, which a crash leaves behind and the next
// start reports as interrupted. Everything belongs to one account.
class Queue {
public:
    struct Entry {
        bool open = false;
        uint64_t recorded_ms = 0;
        Json event; // without age_ms, added at delivery
    };

    Queue(std::filesystem::path file, std::string account);
    // Reads the file: another account's or an unreadable file is discarded, expired results dropped, open runs turned
    // into interrupted results, and every result narrowed to what `consent` still allows. `interrupted` receives the
    // runs turned into results. Returns what was dropped.
    size_t Load(uint64_t now_ms, const Consent& consent, std::vector<Json>* interrupted = nullptr);
    bool Save() const;
    void Open(Json event, uint64_t now_ms);
    void Finish(Json event, uint64_t now_ms);
    std::vector<Json> Batch(uint64_t now_ms);
    void Remove(const std::string& id);
    size_t Pending() const;
    const std::deque<Entry>& entries() const { return entries_; }
    const Entry* Find(const std::string& id) const;

private:
    void Trim();
    std::filesystem::path file_;
    std::string account_;
    std::deque<Entry> entries_;
};

struct Delivery {
    enum class Kind { kAnswered, kUnsupported, kLimited, kFailed } kind = Kind::kFailed;
    std::string error;
    struct Result {
        std::string id, status, reason;
    };
    std::vector<Result> results;
};
using Transport = std::function<Delivery(const std::vector<Json>& events)>;

// The queue's owner. Step() is one turn of the worker: take the inbox, persist, and deliver when the retry time allows.
class Sender {
public:
    Sender(Queue queue, Transport transport, std::string version, std::function<uint64_t()> now_ms, Consent consent);
    ~Sender();
    void Started(const PitTelemetryRun& run);
    void Finished(const PitTelemetryRun& run);
    void Publish(Json event);
    void Step();
    // Writes what the inbox holds to the queue file without waiting for a delivery in flight.
    void Persist();
    void StartThread();
    uint64_t next_try_ms() const { return next_try_ms_; }
    const std::string& version() const { return version_; }
    size_t pending() const;
    Queue& queue() { return queue_; }
    // Called for every run result the lobby answers, with the result as queued.
    void SetObserver(std::function<void(const Json& event, const Delivery::Result& result)> observer) { observer_ = std::move(observer); }

private:
    struct Inbox {
        bool open;
        Json event;
    };
    void Deliver(uint64_t now);
    void Run();
    void Take(bool open, Json event);

    Queue queue_;
    Transport transport_;
    std::string version_;
    std::function<uint64_t()> now_ms_;
    Consent consent_;
    std::function<void(const Json&, const Delivery::Result&)> observer_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<Inbox> inbox_;
    uint64_t next_try_ms_ = 0, retry_ms_ = 0;
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace sos::pit_telemetry
