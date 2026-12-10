/* SOS-76NZYH: the save sequence of an Eikon Reflection photo on the production save implementation
 * (src/runtime_savedata.c), in the order the game's log shows it: the photo bundle (GOWSOSSAVE100) loaded read-only,
 * a hidden photo removed and its id reused by the next capture, each bundle save followed by the map metadata save
 * (GOWSOSSAVE0), repeated captures on new threads, a save deferred while the bundle is still open, and saves cut short.
 * The guest writes where its mount point is mapped. A disposable user folder is used. */
#include "runtime.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(path) _mkdir(path)
#else
#define make_dir(path) mkdir(path, 0755)
#endif

#define ERR_BAD_MOUNTED ((int32_t)0x809F000D)
#define MODE_RDONLY 1
#define MODE_CREATE2 32
#define PHOTOS "GOWSOSSAVE100"
#define MAP "GOWSOSSAVE0"
#define GLOBAL "GOWSOSSAVE999"

#undef printf
static char user_dir[600];
int runtime_log_printf(const char *format, ...) { (void)format; return 0; }
const char *runtime_file_user_dir(void) { return user_dir; }
static pthread_mutex_t mapping_lock = PTHREAD_MUTEX_INITIALIZER;
static char mapped[16][720];
int runtime_file_mount(const char *guest_path, const char *host_path) {
    const int index = atoi(guest_path + strlen("/savedata")) & 15;
    pthread_mutex_lock(&mapping_lock);
    snprintf(mapped[index], sizeof(mapped[index]), "%s", host_path);
    pthread_mutex_unlock(&mapping_lock);
    return 0;
}
void runtime_file_unmount(const char *guest_path) { (void)guest_path; }
void runtime_history_note(const char *api, const char *library, uintptr_t caller) { (void)api; (void)library; (void)caller; }
uint64_t runtime_monotonic_ms(void) { return 1; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, name)) return (uintptr_t)table[i].function;
    return 0;
}

typedef struct { char data[32]; } DirName;
typedef struct { char data[16]; } MountPoint;
typedef struct { int32_t user; int32_t pad; const void *title; const DirName *dir; const void *fingerprint;
                 uint64_t blocks; uint32_t mode; uint8_t reserved[32]; } Mount;
typedef struct { MountPoint point; uint64_t required_blocks; uint32_t unused, status; uint8_t reserved[28]; int32_t pad; } MountResult;
_Static_assert(sizeof(Mount) == 80 && sizeof(MountResult) == 64, "save layouts");

static int32_t (ABI *init)(const void *);
static int32_t (ABI *mount)(const Mount *, MountResult *);
static int32_t (ABI *unmount)(const MountPoint *);

static int failures;
static void check(const char *name, int condition) {
    printf("  [%s] %s\n", condition ? "ok" : "fail", name);
    failures += !condition;
}

static int32_t open_save(const char *name, uint32_t mode, MountResult *result) {
    DirName dir;
    memset(&dir, 0, sizeof(dir));
    snprintf(dir.data, sizeof(dir.data), "%s", name);
    const Mount m = {.user = 1, .dir = &dir, .blocks = 1024, .mode = mode};
    memset(result, 0, sizeof(*result));
    return mount(&m, result);
}
static void data_path(const MountResult *result, const char *name, char *out, size_t size) {
    pthread_mutex_lock(&mapping_lock);
    snprintf(out, size, "%s/GoW_SoS%s.dat", mapped[atoi(result->point.data + strlen("/savedata")) & 15],
             name + strlen("GOWSOSSAVE"));
    pthread_mutex_unlock(&mapping_lock);
}
static int write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    const int ok = fwrite(text, 1, strlen(text), f) == strlen(text);
    return !fclose(f) && ok;
}
static int read_text(const char *path, char *out, size_t size) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    const size_t got = fread(out, 1, size - 1, f);
    out[got] = 0;
    fclose(f);
    return 1;
}
static void host_path(const char *name, const char *suffix, char *out, size_t size) {
    snprintf(out, size, "%s/savedata/1/CUSA57767/%s%s", user_dir, name, suffix);
}
static int exists(const char *name, const char *suffix) {
    char path[800];
    struct stat st;
    host_path(name, suffix, path, sizeof(path));
    return stat(path, &st) == 0;
}

/* One queued save as the game runs it: mount for writing, write, unmount (the commit). */
static int save(const char *name, const char *text) {
    MountResult result;
    char path[800];
    if (open_save(name, MODE_CREATE2, &result)) return 0;
    data_path(&result, name, path, sizeof(path));
    const int wrote = write_text(path, text);
    return unmount(&result.point) == 0 && wrote;
}
static int saved(const char *name, const char *text) {
    MountResult result;
    char path[800], buffer[256] = {0};
    if (open_save(name, MODE_RDONLY, &result)) return 0;
    data_path(&result, name, path, sizeof(path));
    const int read = read_text(path, buffer, sizeof(buffer));
    return unmount(&result.point) == 0 && read && !strcmp(buffer, text);
}
static int settled(const char *name) {
    return !exists(name, ".sos-work") && !exists(name, ".sos-commit") && !exists(name, ".sos-old") &&
           !exists(name, ".sos-tmp") && !runtime_savedata_writing();
}

static void capture_after_cleanup(void) {
    check("the photo bundle and the map are on disk",
          save(PHOTOS, "photos 0 1 2 3 4 -") && save(MAP, "markers 0 1 2 3 hidden:4") && save(GLOBAL, "global"));
    check("the bundle loads read-only with its six entries", saved(PHOTOS, "photos 0 1 2 3 4 -"));
    check("the hidden photo is removed from the bundle", save(PHOTOS, "photos 0 1 2 3 - -"));
    check("the map metadata follows the bundle", save(MAP, "markers 0 1 2 3"));
    check("the cleanup is what loads", saved(PHOTOS, "photos 0 1 2 3 - -") && saved(MAP, "markers 0 1 2 3"));
    check("the cleanup leaves no work copy, marker or mount behind", settled(PHOTOS) && settled(MAP));
    check("the capture reuses id 4 in the bundle", save(PHOTOS, "photos 0 1 2 3 4' -"));
    check("the capture's map metadata is saved", save(MAP, "markers 0 1 2 3 4'"));
    check("the next load sees the captured photo and its marker",
          saved(PHOTOS, "photos 0 1 2 3 4' -") && saved(MAP, "markers 0 1 2 3 4'"));
    check("the other saves are untouched", saved(GLOBAL, "global"));
    check("the capture leaves the saves settled", settled(PHOTOS) && settled(MAP) && settled(GLOBAL));
}

typedef struct { int round; int ok; } Round;
static void *capture_round(void *context) {
    Round *round = context;
    char photos[64], map[64];
    const int id = round->round % 6;
    snprintf(photos, sizeof(photos), "photos round %d without %d", round->round, id);
    snprintf(map, sizeof(map), "markers round %d without %d", round->round, id);
    round->ok = save(PHOTOS, photos) && save(MAP, map) && saved(PHOTOS, photos) && saved(MAP, map);
    snprintf(photos, sizeof(photos), "photos round %d with %d", round->round, id);
    snprintf(map, sizeof(map), "markers round %d with %d", round->round, id);
    round->ok = round->ok && save(PHOTOS, photos) && save(MAP, map) && saved(PHOTOS, photos) && saved(MAP, map) &&
                settled(PHOTOS) && settled(MAP);
    return NULL;
}

static void repeated_captures(void) {
    int all = 1, threads = 1;
    for (int r = 0; r < 12; ++r) {
        Round round = {r, 0};
        pthread_t thread;
        if (pthread_create(&thread, NULL, capture_round, &round)) { threads = 0; break; }
        pthread_join(thread, NULL);
        all = all && round.ok;
    }
    check("each capture runs its saves on a new thread", threads);
    check("twelve deletions and captures reusing the same ids are each saved and read back", all);
    check("the last capture is what loads", saved(PHOTOS, "photos round 11 with 5") && saved(MAP, "markers round 11 with 5"));
    check("repeated captures leave the other saves untouched", saved(GLOBAL, "global"));
}

static double seconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + now.tv_nsec / 1e9;
}

/* "Bundle 100 still incomplete. Save deferred.": a save of the bundle while it is still open is refused at once, never
 * waited for, and the deferred save goes through once it is closed. */
static void deferred_while_open(void) {
    MountResult reading, writing;
    check("the bundle is open for reading", open_save(PHOTOS, MODE_RDONLY, &reading) == 0);
    const double start = seconds();
    const int32_t refused = open_save(PHOTOS, MODE_CREATE2, &writing);
    const double took = seconds() - start;
    check("a save of the open bundle is refused", refused == ERR_BAD_MOUNTED);
    check("the refusal does not wait", took < 1.0);
    check("the map can be saved meanwhile", save(MAP, "markers while the bundle is open"));
    check("the bundle closes", unmount(&reading.point) == 0);
    check("the deferred bundle save goes through", save(PHOTOS, "photos deferred") && saved(PHOTOS, "photos deferred"));
    check("the deferred save leaves the saves settled", settled(PHOTOS) && settled(MAP));
}

static int plant(const char *name, const char *suffix, const char *text) {
    char dir[800], path[860];
    host_path(name, suffix, dir, sizeof(dir));
    make_dir(dir);
    snprintf(path, sizeof(path), "%s/GoW_SoS%s.dat", dir, name + strlen("GOWSOSSAVE"));
    return write_text(path, text);
}

/* A capture cut short keeps the photos saved before it; one cut after its commit keeps the new photo. */
static void interrupted_captures(void) {
    check("a capture save stopped before its unmount is planted", plant(PHOTOS, ".sos-work", "photos half written"));
    check("the photos saved before it load", saved(PHOTOS, "photos deferred"));
    check("the unfinished copy is dropped", !exists(PHOTOS, ".sos-work"));
    char marker[800];
    host_path(PHOTOS, ".sos-commit", marker, sizeof(marker));
    check("a capture save stopped after its commit is planted",
          plant(PHOTOS, ".sos-work", "photos committed") && write_text(marker, ""));
    check("the committed photo loads", saved(PHOTOS, "photos committed"));
    check("the interrupted swap is finished and settled", settled(PHOTOS));
}

static int resolve(void) {
    init = (int32_t (ABI *)(const void *))runtime_savedata_resolve("sceSaveDataInitialize3");
    mount = (int32_t (ABI *)(const Mount *, MountResult *))runtime_savedata_resolve("sceSaveDataMount");
    unmount = (int32_t (ABI *)(const MountPoint *))runtime_savedata_resolve("sceSaveDataUmount");
    return init && mount && unmount;
}

int main(void) {
    const char *dir = getenv("SOS_TEST_SAVE_DIR");
    if (!dir || !*dir || !resolve()) {
        puts("  [fail] the test folder or the save exports are missing");
        return 1;
    }
    snprintf(user_dir, sizeof(user_dir), "%s", dir);
    runtime_savedata_configure("CUSA57767");
    init(NULL);
    capture_after_cleanup();
    repeated_captures();
    deferred_while_open();
    interrupted_captures();
    printf("screenshot save tests: %d failures\n", failures);
    fflush(stdout);
    return failures ? 1 : 0;
}
