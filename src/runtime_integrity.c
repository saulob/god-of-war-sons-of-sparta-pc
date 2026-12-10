#include "runtime_integrity.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "runtime.h"
#include "runtime_cheats.h"

/* launcher/save_integrity.h */
int sos_save_integrity_scope(const char *user_dir, const char *title_id, const char *save_dir, const char *scope);
int sos_save_integrity_mark(const char *user_dir, const char *title_id, const char *save_dir, const char *const *scopes,
                            int count, unsigned bits);
int sos_save_integrity_observe(const char *user_dir, const char *title_id, const char *save_dir, const char *path,
                               int existed_before, int cheats_configured);
int sos_save_integrity_record(const char *user_dir, const char *title_id, const char *save_dir, const char *path);
unsigned sos_save_integrity_history(const char *user_dir, const char *title_id, const char *save_dir);

#define CHEAT_USED 1u
#define UNRESOLVED 8u /* save_integrity.h kIntegrityUnresolved */
#define PREEXISTING 16u /* kIntegrityPreexisting */
#define OBSERVE_UNKNOWN 16 /* sos_save_integrity_observe: the container's integrity cannot be attributed */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char user[1024];
static char global_title[16];
static char campaign_title[16], campaign_dir[33];
static int (*pit_context)(void);
/* Cheat activity waiting for the progression it benefited to be written. */
static atomic_int pit_benefit, campaign_benefit, unresolved_benefit;
static atomic_int run_activity;
/* A container whose mount or write could not be recorded: its progression reads unknown until a later mount settles it. */
static atomic_int global_unrecorded, campaign_unrecorded;

int runtime_integrity_container_kind(const char *dir) {
    if (!dir || strncmp(dir, RUNTIME_INTEGRITY_SAVE_PREFIX, strlen(RUNTIME_INTEGRITY_SAVE_PREFIX))) return -1;
    if (!strcmp(dir, RUNTIME_INTEGRITY_GLOBAL_SAVE)) return 1;
    const char *digits = dir + strlen(RUNTIME_INTEGRITY_SAVE_PREFIX);
    if (!*digits || strlen(digits) > 3) return -1;
    for (const char *p = digits; *p; ++p)
        if (!isdigit((unsigned char)*p)) return -1;
    return 0;
}

static void note_activity(void) {
    const int context = pit_context ? pit_context() : -1;
    if (context > 0) atomic_store(&run_activity, 1);
    else if (context == 0) atomic_store(&campaign_benefit, 1);
    else atomic_store(&unresolved_benefit, 1);
}

/* Items have no Pit run of their own: added in Pit mode they went to the Pit's wallet. */
static void cheat_activity(int kind) {
    const int context = pit_context ? pit_context() : -1;
    if (kind == SOS_CHEAT_ACTIVITY_ITEM && context > 0) atomic_store(&pit_benefit, 1);
    note_activity();
}

void runtime_integrity_frame(void) {
    if (runtime_cheats_gameplay_active()) note_activity();
}

void runtime_integrity_pit_run_ended(int credited, int cheated) {
    const int active = atomic_exchange(&run_activity, 0);
    if (credited && (cheated || active)) atomic_store(&pit_benefit, 1);
}

static int mark(const char *title, const char *dir, const char *scope, unsigned bits) {
    const char *scopes[1] = {scope};
    const int ok = sos_save_integrity_mark(user, title, dir, scopes, 1, bits);
    if (ok) printf("Save integrity: gameplay cheats benefited %s progression of %s/%s\n", scope, title, dir);
    else printf("Save integrity: could not record cheat use for %s/%s\n", title, dir);
    return ok;
}

static void mounted(const char *title, const char *dir, int kind, int existed, const char *path) {
    static const char *const names[] = {"known", "created", "existed before tracking", "a copy of a known save",
                                        "a restore of a known save", "content no recorded state explains"};
    const int result = sos_save_integrity_observe(user, title, dir, path, existed, runtime_cheats_configured());
    atomic_int *unrecorded = kind == 1 ? &global_unrecorded : &campaign_unrecorded;
    if (result < 0) {
        atomic_store(unrecorded, 1);
        printf("Save integrity: %s/%s could not be recorded; its progression reads unknown\n", title, dir);
        return;
    }
    atomic_store(unrecorded, 0);
    const int observation = result & 15;
    if (observation >= 2 && observation <= 5)
        printf("Save integrity: %s/%s is %s%s\n", title, dir, names[observation],
               result & OBSERVE_UNKNOWN ? "; its integrity is unknown" : "");
}

/* Before the save is committed: the marks and the new state reach disk first, so a save that gained a benefit without
 * its evidence reads as unknown at the next mount instead of clean. */
static void writing(const char *title, const char *dir, int kind, const char *path) {
    int ok = 1;
    if (atomic_load(&unresolved_benefit)) {
        ok = mark(title, dir, "shared", CHEAT_USED | UNRESOLVED) && ok;
        if (ok && !runtime_cheats_gameplay_active()) atomic_store(&unresolved_benefit, 0);
    }
    if (kind == 1 && atomic_load(&pit_benefit)) {
        if (mark(title, dir, "pit", CHEAT_USED)) atomic_store(&pit_benefit, 0);
        else ok = 0;
    }
    if (kind == 0 && atomic_load(&campaign_benefit)) {
        if (mark(title, dir, "campaign", CHEAT_USED)) {
            if (!runtime_cheats_gameplay_active()) atomic_store(&campaign_benefit, 0);
        } else {
            ok = 0;
        }
    }
    if (ok) ok = sos_save_integrity_record(user, title, dir, path);
    if (!ok) {
        atomic_store(kind == 1 ? &global_unrecorded : &campaign_unrecorded, 1);
        printf("Save integrity: the write of %s/%s could not be recorded; its progression reads unknown\n", title, dir);
    }
}

static void observe(const char *title, const char *dir, int event, int existed, const char *path) {
    const int kind = runtime_integrity_container_kind(dir);
    if (kind < 0 || !title || !*title || !path) return;
    pthread_mutex_lock(&lock);
    if (kind == 1) snprintf(global_title, sizeof(global_title), "%s", title);
    if (kind == 0 && event == RUNTIME_SAVEDATA_MOUNTED) {
        snprintf(campaign_title, sizeof(campaign_title), "%s", title);
        snprintf(campaign_dir, sizeof(campaign_dir), "%s", dir);
    }
    if (event == RUNTIME_SAVEDATA_MOUNTED) mounted(title, dir, kind, existed, path);
    else if (event == RUNTIME_SAVEDATA_WRITING) writing(title, dir, kind, path);
    pthread_mutex_unlock(&lock);
}

void runtime_integrity_start(const char *user_dir, int (*in_pit)(void)) {
    snprintf(user, sizeof(user), "%s", user_dir ? user_dir : "user");
    pit_context = in_pit;
    runtime_cheats_set_activity_sink(cheat_activity);
    runtime_savedata_set_observer(observe);
}

int runtime_integrity_pit(int *preexisting) {
    char title[16];
    pthread_mutex_lock(&lock);
    snprintf(title, sizeof(title), "%s", global_title);
    pthread_mutex_unlock(&lock);
    if (preexisting) *preexisting = 0;
    if (!title[0] || atomic_load(&global_unrecorded)) return -1;
    if (atomic_load(&pit_benefit)) return 1;
    const int flags = sos_save_integrity_scope(user, title, RUNTIME_INTEGRITY_GLOBAL_SAVE, "pit");
    if (preexisting) *preexisting = (sos_save_integrity_history(user, title, RUNTIME_INTEGRITY_GLOBAL_SAVE) & PREEXISTING) != 0;
    return flags;
}

int runtime_integrity_current(void) {
    const int context = pit_context ? pit_context() : -1;
    if (context > 0) return runtime_integrity_pit(NULL);
    if (context < 0 || atomic_load(&campaign_unrecorded)) return -1;
    if (atomic_load(&campaign_benefit)) return 1;
    char title[16], dir[33];
    pthread_mutex_lock(&lock);
    snprintf(title, sizeof(title), "%s", campaign_title);
    snprintf(dir, sizeof(dir), "%s", campaign_dir);
    pthread_mutex_unlock(&lock);
    return title[0] ? sos_save_integrity_scope(user, title, dir, "campaign") : -1;
}
