#include "sos_reveal_map_points.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "guest_cpu.h"

typedef struct { float x, y, z; } Vector3;
typedef struct { int32_t x, y; } Vector2Int;
typedef struct { float r, g, b, a; } Color;

typedef void *(SOS_CHEAT_SYSV *Get)(void *, const void *);
typedef void *(SOS_CHEAT_SYSV *GetStatic)(const void *);
typedef bool (SOS_CHEAT_SYSV *GetBool)(void *, const void *);
typedef int32_t (SOS_CHEAT_SYSV *GetId)(void *, const void *);
typedef void *(SOS_CHEAT_SYSV *FindId)(int32_t, const void *);
typedef void *(SOS_CHEAT_SYSV *FindMarker)(void *, void *, const void *);
typedef bool (SOS_CHEAT_SYSV *HasFlag)(void *, void *, const void *);
typedef Vector3 (SOS_CHEAT_SYSV *GetPosition)(void *, void *, const void *);
typedef Vector2Int (SOS_CHEAT_SYSV *ToTile)(void *, Vector3, const void *);
typedef bool (SOS_CHEAT_SYSV *ValidTile)(void *, Vector2Int, bool, const void *);
typedef void *(SOS_CHEAT_SYSV *Place)(void *, Vector3, const void *);
typedef void (SOS_CHEAT_SYSV *ObjectAction)(void *, void *, const void *);
typedef void (SOS_CHEAT_SYSV *Destroy)(void *, const void *);
typedef void (SOS_CHEAT_SYSV *SetActive)(void *, bool, const void *);
typedef Color (SOS_CHEAT_SYSV *GetColor)(void *, const void *);
typedef void (SOS_CHEAT_SYSV *SetColor)(void *, Color, const void *);

enum {
    kOpen, kClose, kAdd, kPlaceTemple, kPlaceSave, kTrack, kGetMarker, kToggle, kSelect,
    kGetMap, kGetTilemap, kGetPoints, kGetPlayer, kGetFlags, kHasFlag, kFlagId, kGetPosition, kToTile, kValidTile,
    kRemoveMarker, kRemoveTile, kGetId, kFindId, kGetObject, kSetActive, kDestroy, kGetColor, kSetColor, kValidateAuthored, kMethodCount
};
enum { kAfterOpen, kAfterClose, kBeforeAdd, kCaptureTemple, kCaptureSave, kHookCount };

_Static_assert(SOS_REVEAL_MAP_POINT_STUB_BYTES == kHookCount * SOS_CHEAT_STUB_SIZE, "marker hook stub budget");

typedef struct {
    const char *key;
    uint64_t size;
    uint32_t capture_temple, capture_save;
    SosCheatFunction methods[kMethodCount];
} PointBuild;

#include "sos_reveal_map_points_sites.h"

static const uint8_t *guest_image;
static const PointBuild *guest_build;
#ifndef SOS_MAP_POINT_ADDRESS
#define SOS_MAP_POINT_ADDRESS(method) (guest_image + guest_build->methods[method].begin)
#endif
#define GAME(kind, method) ((kind)SOS_MAP_POINT_ADDRESS(method))
#if defined(__x86_64__) || defined(_M_X64)
#define CALL(kind, method, ...) GAME(kind, method)(__VA_ARGS__)
#else
/* ARM64: the game's IL2CPP methods run under FEX; each signature marshals its SysV registers by hand. */
#define CALL(kind, method, ...) call_##kind((uintptr_t)SOS_MAP_POINT_ADDRESS(method), __VA_ARGS__)
#define ARG(x) ((uint64_t)(uintptr_t)(x))
static uint64_t call_ints(uintptr_t fn, const uint64_t *ints, unsigned count) { return guest_call(fn, ints, count); }
static void *call_Get(uintptr_t fn, void *a, const void *m) { return (void *)(uintptr_t)call_ints(fn, (uint64_t[]){ARG(a), ARG(m)}, 2); }
static void *call_GetStatic(uintptr_t fn, const void *m) { return (void *)(uintptr_t)call_ints(fn, (uint64_t[]){ARG(m)}, 1); }
static bool call_GetBool(uintptr_t fn, void *a, const void *m) { return (call_ints(fn, (uint64_t[]){ARG(a), ARG(m)}, 2) & 0xff) != 0; }
static int32_t call_GetId(uintptr_t fn, void *a, const void *m) { return (int32_t)call_ints(fn, (uint64_t[]){ARG(a), ARG(m)}, 2); }
static void *call_FindId(uintptr_t fn, int32_t id, const void *m) {
    return (void *)(uintptr_t)call_ints(fn, (uint64_t[]){(uint64_t)(int64_t)id, ARG(m)}, 2);
}
static void *call_FindMarker(uintptr_t fn, void *a, void *b, const void *m) {
    return (void *)(uintptr_t)call_ints(fn, (uint64_t[]){ARG(a), ARG(b), ARG(m)}, 3);
}
static bool call_HasFlag(uintptr_t fn, void *a, void *b, const void *m) {
    return (call_ints(fn, (uint64_t[]){ARG(a), ARG(b), ARG(m)}, 3) & 0xff) != 0;
}
static void call_ObjectAction(uintptr_t fn, void *a, void *b, const void *m) { call_ints(fn, (uint64_t[]){ARG(a), ARG(b), ARG(m)}, 3); }
static void call_Destroy(uintptr_t fn, void *a, const void *m) { call_ints(fn, (uint64_t[]){ARG(a), ARG(m)}, 2); }
static void call_SetActive(uintptr_t fn, void *a, bool on, const void *m) { call_ints(fn, (uint64_t[]){ARG(a), on ? 1u : 0u, ARG(m)}, 3); }
/* Structs of floats: two per xmm register, so Vector3 and Color take xmm0 and xmm1. */
static Vector3 call_GetPosition(uintptr_t fn, void *a, void *b, const void *m) {
    uint64_t xmm[2];
    guest_call_full(fn, (uint64_t[]){ARG(a), ARG(b), ARG(m)}, 3, NULL, 0, xmm);
    Vector3 v;
    memcpy(&v.x, &xmm[0], 8);
    memcpy(&v.z, &xmm[1], 4);
    return v;
}
static Vector2Int call_ToTile(uintptr_t fn, void *a, Vector3 p, const void *m) {
    uint64_t xmm[2] = {0, 0};
    memcpy(&xmm[0], &p.x, 8);
    memcpy(&xmm[1], &p.z, 4);
    const uint64_t rax = guest_call_full(fn, (uint64_t[]){ARG(a), ARG(m)}, 2, xmm, 2, NULL);
    Vector2Int tile;
    memcpy(&tile, &rax, sizeof(tile));
    return tile;
}
static bool call_ValidTile(uintptr_t fn, void *a, Vector2Int tile, bool flag, const void *m) {
    uint64_t packed;
    memcpy(&packed, &tile, sizeof(packed));
    return (call_ints(fn, (uint64_t[]){ARG(a), packed, flag ? 1u : 0u, ARG(m)}, 4) & 0xff) != 0;
}
static void *call_Place(uintptr_t fn, void *a, Vector3 p, const void *m) {
    uint64_t xmm[2] = {0, 0};
    memcpy(&xmm[0], &p.x, 8);
    memcpy(&xmm[1], &p.z, 4);
    return (void *)(uintptr_t)guest_call_full(fn, (uint64_t[]){ARG(a), ARG(m)}, 2, xmm, 2, NULL);
}
static Color call_GetColor(uintptr_t fn, void *a, const void *m) {
    uint64_t xmm[2];
    guest_call_full(fn, (uint64_t[]){ARG(a), ARG(m)}, 2, NULL, 0, xmm);
    Color c;
    memcpy(&c, xmm, sizeof(c));
    return c;
}
static void call_SetColor(uintptr_t fn, void *a, Color c, const void *m) {
    uint64_t xmm[2];
    memcpy(xmm, &c, sizeof(c));
    guest_call_full(fn, (uint64_t[]){ARG(a), ARG(m)}, 2, xmm, 2, NULL);
}
#endif

enum {
    kNativeObject = 0x10, kMenuTracker = 0x120, kMenuMarkers = 0x150, kMenuTravel = 0x160,
    kManagerTileHandler = 0x20, kTravelHandler = 0x28, kTemplePrefab = 0x60, kSavePrefab = 0x68,
    kTravelMarkers = 0x20, kPointsList = 0x18, kPointFlag = 0x30, kDestination = 0x48, kMarkerData = 0xa8,
    kTrackerDatabase = 0x18, kAuthoredList = 0x18, kAuthoredType = 0x10,
    kMapInitialized = 0xc0, kSprite = 0x48, kBackground = 0x50,
    kListItems = 0x10, kListCount = 0x18, kArrayLength = 0x18, kArrayData = 0x20,
    kTemple = 0, kSavePoint = 1, kCategoryCount = 2, kMaxPoints = 256,
    kNpc = 9, kOlive = 11, kMonument = 12
};

typedef struct { void *handler, *marker; } Capture;
static _Thread_local Capture *preview_capture;

typedef struct { int32_t point, marker; bool keep; } Preview;
typedef struct { unsigned catalog, available, shown; } PointCount;
typedef struct {
    PointCount kind[kCategoryCount];
    unsigned total, duplicates, invalid, awaiting_original;
    unsigned authored, npc, olive, monument;
} PointSummary;

typedef struct {
    int32_t manager;
    size_t count;
    Preview entries[kMaxPoints];
    PointSummary summary;
    bool logged;
    bool factory_failed;
} PreviewSet;

/* Unity owns the objects. Only instance IDs survive a map callback. */
static _Thread_local PreviewSet previews;
static _Thread_local bool rebuilding;
static _Thread_local const char *last_pending;

static void *field(const void *object, size_t offset) {
    void *value = NULL;
    if (object) memcpy(&value, (const uint8_t *)object + offset, sizeof(value));
    return value;
}

static bool live(const void *object) { return field(object, kNativeObject) != NULL; }

static int32_t number(const void *object, size_t offset) {
    int32_t value;
    memcpy(&value, (const uint8_t *)object + offset, sizeof(value));
    return value;
}

static bool read_list(const void *list, const void **items, int32_t *count) {
    *items = field(list, kListItems);
    if (!*items) return false;
    *count = number(list, kListCount);
    uint64_t length;
    memcpy(&length, (const uint8_t *)*items + kArrayLength, sizeof(length));
    return *count >= 0 && *count <= kMaxPoints && (uint64_t)*count <= length;
}

static void count_authored(void *tracker, PointSummary *summary) {
    void *database = field(tracker, kTrackerDatabase);
    if (!live(database)) return;
    const void *items;
    int32_t count;
    if (!read_list(field(database, kAuthoredList), &items, &count)) return;
    summary->authored = (unsigned)count;
    for (int32_t i = 0; i < count; ++i) {
        void *entry = field(items, kArrayData + (size_t)i * sizeof(void *));
        if (!entry) continue;
        switch (number(entry, kAuthoredType)) {
        case kNpc: ++summary->npc; break;
        case kOlive: ++summary->olive; break;
        case kMonument: ++summary->monument; break;
        }
    }
}

static void *locate(int32_t id) {
    void *object = CALL(FindId, kFindId, id, NULL);
    return live(object) ? object : NULL;
}

static void destroy_preview(void *manager, void *marker, void *object) {
    if (!live(object)) return;
    CALL(SetActive, kSetActive, object, false, NULL);
    if (marker && field(manager, kManagerTileHandler)) {
        CALL(ObjectAction, kRemoveMarker, manager, marker, NULL);
    }
    CALL(Destroy, kDestroy, object, NULL);
}

static void forget_preview(void *manager, size_t index) {
    const Preview entry = previews.entries[index];
    previews.entries[index] = previews.entries[--previews.count];
    void *marker = locate(entry.marker);
    if (marker && !field(marker, kMarkerData)) {
        destroy_preview(manager, marker, CALL(Get, kGetObject, marker, NULL));
    }
}

static size_t find_preview(int32_t point) {
    for (size_t i = 0; i < previews.count; ++i) {
        if (previews.entries[i].point == point) return i;
    }
    return previews.count;
}

static void dim_sprite(void *sprite) {
    if (!live(sprite)) return;
    Color color = CALL(GetColor, kGetColor, sprite, NULL);
    color.a *= 0.55f;
    CALL(SetColor, kSetColor, sprite, color, NULL);
}

static int32_t place_preview(void *manager, void *handler, int32_t kind, Vector3 position) {
    Capture capture = {handler, NULL};
    preview_capture = &capture;
    void *object = CALL(Place, kind == kTemple ? kPlaceTemple : kPlaceSave, manager, position, NULL);
    preview_capture = NULL;
    if (!live(object)) return 0;
    void *marker = capture.marker;
    if (!live(marker) || field(marker, kMarkerData) || CALL(Get, kGetObject, marker, NULL) != object) {
        destroy_preview(manager, NULL, object);
        previews.factory_failed = true;
        return 0;
    }
    const int32_t id = CALL(GetId, kGetId, marker, NULL);
    if (!id) {
        destroy_preview(manager, marker, object);
        return 0;
    }
    dim_sprite(field(marker, kSprite));
    dim_sprite(field(marker, kBackground));
    return id;
}

static void report_points(const PointSummary *summary) {
    last_pending = NULL;
    if (previews.logged && !memcmp(&previews.summary, summary, sizeof(*summary))) return;
    previews.logged = true;
    previews.summary = *summary;
    const PointCount *save = &summary->kind[kSavePoint], *temple = &summary->kind[kTemple];
    printf("Reveal Full Map points: catalog=%u save_points=%u/%u/%u temples=%u/%u/%u "
           "(catalog/original/preview), duplicates=%u invalid_or_unplaced=%u awaiting_original=%u "
           "authored_catalog=%u (npc=%u olive=%u monument=%u)\n",
           summary->total, save->catalog, save->available, save->shown, temple->catalog, temple->available, temple->shown,
           summary->duplicates, summary->invalid, summary->awaiting_original, summary->authored,
           summary->npc, summary->olive, summary->monument);
}

static void report_pending(const char *reason) {
    if (last_pending != reason) printf("Reveal Full Map points: %s\n", reason);
    last_pending = reason;
}

static void open_points(void *menu) {
    if (!live(menu) || !CALL(GetBool, kGetMap, menu, NULL)) return;
    void *manager = field(menu, kMenuMarkers);
    void *travel = field(menu, kMenuTravel);
    void *handler = field(manager, kTravelHandler);
    if (!live(manager) || !live(travel) || field(travel, kTravelMarkers) != manager ||
        !handler || !field(manager, kManagerTileHandler)) {
        report_pending("marker manager not ready");
        return;
    }
    void *map = CALL(Get, kGetTilemap, travel, NULL);
    if (!live(map) || !*((const uint8_t *)map + kMapInitialized)) {
        report_pending("tilemap not ready");
        return;
    }
    void *player = CALL(GetStatic, kGetPlayer, NULL);
    void *flags = live(player) ? CALL(Get, kGetFlags, player, NULL) : NULL;
    if (!flags) {
        report_pending("player flags not available");
        return;
    }
    void *tracker = field(menu, kMenuTracker);
    if (tracker) CALL(ObjectAction, kValidateAuthored, tracker, player, NULL);

    const int32_t owner = CALL(GetId, kGetId, manager, NULL);
    if (!owner) return;
    if (previews.manager != owner) {
        void *old_manager = previews.count ? locate(previews.manager) : NULL;
        while (previews.count) forget_preview(old_manager, previews.count - 1);
        memset(&previews, 0, sizeof(previews));
        previews.manager = owner;
    }
    void *catalog = CALL(Get, kGetPoints, travel, NULL);
    if (!live(catalog)) {
        report_pending("travel catalog not ready");
        return;
    }
    const void *items;
    int32_t count;
    if (!read_list(field(catalog, kPointsList), &items, &count)) {
        report_pending("unrecognized travel catalog layout");
        return;
    }

    PointSummary summary = {0};
    summary.total = (unsigned)count;
    count_authored(tracker, &summary);
    int32_t seen[kMaxPoints];
    size_t unique = 0;
    for (size_t i = 0; i < previews.count; ++i) previews.entries[i].keep = false;
    for (int32_t i = 0; i < count; ++i) {
        void *point = field(items, kArrayData + (size_t)i * sizeof(void *));
        const int32_t id = live(point) ? CALL(GetId, kGetId, point, NULL) : 0;
        const int32_t kind = id ? number(point, kDestination) : -1;
        if (kind < 0 || kind >= kCategoryCount) { ++summary.invalid; continue; }
        ++summary.kind[kind].catalog;
        bool duplicate = false;
        for (size_t j = 0; j < unique; ++j) duplicate |= seen[j] == id;
        if (duplicate) { ++summary.duplicates; continue; }
        seen[unique++] = id;
        size_t at = find_preview(id);
        void *vanilla = CALL(FindMarker, kGetMarker, handler, point, NULL);
        if (live(vanilla)) {
            ++summary.kind[kind].available;
            continue;
        }
        void *flag = field(point, kPointFlag);
        void *flag_id = live(flag) ? CALL(Get, kFlagId, flag, NULL) : NULL;
        if (!flag_id) { ++summary.invalid; continue; }
        if (CALL(HasFlag, kHasFlag, flags, flag_id, NULL)) { ++summary.awaiting_original; continue; }
        Vector3 position = CALL(GetPosition, kGetPosition, travel, point, NULL);
        if (!isfinite(position.x) || !isfinite(position.y) || !isfinite(position.z) ||
            !CALL(ValidTile, kValidTile, map, CALL(ToTile, kToTile, map, position, NULL), false, NULL)) {
            ++summary.invalid;
            continue;
        }
        if (at < previews.count && !locate(previews.entries[at].marker)) {
            previews.entries[at] = previews.entries[--previews.count];
            at = previews.count;
        }
        if (at < previews.count) {
            previews.entries[at].keep = true;
            ++summary.duplicates;
        } else {
            const size_t prefab = kind == kTemple ? kTemplePrefab : kSavePrefab;
            if (previews.factory_failed || previews.count == kMaxPoints || !live(field(manager, prefab))) {
                ++summary.invalid;
                continue;
            }
            const int32_t marker = place_preview(manager, handler, kind, position);
            if (!marker) { ++summary.invalid; continue; }
            previews.entries[previews.count++] = (Preview){id, marker, true};
        }
        ++summary.kind[kind].shown;
    }
    for (size_t i = previews.count; i > 0; --i) {
        if (!previews.entries[i - 1].keep) forget_preview(manager, i - 1);
    }
    report_points(&summary);
}

static int SOS_CHEAT_SYSV after_open(SosCheatContext *ctx, SosCheatVector *vectors) {
    (void)vectors;
    if (rebuilding) return 0;
    rebuilding = true;
    open_points((void *)(uintptr_t)ctx->rdi);
    rebuilding = false;
    return 0;
}

static int SOS_CHEAT_SYSV after_close(SosCheatContext *ctx, SosCheatVector *vectors) {
    (void)vectors;
    if (rebuilding || !previews.count) return 0;
    void *manager = field((void *)(uintptr_t)ctx->rdi, kMenuMarkers);
    if (live(manager) && CALL(GetId, kGetId, manager, NULL) == previews.manager) {
        rebuilding = true;
        while (previews.count) forget_preview(manager, previews.count - 1);
        rebuilding = false;
    }
    return 0;
}

static int SOS_CHEAT_SYSV before_add(SosCheatContext *ctx, SosCheatVector *vectors) {
    (void)vectors;
    if (rebuilding || !previews.count) return 0;
    void *manager = field((void *)(uintptr_t)ctx->rdi, kTravelMarkers);
    void *point = (void *)(uintptr_t)ctx->rsi;
    if (live(manager) && live(point) && CALL(GetId, kGetId, manager, NULL) == previews.manager) {
        const size_t at = find_preview(CALL(GetId, kGetId, point, NULL));
        if (at < previews.count) {
            rebuilding = true;
            forget_preview(manager, at);
            rebuilding = false;
        }
    }
    return 0;
}

static int SOS_CHEAT_SYSV capture_marker(SosCheatContext *ctx, SosCheatVector *vectors) {
    (void)vectors;
    if (!preview_capture || preview_capture->handler != (void *)(uintptr_t)ctx->rdi) return 0;
    preview_capture->marker = (void *)(uintptr_t)ctx->rsi;
    return 1;
}

static const PointBuild *find_build(const char *key) {
    for (size_t i = 0; key && i < sizeof(kPointBuilds) / sizeof(*kPointBuilds); ++i) {
        if (strcmp(key, kPointBuilds[i].key) == 0) return &kPointBuilds[i];
    }
    return NULL;
}

static bool has_fingerprint(const uint8_t *image, uint64_t size, SosCheatFunction method) {
    if (method.begin >= method.end || method.end > size) return false;
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (uint32_t i = method.begin; i < method.end; ++i) hash = (hash ^ image[i]) * UINT64_C(0x100000001b3);
    return hash == method.hash;
}

const char *sos_reveal_map_points_install(uint8_t *image, uint64_t size, const char *key, uint8_t *stubs, size_t capacity) {
    const PointBuild *build = find_build(key);
    if (!build || !image || size != build->size) return "unavailable (unsupported image)";
    const uintptr_t scratch = (uintptr_t)stubs, base = (uintptr_t)image;
    if (!stubs || capacity < SOS_REVEAL_MAP_POINT_STUB_BYTES || scratch < base || scratch - base < size ||
        scratch - base > INT32_MAX - SOS_REVEAL_MAP_POINT_STUB_BYTES) return "unavailable (stub space)";
    for (size_t i = 0; i < kMethodCount; ++i) {
        if (!has_fingerprint(image, size, build->methods[i])) return "unavailable (marker fingerprint mismatch)";
    }

    const uint32_t offsets[] = {build->methods[kOpen].begin, build->methods[kClose].begin, build->methods[kAdd].begin,
                                build->capture_temple, build->capture_save};
    const uint8_t original[][6] = {{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57}, {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57},
                                   {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57}, {0xe8, 0xa2, 0x2c, 0xff, 0xff},
                                   {0xe8, 0xa2, 0x2b, 0xff, 0xff}};
    const SosCheatHandler handlers[] = {after_open, after_close, before_add, capture_marker, capture_marker};
    SosCheatDetour detours[kHookCount];
    for (size_t i = 0; i < kHookCount; ++i) {
        const bool capture = i == kCaptureTemple || i == kCaptureSave;
        const uint8_t length = capture ? 5 : 6;
        const uint32_t at = offsets[i];
        if ((uint64_t)at + length > size || memcmp(image + at, original[i], length)) {
            return "unavailable (marker hook instruction differs)";
        }
        for (size_t j = 0; j < i; ++j) {
            if (at < offsets[j] + detours[j].length && offsets[j] < at + length) {
                return "unavailable (overlapping marker hooks)";
            }
        }
        SosCheatSite site = {.rva = at, .length = length, .executed = length, .rip_displacement = -1,
                             .relative_branch = capture};
        memcpy(site.original, original[i], length);
        uint8_t *stub = stubs + i * SOS_CHEAT_STUB_SIZE;
        if (!sos_cheat_stub_build(stub, SOS_CHEAT_STUB_SIZE, image, &site, handlers[i]) ||
            !sos_cheat_detour_prepare(&detours[i], image, &site, stub)) return "unavailable (marker detour)";
    }

    guest_build = build;
    guest_image = image;
    for (size_t i = 0; i < kHookCount; ++i) memcpy(detours[i].at, detours[i].patched, detours[i].length);
    return "enabled";
}
