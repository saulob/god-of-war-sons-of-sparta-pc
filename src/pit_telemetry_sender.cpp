#include "pit_telemetry_sender.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "online/random.h"

namespace sos::pit_telemetry {
namespace {

constexpr char kHeader[] = "SOSPT 1";
const char* const kModes[] = {"unknown", "solo", "local_coop", "online_coop"};
// GambleChallengeType and AgonyType, in the game's order (scripts/pit_stats_sites.py).
const char* const kChallenges[] = {"nocrates", "floor_is_lava", "vip", "sky_high", "rock_and_hard", "goalie", "pull",
                                   "every_breath_you_take", "chug", "eyes_up", "fight_in_the_shade"};
const char* const kAgonies[] = {"health", "magic", "spirit", "regeneration", "explosion", "health_drain", "momentum",
                                "status_effect", "meter_gate"};
static_assert(std::size(kChallenges) == PIT_CHALLENGE_TYPES && std::size(kAgonies) == PIT_AGONIES);

uint64_t SystemMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count());
}

bool WriteAtomically(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::path temporary = path;
    temporary += ".tmp";
#ifdef _WIN32
    FILE* out = _wfopen(temporary.c_str(), L"wb");
#else
    FILE* out = std::fopen(temporary.c_str(), "wb");
#endif
    if (!out) return false;
    bool ok = std::fwrite(text.data(), 1, text.size(), out) == text.size() && std::fflush(out) == 0;
#ifdef _WIN32
    ok = ok && FlushFileBuffers(HANDLE(_get_osfhandle(_fileno(out))));
#else
    ok = ok && fsync(fileno(out)) == 0;
#endif
    ok = std::fclose(out) == 0 && ok;
#ifdef _WIN32
    ok = ok && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    ok = ok && std::rename(temporary.c_str(), path.c_str()) == 0;
#endif
    if (!ok) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
    }
    return ok;
}

std::string Short(const std::string& id) { return id.substr(0, 8); }

Json Reasons(unsigned bits) {
    Json list = Json::Array();
    for (unsigned bit = 1; bit; bit <<= 1)
        if (bits & bit)
            if (const char* name = pit_telemetry_reason_name(bit)) list.push(name);
    return list;
}

Json Agonies(const int8_t (&levels)[PIT_AGONIES]) {
    Json list = Json::Array();
    for (int i = 0; i < PIT_AGONIES; ++i) {
        if (levels[i] <= 0) continue;
        Json agony = Json::Object();
        agony.set("id", kAgonies[i]);
        agony.set("level", int(levels[i]));
        list.push(std::move(agony));
    }
    return list;
}

Json Upgrades(const int8_t (&levels)[PIT_UPGRADES]) {
    Json list = Json::Array();
    for (int i = 0; i < PIT_UPGRADES; ++i) list.push(int(levels[i]));
    return list;
}

Json Integrity(int flags) { return flags >= 0 && flags <= 3 ? Json(flags) : Json(); }

void Common(Json& e, int integrity, unsigned attempt_flags, unsigned ineligible, const std::string& version) {
    e.set("format", int(PIT_TELEMETRY_FORMAT));
    e.set("integrity", Integrity(integrity));
    e.set("attempt_flags", int(attempt_flags & 0xff));
    e.set("eligible", ineligible == 0);
    e.set("ineligible", Reasons(ineligible));
    e.set("version", version);
}

// Null for a run whose deaths were not watched (hooks not installed): unknown, never zero. A key of its own, because older
// lobbies check `deaths` as a plain count and would refuse the result.
void SetDeaths(Json& e, const PitTelemetryRun& r) {
    if (!r.deaths_known) {
        e.set("player_deaths", Json());
        return;
    }
    const auto pair = [](const int16_t (&values)[PIT_PLAYERS]) {
        Json out = Json::Object();
        out.set("kratos", int(values[0]));
        out.set("deimos", int(values[1]));
        return out;
    };
    Json deaths = pair(r.deaths);
    deaths.set("guest", r.mode == PIT_MODE_ONLINE_COOP ? Json(int(r.guest_deaths)) : Json());
    Json rooms = Json::Array();
    for (int room = 0; room <= PIT_ROOMS; ++room) {
        if (!r.death_rooms[room]) continue;
        Json entry = Json::Array();
        entry.push(room);
        entry.push(int(r.death_rooms[room]));
        rooms.push(std::move(entry));
    }
    deaths.set("rooms", std::move(rooms));
    deaths.set("revives", pair(r.revives));
    e.set("player_deaths", std::move(deaths));
}

} // namespace

std::string NewEventId() {
    uint8_t bytes[16];
    if (!online::RandomBytes(bytes, sizeof(bytes))) {
        const uint64_t a = SystemMs() ^ uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
        std::memcpy(bytes, &a, 8);
        std::memcpy(bytes + 8, &a, 8);
    }
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    for (const uint8_t byte : bytes) {
        out.push_back(kHex[byte >> 4]);
        out.push_back(kHex[byte & 15]);
    }
    return out;
}

void Stamp(Json& event, const Consent& consent) { event.set("publish", consent.publish); }

bool Narrow(Json& event, const Consent& consent) {
    const bool publish = consent.publish && event["publish"].as_bool();
    event.set("publish", publish);
    return publish;
}

Json RunJson(const PitTelemetryRun& r, const std::string& version) {
    Json e = Json::Object();
    e.set("id", r.id);
    e.set("kind", "run");
    e.set("run", r.run);
    e.set("build", r.build ? r.build : "");
    e.set("outcome", pit_telemetry_outcome_name(r.outcome));
    e.set("mode", kModes[r.mode]);
    e.set("humans", r.humans >= 1 && r.humans <= 2 ? Json(r.humans) : Json());
    e.set("role", r.mode == PIT_MODE_ONLINE_COOP ? "host" : "none");
    e.set("score", r.score >= 0 ? Json(r.score) : Json());
    e.set("best_score", r.best_score >= 0 ? Json(r.best_score) : Json());
    e.set("high_score_before", r.high_score_before >= 0 ? Json(r.high_score_before) : Json());
    e.set("depth", r.rooms_cleared >= 0 ? Json(r.rooms_cleared) : Json());
    e.set("rooms_cleared", r.rooms_cleared >= 0 ? Json(r.rooms_cleared) : Json());
    e.set("rooms_entered", Json());
    e.set("enemies", Json());
    e.set("agony_changes", r.agony_changes);
    e.set("agonies", r.agonies_known ? Agonies(r.agonies) : Json());
    e.set("initial_agonies", r.agonies_known ? Agonies(r.initial_agonies) : Json());
    e.set("upgrades", r.upgrades_known ? Upgrades(r.upgrades) : Json());
    e.set("initial_upgrades", r.upgrades_known ? Upgrades(r.initial_upgrades) : Json());
    Json challenges = Json::Array();
    for (int i = 0; i < r.challenge_count && i < PIT_CHALLENGES_MAX; ++i) {
        if (r.challenges[i].type >= PIT_CHALLENGE_TYPES) continue;
        Json c = Json::Object();
        c.set("id", kChallenges[r.challenges[i].type]);
        c.set("result", r.challenges[i].result == 1 ? "completed" : "failed");
        challenges.push(std::move(c));
    }
    e.set("challenges", std::move(challenges));
    e.set("elapsed_ms", r.timing_known ? Json(r.elapsed_ms) : Json());
    e.set("combat_ms", r.combat_ms >= 0 ? Json(r.combat_ms) : Json());
    e.set("timing", r.timing_known ? Json(int(PIT_TELEMETRY_TIMING)) : Json());
    Json flags = Json::Array();
    if (r.time_flags & PIT_TIME_SKIP_DIALOGUE) flags.push("skip_dialogue");
    if (r.time_flags & PIT_TIME_IMPLAUSIBLE) flags.push("implausible");
    e.set("time_flags", std::move(flags));
    e.set("preexisting", r.preexisting != 0);
    e.set("started_ms", Json(int64_t(r.started_unix_ms)));
    SetDeaths(e, r);
    Common(e, r.save_integrity, r.attempt_flags, r.ineligible, version);
    return e;
}

// What a crash during the run leaves: an interrupted result whose deaths are those seen until then.
Json OpenRunJson(const PitTelemetryRun& r, const std::string& version) {
    Json event = RunJson(r, version);
    event.set("outcome", "interrupted");
    event.set("timing", Json());
    event.set("elapsed_ms", Json());
    if (event["player_deaths"].is_object()) {
        Json deaths = event["player_deaths"];
        deaths.set("partial", true);
        event.set("player_deaths", std::move(deaths));
    }
    return event;
}

Json TrophyJson(const std::string& id, const std::string& np, int trophy, int grade, int integrity, unsigned attempt_flags,
                const std::string& version) {
    static const char* const kGrades[] = {"unknown", "platinum", "gold", "silver", "bronze"};
    Json e = Json::Object();
    e.set("id", id);
    e.set("kind", "trophy");
    e.set("np", np);
    e.set("trophy", trophy);
    e.set("grade", kGrades[grade >= 0 && grade <= 4 ? grade : 0]);
    Common(e, integrity, attempt_flags, pit_telemetry_ineligible(integrity, attempt_flags, 0, 1), version);
    return e;
}

Json TrophySetJson(const std::string& id, const std::string& np, int trophies, int integrity, const std::string& version) {
    Json e = TrophyJson(id, np, 0, 0, integrity, 0, version);
    e.set("kind", "trophy_set");
    e.set("trophies", trophies >= 1 && trophies <= 128 ? trophies : 36);
    return e;
}

Queue::Queue(std::filesystem::path file, std::string account) : file_(std::move(file)), account_(std::move(account)) {}

size_t Queue::Load(uint64_t now_ms, const Consent& consent, std::vector<Json>* interrupted) {
    entries_.clear();
    std::error_code error;
    if (!std::filesystem::exists(file_, error)) return 0;
    std::ifstream in(file_, std::ios::binary);
    std::string line;
    size_t dropped = 0;
    const std::string header = std::string(kHeader) + " " + account_;
    if (!std::getline(in, line) || line != header) {
        size_t lines = 0;
        while (std::getline(in, line)) ++lines;
        in.close();
        std::filesystem::remove(file_, error);
        return lines;
    }
    while (std::getline(in, line)) {
        std::istringstream fields(line);
        char state = 0;
        Entry entry;
        std::string json;
        fields >> state >> entry.recorded_ms;
        std::getline(fields >> std::ws, json);
        std::optional<Json> event = Json::parse(json);
        if ((state != 'o' && state != 'f') || !event || !event->is_object() || (*event)["id"].as_string().size() != 32 ||
            now_ms - std::min(now_ms, entry.recorded_ms) > kMaxAgeMs) {
            ++dropped;
            continue;
        }
        entry.event = std::move(*event);
        if (state == 'o') {
            entry.event.set("outcome", "interrupted");
            entry.event.set("timing", Json());
            entry.event.set("elapsed_ms", Json());
            if (interrupted) interrupted->push_back(entry.event);
        }
        if (!Narrow(entry.event, consent)) {
            ++dropped;
            continue;
        }
        entries_.push_back(std::move(entry));
    }
    Trim();
    return dropped;
}

bool Queue::Save() const {
    std::string text = std::string(kHeader) + " " + account_ + "\n";
    for (const Entry& entry : entries_)
        text += std::string(entry.open ? "o " : "f ") + std::to_string(entry.recorded_ms) + " " + entry.event.dump() + "\n";
    std::error_code error;
    std::filesystem::create_directories(file_.parent_path(), error);
    return WriteAtomically(file_, text);
}

// A later open record of the same run (deaths so far) replaces the earlier one.
void Queue::Open(Json event, uint64_t now_ms) {
    const std::string& run = event["run"].as_string();
    for (Entry& entry : entries_) {
        if (entry.open && !run.empty() && entry.event["run"].as_string() == run) {
            entry.event = std::move(event);
            return;
        }
    }
    entries_.push_back({true, now_ms, std::move(event)});
    Trim();
}

// A result replaces the open record of its run, so a crash after the end never also reports it as interrupted.
void Queue::Finish(Json event, uint64_t now_ms) {
    const std::string& run = event["run"].as_string();
    for (Entry& entry : entries_) {
        if (entry.open && !run.empty() && entry.event["run"].as_string() == run) {
            entry.open = false;
            entry.event = std::move(event);
            return;
        }
    }
    entries_.push_back({false, now_ms, std::move(event)});
    Trim();
}

void Queue::Trim() {
    while (entries_.size() > kQueueMax) {
        auto oldest = std::find_if(entries_.begin(), entries_.end(), [](const Entry& e) { return !e.open; });
        if (oldest == entries_.end()) oldest = entries_.begin();
        std::printf("Pit Telemetry: delivery failed id=%s (queue full, oldest result dropped)\n",
                    Short(oldest->event["id"].as_string()).c_str());
        entries_.erase(oldest);
    }
}

std::vector<Json> Queue::Batch(uint64_t now_ms) {
    std::vector<Json> batch;
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (!it->open && now_ms - std::min(now_ms, it->recorded_ms) > kMaxAgeMs) {
            std::printf("Pit Telemetry: delivery failed id=%s (expired before delivery)\n", Short(it->event["id"].as_string()).c_str());
            it = entries_.erase(it);
            continue;
        }
        if (!it->open && batch.size() < kBatchMax) {
            Json event = it->event;
            event.set("age_ms", Json(int64_t(now_ms - std::min(now_ms, it->recorded_ms))));
            batch.push_back(std::move(event));
        }
        ++it;
    }
    return batch;
}

void Queue::Remove(const std::string& id) {
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [&](const Entry& e) { return !e.open && e.event["id"].as_string() == id; }),
                   entries_.end());
}

const Queue::Entry* Queue::Find(const std::string& id) const {
    for (const Entry& e : entries_)
        if (!e.open && e.event["id"].as_string() == id) return &e;
    return nullptr;
}

size_t Queue::Pending() const {
    return size_t(std::count_if(entries_.begin(), entries_.end(), [](const Entry& e) { return !e.open; }));
}

Sender::Sender(Queue queue, Transport transport, std::string version, std::function<uint64_t()> now_ms, Consent consent)
    : queue_(std::move(queue)), transport_(std::move(transport)), version_(std::move(version)), now_ms_(std::move(now_ms)),
      consent_(consent) {
    if (!now_ms_) now_ms_ = SystemMs;
}

Sender::~Sender() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void Sender::Take(bool open, Json event) {
    Stamp(event, consent_);
    if (!consent_.publish) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        inbox_.push_back({open, std::move(event)});
    }
    wake_.notify_all();
}

void Sender::Started(const PitTelemetryRun& run) { Take(true, OpenRunJson(run, version_)); }

void Sender::Finished(const PitTelemetryRun& run) { Take(false, RunJson(run, version_)); }

void Sender::Publish(Json event) { Take(false, std::move(event)); }

size_t Sender::pending() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.Pending();
}

void Sender::Step() {
    std::vector<Inbox> taken;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        taken.swap(inbox_);
    }
    const uint64_t now = now_ms_();
    if (!taken.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (Inbox& item : taken) {
            if (item.open) queue_.Open(std::move(item.event), now);
            else queue_.Finish(std::move(item.event), now);
        }
        if (!queue_.Save()) std::printf("Pit Telemetry: the waiting results could not be saved\n");
    }
    Deliver(now);
}

void Sender::Deliver(uint64_t now) {
    for (int round = 0; round < 10 && now >= next_try_ms_; ++round) {
        std::vector<Json> batch;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            batch = queue_.Batch(now);
        }
        if (batch.empty()) return;
        const Delivery delivery = transport_(batch);
        std::lock_guard<std::mutex> lock(mutex_);
        if (delivery.kind == Delivery::Kind::kAnswered) {
            retry_ms_ = 0;
            for (const Delivery::Result& result : delivery.results) {
                if (const Queue::Entry* entry = queue_.Find(result.id); entry && observer_) observer_(entry->event, result);
                queue_.Remove(result.id);
                if (result.status == "rejected")
                    std::printf("Pit Telemetry: delivery failed id=%s (refused: %s)\n", Short(result.id).c_str(), result.reason.c_str());
                else
                    std::printf("Pit Telemetry: result accepted id=%s%s\n", Short(result.id).c_str(),
                                result.status == "duplicate" ? " (already received)" : "");
            }
            queue_.Save();
            if (delivery.results.empty()) return;
            continue;
        }
        retry_ms_ = delivery.kind == Delivery::Kind::kUnsupported ? kRetryMaxMs
                    : retry_ms_ ? std::min(retry_ms_ * 2, kRetryMaxMs)
                                : kRetryFirstMs;
        next_try_ms_ = now + retry_ms_;
        std::printf("Pit Telemetry: delivery deferred, %zu result(s) kept, next try in %llu s (%s)\n", queue_.Pending(),
                    (unsigned long long)(retry_ms_ / 1000),
                    delivery.kind == Delivery::Kind::kUnsupported && delivery.error.empty() ? "the lobby does not take Pit results yet"
                    : delivery.kind == Delivery::Kind::kLimited                             ? "the lobby asked to slow down"
                                                                                            : delivery.error.c_str());
        return;
    }
}

void Sender::Run() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
        lock.unlock();
        Step();
        lock.lock();
        if (stopping_) break;
        if (!inbox_.empty()) continue;
        if (queue_.Pending()) {
            const uint64_t now = now_ms_();
            const uint64_t wait = next_try_ms_ > now ? next_try_ms_ - now : 1000;
            wake_.wait_for(lock, std::chrono::milliseconds(wait), [&] { return stopping_ || !inbox_.empty(); });
        } else {
            wake_.wait(lock, [&] { return stopping_ || !inbox_.empty(); });
        }
    }
}

void Sender::StartThread() {
    thread_ = std::thread([this] { Run(); });
}

} // namespace sos::pit_telemetry
