#include "pit_telemetry.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static PitTelemetrySink sink;
static PitTelemetryProbes probes;
static const char *build_key = "";
static atomic_int run_live;
static atomic_int cheat_used;
static atomic_int cheat_seen;
static atomic_int death_tracking;
static atomic_ullong frames;

/* Game thread only. */
static struct {
    PitTelemetryRun run;
    int open, cash_out, pending_challenge;
    uint64_t started_ms;
    unsigned skips_at_start;
    uintptr_t death_source[PIT_PLAYERS];
    unsigned long long death_frame[PIT_PLAYERS], revive_frame[PIT_PLAYERS];
} now = {.pending_challenge = -1};

void pit_telemetry_set_sink(const PitTelemetrySink *next) {
    if (next) sink = *next;
    else memset(&sink, 0, sizeof(sink));
}

int pit_telemetry_enabled(void) { return sink.finished && sink.new_id; }

void pit_telemetry_set_probes(const PitTelemetryProbes *next) {
    if (next) probes = *next;
    else memset(&probes, 0, sizeof(probes));
}

void pit_telemetry_set_build(const char *build) { build_key = build ? build : ""; }

void pit_telemetry_reset(void) {
    memset(&now, 0, sizeof(now));
    now.pending_challenge = -1;
    atomic_store(&run_live, 0);
    atomic_store(&cheat_used, 0);
    atomic_store(&cheat_seen, 0);
    atomic_store(&death_tracking, 0);
}

void pit_telemetry_set_death_tracking(int on) { atomic_store(&death_tracking, on != 0); }

static const char *const kReasons[] = {"save_cheats", "save_editor", "integrity_unknown", "cheat_active", "cheat_used",
                                       "timing_unknown"};
static const char *const kOutcomes[] = {"clear", "defeat", "quit", "interrupted", "unknown", "cash_out"};

const char *pit_telemetry_reason_name(unsigned bit) {
    for (unsigned i = 0; i < sizeof(kReasons) / sizeof(kReasons[0]); ++i)
        if (bit == 1u << i) return kReasons[i];
    return NULL;
}

const char *pit_telemetry_outcome_name(PitTelemetryOutcome outcome) {
    return (unsigned)outcome < sizeof(kOutcomes) / sizeof(kOutcomes[0]) ? kOutcomes[outcome] : "unknown";
}

unsigned pit_telemetry_ineligible(int save_integrity, unsigned attempt_flags, int cleared, int timing_known) {
    unsigned reasons = 0;
    if (save_integrity < 0 || save_integrity > 3) reasons |= PIT_INELIGIBLE_INTEGRITY_UNKNOWN;
    else {
        if (save_integrity & 1) reasons |= PIT_INELIGIBLE_SAVE_CHEATS;
        if (save_integrity & 2) reasons |= PIT_INELIGIBLE_SAVE_EDITOR;
    }
    if (attempt_flags & PIT_ATTEMPT_CHEAT_ACTIVE) reasons |= PIT_INELIGIBLE_CHEAT_ACTIVE;
    if (attempt_flags & PIT_ATTEMPT_CHEAT_USED) reasons |= PIT_INELIGIBLE_CHEAT_USED;
    if (cleared && !timing_known) reasons |= PIT_INELIGIBLE_TIMING_UNKNOWN;
    return reasons;
}

static void reasons_text(unsigned reasons, char *out, size_t size) {
    size_t used = 0;
    out[0] = 0;
    for (unsigned i = 0; i < sizeof(kReasons) / sizeof(kReasons[0]) && used < size; ++i)
        if (reasons & (1u << i)) used += (size_t)snprintf(out + used, size - used, "%s%s", used ? "," : "", kReasons[i]);
}

static int cheats_active(void) { return probes.cheats_active && probes.cheats_active(); }

/* The integrity of the progression the run uses, the worse of two readings: a cheat that marks it during the run counts. */
static int merged_integrity(int a, int b) {
    if (a > 0 || b > 0) return (a > 0 ? a : 0) | (b > 0 ? b : 0);
    return a < 0 || b < 0 ? -1 : 0;
}

static int read_integrity(int *preexisting) {
    *preexisting = 0;
    return probes.pit_integrity ? probes.pit_integrity(preexisting) : -1;
}

static const char *mode_text(PitTelemetryMode mode) {
    static const char *const names[] = {"unknown", "solo", "local co-op", "online co-op"};
    return names[mode];
}

static void close_run(PitTelemetryOutcome outcome, const PitTelemetrySnapshot *end);

void pit_telemetry_run_begin(const PitTelemetrySnapshot *start) {
    if (!pit_telemetry_enabled() || !start) return;
    if (probes.watching && probes.watching()) return;
    if (now.open) close_run(PIT_OUTCOME_UNKNOWN, NULL);
    PitTelemetryRun *r = &now.run;
    memset(r, 0, sizeof(*r));
    sink.new_id(r->run);
    sink.new_id(r->id);
    r->build = build_key;
    r->score = r->best_score = -1;
    r->high_score_before = start->high_score;
    r->rooms_cleared = 0;
    r->combat_ms = -1;
    r->outcome = PIT_OUTCOME_UNKNOWN;
    if (start->coop < 0) {
        r->mode = PIT_MODE_UNKNOWN;
        r->humans = 0;
    } else if (!start->coop) {
        r->mode = PIT_MODE_SOLO;
        r->humans = 1;
    } else {
        const int online = probes.online_guest && probes.online_guest();
        r->mode = online ? PIT_MODE_ONLINE_COOP : PIT_MODE_LOCAL_COOP;
        r->humans = 2;
        r->host = online;
    }
    r->agonies_known = start->agonies_known;
    memcpy(r->initial_agonies, start->agony_level, sizeof(r->initial_agonies));
    r->upgrades_known = start->upgrades_known;
    memcpy(r->initial_upgrades, start->upgrade_level, sizeof(r->initial_upgrades));
    memcpy(r->upgrades, start->upgrade_level, sizeof(r->upgrades));
    r->save_integrity = read_integrity(&r->preexisting);
    r->deaths_known = atomic_load(&death_tracking);
    memset(now.death_source, 0, sizeof(now.death_source));
    memset(now.death_frame, 0xff, sizeof(now.death_frame));
    memset(now.revive_frame, 0xff, sizeof(now.revive_frame));
    if (cheats_active()) r->attempt_flags |= PIT_ATTEMPT_CHEAT_ACTIVE;
    atomic_store(&cheat_used, 0);
    atomic_store(&cheat_seen, 0);
    now.open = 1;
    now.cash_out = 0;
    now.pending_challenge = -1;
    now.started_ms = probes.monotonic_ms ? probes.monotonic_ms() : 0;
    now.skips_at_start = probes.skip_uses ? probes.skip_uses() : 0;
    r->started_unix_ms = probes.unix_ms ? probes.unix_ms() : 0;
    atomic_store(&run_live, 1);
    printf("Pit Telemetry: run started id=%.8s mode=%s integrity=%d%s\n", r->run, mode_text(r->mode), r->save_integrity,
           r->attempt_flags ? " (cheat active)" : "");
    if (sink.started) sink.started(r);
    if (r->mode == PIT_MODE_ONLINE_COOP && sink.bind) sink.bind(r->run);
}

int pit_telemetry_run_open(void) { return atomic_load(&run_live); }

void pit_telemetry_score(int32_t delta, PitScoreSource source, int64_t before) {
    if (!now.open) return;
    PitTelemetryRun *r = &now.run;
    const int64_t after = before + delta > 0 ? before + delta : 0;
    if (after > r->best_score) r->best_score = after;
    if (source == PIT_SCORE_ROOM_CLEAR && delta > 0 && r->rooms_cleared < PIT_ROOMS) r->rooms_cleared += 1;
    if (source == PIT_SCORE_AGONY_NEW || source == PIT_SCORE_AGONY_UPGRADE) r->agony_changes += 1;
}

void pit_telemetry_challenge_start(int type) {
    if (now.open && type >= 0 && type < PIT_CHALLENGE_TYPES) now.pending_challenge = type;
}

void pit_telemetry_challenge_result(int result) {
    PitTelemetryRun *r = &now.run;
    if (!now.open || now.pending_challenge < 0 || (result != 1 && result != 2)) return;
    if (r->challenge_count < PIT_CHALLENGES_MAX) {
        r->challenges[r->challenge_count].type = (uint8_t)now.pending_challenge;
        r->challenges[r->challenge_count].result = (uint8_t)result;
        r->challenge_count += 1;
    }
    now.pending_challenge = -1;
}

void pit_telemetry_cash_out(void) {
    if (now.open) now.cash_out = 1;
}

static const char *const kCharacters[PIT_PLAYERS] = {"Kratos", "Deimos"};

/* Slot 1 is Deimos: an inactive object in a solo run, never counted there. */
static int player_slot(int slot) { return now.open && now.run.deaths_known && slot >= 0 && slot < PIT_PLAYERS && (slot == 0 || now.run.humans == 2); }

void pit_telemetry_player_death(int slot, uintptr_t source) {
    if (!player_slot(slot)) return;
    PitTelemetryRun *r = &now.run;
    const unsigned long long frame = atomic_load(&frames);
    if (now.death_source[slot] == source && now.death_frame[slot] == frame) return;
    now.death_source[slot] = source;
    now.death_frame[slot] = frame;
    if (r->deaths[slot] < INT16_MAX) r->deaths[slot] += 1;
    if (slot == 1 && r->mode == PIT_MODE_ONLINE_COOP && probes.online_guest && probes.online_guest() && r->guest_deaths < INT16_MAX)
        r->guest_deaths += 1;
    const int room = r->rooms_cleared < 0 ? 0 : r->rooms_cleared > PIT_ROOMS ? PIT_ROOMS : r->rooms_cleared;
    if (r->death_rooms[room] < UINT8_MAX) r->death_rooms[room] += 1;
    printf("Pit Telemetry: %s died after %d room(s) cleared (deaths %d/%d)\n", kCharacters[slot], room, r->deaths[0], r->deaths[1]);
    if (sink.progress) sink.progress(r);
}

void pit_telemetry_player_revived(int slot) {
    if (!player_slot(slot)) return;
    PitTelemetryRun *r = &now.run;
    const unsigned long long frame = atomic_load(&frames);
    if (now.revive_frame[slot] == frame) return;
    now.revive_frame[slot] = frame;
    if (r->revives[slot] < INT16_MAX) r->revives[slot] += 1;
    printf("Pit Telemetry: %s revived\n", kCharacters[slot]);
    if (sink.progress) sink.progress(r);
}

static void close_run(PitTelemetryOutcome outcome, const PitTelemetrySnapshot *end) {
    PitTelemetryRun *r = &now.run;
    now.open = 0;
    atomic_store(&run_live, 0);
    if (outcome == PIT_OUTCOME_DEFEAT && now.cash_out) outcome = PIT_OUTCOME_CASH_OUT;
    r->outcome = outcome;
    const uint64_t ended = probes.monotonic_ms ? probes.monotonic_ms() : now.started_ms;
    r->elapsed_ms = (uint32_t)(ended - now.started_ms);
    r->ended_unix_ms = probes.unix_ms ? probes.unix_ms() : 0;
    if (end) {
        if (end->score >= 0) {
            r->score = end->score;
            if (end->score > r->best_score) r->best_score = end->score;
        }
        r->combat_ms = end->combat_ms;
        if (end->agonies_known) {
            r->agonies_known = 1;
            memcpy(r->agonies, end->agony_level, sizeof(r->agonies));
        }
        if (end->upgrades_known) memcpy(r->upgrades, end->upgrade_level, sizeof(r->upgrades));
        else r->upgrades_known = 0;
    } else {
        r->best_score = -1;
    }
    if (r->score < 0) r->best_score = -1;
    /* Every Victory path clears all 21 combat rooms of the map (PitMapData). */
    if (outcome == PIT_OUTCOME_CLEAR) r->rooms_cleared = PIT_ROOMS;
    if (probes.skip_uses && probes.skip_uses() != now.skips_at_start) r->time_flags |= PIT_TIME_SKIP_DIALOGUE;
    if (r->combat_ms > 0 && (uint32_t)r->combat_ms > r->elapsed_ms + 2000u) r->time_flags |= PIT_TIME_IMPLAUSIBLE;
    r->timing_known = outcome != PIT_OUTCOME_UNKNOWN && probes.monotonic_ms != NULL;
    if (atomic_load(&cheat_seen) || cheats_active()) r->attempt_flags |= PIT_ATTEMPT_CHEAT_ACTIVE;
    if (atomic_load(&cheat_used)) r->attempt_flags |= PIT_ATTEMPT_CHEAT_USED;
    int preexisting = 0;
    r->save_integrity = merged_integrity(r->save_integrity, read_integrity(&preexisting));
    r->preexisting |= preexisting;
    r->ineligible = pit_telemetry_ineligible(r->save_integrity, r->attempt_flags, outcome == PIT_OUTCOME_CLEAR, r->timing_known);
    sink.new_id(r->id);
    printf("Pit Telemetry: run ended id=%.8s outcome=%s score=%lld rooms=%d time=%u ms\n", r->run,
           pit_telemetry_outcome_name(outcome), (long long)r->score, r->rooms_cleared, r->elapsed_ms);
    if (r->ineligible) {
        char reasons[128];
        reasons_text(r->ineligible, reasons, sizeof(reasons));
        printf("Pit Telemetry: run not ranked id=%.8s reason=%s\n", r->run, reasons);
    }
    if (r->mode == PIT_MODE_ONLINE_COOP && sink.close) sink.close(r->run, pit_telemetry_outcome_name(outcome));
    sink.finished(r);
}

void pit_telemetry_run_end(PitTelemetryOutcome outcome, const PitTelemetrySnapshot *end) {
    if (!now.open || !pit_telemetry_enabled()) return;
    close_run(outcome, end);
}

void pit_telemetry_cheat_used(void) {
    if (atomic_load(&run_live)) atomic_store(&cheat_used, 1);
}

void pit_telemetry_frame(void) {
    atomic_fetch_add(&frames, 1);
    if (atomic_load(&run_live) && cheats_active()) atomic_store(&cheat_seen, 1);
}
