/* Pit of Agonies runs as structured results for the Leaderboards (docs/ONLINE.md, Leaderboards). sos_pit_stats.cpp reports
 * the native points where a run is decided; this module adds the run's identity, mode, integrity and eligibility and hands
 * each result to the sink (pit_telemetry_service.cpp). Nothing here blocks: the sink only queues. */
#ifndef SOS_PIT_TELEMETRY_H
#define SOS_PIT_TELEMETRY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PIT_TELEMETRY_FORMAT = 1,
    PIT_TELEMETRY_TIMING = 1,
    PIT_TELEMETRY_ID = 33,
    PIT_ROOMS = 21,
    PIT_AGONIES = 9,
    PIT_UPGRADES = 14, /* PermanentUpgradeType */
    PIT_CHALLENGE_TYPES = 11,
    PIT_CHALLENGES_MAX = 16,
    PIT_PLAYERS = 2 /* the native player slots: 0 Kratos (the host online), 1 Deimos */
};

typedef enum { PIT_MODE_UNKNOWN, PIT_MODE_SOLO, PIT_MODE_LOCAL_COOP, PIT_MODE_ONLINE_COOP } PitTelemetryMode;

/* quit: the pause menu's exit, to the Pit entrance or the main menu; cash_out: Willful Retreat, which ends through the game's Defeat state; unknown: the Pit was
 * left without an outcome the game decided; interrupted: the game closed with the run open (found at the next start). */
typedef enum {
    PIT_OUTCOME_CLEAR,
    PIT_OUTCOME_DEFEAT,
    PIT_OUTCOME_QUIT,
    PIT_OUTCOME_INTERRUPTED,
    PIT_OUTCOME_UNKNOWN,
    PIT_OUTCOME_CASH_OUT
} PitTelemetryOutcome;

/* What makes a run ineligible; a bit never clears for that run. */
enum {
    PIT_INELIGIBLE_SAVE_CHEATS = 1 << 0,
    PIT_INELIGIBLE_SAVE_EDITOR = 1 << 1,
    PIT_INELIGIBLE_INTEGRITY_UNKNOWN = 1 << 2,
    PIT_INELIGIBLE_CHEAT_ACTIVE = 1 << 3,
    PIT_INELIGIBLE_CHEAT_USED = 1 << 4,
    PIT_INELIGIBLE_TIMING_UNKNOWN = 1 << 5
};
/* attempt_flags on the wire: what happened during the run itself. */
enum { PIT_ATTEMPT_CHEAT_ACTIVE = 1 << 0, PIT_ATTEMPT_CHEAT_USED = 1 << 1 };
/* Facts that keep only the run's time off the boards. */
enum { PIT_TIME_SKIP_DIALOGUE = 1 << 0, PIT_TIME_IMPLAUSIBLE = 1 << 1 };

/* The score sources the game's own call sites identify (scripts/pit_stats_sites.py). */
typedef enum { PIT_SCORE_OTHER, PIT_SCORE_ROOM_CLEAR, PIT_SCORE_AGONY_NEW, PIT_SCORE_AGONY_UPGRADE, PIT_SCORE_COOP_KO } PitScoreSource;

/* The native run state read at a lifecycle point; a field the hook could not read is -1. */
typedef struct {
    int coop;                  /* PitModeManager.IsCoopActive */
    int64_t score;             /* CurrentRunScore */
    int64_t high_score;        /* the saved HighScore, before a Victory updates it */
    int32_t combat_ms;         /* CurrentRunTime: the native timer, running only in fights and challenges */
    int agonies_known;
    int8_t agony_level[PIT_AGONIES]; /* 0 absent; else the game's saved level (stack + 1) */
    int upgrades_known;
    int8_t upgrade_level[PIT_UPGRADES]; /* the saved level of each permanent upgrade */
} PitTelemetrySnapshot;

typedef struct {
    char id[PIT_TELEMETRY_ID];  /* this result */
    char run[PIT_TELEMETRY_ID]; /* the run; the same in its open record, its bind and its result */
    const char *build;
    PitTelemetryMode mode;
    int humans, host;           /* host: online co-op with this PC as host */
    PitTelemetryOutcome outcome;
    int64_t score, best_score, high_score_before; /* -1 unknown */
    int rooms_cleared;          /* combat rooms the game scored as cleared; -1 unknown */
    int agony_changes;
    int agonies_known;
    int8_t initial_agonies[PIT_AGONIES], agonies[PIT_AGONIES];
    int upgrades_known;
    int8_t initial_upgrades[PIT_UPGRADES], upgrades[PIT_UPGRADES]; /* at the run's start and at its end (a Pit stop can buy) */
    struct {
        uint8_t type, result; /* GambleChallengeType; 1 completed, 2 failed */
    } challenges[PIT_CHALLENGES_MAX];
    int challenge_count;
    uint32_t elapsed_ms; /* wall clock from the native run start to its outcome */
    int32_t combat_ms;   /* -1 unknown */
    int timing_known;
    int save_integrity; /* the Pit progression's integrity at the start and end: 0..3, -1 unknown */
    int preexisting;    /* that progression existed before this port tracked it */
    unsigned attempt_flags, time_flags, ineligible;
    uint64_t started_unix_ms, ended_unix_ms;
    /* Deaths are the game's own death events (Vitals.dead set); a co-op partner can revive a dead player. Known only when
     * the death hooks watched the run from its start. */
    int deaths_known;
    int16_t deaths[PIT_PLAYERS], revives[PIT_PLAYERS];
    int16_t guest_deaths;                 /* Deimos deaths while the online guest controlled Deimos */
    uint8_t death_rooms[PIT_ROOMS + 1];   /* deaths by the combat rooms cleared at that moment */
} PitTelemetryRun;

/* Where results go. `started` keeps the open run so a crash still reports it later; `bind` and `close` reach the online
 * service for an online co-op run. Unset: nothing is built. */
typedef struct {
    void (*started)(const PitTelemetryRun *run);
    void (*finished)(const PitTelemetryRun *run);
    void (*new_id)(char out[PIT_TELEMETRY_ID]);
    void (*bind)(const char *run);
    void (*close)(const char *run, const char *outcome);
    /* The open run changed (a death or a revive): the record a crash would leave is brought up to date. */
    void (*progress)(const PitTelemetryRun *run);
} PitTelemetrySink;
void pit_telemetry_set_sink(const PitTelemetrySink *sink);
int pit_telemetry_enabled(void);

typedef struct {
    int (*cheats_active)(void);
    unsigned (*skip_uses)(void);
    /* The Pit progression's integrity (0..3, -1 unknown) and whether it predates this port's tracking. */
    int (*pit_integrity)(int *preexisting);
    /* 1 while this PC shows another host's game (a guest): nothing is recorded. */
    int (*watching)(void);
    /* 1 when the online guest's controller plays the second native player on this host. */
    int (*online_guest)(void);
    uint64_t (*monotonic_ms)(void);
    uint64_t (*unix_ms)(void);
} PitTelemetryProbes;
void pit_telemetry_set_probes(const PitTelemetryProbes *probes);
void pit_telemetry_set_build(const char *build);

/* Game thread, from the native lifecycle (sos_pit_stats.cpp). */
void pit_telemetry_run_begin(const PitTelemetrySnapshot *snapshot);
void pit_telemetry_score(int32_t delta, PitScoreSource source, int64_t before);
void pit_telemetry_challenge_start(int type);
void pit_telemetry_challenge_result(int result);
void pit_telemetry_cash_out(void);
/* The native death and revive hooks are installed; runs that start afterwards know their deaths. */
void pit_telemetry_set_death_tracking(int on);
/* A player's death (slot 0 or 1); `source` is that player's Vitals, so a repeated callback in one frame counts once. */
void pit_telemetry_player_death(int slot, uintptr_t source);
void pit_telemetry_player_revived(int slot);
void pit_telemetry_run_end(PitTelemetryOutcome outcome, const PitTelemetrySnapshot *snapshot);
int pit_telemetry_run_open(void);

/* Any thread: a cheat was turned on or an item added; once per presented frame. */
void pit_telemetry_cheat_used(void);
void pit_telemetry_frame(void);

/* The game process's side (pit_telemetry_service.cpp): local records always, delivery with the player's consent. */
void pit_telemetry_service_start(const char *settings_file, const char *user_dir, const char *build);
/* Any thread, before the process ends: a result still in memory reaches the delivery queue's file. */
void pit_telemetry_service_flush(void);

/* For the tests: what the eligibility rules make of these facts. */
unsigned pit_telemetry_ineligible(int save_integrity, unsigned attempt_flags, int cleared, int timing_known);
const char *pit_telemetry_reason_name(unsigned bit);
const char *pit_telemetry_outcome_name(PitTelemetryOutcome outcome);
void pit_telemetry_reset(void);

#ifdef __cplusplus
}
#endif

#endif
