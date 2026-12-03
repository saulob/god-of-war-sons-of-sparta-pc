/* Save integrity in the game process (docs/ONLINE.md, Save integrity). */
#ifndef SOS_RUNTIME_INTEGRITY_H
#define SOS_RUNTIME_INTEGRITY_H

#ifdef __cplusplus
extern "C" {
#endif

/* The game's global save (its "index 999"), which holds the Pit progression, and the campaign slots beside it. */
#define RUNTIME_INTEGRITY_GLOBAL_SAVE "GOWSOSSAVE999"
#define RUNTIME_INTEGRITY_SAVE_PREFIX "GOWSOSSAVE"

/* Watches save mounts and writes and cheat activity. `in_pit` answers 1 in Pit mode, 0 outside it, -1 when that cannot be
 * told (no Pit hooks on this build). */
void runtime_integrity_start(const char *user_dir, int (*in_pit)(void));
/* Once per presented frame, any thread: a gameplay cheat in effect is activity in the current context. */
void runtime_integrity_frame(void);
/* A Pit run ended: when it had cheat activity and the game credited its progression (a clear or a cash-out banks Ashes of
 * Agony), the next write of the global save marks the Pit progression. */
void runtime_integrity_pit_run_ended(int credited, int cheated);
/* The Pit progression's integrity: 0 clean, 1 cheats, -1 unknown; `preexisting` when it predates this port's tracking. */
int runtime_integrity_pit(int *preexisting);

/* The integrity of the progression being played now: the Pit's in Pit mode, else the last mounted campaign slot's. */
int runtime_integrity_current(void);

/* What a container name holds: 1 the global save, 0 a campaign slot, -1 neither. */
int runtime_integrity_container_kind(const char *dir);

#ifdef __cplusplus
}
#endif

#endif
