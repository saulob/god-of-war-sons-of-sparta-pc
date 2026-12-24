// The Leaderboards in the game process: Pit run results and clean trophy unlocks, kept on this PC (pit_history.h) and,
// with the player's consent, delivered by the sender (pit_telemetry_sender.h) on a sign-in that is never online.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "online/identity.h"
#include "online/lobby_link.h"
#include "online/protocol.h"
#include "pit_history.h"
#include "pit_telemetry.h"
#include "pit_telemetry_sender.h"
#include "runtime_cheats.h"
#include "runtime_integrity.h"
#include "runtime_online.h"
#include "sos_skip_dialogue.h"
#include "trophies/trophy_runtime.h"

extern "C" const char* runtime_file_user_dir(void);

namespace {

using sos::net::Json;
namespace telemetry = sos::pit_telemetry;

constexpr int kLeaderboardsNotice = 1;
constexpr auto kStepTimeout = std::chrono::seconds(10);

std::filesystem::path g_user_dir;
std::shared_ptr<telemetry::Sender> g_sender;

std::string IniValue(const std::filesystem::path& file, const std::string& key, const std::string& fallback) {
    std::ifstream in(file, std::ios::binary);
    std::string line, value = fallback;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string name = line.substr(0, eq), text = line.substr(eq + 1);
        while (!name.empty() && name.back() == ' ') name.pop_back();
        while (!text.empty() && text.front() == ' ') text.erase(text.begin());
        if (name == key) value = text;
    }
    return value;
}

bool IniBool(const std::filesystem::path& file, const std::string& key, bool fallback) {
    const std::string value = IniValue(file, key, fallback ? "1" : "0");
    return value == "1" || value == "true" || value == "True" || value == "on";
}

uint64_t MonotonicMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint64_t UnixMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

// One short sign-in on its own socket: hello, requests, close. Used only on the sender's thread.
class LobbySession {
public:
    bool Open(const std::string& url, const sos::online::HelloFields& hello, Json* reply, std::string* error) {
        channel_ = sos::online::OpenLobbyLink(url);
        if (!channel_) return Fail(error, "the lobby link could not be opened");
        if (!WaitOpen(error)) return false;
        const std::optional<Json> answer = Request(sos::online::EncodeHello(seq_, hello), error);
        if (!answer) return false;
        if ((*answer)["code"].as_string() != "ok") return Fail(error, "the lobby refused the sign-in: " + (*answer)["code"].as_string());
        *reply = *answer;
        return true;
    }

    std::optional<Json> Call(const char* op, Json body, std::string* code) {
        body.set("op", op);
        body.set("seq", seq_);
        std::string error;
        const std::optional<Json> answer = Request(body.dump(), &error);
        if (!answer) {
            *code = error.empty() ? "unavailable" : error;
            return std::nullopt;
        }
        *code = (*answer)["code"].as_string();
        if (*code != "ok") return std::nullopt;
        return answer;
    }

    void Close() {
        if (channel_) channel_->Close();
        channel_.reset();
    }
    ~LobbySession() { Close(); }

private:
    static bool Fail(std::string* error, const std::string& text) {
        if (error) *error = text;
        return false;
    }

    bool WaitOpen(std::string* error) {
        const auto deadline = std::chrono::steady_clock::now() + kStepTimeout;
        sos::online::ChannelEvent event;
        while (std::chrono::steady_clock::now() < deadline) {
            while (channel_->Poll(event)) {
                if (event.kind == sos::online::ChannelEvent::Kind::kOpen) return true;
                if (event.kind == sos::online::ChannelEvent::Kind::kClosed) return Fail(error, "the lobby is unreachable (" + event.text + ")");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return Fail(error, "the lobby did not answer");
    }

    std::optional<Json> Request(const std::string& text, std::string* error) {
        const int seq = seq_++;
        channel_->Send(text);
        const auto deadline = std::chrono::steady_clock::now() + kStepTimeout;
        sos::online::ChannelEvent event;
        while (std::chrono::steady_clock::now() < deadline) {
            while (channel_->Poll(event)) {
                if (event.kind == sos::online::ChannelEvent::Kind::kClosed) {
                    Fail(error, "the lobby closed the link (" + event.text + ")");
                    return std::nullopt;
                }
                if (event.kind != sos::online::ChannelEvent::Kind::kText) continue;
                std::optional<Json> message = Json::parse(event.text);
                if (message && (*message)["re"].as_int(-1) == seq) return message;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        Fail(error, "timeout");
        return std::nullopt;
    }

    std::unique_ptr<sos::online::LobbyChannel> channel_;
    int seq_ = 1;
};

telemetry::Delivery Send(const std::string& url, const sos::online::HelloFields& hello, const std::vector<Json>& events) {
    telemetry::Delivery out;
    LobbySession session;
    Json reply;
    if (!session.Open(url, hello, &reply, &out.error)) return out;
    if (reply["capabilities"]["pit_telemetry"].as_int() < 1) {
        out.kind = telemetry::Delivery::Kind::kUnsupported;
        return out;
    }
    Json list = Json::Array();
    for (const Json& event : events) list.push(event);
    Json body = Json::Object();
    body.set("events", std::move(list));
    std::string code;
    const std::optional<Json> answer = session.Call("pit.report", std::move(body), &code);
    session.Close();
    if (!answer) {
        out.kind = code == "limit" ? telemetry::Delivery::Kind::kLimited : telemetry::Delivery::Kind::kFailed;
        out.error = "the lobby answered " + code;
        return out;
    }
    out.kind = telemetry::Delivery::Kind::kAnswered;
    for (const Json& result : (*answer)["results"].items()) {
        if (result["id"].is_string()) out.results.push_back({result["id"].as_string(), result["status"].as_string(), result["reason"].as_string()});
    }
    return out;
}

int CheatsActive() { return runtime_cheats_gameplay_active(); }
unsigned SkipUses() { return sos_skip_dialogue_uses(); }
int PitIntegrity(int* preexisting) { return runtime_integrity_pit(preexisting); }
int Watching() { return runtime_online_viewing(); }
int OnlineGuest() { return runtime_online_pit_guest(); }

void NewId(char out[PIT_TELEMETRY_ID]) {
    std::snprintf(out, PIT_TELEMETRY_ID, "%s", telemetry::NewEventId().c_str());
}

// A run records whether it may be published; one recorded without consent is never queued or published later.
Json Recorded(Json event) {
    event.set("publish", bool(g_sender));
    return event;
}

void OnStarted(const PitTelemetryRun* run) {
    sos::pit_history::SaveOpen(g_user_dir, Recorded(telemetry::OpenRunJson(*run, SOS_PORT_VERSION)));
    if (const auto sender = g_sender) sender->Started(*run);
}

void OnFinished(const PitTelemetryRun* run) {
    const bool credited = run->outcome == PIT_OUTCOME_CLEAR || run->outcome == PIT_OUTCOME_CASH_OUT;
    runtime_integrity_pit_run_ended(credited, run->attempt_flags != 0);
    const Json event = Recorded(telemetry::RunJson(*run, SOS_PORT_VERSION));
    if (!sos::pit_history::Append(g_user_dir, event)) std::printf("Pit Telemetry: the local run history could not be saved\n");
    sos::pit_history::ClearOpen(g_user_dir);
    if (const auto sender = g_sender) sender->Finished(*run);
}

void OnBind(const char* run) { runtime_online_pit_request("bind", run, nullptr); }
void OnClose(const char* run, const char* outcome) { runtime_online_pit_request("close", run, outcome); }

void OnTrophyEarned(const char* np, int32_t id, int32_t grade) {
    const auto sender = g_sender;
    if (!sender || !np) return;
    const unsigned flags = (runtime_cheats_gameplay_active() ? unsigned(PIT_ATTEMPT_CHEAT_ACTIVE) : 0u) |
                           (runtime_cheats_used() ? unsigned(PIT_ATTEMPT_CHEAT_USED) : 0u);
    sender->Publish(telemetry::TrophyJson(telemetry::NewEventId(), np, id, grade, runtime_integrity_current(), flags, sender->version()));
    std::printf("Pit Telemetry: trophy %d queued for the Leaderboards\n", id);
}

const char* PublishingOff(const std::filesystem::path& settings) {
    if (!runtime_online_play_enabled()) return "Online Play is off";
    if (std::atoi(IniValue(settings, "leaderboards_notice", "0").c_str()) < kLeaderboardsNotice) return "the Leaderboards notice was not confirmed";
    if (!IniBool(settings, "leaderboard_participation", true)) return "Leaderboard Participation is off";
    return nullptr;
}

} // namespace

extern "C" void pit_telemetry_service_flush(void) {
    if (const auto sender = g_sender) sender->Persist();
}

extern "C" void pit_telemetry_service_start(const char* settings_file, const char* user_dir, const char* build) {
    g_user_dir = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(user_dir && *user_dir ? user_dir : "user")));
    const std::filesystem::path settings = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(settings_file ? settings_file : "")));
    const PitTelemetryProbes probes = {CheatsActive, SkipUses, PitIntegrity, Watching, OnlineGuest, MonotonicMs, UnixMs};
    pit_telemetry_set_probes(&probes);
    const PitTelemetrySink sink = {OnStarted, OnFinished, NewId, OnBind, OnClose, OnStarted};
    pit_telemetry_set_sink(&sink);
    trophy_runtime_set_unlock_listener(nullptr);
    if (const std::optional<Json> lost = sos::pit_history::RecoverOpen(g_user_dir)) {
        std::printf("Pit Telemetry: the last game closed during run %.8s; it is recorded as interrupted\n", (*lost)["run"].as_string().c_str());
    }
    const std::filesystem::path file = g_user_dir / telemetry::kQueueFile;
    std::error_code error;
    if (const char* off = PublishingOff(settings)) {
        if (std::filesystem::remove(file, error)) std::printf("Pit Telemetry: publishing is off; results waiting for delivery were discarded\n");
        std::printf("Pit Telemetry: local records on; publishing off (%s)\n", off);
        return;
    }
    const sos::online::Identity identity = sos::online::LoadOrCreateIdentity(g_user_dir);
    const char* env = std::getenv("SOS_LOBBY");
    const std::string url = env && *env ? env : IniValue(settings, "online_lobby", sos::online::kDefaultServiceUrl);
    if (!identity.ok() || url.empty()) {
        std::printf("Pit Telemetry: local records on; publishing unavailable (%s)\n", identity.ok() ? "no lobby address" : identity.error.c_str());
        return;
    }
    sos::online::HelloFields hello;
    hello.image = build && *build ? build : sos::online::kImageId;
    hello.player = identity.player_id;
    hello.token = identity.token;
    hello.name = sos::online::CleanOnlineName(IniValue(settings, "online_name", sos::online::kDefaultOnlineName));
    hello.version = SOS_PORT_VERSION;
#ifdef _WIN32
    hello.platform = "Windows";
#elif defined(__ANDROID__)
    hello.platform = "Android";
#else
    hello.platform = "Linux";
#endif
    hello.presence = false;
    hello.leaderboard_publish = true;
    hello.leaderboard_participation = true;
    const telemetry::Consent consent{true};
    telemetry::Queue queue(file, identity.player_id);
    std::vector<Json> interrupted;
    const size_t dropped = queue.Load(UnixMs(), consent, &interrupted);
    if (dropped) std::printf("Pit Telemetry: %zu stored result(s) dropped (expired, unreadable or another account)\n", dropped);
    for (const Json& run : interrupted) {
        sos::pit_history::Append(g_user_dir, run);
        std::printf("Pit Telemetry: the last game closed during run %.8s; it is reported as interrupted\n", run["run"].as_string().c_str());
    }
    queue.Save();
    auto sender = std::make_shared<telemetry::Sender>(
        std::move(queue), [url, hello](const std::vector<Json>& events) { return Send(url, hello, events); }, SOS_PORT_VERSION,
        nullptr, consent);
    sender->SetObserver([](const Json& event, const telemetry::Delivery::Result& result) {
        if (event["kind"].as_string() != "run") return;
        sos::pit_history::MarkDelivery(g_user_dir, event["run"].as_string(), result.status == "rejected" ? "rejected" : "accepted", result.reason);
    });
    std::printf("Pit Telemetry: local records on; publishing on, %zu result(s) waiting for delivery\n", sender->pending());
    sender->StartThread();
    char np[16];
    int32_t trophies = 0;
    // Never released: joining at process exit could wait for a delivery in flight.
    new std::shared_ptr<telemetry::Sender>(sender);
    g_sender = sender;
    if (trophy_runtime_set_info(np, sizeof(np), &trophies)) {
        sender->Publish(telemetry::TrophySetJson(telemetry::NewEventId(), np, trophies, runtime_integrity_current(), sender->version()));
        trophy_runtime_set_unlock_listener(OnTrophyEarned);
    }
}
