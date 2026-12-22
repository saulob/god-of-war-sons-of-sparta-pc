#include <stdlib.h>

#include "guest_start.h"
#include "sos_guest_call.h"

static const void *test_address(unsigned method);
#define SOS_MAP_POINT_ADDRESS(method) test_address(method)
#include "../src/sos_reveal_map_points.c"

typedef struct {
    uint8_t fields[0x180];
    int32_t id;
    bool unlocked;
} Object;

static Object menu, manager, next_manager, travel, catalog, list, array, player, map, prefab;
static Object handler, tile_handler, tracker, points[5], flags[5], vanilla;
static Object authored_db, authored_list, authored_array, authored[3];
static Object markers[16], objects[16], sprites[16];
static Object *registered[5];
static unsigned created, destroyed, removed, dimmed, tracker_refreshes, failures, checks;
static bool has_map = true;
static int32_t unavailable_tile = 3;

static void check(bool ok, const char *label) {
    ++checks;
    if (!ok) {
        ++failures;
        printf("  [fail] %s\n", label);
    }
}

static void set_field(Object *object, size_t offset, void *value) {
    memcpy(object->fields + offset, &value, sizeof(value));
}

static void init(Object *object, int32_t id) {
    set_field(object, kNativeObject, object);
    object->id = id;
}

static bool SOS_CHEAT_SYSV has_map_view(void *unused, const void *method) {
    (void)unused; (void)method;
    return has_map;
}

static void *SOS_CHEAT_SYSV get_player(const void *method) { (void)method; return &player; }

#define MOCK_GET(name, value) \
    static void *SOS_CHEAT_SYSV name(void *object, const void *method) { (void)object; (void)method; return (value); }
MOCK_GET(get_map, &map)
MOCK_GET(get_catalog, &catalog)
MOCK_GET(get_flags, &flags)
MOCK_GET(get_flag_id, object)
MOCK_GET(get_game_object, field(object, 0x100))
#undef MOCK_GET

static int32_t SOS_CHEAT_SYSV get_id(void *object, const void *method) {
    (void)method;
    return ((Object *)object)->id;
}

static void *SOS_CHEAT_SYSV find_id(int32_t id, const void *method) {
    (void)method;
    if (id == manager.id) return &manager;
    if (id == next_manager.id) return &next_manager;
    for (unsigned i = 0; i < created; ++i) {
        if (markers[i].id == id && live(&markers[i])) return &markers[i];
    }
    return NULL;
}

static void *SOS_CHEAT_SYSV get_marker(void *ignored, void *point, const void *method) {
    (void)ignored; (void)method;
    return registered[(Object *)point - points];
}

static bool SOS_CHEAT_SYSV has_flag(void *ignored, void *flag, const void *method) {
    (void)ignored; (void)method;
    return ((Object *)flag)->unlocked;
}

static Vector3 SOS_CHEAT_SYSV get_position(void *ignored, void *point, const void *method) {
    (void)ignored; (void)method;
    return (Vector3){(float)(((Object *)point)->id - points[0].id), 0.0f, 0.0f};
}

static Vector2Int SOS_CHEAT_SYSV to_tile(void *ignored, Vector3 position, const void *method) {
    (void)ignored; (void)method;
    return (Vector2Int){(int32_t)position.x, 0};
}

static bool SOS_CHEAT_SYSV valid_tile(void *ignored, Vector2Int coordinate, bool visible, const void *method) {
    (void)ignored; (void)method;
    return !visible && coordinate.x != unavailable_tile;
}

static void *place(Vector3 position, int32_t kind) {
    if (created == sizeof(markers) / sizeof(*markers)) abort();
    const unsigned i = created++;
    init(&markers[i], 100 + (int32_t)i);
    init(&objects[i], 200 + (int32_t)i);
    init(&sprites[i], 300 + (int32_t)i);
    set_field(&markers[i], 0x100, &objects[i]);
    set_field(&markers[i], kSprite, &sprites[i]);
    check(number(&points[(int32_t)position.x], kDestination) == kind, "the game's category selects its own prefab");
    SosCheatContext ctx = {.rdi = (uintptr_t)&handler, .rsi = (uintptr_t)&markers[i]};
    check(capture_marker(&ctx, NULL) == 1, "the preview skips the travel handler registration");
    check(!field(&markers[i], kMarkerData), "the visual marker carries no FastTravelData");
    return &objects[i];
}

static void *SOS_CHEAT_SYSV place_temple(void *ignored, Vector3 position, const void *method) {
    (void)ignored; (void)method;
    return place(position, kTemple);
}

static void *SOS_CHEAT_SYSV place_save(void *ignored, Vector3 position, const void *method) {
    (void)ignored; (void)method;
    return place(position, kSavePoint);
}

static Color SOS_CHEAT_SYSV get_color(void *sprite, const void *method) {
    (void)sprite; (void)method;
    return (Color){1, 1, 1, 1};
}

static void SOS_CHEAT_SYSV set_color(void *sprite, Color color, const void *method) {
    (void)sprite; (void)method;
    if (color.a < 1.0f && color.a > 0.0f) ++dimmed;
}

static void SOS_CHEAT_SYSV set_active(void *object, bool activate, const void *method) {
    (void)method;
    ((Object *)object)->unlocked = !activate;
}

static void SOS_CHEAT_SYSV remove_marker(void *owner, void *marker, const void *method) {
    (void)method;
    check((owner == &manager || owner == &next_manager) && live(marker), "cleanup resolves the current marker identity");
    ++removed;
}

static void SOS_CHEAT_SYSV validate_authored(void *owner, void *who, const void *method) {
    (void)method;
    if (owner == &tracker && who == &player) ++tracker_refreshes;
}

static void SOS_CHEAT_SYSV destroy(void *object, const void *method) {
    (void)method;
    check(((Object *)object)->unlocked, "a retiring preview is hidden before Unity destroys it");
    const size_t i = (Object *)object - objects;
    set_field(&markers[i], kNativeObject, NULL);
    set_field(object, kNativeObject, NULL);
    ++destroyed;
}

#if defined(__x86_64__) || defined(_M_X64)
#define PASSED(fn) fn
#else
/* A veneer passes and returns the low half of xmm0 and xmm1: two floats each. */
typedef struct { double low, high; } FloatPair;

static FloatPair passed_get_position(void *a, void *b, const void *method) {
    const Vector3 v = get_position(a, b, method);
    FloatPair pair = {0, 0};
    memcpy(&pair, &v, sizeof(v));
    return pair;
}

static Vector3 passed_vector(double low, double high) {
    const FloatPair pair = {low, high};
    Vector3 v;
    memcpy(&v, &pair, sizeof(v));
    return v;
}

static Vector2Int passed_to_tile(void *a, double low, double high, const void *method) { return to_tile(a, passed_vector(low, high), method); }
static void *passed_place_temple(void *a, double low, double high, const void *method) { return place_temple(a, passed_vector(low, high), method); }
static void *passed_place_save(void *a, double low, double high, const void *method) { return place_save(a, passed_vector(low, high), method); }

static FloatPair passed_get_color(void *sprite, const void *method) {
    const Color color = get_color(sprite, method);
    FloatPair pair;
    memcpy(&pair, &color, sizeof(pair));
    return pair;
}

static void passed_set_color(void *sprite, double low, double high, const void *method) {
    const FloatPair pair = {low, high};
    Color color;
    memcpy(&color, &pair, sizeof(color));
    set_color(sprite, color, method);
}
#define PASSED(fn) passed_##fn
#endif

static const void *test_address(unsigned method) {
    static const void *const addresses[kMethodCount] = {
        [kGetMap] = (const void *)has_map_view, [kGetTilemap] = (const void *)get_map, [kGetPoints] = (const void *)get_catalog,
        [kGetPlayer] = (const void *)get_player, [kGetFlags] = (const void *)get_flags, [kFlagId] = (const void *)get_flag_id,
        [kGetId] = (const void *)get_id, [kFindId] = (const void *)find_id, [kGetMarker] = (const void *)get_marker,
        [kHasFlag] = (const void *)has_flag, [kGetPosition] = (const void *)PASSED(get_position), [kToTile] = (const void *)PASSED(to_tile),
        [kValidTile] = (const void *)valid_tile, [kPlaceTemple] = (const void *)PASSED(place_temple), [kPlaceSave] = (const void *)PASSED(place_save),
        [kGetObject] = (const void *)get_game_object, [kGetColor] = (const void *)PASSED(get_color), [kSetColor] = (const void *)PASSED(set_color),
        [kSetActive] = (const void *)set_active, [kRemoveMarker] = (const void *)remove_marker, [kDestroy] = (const void *)destroy,
        [kValidateAuthored] = (const void *)validate_authored,
    };
    if (!addresses[method]) abort();
    return (const void *)(uintptr_t)sos_guest_handler(addresses[method], "map point mock");
}

static void use_manager(Object *owner) {
    set_field(&menu, kMenuMarkers, owner);
    set_field(&travel, kTravelMarkers, owner);
    set_field(owner, kTravelHandler, &handler);
    set_field(owner, kManagerTileHandler, &tile_handler);
    set_field(owner, kTemplePrefab, &prefab);
    set_field(owner, kSavePrefab, &prefab);
}

static void load_catalog(void) {
    Object *const scene[] = {&menu, &manager, &next_manager, &travel, &map, &catalog, &player, &prefab, &vanilla};
    for (size_t i = 0; i < sizeof(scene) / sizeof(*scene); ++i) init(scene[i], 6 + (int32_t)i);
    use_manager(&manager);
    set_field(&menu, kMenuTravel, &travel);
    set_field(&menu, kMenuTracker, &tracker);
    map.fields[kMapInitialized] = 1;
    set_field(&catalog, kPointsList, &list);
    set_field(&list, kListItems, &array);
    const int32_t count = 6;
    const uint64_t capacity = 6;
    memcpy(list.fields + kListCount, &count, sizeof(count));
    memcpy(array.fields + kArrayLength, &capacity, sizeof(capacity));
    for (int32_t i = 0; i < 5; ++i) {
        init(&points[i], 30 + i);
        init(&flags[i], 40 + i);
        set_field(&points[i], kPointFlag, &flags[i]);
        const int32_t kind = i == 2 ? kTemple : kSavePoint;
        memcpy(points[i].fields + kDestination, &kind, sizeof(kind));
        set_field(&array, kArrayData + (size_t)i * sizeof(void *), &points[i]);
    }
    set_field(&array, kArrayData + 5 * sizeof(void *), &points[1]);
    flags[0].unlocked = flags[4].unlocked = true;
    registered[0] = &vanilla;
    init(&authored_db, 70);
    set_field(&tracker, kTrackerDatabase, &authored_db);
    set_field(&authored_db, kAuthoredList, &authored_list);
    set_field(&authored_list, kListItems, &authored_array);
    const int32_t authored_count = 3;
    const uint64_t authored_capacity = 3;
    memcpy(authored_list.fields + kListCount, &authored_count, sizeof(authored_count));
    memcpy(authored_array.fields + kArrayLength, &authored_capacity, sizeof(authored_capacity));
    const int32_t authored_types[] = {kNpc, kOlive, kMonument};
    for (size_t i = 0; i < sizeof(authored_types) / sizeof(*authored_types); ++i) {
        memcpy(authored[i].fields + kAuthoredType, &authored_types[i], sizeof(authored_types[i]));
        set_field(&authored_array, kArrayData + i * sizeof(void *), &authored[i]);
    }
}

int main(void) {
    if (!guest_start("Map points")) return 1;
    load_catalog();
    SosCheatContext map_context = {.rdi = (uintptr_t)&menu};
    SosCheatContext unlock_context = {.rdi = (uintptr_t)&travel, .rsi = (uintptr_t)&points[1]};
    check(capture_marker(&unlock_context, NULL) == 0, "normal marker tracking passes through");
    has_map = false;
    after_open(&map_context, NULL);
    check(created == 0 && tracker_refreshes == 0, "a mode with no map creates no markers");
    has_map = true;
    after_open(&map_context, NULL);
    check(created == 2 && dimmed == 2 && previews.count == 2, "only the locked valid save point and temple are previewed");
    check(tracker_refreshes == 1 && previews.summary.authored == 3 &&
          previews.summary.npc == 1 && previews.summary.olive == 1 && previews.summary.monument == 1,
          "map open refreshes the original tracker and counts its three authored POI categories");
    check(previews.summary.kind[kSavePoint].available == 1 && previews.summary.invalid == 1 &&
          previews.summary.duplicates == 1 && previews.summary.awaiting_original == 1, "counts classify all catalog entries");
    check(registered[0] == &vanilla && !registered[1] && !registered[2], "available markers keep their preview-independent state");
    after_open(&map_context, NULL);
    check(created == 2 && previews.count == 2, "repeated opens reuse both live previews");
    flags[1].unlocked = true;
    before_add(&unlock_context, NULL);
    check(destroyed == 1 && previews.count == 1 && !live(&objects[0]), "natural discovery removes the matching preview first");
    registered[1] = &vanilla;
    after_open(&map_context, NULL);
    check(created == 2 && previews.summary.kind[kSavePoint].available == 2, "the newly available save point stays native");
    after_close(&map_context, NULL);
    check(destroyed == 2 && previews.count == 0, "closing clears the remaining visual object");
    after_open(&map_context, NULL);
    use_manager(&next_manager);
    after_open(&map_context, NULL);
    check(created == 4 && destroyed == 3 && previews.count == 1, "a map manager change retires the previous live preview");
    after_close(&map_context, NULL);
    flags[1].unlocked = false;
    registered[1] = NULL;
    after_open(&map_context, NULL);
    check(previews.count == 2 && !flags[1].unlocked && !flags[2].unlocked && flags[0].unlocked,
          "reopening with another save uses its flags and never writes discovery");
    unavailable_tile = 2;
    after_open(&map_context, NULL);
    check(previews.count == 2 && previews.summary.kind[kTemple].shown == 0 &&
          previews.summary.kind[kSavePoint].shown == 2, "a region change retires a preview whose tile became unavailable");
    const unsigned before_scene = destroyed;
    set_field(&next_manager, kNativeObject, NULL);
    use_manager(&manager);
    after_open(&map_context, NULL);
    check(destroyed == before_scene + 2 && previews.count == 2,
          "a scene change retires leftover previews even when their old manager is gone");
    after_close(&map_context, NULL);
    check(created == destroyed && destroyed == removed + 2, "cleanup skips the destroyed manager and retires all previews");
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
