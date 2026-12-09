// Headless checks of the Leaderboards' client side: the save integrity store, Pit run telemetry and eligibility, the
// delivery queue and sender, the local run history and the launcher's model. argv[1] is a fresh scratch directory.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>
#include <vector>

#include "leaderboard_model.h"
#include "online/protocol.h"
#include "pit_history.h"
#include "pit_telemetry.h"
#include "pit_telemetry_sender.h"
#include "save_integrity.h"
#include "save_lineage.h"
#include "utf8.h"

namespace fs = std::filesystem;
using sos::net::Json;

namespace {

int checks, failures;

void Check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

fs::path g_root;

fs::path Fresh(const std::string& name) {
    const fs::path dir = g_root / sos::PathFromUtf8(name);
    Check(dir.parent_path() == g_root && !name.empty() && name.find("..") == std::string::npos, "test dir stays inside the scratch root");
    fs::create_directories(dir);
    return dir;
}

std::string ReadText(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// ---- save integrity ----

void TestIntegrityStore() {
    using namespace sos;
    const fs::path user = Fresh("integrity_\xc3\xa9\xe5\xad\x97");
    const SaveKey global{"CUSA57767", "GOWSOSSAVE999"}, slot{"CUSA57767", "GOWSOSSAVE0"};
    Check(ReadScopeState(user, global, kPitScope).integrity == 0, "a container with no marks reads clean (no evidence)");
    Check(ReadScopeState(user, global, kPitScope).tracked == false, "an unseen container is not tracked");
    const std::vector<std::string> pit = {std::string(kPitScope)};
    Check(MarkIntegrityScopes(user, global, pit, kIntegrityCheatUsed) == MarkResult::kMarked, "a Pit cheat mark is written");
    Check(MarkIntegrityScopes(user, global, pit, kIntegrityCheatUsed) == MarkResult::kAlreadySet, "marking twice changes nothing");
    Check(ReadScopeState(user, global, kPitScope).integrity == 1, "the Pit progression reads cheats used");
    Check(ReadScopeState(user, global, kCampaignScope).integrity == 0, "another scope of the same save stays clean");
    Check(ReadScopeState(user, slot, kCampaignScope).integrity == 0, "an unrelated campaign slot stays clean");
    Check(sos_save_integrity_scope(sos::Utf8(user).c_str(), "CUSA57767", "GOWSOSSAVE999", "pit") == 1, "the C entry reads the same");

    // An unresolved cheat leaves every scope without marks of its own unknown, never clean.
    const std::vector<std::string> shared = {std::string(kSharedScope)};
    Check(MarkIntegrityScopes(user, slot, shared, kIntegrityCheatUsed | kIntegrityUnresolved) == MarkResult::kMarked, "unresolved mark");
    Check(ReadScopeState(user, slot, kCampaignScope).integrity == -1, "unresolved benefit reads unknown");

    // The file survives a reload, keeps every mark, and a newer or broken file is never overwritten.
    SaveIntegrityStore store(SaveIntegrityStorePath(user));
    Check(store.Load() && store.scoped().size() == 2, "the store reads back both marks");
    const std::vector<uint8_t> bytes = store.Serialize();
    SaveIntegrityStore again(SaveIntegrityStorePath(user));
    Check(again.Parse(bytes) && again.Serialize() == bytes, "serialize and parse round trip");
    std::vector<uint8_t> newer = bytes;
    newer[4] = 9;
    Check(!again.Parse(newer), "an unknown file version is refused");
    std::vector<uint8_t> cut(bytes.begin(), bytes.end() - 1);
    Check(!again.Parse(cut), "a truncated file is refused");
    {
        std::ofstream out(SaveIntegrityStorePath(user), std::ios::binary | std::ios::trunc);
        out << "garbage";
    }
    Check(MarkIntegrityScopes(user, slot, shared, kIntegrityCheatUsed) == MarkResult::kFailed, "an unreadable file is not replaced");
    Check(ReadText(SaveIntegrityStorePath(user)) == "garbage", "the unreadable file is left as it was");
    Check(ReadScopeState(user, global, kPitScope).integrity == -1, "an unreadable file reads unknown, never clean");
    Check(!ValidScope("..") && !ValidScope("") && ValidScope("pit"), "scopes are a closed list");
    Check(!ValidSaveKey({"CUSA57767", "../x"}) && !ValidSaveKey({"", "a"}), "save keys refuse paths");
}

// A save folder in the game's format: twelve header bytes in place of the first three characters, then four bytes a character.
void WriteSave(const fs::path& dir, const std::string& json, const std::string& file = "GoW_SoS999.dat") {
    fs::create_directories(dir);
    std::vector<uint8_t> bytes = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 0};
    for (size_t i = 3; i < json.size(); ++i) {
        bytes.push_back(uint8_t(json[i]));
        bytes.insert(bytes.end(), 3, 0);
    }
    bytes.insert(bytes.end(), 4, 0);
    std::ofstream out(dir / file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

std::string GlobalJson(const std::string& pit, int volume) {
    return "{\"version\":1,\"globalSaveDataV1ref\":{\"pitData\":\"" + pit + "\",\"isPitUnlocked\":true,\"volume\":" + std::to_string(volume) + "}}";
}

void WriteGlobal(const fs::path& dir, const std::string& pit, int volume = 5) { WriteSave(dir, GlobalJson(pit, volume)); }
void WriteSlot(const fs::path& dir, const std::string& progress) { WriteSave(dir, "{\"version\":1,\"slot\":\"" + progress + "\"}", "GoW_SoS0.dat"); }

void CopyFolder(const fs::path& from, const fs::path& to) {
    fs::remove_all(to);
    fs::copy(from, to, fs::copy_options::recursive);
}

constexpr const char* kTitle = "CUSA57767";

std::optional<sos::ObserveResult> Observe(const fs::path& user, const fs::path& saves, const std::string& dir, bool existed, bool cheats = false) {
    return sos::ObserveContainer(user, {kTitle, dir}, saves / dir, existed, cheats);
}

bool Is(const std::optional<sos::ObserveResult>& result, sos::Observation observation, bool unknown = false) {
    return result && result->observation == observation && result->unknown == unknown;
}

void TestSaveLineage() {
    using namespace sos;
    const fs::path user = Fresh("lineage_\xc3\xa9\xe5\xad\x97"), saves = user / "saves";
    const SaveKey global{kTitle, "GOWSOSSAVE999"};

    // Progress that exists before tracking is adopted as it is: no cheat evidence, labelled, never retroactively unknown.
    WriteGlobal(saves / "GOWSOSSAVE999", "ashes-1");
    WriteSlot(saves / "GOWSOSSAVE1", "chapter-3");
    Check(Is(Observe(user, saves, "GOWSOSSAVE999", true), Observation::kPreexisting), "existing Pit progress is adopted as preexisting");
    const ScopeState adopted = ReadScopeState(user, global, kPitScope);
    Check(adopted.integrity == 0 && adopted.preexisting && adopted.tracked, "adopted progress has no evidence, is labelled and tracked");
    const ScopeState sibling = ReadScopeState(user, {kTitle, "GOWSOSSAVE1"}, kCampaignScope);
    Check(sibling.integrity == 0 && sibling.preexisting && sibling.tracked, "its sibling campaign slot is adopted in the same first sight");
    Check(Is(Observe(user, saves, "GOWSOSSAVE999", true), Observation::kKnown), "adoption happens once");

    // Settings are not progression: a volume change keeps the container's identity.
    WriteGlobal(saves / "GOWSOSSAVE999", "ashes-1", 9);
    Check(Is(Observe(user, saves, "GOWSOSSAVE999", true), Observation::kKnown), "a settings change is not a new progression");

    // The game saves: the state is recorded before the commit and is known afterwards.
    WriteGlobal(saves / "GOWSOSSAVE999", "ashes-2");
    Check(RecordContainerState(user, global, saves / "GOWSOSSAVE999"), "a pending write is recorded first");
    Check(Is(Observe(user, saves, "GOWSOSSAVE999", true), Observation::kKnown) && ReadScopeState(user, global, kPitScope).integrity == 0,
          "the saved progression is known and still clean");

    // A cheated Pit progression stays cheated under any folder name.
    const std::vector<std::string> pit = {std::string(kPitScope)};
    Check(MarkIntegrityScopes(user, global, pit, kIntegrityCheatUsed) == MarkResult::kMarked, "the Pit progression is marked");
    CopyFolder(saves / "GOWSOSSAVE999", saves / "GOWSOSSAVE5");
    Check(Is(Observe(user, saves, "GOWSOSSAVE5", true), Observation::kCopy), "a copied folder is recognised as a copy");
    Check(ReadScopeState(user, {kTitle, "GOWSOSSAVE5"}, kPitScope).integrity == 1, "a copy of a cheated progression is cheated");
    fs::rename(saves / "GOWSOSSAVE999", saves / "RENAMED");
    Check(Is(Observe(user, saves, "RENAMED", true), Observation::kCopy), "a renamed folder is recognised by its progression");
    Check(ReadScopeState(user, {kTitle, "RENAMED"}, kPitScope).integrity == 1, "a renamed cheated progression stays cheated");
    fs::rename(saves / "RENAMED", saves / "GOWSOSSAVE999");

    // A restored backup moves a container into the lineage the content came from.
    fs::create_directories(saves / "GOWSOSSAVE8");
    Check(Is(Observe(user, saves, "GOWSOSSAVE8", false), Observation::kCreated), "a container the game just created is tracked from its start");
    WriteGlobal(saves / "GOWSOSSAVE8", "clean-run");
    Check(RecordContainerState(user, {kTitle, "GOWSOSSAVE8"}, saves / "GOWSOSSAVE8"), "its first write is recorded");
    Check(ReadScopeState(user, {kTitle, "GOWSOSSAVE8"}, kPitScope).integrity == 0, "a clean created progression reads clean");
    CopyFolder(saves / "GOWSOSSAVE5", saves / "GOWSOSSAVE8");
    Check(Is(Observe(user, saves, "GOWSOSSAVE8", true), Observation::kRestored), "restoring another progression's save is a restore");
    Check(ReadScopeState(user, {kTitle, "GOWSOSSAVE8"}, kPitScope).integrity == 1, "restoring a cheated backup does not launder it");

    // Content no recorded state explains is unknown, whether imported into a new folder or edited in an existing one.
    WriteGlobal(saves / "GOWSOSSAVE9", "from-elsewhere");
    Check(Is(Observe(user, saves, "GOWSOSSAVE9", true), Observation::kForeign, true), "an imported progression is foreign and unknown");
    const ScopeState imported = ReadScopeState(user, {kTitle, "GOWSOSSAVE9"}, kPitScope);
    Check(imported.integrity == -1 && !imported.preexisting, "an imported progression is unknown, not clean and not preexisting");
    WriteGlobal(saves / "GOWSOSSAVE999", "edited-outside");
    Check(Is(Observe(user, saves, "GOWSOSSAVE999", true), Observation::kForeign, true), "an edit outside the game is foreign");
    Check(ReadScopeState(user, global, kPitScope).integrity == 1, "marks stay with the container name, so an edited cheated save is never clean");
    fs::create_directories(saves / "GOWSOSSAVE6");
    Check(Is(Observe(user, saves, "GOWSOSSAVE6", false), Observation::kCreated), "a second created container is tracked from its start");
    WriteGlobal(saves / "GOWSOSSAVE6", "clean-then-edited");
    Check(RecordContainerState(user, {kTitle, "GOWSOSSAVE6"}, saves / "GOWSOSSAVE6"), "its first write is recorded too");
    WriteGlobal(saves / "GOWSOSSAVE6", "something-else");
    Check(Is(Observe(user, saves, "GOWSOSSAVE6", true), Observation::kForeign, true), "an unmarked save edited outside the game is foreign");
    Check(ReadScopeState(user, {kTitle, "GOWSOSSAVE6"}, kPitScope).integrity == -1, "an edited progression reads unknown, never clean");

    // Campaign slots are separate progressions: marking one never marks another because the global save was written.
    const SaveKey slot1{kTitle, "GOWSOSSAVE1"}, slot2{kTitle, "GOWSOSSAVE2"};
    WriteSlot(saves / "GOWSOSSAVE2", "chapter-9");
    Check(Is(Observe(user, saves, "GOWSOSSAVE2", true), Observation::kForeign, true), "a slot that appears after tracking began is foreign");
    Check(Observe(user, saves, "GOWSOSSAVE1", true).has_value(), "the adopted slot is still known");
    const std::vector<std::string> campaign = {std::string(kCampaignScope)};
    Check(MarkIntegrityScopes(user, slot1, campaign, kIntegrityCheatUsed) == MarkResult::kMarked, "slot 1 is marked");
    Check(ReadScopeState(user, slot1, kCampaignScope).integrity == 1, "slot 1 reads cheats used");
    Check(ReadScopeState(user, {kTitle, "GOWSOSSAVE5"}, kCampaignScope).integrity != 1, "another progression is not marked with it");

    // A ledger that cannot be updated or trusted is never overwritten and no progression is attested.
    Check(!RecordContainerState(user, {kTitle, "GOWSOSSAVE404"}, saves / "GOWSOSSAVE404"), "an untracked container cannot be recorded");
    {
        std::ofstream out(user / "save_lineage.json", std::ios::binary | std::ios::trunc);
        out << "{broken";
    }
    Check(!Observe(user, saves, "GOWSOSSAVE999", true).has_value(), "an unreadable ledger fails the observation");
    Check(!RecordContainerState(user, global, saves / "GOWSOSSAVE999"), "an unreadable ledger fails the record");
    Check(ReadText(user / "save_lineage.json") == "{broken", "the unreadable ledger is left as it was");
    Check(ReadScopeState(user, global, kPitScope).integrity == -1, "without a ledger the progression reads unknown");
}

void TestLineageLedger() {
    using namespace sos;
    const fs::path path = Fresh("ledger") / "save_lineage.json";
    const auto hex = [](char c) { return std::string(32, c); };
    SaveLineage ledger(path);
    Check(ledger.Load() && !ledger.Started(kTitle), "a missing ledger loads empty");
    const LineageSibling other{"GOWSOSSAVE1", hex('1')};
    // Cheats configured when existing progress is first seen: it cannot be shown clean.
    const LineageVerdict cheated = ledger.Observe(kTitle, "GOWSOSSAVE999", hex('a'), true, true, std::span<const LineageSibling>(&other, 1));
    Check(cheated.origin == LineageOrigin::kPreexisting && cheated.unknown, "existing progress found with cheats configured is unknown");
    Check(ledger.Unknown(kTitle, "GOWSOSSAVE999") && ledger.Preexisting(kTitle, "GOWSOSSAVE1"), "its sibling is adopted as preexisting");
    Check(ledger.Save(), "the ledger saves");
    SaveLineage reload(path);
    Check(reload.Load() && reload.Started(kTitle) && reload.Has(kTitle, "GOWSOSSAVE1"), "the ledger reads back");

    // Two progressions that both held one state make that state unattributable.
    SaveLineage two(Fresh("ledger_ambiguous") / "save_lineage.json");
    two.Observe(kTitle, "A", "", false, false, {});
    two.Observe(kTitle, "B", "", false, false, {});
    two.Record(kTitle, "A", hex('c'));
    two.Record(kTitle, "B", hex('c'));
    const LineageVerdict ambiguous = two.Observe(kTitle, "C", hex('c'), true, false, {});
    Check(ambiguous.origin == LineageOrigin::kForeign && ambiguous.unknown, "a state two progressions held is unknown");
    Check(!two.Record(kTitle, "Z", hex('d')), "an unseen container cannot gain a state");
}

// ---- Pit run telemetry ----

std::vector<PitTelemetryRun> g_started, g_finished;
std::vector<std::string> g_bound, g_closed;
int g_ids, g_cheats, g_integrity, g_watching, g_online;
unsigned g_skips;
uint64_t g_clock;

void NewId(char out[PIT_TELEMETRY_ID]) { std::snprintf(out, PIT_TELEMETRY_ID, "%032x", ++g_ids); }
void Started(const PitTelemetryRun* r) { g_started.push_back(*r); }
void Finished(const PitTelemetryRun* r) { g_finished.push_back(*r); }
void Bind(const char* run) { g_bound.emplace_back(run); }
void Close(const char* run, const char* outcome) { g_closed.push_back(std::string(run) + ":" + outcome); }
int CheatsActive() { return g_cheats; }
unsigned SkipUses() { return g_skips; }
int PitIntegrity(int* preexisting) {
    *preexisting = 0;
    return g_integrity;
}
int Watching() { return g_watching; }
int OnlineGuest() { return g_online; }
uint64_t Clock() { return g_clock; }

PitTelemetrySnapshot Snapshot(int coop, int64_t score) {
    PitTelemetrySnapshot s{};
    s.coop = coop;
    s.score = score;
    s.high_score = 5000;
    s.combat_ms = 400000;
    s.agonies_known = 1;
    return s;
}

void ResetTelemetry() {
    pit_telemetry_reset();
    g_started.clear();
    g_finished.clear();
    g_bound.clear();
    g_closed.clear();
    g_cheats = g_watching = g_online = 0;
    g_integrity = 0;
    g_skips = 0;
    g_clock = 1000;
    const PitTelemetrySink sink = {Started, Finished, NewId, Bind, Close, nullptr};
    pit_telemetry_set_sink(&sink);
    const PitTelemetryProbes probes = {CheatsActive, SkipUses, PitIntegrity, Watching, OnlineGuest, Clock, Clock};
    pit_telemetry_set_probes(&probes);
    pit_telemetry_set_build("CUSA57767-1.01");
}

std::vector<PitTelemetryRun> g_progress;
void Progress(const PitTelemetryRun* r) { g_progress.push_back(*r); }

void TestDeathTelemetry() {
    ResetTelemetry();
    g_progress.clear();
    const PitTelemetrySink sink = {Started, Finished, NewId, Bind, Close, Progress};
    pit_telemetry_set_sink(&sink);
    PitTelemetrySnapshot solo = Snapshot(0, 0);
    pit_telemetry_player_death(0, 1);
    Check(g_progress.empty(), "a death outside a Pit run (the campaign) counts nothing");
    pit_telemetry_run_begin(&solo);
    pit_telemetry_player_death(0, 1);
    pit_telemetry_run_end(PIT_OUTCOME_DEFEAT, &solo);
    Check(!g_finished.back().deaths_known, "without the death hooks a run's deaths are unknown, not zero");
    Check(sos::pit_telemetry::RunJson(g_finished.back(), "0.1.3")["player_deaths"].is_null(), "and the result says so");

    pit_telemetry_set_death_tracking(1);
    pit_telemetry_run_begin(&solo);
    pit_telemetry_score(50, PIT_SCORE_ROOM_CLEAR, 0);
    pit_telemetry_player_death(0, 0x100);
    pit_telemetry_player_death(0, 0x100);
    Check(g_progress.size() == 1, "a repeated callback in the same frame counts once");
    pit_telemetry_player_death(1, 0x200);
    Check(g_progress.size() == 1, "the inactive Deimos of a solo run is never counted");
    pit_telemetry_frame();
    pit_telemetry_player_revived(0);
    pit_telemetry_player_death(0, 0x100);
    pit_telemetry_run_end(PIT_OUTCOME_DEFEAT, &solo);
    pit_telemetry_player_death(0, 0x100);
    const PitTelemetryRun solo_run = g_finished.back();
    Check(solo_run.deaths_known && solo_run.deaths[0] == 2 && solo_run.deaths[1] == 0 && solo_run.revives[0] == 1,
          "a death, a revive and a second death in one run; teardown after the end adds nothing");
    Check(solo_run.death_rooms[1] == 2, "both deaths after one room cleared");
    const Json solo_json = sos::pit_telemetry::RunJson(solo_run, "0.1.3");
    Check(solo_json["player_deaths"]["kratos"].as_int() == 2 && solo_json["player_deaths"]["guest"].is_null() &&
              solo_json["player_deaths"]["rooms"].items().size() == 1 && solo_json["deaths"].is_null(),
          "the result carries player_deaths and never the older `deaths` count");

    pit_telemetry_run_begin(&solo);
    pit_telemetry_run_end(PIT_OUTCOME_CASH_OUT, &solo);
    Check(g_finished.back().deaths_known && g_finished.back().deaths[0] == 0, "a Willful Retreat without deaths has a known zero");

    PitTelemetrySnapshot coop = Snapshot(1, 0);
    g_online = 1;
    pit_telemetry_run_begin(&coop);
    pit_telemetry_player_death(0, 0x100);
    pit_telemetry_frame();
    pit_telemetry_player_death(1, 0x200);
    pit_telemetry_frame();
    pit_telemetry_player_revived(1);
    pit_telemetry_player_death(1, 0x200);
    g_online = 0;
    pit_telemetry_frame();
    pit_telemetry_player_death(1, 0x200);
    const PitTelemetryRun open = g_progress.back();
    pit_telemetry_run_end(PIT_OUTCOME_CLEAR, &coop);
    const PitTelemetryRun online = g_finished.back();
    Check(online.mode == PIT_MODE_ONLINE_COOP && online.deaths[0] == 1 && online.deaths[1] == 3 && online.guest_deaths == 2,
          "online co-op: Kratos for the host, Deimos deaths while the guest controlled Deimos for the guest, not after it left");
    Check(online.outcome == PIT_OUTCOME_CLEAR, "a clear with deaths stays a clear");
    const Json partial = sos::pit_telemetry::OpenRunJson(open, "0.1.3");
    Check(partial["outcome"].as_string() == "interrupted" && partial["player_deaths"]["partial"].as_bool() &&
              partial["player_deaths"]["deimos"].as_int() == 3,
          "the record a crash would leave carries the deaths so far, marked partial");
    pit_telemetry_set_death_tracking(0);
    ResetTelemetry();
}

void TestTelemetry() {
    ResetTelemetry();
    PitTelemetrySnapshot start = Snapshot(0, 0);
    pit_telemetry_score(50, PIT_SCORE_ROOM_CLEAR, 0);
    Check(g_finished.empty() && !pit_telemetry_run_open(), "score outside a run records nothing (the menu is not a run)");
    pit_telemetry_run_begin(&start);
    Check(g_started.size() == 1 && pit_telemetry_run_open(), "a native run start opens one run");
    const std::string run = g_started[0].run;
    pit_telemetry_score(50, PIT_SCORE_ROOM_CLEAR, 0);
    pit_telemetry_score(250, PIT_SCORE_AGONY_NEW, 50);
    pit_telemetry_score(0, PIT_SCORE_ROOM_CLEAR, 300);
    pit_telemetry_score(-500, PIT_SCORE_COOP_KO, 300);
    pit_telemetry_challenge_start(5);
    pit_telemetry_challenge_result(1);
    pit_telemetry_challenge_result(2);
    pit_telemetry_challenge_start(99);
    pit_telemetry_challenge_result(2);
    g_clock += 600000;
    PitTelemetrySnapshot end = Snapshot(0, 300);
    end.agony_level[1] = 2;
    pit_telemetry_run_end(PIT_OUTCOME_DEFEAT, &end);
    Check(g_finished.size() == 1, "one result per run");
    const PitTelemetryRun& r = g_finished[0];
    Check(r.run == run && std::string(r.id) != r.run, "the result shares the run id and has its own event id");
    Check(r.mode == PIT_MODE_SOLO && r.humans == 1, "solo");
    Check(r.outcome == PIT_OUTCOME_DEFEAT && r.score == 300 && r.best_score == 300, "the native score at the end");
    Check(r.rooms_cleared == 1, "only scored combat rooms count as cleared");
    Check(r.agony_changes == 1 && r.agonies[1] == 2, "Agony changes and the final configuration");
    Check(r.challenge_count == 1 && r.challenges[0].type == 5 && r.challenges[0].result == 1, "one challenge result per start");
    Check(r.elapsed_ms == 600000 && r.combat_ms == 400000 && r.timing_known, "wall-clock and native combat time");
    Check(r.ineligible == 0, "a clean run is eligible");
    pit_telemetry_run_end(PIT_OUTCOME_CLEAR, &end);
    Check(g_finished.size() == 1, "an outcome after the end changes nothing");

    // A cheat on at any point, even turned off before the end, keeps the run out; so does unknown integrity.
    ResetTelemetry();
    pit_telemetry_run_begin(&start);
    g_cheats = 1;
    pit_telemetry_frame();
    g_cheats = 0;
    pit_telemetry_run_end(PIT_OUTCOME_CLEAR, &end);
    Check(g_finished.back().ineligible & PIT_INELIGIBLE_CHEAT_ACTIVE, "a cheat turned off before the clear keeps it ineligible");
    Check(g_finished.back().rooms_cleared == PIT_ROOMS, "a clear has cleared every combat room");
    pit_telemetry_run_begin(&start);
    pit_telemetry_cheat_used();
    pit_telemetry_run_end(PIT_OUTCOME_DEFEAT, &end);
    Check(g_finished.back().ineligible & PIT_INELIGIBLE_CHEAT_USED, "an item cheat used during the run");
    g_integrity = -1;
    pit_telemetry_run_begin(&start);
    pit_telemetry_run_end(PIT_OUTCOME_DEFEAT, &end);
    Check(g_finished.back().ineligible == PIT_INELIGIBLE_INTEGRITY_UNKNOWN, "unknown integrity is never clean");
    g_integrity = 0;
    pit_telemetry_run_begin(&start);
    g_integrity = 1;
    pit_telemetry_run_end(PIT_OUTCOME_DEFEAT, &end);
    Check(g_finished.back().ineligible & PIT_INELIGIBLE_SAVE_CHEATS, "a mark made during the run counts at the end");

    // Cash-out, quit, unknown, timing.
    ResetTelemetry();
    pit_telemetry_run_begin(&start);
    pit_telemetry_cash_out();
    pit_telemetry_run_end(PIT_OUTCOME_DEFEAT, &end);
    Check(g_finished.back().outcome == PIT_OUTCOME_CASH_OUT, "Willful Retreat is its own outcome");
    pit_telemetry_run_begin(&start);
    g_skips = 3;
    pit_telemetry_run_end(PIT_OUTCOME_CLEAR, &end);
    Check(g_finished.back().time_flags & PIT_TIME_SKIP_DIALOGUE, "Skip Dialogue during the run keeps its time off");
    Check(g_finished.back().ineligible == 0, "but the clear itself is eligible");
    pit_telemetry_run_begin(&start);
    pit_telemetry_run_begin(&start);
    Check(g_finished.back().outcome == PIT_OUTCOME_UNKNOWN, "a new start closes an open run as unknown");

    // Co-op and the online guest.
    ResetTelemetry();
    PitTelemetrySnapshot coop = Snapshot(1, 0);
    pit_telemetry_run_begin(&coop);
    pit_telemetry_run_end(PIT_OUTCOME_DEFEAT, &end);
    Check(g_finished.back().mode == PIT_MODE_LOCAL_COOP && g_finished.back().humans == 2 && g_bound.empty(),
          "two native players without an online guest are local co-op and never bound");
    g_online = 1;
    pit_telemetry_run_begin(&coop);
    pit_telemetry_run_end(PIT_OUTCOME_CLEAR, &end);
    Check(g_finished.back().mode == PIT_MODE_ONLINE_COOP && g_finished.back().host, "the online guest's controller makes online co-op");
    Check(g_bound.size() == 1 && g_bound[0] == g_finished.back().run, "the host binds that run");
    Check(g_closed.size() == 1 && g_closed[0] == std::string(g_finished.back().run) + ":clear", "and closes it with its outcome");
    g_watching = 1;
    const size_t before = g_finished.size();
    pit_telemetry_run_begin(&coop);
    pit_telemetry_run_end(PIT_OUTCOME_CLEAR, &end);
    Check(g_finished.size() == before, "a guest watching the host's game records nothing");

    Check(pit_telemetry_ineligible(0, 0, 1, 0) == PIT_INELIGIBLE_TIMING_UNKNOWN, "a clear without a time is unranked");
    Check(std::string(pit_telemetry_reason_name(PIT_INELIGIBLE_CHEAT_USED)) == "cheat_used", "reason names match the lobby");
}

// ---- delivery ----

PitTelemetryRun SampleRun(const char* run, PitTelemetryOutcome outcome) {
    PitTelemetryRun r{};
    std::snprintf(r.id, sizeof(r.id), "%s", sos::pit_telemetry::NewEventId().c_str());
    std::snprintf(r.run, sizeof(r.run), "%s", run);
    r.build = "CUSA57767-1.01";
    r.mode = PIT_MODE_SOLO;
    r.humans = 1;
    r.outcome = outcome;
    r.score = r.best_score = 1200;
    r.high_score_before = -1;
    r.rooms_cleared = outcome == PIT_OUTCOME_CLEAR ? PIT_ROOMS : 6;
    r.combat_ms = -1;
    r.elapsed_ms = 1000;
    r.timing_known = 1;
    r.agonies_known = 1;
    r.agonies[0] = 1;
    return r;
}

void TestSender() {
    namespace t = sos::pit_telemetry;
    const fs::path user = Fresh("sender");
    const fs::path file = user / t::kQueueFile;
    const std::string run = "11111111111111111111111111111111";
    const Json json = t::RunJson(SampleRun(run.c_str(), PIT_OUTCOME_CLEAR), "0.1.3");
    Check(json["kind"].as_string() == "run" && json["depth"].as_int() == PIT_ROOMS && json["timing"].as_int() == 1, "run json");
    Check(json["agonies"].items().size() == 1 && json["agonies"].items()[0]["id"].as_string() == "health", "Agony ids are native");
    Check(json["enemies"].is_null() && json["rooms_entered"].is_null(), "what the game cannot tell stays null, never 0");
    Check(json["integrity"].as_int() == 0 && json["eligible"].as_bool(), "integrity and eligibility");

    uint64_t now = 1'000'000'000;
    std::vector<std::vector<Json>> sent;
    t::Delivery answer;
    answer.kind = t::Delivery::Kind::kFailed;
    answer.error = "offline";
    auto transport = [&](const std::vector<Json>& events) {
        sent.push_back(events);
        t::Delivery out = answer;
        if (out.kind == t::Delivery::Kind::kAnswered)
            for (const Json& e : events) out.results.push_back({e["id"].as_string(), "accepted", ""});
        return out;
    };
    {
        t::Queue queue(file, "ABCD-2345");
        t::Sender sender(std::move(queue), transport, "0.1.3", [&] { return now; }, t::Consent{true});
        PitTelemetryRun open = SampleRun(run.c_str(), PIT_OUTCOME_UNKNOWN);
        sender.Started(open);
        sender.Step();
        Check(sent.empty(), "an open run is kept, never sent");
        sender.Finished(SampleRun(run.c_str(), PIT_OUTCOME_CLEAR));
        sender.Step();
        Check(sent.size() == 1 && sent[0].size() == 1 && sent[0][0]["outcome"].as_string() == "clear",
              "the result replaces its open record and is sent once");
        Check(sender.pending() == 1 && sender.next_try_ms() == now + t::kRetryFirstMs, "a failure keeps it and backs off");
        sender.Step();
        Check(sent.size() == 1, "no retry before the backoff");
        now += t::kRetryFirstMs;
        answer.kind = t::Delivery::Kind::kAnswered;
        sender.Step();
        Check(sent.size() == 2 && sender.pending() == 0, "accepted results are forgotten");
    }
    // A crash with a run open: the next start turns it into an interrupted result.
    {
        t::Queue queue(file, "ABCD-2345");
        t::Sender sender(std::move(queue), transport, "0.1.3", [&] { return now; }, t::Consent{true});
        sender.Started(SampleRun("22222222222222222222222222222222", PIT_OUTCOME_UNKNOWN));
        sender.Step();
    }
    {
        t::Queue queue(file, "ABCD-2345");
        Check(queue.Load(now, t::Consent{true}) == 0 && queue.Pending() == 1, "the open run comes back");
        Check(queue.entries()[0].event["outcome"].as_string() == "interrupted" && queue.entries()[0].event["timing"].is_null(),
              "as interrupted, without a time");
    }
    {
        t::Queue queue(file, "WXYZ-9999");
        Check(queue.Load(now, t::Consent{true}) > 0 && queue.Pending() == 0, "another account's queue is discarded");
    }
    {
        t::Queue queue(file, "ABCD-2345");
        answer.kind = t::Delivery::Kind::kFailed;
        t::Sender sender(std::move(queue), transport, "0.1.3", [&] { return now; }, t::Consent{true});
        sender.Finished(SampleRun("33333333333333333333333333333333", PIT_OUTCOME_DEFEAT));
        sender.Step();
    }
    {
        t::Queue queue(file, "ABCD-2345");
        Check(queue.Load(now, t::Consent{false}) == 1 && queue.Pending() == 0, "a consent withdrawn before delivery drops what waits");
    }
    {
        t::Queue queue(file, "ABCD-2345");
        for (int i = 0; i < int(t::kQueueMax) + 5; ++i) queue.Finish(Json(t::RunJson(SampleRun(t::NewEventId().c_str(), PIT_OUTCOME_DEFEAT), "0.1.3")), now);
        Check(queue.Pending() == t::kQueueMax, "the queue is bounded");
        Check(queue.Batch(now).size() == t::kBatchMax, "batches are bounded");
        Check(queue.Batch(now + t::kMaxAgeMs + 1).empty(), "expired results are dropped, never sent");
    }
    {
        t::Queue queue(file, "ABCD-2345");
        t::Sender sender(std::move(queue), transport, "0.1.3", [&] { return now; }, t::Consent{false});
        const size_t before = sent.size();
        sender.Finished(SampleRun("44444444444444444444444444444444", PIT_OUTCOME_CLEAR));
        sender.Publish(t::TrophyJson(t::NewEventId(), "NPWR58134_00", 3, 4, 0, 0, "0.1.3"));
        sender.Step();
        Check(sent.size() == before && sender.pending() == 0, "without consent nothing is queued or sent");
    }
    // A game closed while a delivery is still in flight keeps the real result, never an interrupted one.
    {
        const fs::path closing = Fresh("sender_exit") / t::kQueueFile;
        t::Sender sender(t::Queue(closing, "ABCD-2345"), transport, "0.1.3", [&] { return now; }, t::Consent{true});
        const size_t before = sent.size();
        const std::string last = "55555555555555555555555555555555";
        sender.Started(SampleRun(last.c_str(), PIT_OUTCOME_UNKNOWN));
        sender.Step();
        sender.Finished(SampleRun(last.c_str(), PIT_OUTCOME_CLEAR));
        sender.Persist();
        sender.Persist();
        t::Queue queue(closing, "ABCD-2345");
        Check(queue.Load(now, t::Consent{true}) == 0 && queue.Pending() == 1 && queue.entries().size() == 1 &&
                  queue.entries()[0].event["outcome"].as_string() == "clear",
              "the result is on disk once");
        Check(sent.size() == before, "writing it out sends nothing");
    }
    const Json trophy = t::TrophyJson(t::NewEventId(), "NPWR58134_00", 3, 4, 0, PIT_ATTEMPT_CHEAT_USED, "0.1.3");
    Check(!trophy["eligible"].as_bool() && trophy["grade"].as_string() == "bronze", "a trophy earned after cheats does not rank");
}

void TestHistory() {
    const fs::path user = Fresh("history");
    for (int i = 0; i < int(sos::pit_history::kMax) + 3; ++i) {
        char id[33];
        std::snprintf(id, sizeof(id), "%032x", i + 1);
        sos::pit_history::Append(user, sos::pit_telemetry::RunJson(SampleRun(id, PIT_OUTCOME_DEFEAT), "0.1.3"));
    }
    std::vector<Json> runs = sos::pit_history::Read(user);
    Check(runs.size() == sos::pit_history::kMax, "the local history is bounded");
    Check(sos::pit_history::Append(user, runs.back()) && sos::pit_history::Read(user).size() == sos::pit_history::kMax,
          "the same run is never added twice");
    Json open = sos::pit_telemetry::RunJson(SampleRun("feedfeedfeedfeedfeedfeedfeedfeed", PIT_OUTCOME_UNKNOWN), "0.1.3");
    Check(sos::pit_history::SaveOpen(user, open), "the open run is written");
    const auto lost = sos::pit_history::RecoverOpen(user);
    Check(lost && (*lost)["outcome"].as_string() == "interrupted", "the next start recovers it as interrupted");
    Check(!sos::pit_history::RecoverOpen(user), "once");
    const auto local = sos::leaderboards::ReadLocalRecords(user);
    Check(local.runs.front().run == "feedfeedfeedfeedfeedfeedfeedfeed" && !local.runs.front().eligible,
          "the newest run is first and an interrupted run never ranks");
}

// ---- launcher model ----

void TestModel() {
    using namespace sos::leaderboards;
    Filters f;
    f.agony = 3;
    f.mode = 0;
    f.config = "magic:2";
    const Filters fastest = Normalize(Board::kFastestClear, f);
    Check(fastest.mode == 1 && fastest.agony == 0 && fastest.config == "magic:2", "Fastest Clear compares one mode and one configuration");
    Check(Normalize(Board::kHighestScore, f).config.empty(), "other boards drop the configuration");
    Check(Normalize(Board::kSoloRuns, f).mode == 0, "a fixed-mode board has no mode filter");
    const Json body = RankingsBody(Board::kFastestClear, fastest, 2, "NPWR58134_00", "");
    Check(body["board"].as_string() == "fastest_clear" && body["mode"].as_string() == "solo" && body["config"].as_string() == "magic:2" &&
              body["page"].as_int() == 2 && !body.has("np"),
          "the rankings body carries only what the board uses");
    Check(RankingsKey(Board::kRunsPlayed, {}, 0) != RankingsKey(Board::kRunsPlayed, {}, 1), "pages have their own key");
    Check(ConfigLabel("health:1,magic:2") == "Fear 1, Misery 2" && ConfigLabel("") == "No Agonies", "Agony labels are the game's names");
    Json agonies = Json::Array();
    for (const char* id : {"magic", "health"}) {
        Json a = Json::Object();
        a.set("id", id);
        a.set("level", 1);
        agonies.push(a);
    }
    Json none = Json::Array(), bought = Json::Array(), unbought = Json::Array();
    for (int i = 0; i < 14; ++i) {
        bought.push(i == 5 ? 2 : 0);
        unbought.push(i == 10 ? 3 : 0);  // Ashes of Agony does not change how fast a run clears
    }
    Check(ConfigOf(agonies, Json(), Json()) == "health:1,magic:1", "without the upgrade levels a run has no tier");
    Check(ConfigOf(agonies, unbought, unbought) == "base;health:1,magic:1", "the configuration is in the game's order, as the lobby keys it");
    Check(ConfigOf(agonies, bought, unbought) == "upgraded;health:1,magic:1", "a clear-speed upgrade makes the run Upgraded");
    Check(ConfigOf(Json::Array(), unbought, unbought) == "base;", "no Agonies keeps the tier");
    Check(ConfigLabel("upgraded;health:1") == "Upgraded \xC2\xB7 Fear 1" && ConfigLabel("base;") == "Base Upgrades \xC2\xB7 No Agonies",
          "the tier is part of the label");
    Check(ChallengeLabel("goalie") == std::string("Defender") && std::string(ChallengeLabel("rock_and_hard")).empty(),
          "only the challenges the game can place are listed");
    const auto page = ParseRankPage(*Json::parse(
        R"({"total":3,"page":0,"pages":1,"me":{"rank":2,"page":0},"rows":[{"rank":1,"name":"A","value":9000,"mode":"solo"},)"
        R"({"rank":2,"name":"B","me":true,"partner":"C","score":300,"runs":2}]})"));
    Check(page && page->rows.size() == 2 && page->my_rank == 2 && page->rows[1].value == 300 && page->rows[1].partner == "C",
          "rank pages parse, a duo's score is its value");
    const Summary summary = ParseSummary(*Json::parse(R"({"online_players":4,"pit_runs":10})"));
    Check(summary.online_players == 4 && !summary.ranked_players, "a value the lobby left out stays unknown");
    Collection c;
    c.np = "NPWR58134_00";
    c.total = 36;
    c.times = {{0, 100}, {5, 200}, {35, 300}};
    c.grades = {{0, 1}, {5, 4}};
    const Json collection = CollectionBody(c);
    Check(collection["mask"].as_string() == "00000000000000000000000800000021", "the 128-bit mask of the shared ids");
    Check(MedalOf(1) == Medal::kGold && MedalOf(4) == Medal::kNone, "medals");
    Check(FormatTime(61234) == "1:01.23" && FormatDuration(3'900'000) == "1 h 05 m", "times");
    AnswerCache cache;
    Check(cache.Due("k", 0), "an unknown key is due");
    cache.Begin("k", 0);
    Check(cache.Busy() && !cache.Due("k", 0), "one request in flight");
    cache.Fail("k", "limit", 1, 5000);
    Check(!cache.Busy() && !cache.Due("k", 2) && cache.Due("k", 6.1), "a limit waits the lobby's time");
    Check(DescribeIntegrity(std::nullopt, false).tone == IntegrityTone::kUnknown && DescribeIntegrity(1, false).tone == IntegrityTone::kIneligible,
          "integrity tones");
}

void TestStatMarks() {
    using namespace sos::leaderboards;
    const std::array<MarkPoint, 10> star = StarMark();
    bool inside = true, symmetric = true, alternates = true;
    float top = 1.0f;
    for (size_t i = 0; i < star.size(); ++i) {
        inside = inside && star[i].x >= 0.0f && star[i].x <= 1.0f && star[i].y >= 0.0f && star[i].y <= 1.0f;
        const MarkPoint& mirror = star[(10 - i) % 10];
        symmetric = symmetric && std::fabs(star[i].x + mirror.x - 1.0f) < 1e-4f && std::fabs(star[i].y - mirror.y) < 1e-4f;
        const float radius = std::hypot(star[i].x - 0.5f, star[i].y - 0.54f);
        alternates = alternates && (i % 2 == 0 ? radius > 0.49f : radius < 0.21f);
        top = std::min(top, star[i].y);
    }
    Check(inside && symmetric && alternates && std::fabs(star[0].x - 0.5f) < 1e-4f && top == star[0].y,
          "the star: ten points in the unit square, symmetric, a tip straight up, tips and notches alternating");

    const auto inside_box = [](const MarkShape& shape) {
        const float* v = shape.v;
        float lo_x = 1, hi_x = 0, lo_y = 1, hi_y = 0;
        const auto take = [&](float x0, float y0, float x1, float y1) {
            lo_x = std::min(lo_x, x0), hi_x = std::max(hi_x, x1), lo_y = std::min(lo_y, y0), hi_y = std::max(hi_y, y1);
        };
        switch (shape.kind) {
        case MarkShape::Kind::kDisc: take(v[0] - v[2], v[1] - v[2], v[0] + v[2], v[1] + v[2]); break;
        case MarkShape::Kind::kRing: take(v[0] - v[2] - v[3] / 2, v[1] - v[2] - v[3] / 2, v[0] + v[2] + v[3] / 2, v[1] + v[2] + v[3] / 2); break;
        case MarkShape::Kind::kRect: take(v[0], v[1], v[0] + v[2], v[1] + v[3]); break;
        case MarkShape::Kind::kLine:
            take(std::min(v[0], v[2]) - v[4] / 2, std::min(v[1], v[3]) - v[4] / 2, std::max(v[0], v[2]) + v[4] / 2, std::max(v[1], v[3]) + v[4] / 2);
            break;
        case MarkShape::Kind::kTriangle:
            take(std::min({v[0], v[2], v[4]}), std::min({v[1], v[3], v[5]}), std::max({v[0], v[2], v[4]}), std::max({v[1], v[3], v[5]}));
            break;
        }
        return lo_x >= 0.0f && hi_x <= 1.0f && lo_y >= 0.0f && hi_y <= 1.0f;
    };
    int solid = 0, cuts = 0;
    bool in_box = true;
    for (const MarkShape& shape : SkullMark()) {
        in_box = in_box && inside_box(shape);
        (shape.cut ? cuts : solid)++;
    }
    const std::span<const MarkShape> skull = SkullMark();
    Check(in_box && solid == 2 && cuts == 6, "the skull: a cranium and a jaw with two eyes, a nose and three tooth gaps, all inside the unit square");
    Check(std::fabs(skull[2].v[0] + skull[3].v[0] - 1.0f) < 1e-4f && skull[2].v[1] == skull[3].v[1] && skull[2].v[2] == skull[3].v[2],
          "the skull's eyes mirror each other");

    const MetricIcon icons[] = {MetricIcon::kRuns, MetricIcon::kClears, MetricIcon::kDefeats, MetricIcon::kWinRate,
                                MetricIcon::kParticipants, MetricIcon::kSolo, MetricIcon::kLocalCoop, MetricIcon::kOnlineCoop,
                                MetricIcon::kDuos, MetricIcon::kRooms, MetricIcon::kTime, MetricIcon::kDeaths};
    bool drawn = true, contained = true;
    for (const MetricIcon icon : icons) {
        const std::span<const MarkShape> shapes = MetricShapes(icon);
        const bool file = MetricIconFile(icon) != nullptr;
        drawn = drawn && (icon == MetricIcon::kClears || file ? shapes.empty() : !shapes.empty()) && !(file && !shapes.empty());
        for (const MarkShape& shape : shapes) contained = contained && inside_box(shape);
    }
    Check(drawn && contained, "every metric icon is the star, a shipped SVG or shapes inside the unit square");
    Check(std::string(MetricIconFile(MetricIcon::kOnlineCoop)) == "online.svg" && std::string(MetricIconFile(MetricIcon::kLocalCoop)) == "gameplay.svg",
          "the globe and the gamepad are the launcher's own SVGs");
    Check(MetricShapes(MetricIcon::kDeaths).data() == SkullMark().data() && MetricShapes(MetricIcon::kDefeats).data() == SkullMark().data(),
          "Defeats and Deaths share the skull");
    Check(MetricShapes(MetricIcon::kNone).empty(), "no icon draws nothing");
}

void TestCardLayout() {
    using namespace sos::leaderboards;
    for (const float scale : {1.0f, 1.5f, 2.25f}) {
        const float pad = std::round(8.0f * scale), number = std::round(19.0f * scale);
        const CardMetrics with = CardLayout(pad, number, scale, true), without = CardLayout(pad, number, scale, false);
        Check(with.icon_x == pad && with.value_x > with.icon_x + with.mark, "the icon comes first, the value after it");
        Check(with.value_x - (with.icon_x + with.mark) == std::round(6.0f * scale), "the gap between icon and value scales with DPI");
        Check(std::fabs((with.icon_y + with.mark * 0.5f) - (pad + number * 0.5f)) <= 0.5f, "the icon is centred on the number");
        Check(with.mark == std::round(number * 0.72f) && with.mark < number, "the icon keeps its size relative to the number");
        Check(without.value_x == pad && without.mark == 0.0f, "a card without an icon keeps the value at the corner");
    }
}

void TestDeathColumns() {
    using namespace sos::leaderboards;
    const auto columns = ColumnsFor(Board::kRunsPlayed);
    Check(columns == std::vector<Column>{Column::kRank, Column::kPlayer, Column::kValue, Column::kClears, Column::kDeaths},
          "Pit Runs Played: Rank, Player, Runs, Clears, Deaths");
    Check(std::string(ColumnLabel(Column::kValue, Board::kRunsPlayed)) == "Runs", "the ranked figure of Runs Played is Runs");
    for (const Board board : kPlayerBoards) {
        const auto list = ColumnsFor(board);
        int runs = 0, clears = 0, deaths = 0;
        for (const Column c : list) {
            const std::string label = ColumnLabel(c, board);
            runs += label == "Runs";
            clears += label == "Clears";
            deaths += label == "Deaths";
        }
        Check(runs <= 1 && clears <= 1 && deaths <= 1, "no figure appears twice in one table");
        Check(std::count(list.begin(), list.end(), Column::kValue) == 1, "each board shows its ranked figure");
    }
    Check(ColumnAccent(Column::kClears, Board::kRunsPlayed) == StatAccent::kClear &&
              ColumnAccent(Column::kDeaths, Board::kRunsPlayed) == StatAccent::kDefeat &&
              ColumnAccent(Column::kRuns, Board::kMostDeaths) == StatAccent::kNone &&
              ColumnAccent(Column::kValue, Board::kRunsPlayed) == StatAccent::kNone &&
              ColumnAccent(Column::kValue, Board::kMostDefeats) == StatAccent::kDefeat &&
              ColumnAccent(Column::kValue, Board::kRunsCleared) == StatAccent::kClear,
          "Clears gold, Defeats and Deaths red, Runs neutral");
    Check(std::find(std::begin(kPlayerBoards), std::end(kPlayerBoards), Board::kMostDefeats) != std::end(kPlayerBoards) &&
              std::find(std::begin(kPlayerBoards), std::end(kPlayerBoards), Board::kMostDeaths) != std::end(kPlayerBoards) &&
              std::string(BoardWire(Board::kMostDeaths)) == "most_deaths" && std::string(BoardWire(Board::kMostDefeats)) == "most_defeats",
          "Most Defeats and Most Deaths are separate Players boards");

    const auto page = ParseRankPage(*Json::parse(R"({"total":2,"page":0,"pages":1,"rows":[
        {"rank":1,"name":"A","value":4,"runs":4,"clears":1,"defeats":3,"deaths":0},
        {"rank":2,"name":"B","value":2,"runs":2,"clears":0,"defeats":2,"deaths":null}]})"));
    Check(page && page->rows[0].deaths == 0 && !page->rows[1].deaths, "known zero deaths and unknown deaths stay apart");
    const auto community = ParseCommunity(*Json::parse(R"({"pit":{"runs":5,"defeats":4,"deaths":5,"kratos_deaths":3,"deimos_deaths":2,
        "revives":1,"death_runs":3,"death_rooms":[{"rooms_cleared":0,"deaths":1},{"rooms_cleared":4,"deaths":4}]}})"));
    Check(community && community->deaths == 5 && community->defeats == 4 && community->kratos_deaths == 3 && community->revives == 1 &&
              community->death_rooms.size() == 2 && community->death_rooms[1] == std::pair<int, int64_t>{4, 4},
          "Community deaths, by character and by rooms cleared, apart from defeats");
    const auto old = ParseCommunity(*Json::parse(R"({"pit":{"runs":5,"defeats":4,"deaths":null,"death_runs":0}})"));
    Check(old && !old->deaths && !old->kratos_deaths, "a lobby without observed deaths shows none, never zero");
    const auto mine = ParseMyRecords(*Json::parse(R"({"pit":{"runs":2,"deaths":null}})"));
    Check(mine && !mine->deaths, "My Records: older runs only, no deaths");

    std::vector<Json> history;
    history.push_back(*Json::parse(R"({"run":"a","outcome":"defeat","mode":"solo","player_deaths":null})"));
    history.push_back(*Json::parse(R"({"run":"b","outcome":"clear","mode":"local_coop","player_deaths":{"kratos":1,"deimos":2,"revives":{"kratos":1,"deimos":1}}})"));
    history.push_back(*Json::parse(R"({"run":"c","outcome":"interrupted","mode":"solo","player_deaths":{"kratos":4,"deimos":0,"partial":true}})"));
    const LocalRecords local = ParseLocalRecords(history);
    Check(local.runs.size() == 3 && !local.runs[2].kratos_deaths && local.runs[1].kratos_deaths == 1 && local.runs[1].deimos_deaths == 2 &&
              local.runs[1].revives == 2 && local.runs[0].deaths_partial,
          "each local run keeps its own deaths, revives and partial flag");
    Check(local.kratos_deaths == 1 && local.deimos_deaths == 2, "the local totals leave out the partial observation of an interrupted run");

    std::vector<Json> mixed;
    mixed.push_back(*Json::parse(R"({"run":"a","outcome":"clear","eligible":true,"publish":true})"));
    mixed.push_back(*Json::parse(R"({"run":"b","outcome":"clear","eligible":true,"publish":false})"));
    mixed.push_back(*Json::parse(R"({"run":"c","outcome":"defeat","eligible":false,"ineligible":["cheat_used"]})"));
    mixed.push_back(*Json::parse(R"({"run":"d","outcome":"interrupted","eligible":true,"publish":true})"));
    const LocalRecords counts = ParseLocalRecords(mixed);
    Check(counts.played == 4 && counts.eligible == 2 && counts.ineligible() == 2 && counts.local_only == 1,
          "eligible, ineligible and local-only counts come from the local history; an interrupted run never ranks");
    const LocalRecords none = ParseLocalRecords({});
    Check(none.played == 0 && none.ineligible() == 0 && !none.queue && !none.kratos_deaths, "no history: zero runs, deaths unknown");
}

void TestUnifiedCardIcons() {
    using namespace sos::leaderboards;
    Check(!MetricShapes(MetricIcon::kTrophy).empty() && MetricIconFile(MetricIcon::kTrophy) == nullptr, "Personal Best draws a trophy from shapes");
    Check(std::string(MetricIconFile(MetricIcon::kGlobe)) == "online.svg", "Global Rank reuses the launcher globe");
    Check(MetricShapes(MetricIcon::kFriends).data() == MetricShapes(MetricIcon::kParticipants).data(), "Friends Rank reuses the people mark");
    Check(MetricShapes(MetricIcon::kRooms).data() != nullptr && !MetricShapes(MetricIcon::kRooms).empty(), "Deepest Run reuses the open door");
}

void TestDeliveryState() {
    using namespace sos::leaderboards;
    namespace t = sos::pit_telemetry;
    namespace h = sos::pit_history;
    const std::string account = "ABCD-2345";
    const auto record = [](const fs::path& user, const std::string& run, bool consent) {
        Json event = t::RunJson(SampleRun(run.c_str(), PIT_OUTCOME_CLEAR), "0.1.3");
        event.set("publish", consent);
        h::Append(user, event);
    };
    const std::string consented(32, 'a'), unconsented(32, 'b'), third(32, 'c');

    const fs::path user = Fresh("delivery");
    Check(h::ReadQueue(user) && h::ReadQueue(user)->runs.empty() && ReadLocalRecords(user).PendingDelivery(account) == 0,
          "no queue file: nothing waits, a known zero");
    record(user, consented, true);
    record(user, unconsented, false);
    uint64_t now = 1'000'000'000;
    t::Delivery answer;
    answer.kind = t::Delivery::Kind::kFailed;
    answer.error = "offline";
    std::string status = "accepted";
    auto transport = [&](const std::vector<Json>& events) {
        t::Delivery out = answer;
        if (out.kind == t::Delivery::Kind::kAnswered)
            for (const Json& e : events) out.results.push_back({e["id"].as_string(), status, status == "rejected" ? "not a clean run" : ""});
        return out;
    };
    const auto make_sender = [&](bool publish) {
        t::Queue queue(user / t::kQueueFile, account);
        queue.Load(now, t::Consent{publish});
        auto sender = std::make_unique<t::Sender>(std::move(queue), transport, "0.1.3", [&] { return now; }, t::Consent{publish});
        sender->SetObserver([&](const Json& event, const t::Delivery::Result& result) {
            h::MarkDelivery(user, event["run"].as_string(), result.status == "rejected" ? "rejected" : "accepted", result.reason);
        });
        return sender;
    };
    {
        auto sender = make_sender(true);
        sender->Finished(SampleRun(consented.c_str(), PIT_OUTCOME_CLEAR));
        sender->Step();
    }
    LocalRecords records = ReadLocalRecords(user);
    Check(records.PendingDelivery(account) == 1 && records.Queued(consented) && !records.Queued(unconsented),
          "an offline result waits in the queue; the unconsented run was never queued");
    Check(!records.PendingDelivery("WXYZ-9999") && !records.PendingDelivery(""), "another or unknown account's queue is a dash, not a count");
    const auto label = [&](const std::string& run) {
        for (const LocalRun& r : records.runs)
            if (r.run == run) return std::string(DeliveryLabel(r, records));
        return std::string();
    };
    Check(label(consented) == "Eligible, pending delivery" && label(unconsented) == "Eligible, local only" && records.local_only == 1,
          "pending delivery and local only are told apart");

    {
        auto sender = make_sender(true);
        Check(sender->pending() == 1, "the queue survives a restart");
        now += t::kRetryFirstMs;
        answer.kind = t::Delivery::Kind::kAnswered;
        sender->Step();
        Check(sender->pending() == 0, "delivered once the lobby answers");
    }
    records = ReadLocalRecords(user);
    Check(records.PendingDelivery(account) == 0 && records.accepted == 1 && label(consented) == "Eligible, accepted",
          "accepted results leave the queue and are recorded");

    record(user, third, true);
    status = "rejected";
    {
        auto sender = make_sender(true);
        sender->Finished(SampleRun(third.c_str(), PIT_OUTCOME_CLEAR));
        sender->Step();
    }
    records = ReadLocalRecords(user);
    Check(records.rejected == 1 && records.PendingDelivery(account) == 0 && label(third) == "Rejected by the lobby",
          "a rejected result is recorded, not pending");
    bool reason = false;
    for (const LocalRun& r : records.runs) reason = reason || (r.run == third && r.delivery_reason == "not a clean run");
    Check(reason, "the lobby's reason is kept for the run");

    {
        t::Queue queue(user / t::kQueueFile, account);
        Json event = t::RunJson(SampleRun(unconsented.c_str(), PIT_OUTCOME_CLEAR), "0.1.3");
        event.set("publish", false);
        queue.Finish(event, now);
        queue.Save();
    }
    {
        t::Queue queue(user / t::kQueueFile, account);
        Check(queue.Load(now, t::Consent{true}) == 1 && queue.Pending() == 0, "an unconsented result is dropped at load, never sent");
    }

    const fs::path broken = Fresh("delivery_broken");
    {
        std::ofstream out(broken / t::kQueueFile, std::ios::binary);
        out << "not a queue\n";
    }
    Check(!h::ReadQueue(broken) && !ReadLocalRecords(broken).PendingDelivery(account), "an unreadable queue shows a dash, not an estimate");
}

void TestDeathStates() {
    using namespace sos::leaderboards;
    std::vector<Json> history;
    history.push_back(*Json::parse(R"({"run":"a","outcome":"clear","mode":"solo","player_deaths":{"kratos":0,"deimos":0}})"));
    const LocalRecords zero = ParseLocalRecords(history);
    Check(zero.kratos_deaths == 0 && zero.deimos_deaths == 0 && zero.deaths_runs == 1, "a watched run without deaths is a verified zero");
    history.clear();
    history.push_back(*Json::parse(R"({"run":"a","outcome":"clear","mode":"solo"})"));
    history.push_back(*Json::parse(R"({"run":"b","outcome":"defeat","mode":"solo","player_deaths":null})"));
    const LocalRecords unknown = ParseLocalRecords(history);
    Check(!unknown.kratos_deaths && unknown.deaths_runs == 0 && unknown.deaths_partial_runs == 0, "historical runs leave deaths unknown, never zero");
    history.push_back(*Json::parse(R"({"run":"c","outcome":"clear","mode":"solo","player_deaths":{"kratos":0,"deimos":0}})"));
    history.push_back(*Json::parse(R"({"run":"d","outcome":"defeat","mode":"solo","player_deaths":{"kratos":2,"deimos":0}})"));
    const LocalRecords mixed = ParseLocalRecords(history);
    Check(mixed.kratos_deaths == 2 && mixed.deaths_runs == 2 && mixed.played == 4, "mixed history: only the watched runs count, out of all runs");
    history.clear();
    history.push_back(*Json::parse(R"({"run":"e","outcome":"interrupted","mode":"solo","player_deaths":{"kratos":3,"deimos":0,"partial":true}})"));
    const LocalRecords partial = ParseLocalRecords(history);
    Check(!partial.kratos_deaths && partial.deaths_partial_runs == 1 && partial.deaths_runs == 0, "an interrupted run is identified as incomplete, not totalled");
}

void TestProtocol() {
    sos::online::HelloFields hello;
    hello.leaderboard_publish = true;
    hello.leaderboard_participation = false;
    const std::string text = sos::online::EncodeHello(1, hello);
    Check(text.find("\"leaderboard_publish\":true") != std::string::npos && text.find("\"leaderboard_participation\":false") != std::string::npos,
          "the hello carries this player's own consent");
    sos::online::HelloFields old;
    Check(sos::online::EncodeHello(1, old).find("leaderboard") == std::string::npos, "without consent the hello is unchanged");
    Check(sos::online::EncodePitBind(3, "abc", "ff") == R"({"op":"pit.bind","seq":3,"room":"abc","run":"ff"})", "pit.bind");
    const auto reply = sos::online::DecodeServerMessage(R"({"re":1,"code":"ok","capabilities":{"leaderboards":1,"pit_telemetry":1}})");
    Check(reply && reply->capabilities && reply->capabilities->leaderboards == 1 && reply->capabilities->pit_telemetry,
          "capabilities are read");
    const auto older = sos::online::DecodeServerMessage(R"({"re":1,"code":"ok","capabilities":{"protocol_version":1}})");
    Check(older && older->capabilities && older->capabilities->leaderboards == 0, "an older lobby has no Leaderboards");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: leaderboard_tests <scratch dir>\n");
        return 2;
    }
    g_root = fs::weakly_canonical(fs::path(argv[1]));
    if (g_root.empty() || !fs::is_directory(g_root) || g_root == g_root.root_path()) {
        std::printf("refusing scratch dir %s\n", argv[1]);
        return 2;
    }
    TestIntegrityStore();
    TestSaveLineage();
    TestLineageLedger();
    TestTelemetry();
    TestSender();
    TestHistory();
    TestModel();
    TestStatMarks();
    TestCardLayout();
    TestDeathColumns();
    TestUnifiedCardIcons();
    TestDeliveryState();
    TestDeathStates();
    TestDeathTelemetry();
    TestProtocol();
    std::printf("leaderboard tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
