#include "sos_reveal_full_map.h"

#include <stddef.h>
#include <string.h>

enum { kCoverTile, kReportAltar, kMarkerDiscovery, kEditCount };

static const struct {
    size_t length;
    uint8_t bytes[5];
} kEdits[kEditCount] = {
    [kCoverTile] = {4, {0x31, 0xd2, 0x90, 0x90}},
    [kReportAltar] = {5, {0xb8, 0x01, 0x00, 0x00, 0x00}},
    [kMarkerDiscovery] = {5, {0xe9}},
};

typedef struct {
    uint32_t begin, end, offset;
    uint64_t hash;
    uint8_t original[5];
} MapPatch;

typedef struct {
    const char *key;
    uint64_t size;
    struct {
        uint32_t begin, end;
        uint64_t hash;
    } valid_tile;
    MapPatch patches[kEditCount];
} MapBuild;

static const MapBuild kBuilds[] = {
    {"CUSA57767-1.00", 168044704u, {0x4d987f0, 0x4d98911, UINT64_C(0x1354bada0345beed)}, {
        [kCoverTile] = {0x4da6470, 0x4da66a4, 0x4da65c8, UINT64_C(0x3e4eea7f01c66775), {0x49, 0x8b, 0x56, 0x58}},
        [kReportAltar] = {0x4dbf960, 0x4dbfb2f, 0x4dbfaba, UINT64_C(0x2aaa3ce5965b5195), {0xe8, 0x71, 0x00, 0x00, 0x00}},
        [kMarkerDiscovery] = {0x4f841f0, 0x4f844a5, 0x4f84480, UINT64_C(0x5d97cdc64dcb4509), {0xe9, 0x9b, 0x44, 0xe1, 0xff}},
    }},
    {"CUSA57767-1.01", 168046032u, {0x4da0080, 0x4da01a1, UINT64_C(0x02e3aba13ebbaef0)}, {
        [kCoverTile] = {0x4dadd00, 0x4dadf34, 0x4dade58, UINT64_C(0x65de4dd5967aa25f), {0x49, 0x8b, 0x56, 0x58}},
        [kReportAltar] = {0x4dc7210, 0x4dc73df, 0x4dc736a, UINT64_C(0x40409a12b44dedc0), {0xe8, 0x71, 0x00, 0x00, 0x00}},
        [kMarkerDiscovery] = {0x4f8c350, 0x4f8c605, 0x4f8c5e0, UINT64_C(0x10c2e06b4673dd9c), {0xe9, 0xcb, 0x3b, 0xe1, 0xff}},
    }},
};

static const MapBuild *find_build(const char *key) {
    for (size_t i = 0; key && i < sizeof(kBuilds) / sizeof(*kBuilds); ++i)
        if (strcmp(key, kBuilds[i].key) == 0) return &kBuilds[i];
    return NULL;
}

static uint64_t fnv1a(const uint8_t *bytes, size_t length) {
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < length; ++i) hash = (hash ^ bytes[i]) * UINT64_C(0x100000001b3);
    return hash;
}

const char *sos_reveal_full_map_apply(uint8_t *image, uint64_t size, const char *build, int enabled) {
    if (!enabled) return "off";
    const MapBuild *profile = find_build(build);
    if (!profile) return "unavailable (unsupported build)";
    if (!image || size != profile->size) return "unavailable (build fingerprint mismatch)";
    const uint32_t valid_tile = profile->valid_tile.begin;
    uint32_t previous_end = profile->valid_tile.end;
    if (valid_tile >= previous_end || previous_end > size)
        return "unavailable (invalid patch ranges)";
    if (fnv1a(image + valid_tile, previous_end - valid_tile) != profile->valid_tile.hash)
        return "unavailable (build fingerprint mismatch)";
    for (size_t i = 0; i < kEditCount; ++i) {
        const MapPatch *patch = &profile->patches[i];
        const size_t length = kEdits[i].length;
        if (patch->begin < previous_end || patch->offset < patch->begin || (uint64_t)patch->offset + length > patch->end ||
            patch->end > size)
            return "unavailable (invalid patch ranges)";
        if (memcmp(image + patch->offset, patch->original, length) != 0)
            return "unavailable (original map instruction differs)";
        if (fnv1a(image + patch->begin, patch->end - patch->begin) != patch->hash)
            return "unavailable (build fingerprint mismatch)";
        previous_end = patch->end;
    }

    /* The evaluator already passes false in edx. The tile check ignores the trailing MethodInfo. */
    const int64_t displacement = (int64_t)valid_tile - profile->patches[kMarkerDiscovery].offset - 5;
    if (displacement < INT32_MIN || displacement > INT32_MAX)
        return "unavailable (invalid patch ranges)";
    const int32_t rel32 = (int32_t)displacement;
    uint8_t marker_jump[5] = {kEdits[kMarkerDiscovery].bytes[0]};
    memcpy(marker_jump + 1, &rel32, sizeof(rel32));

    /* All edits are validated before the first write and before any guest code runs. */
    for (size_t i = 0; i < kEditCount; ++i) {
        const uint8_t *bytes = i == kMarkerDiscovery ? marker_jump : kEdits[i].bytes;
        memcpy(image + profile->patches[i].offset, bytes, kEdits[i].length);
    }
    return "enabled";
}
