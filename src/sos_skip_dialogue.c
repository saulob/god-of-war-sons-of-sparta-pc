#define _POSIX_C_SOURCE 200809L
#include "sos_skip_dialogue.h"
#include "dcpgpu.h"
#include "runtime.h"
#include "guest_cpu.h"

#include <math.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum {
    Initialize, Close, StartSubtitle, Finish, Responses, Update, UpdateReturn, Voice, Tick, SceneChange, SceneUnload, SaveLoad,
    Title, Destroy, MenuOpen, MenuClose, ConversationMixer, ContinueMixer, GraphStop, BeforeContinue,
    AfterBroadcast, TimelineEvaluate, HookCount
};

enum {
    ControllerView = 0x18, ControllerActive = 0x28, ViewSequencer = 0x38, ViewLastSubtitle = 0x58,
    ViewWait = 0x78, ViewNotify = 0x79, ViewResponseSequence = 0x7a, SubtitleSequence = 0x28,
    SubtitleEntry = 0x38, EntryId = 0x10, EntryConversation = 0x20, IteratorState = 0x10,
    IteratorCommand = 0x20, CommandSequencer = 0x28, ObjectNative = 0x10,
    StringLength = 0x10, StringChars = 0x14, ListSize = 0x18, MenuOpenList = 0x20
};

enum {
    ClassName = 0x10, ClassNamespace = 0x18, ClassParent = 0x58, ListItems = 0x10, ArrayLength = 0x18, ArrayItems = 0x20,
    TimelineTree = 0x10, TreeEntries = 0x10, TreeEntrySize = 24, TreeEntryItem = 0x10,
    RuntimeClipSource = 0x18, RuntimeClipPlayable = 0x20, ClipStart = 0x18, ClipAsset = 0x28, ClipDuration = 0x30,
    InvokerModule = 0x18, InvokerOverrideName = 0x20, InvokerOverrideDefault = 0x28,
    BehaviourTarget = 0x20, BehaviourOwner = 0x28, ModuleActivates = 0x10, ModuleListItems = 0x10,
    EnableInvokerModules = 0x20, EnableInvokerOnEnable = 0x38
};

typedef struct {
    const char *key;
    uint64_t size;
    SosCheatSite hooks[HookCount];
    SosCheatFunction click, pause, resolve;
    SosCheatRange scripted[10];
} Profile;

#define CODE(first, last, hash) {first, last, UINT64_C(hash)}
#define HOOK(first, last, at, hash, displacement, ...)                                               \
    {.rva = at, .length = sizeof((uint8_t[]){__VA_ARGS__}), .executed = sizeof((uint8_t[]){__VA_ARGS__}), \
     .rip_displacement = displacement, .original = {__VA_ARGS__}, .method = {first, last},             \
     .method_hash = UINT64_C(hash)}
#define EPILOGUE(first, last, at, hash) \
    {.rva = at, .length = 5, .executed = 3, .rip_displacement = -1, .original = {0x5b, 0x5d, 0xc3, 0, 0}, \
     .method = {first, last}, .method_hash = UINT64_C(hash)}
static const Profile profiles[] = {
#include "sos_skip_dialogue_sites.h"
};
#undef EPILOGUE
#undef HOOK
#undef CODE

_Static_assert(SOS_SKIP_DIALOGUE_STUB_BYTES == HookCount * SOS_CHEAT_STUB_SIZE, "dialogue hook space");

typedef struct {
    uintptr_t pointer;
    uint32_t version, padding;
} Handle;

_Static_assert(sizeof(Handle) == 16 && offsetof(Handle, version) == 8, "guest playable layout");

typedef struct {
    bool(ABI *handle_valid)(const Handle *);
    void(ABI *get_graph)(const Handle *, Handle *);
    bool(ABI *graph_valid)(const Handle *);
    bool(ABI *graph_playing)(const Handle *);
    int(ABI *root_count)(const Handle *);
    void(ABI *get_root)(const Handle *, int, Handle *);
    uintptr_t(ABI *get_resolver)(const Handle *);
    double(ABI *get_speed)(const Handle *);
    void(ABI *set_speed)(const Handle *, double);
    double(ABI *get_duration)(const Handle *);
    void(ABI *director_graph)(uintptr_t, Handle *);
    double(ABI *get_time)(const Handle *);
    double(ABI *director_time)(uintptr_t);
    uintptr_t(ABI *get_script)(const Handle *);
    uintptr_t(ABI *reference)(uintptr_t, const int32_t *, bool *);
    int(ABI *component_count)(uintptr_t);
    uintptr_t(ABI *component_at)(uintptr_t, int);
    uintptr_t(ABI *playable_asset)(uintptr_t);
    uintptr_t(ABI *object_name)(uintptr_t);
} Playables;

typedef struct {
    uintptr_t controller, view;
    Handle origin;
} Conversation;

typedef struct {
    uintptr_t view, subtitle, sequencer;
    int32_t conversation, entry;
    bool spoken;
} Line;

typedef struct {
    uintptr_t object;
    Handle playable;
    uint64_t seen;
} Mixer;

typedef struct {
    Handle graph, root, mixer;
    uintptr_t director, mixer_object;
    double duration;
} Playback;

typedef struct {
    Line line;
    Playback playback;
    uintptr_t controller, return_slot;
    const char *rejected;
    uint64_t line_generation;
    bool dispatched, finished, invalidated, waited, closed;
} ManualAdvance;

typedef struct {
    double start, end;
} GameplayClip;

enum { MaxGameplayClips = 256 };

/* The clips of a timeline that run game code, and the part of it whose result depends on real time. */
typedef struct {
    GameplayClip clips[MaxGameplayClips];
    unsigned count;
    double hold_start, hold_end;
    const char *hold_cause;
} Pacing;

typedef struct {
    Playback playback;
    uintptr_t controller, mixer_frame;
    uint64_t deadline;
    int32_t conversation, entry;
    unsigned pending;
    double original_speed, applied_speed, initial_time, last_time, frame;
    bool active, source_closed, consumed_in_frame, held, evaluated;
} Acceleration;

static struct {
    const Profile *profile;
    uint8_t *image;
    bool(ABI *paused)(const void *);
    uintptr_t(ABI *resolve)(const char *);
    int playables_state;
    Playables api;
    Conversation conversations[8];
    Mixer mixers[8];
    uint64_t mixer_overflow;
    bool conversation_overflow, menu_open;
    uintptr_t origin_frame;
    Handle origin_playable;
    Line line;
    ManualAdvance manual;
    Acceleration acceleration;
    Pacing pacing;
    Playback observed;
    double observed_time;
    uint64_t generation;
} game;

#if defined(__x86_64__) || defined(_M_X64)
#define PLAY(field, ...) game.api.field(__VA_ARGS__)
#define GAME_CALL(field, ...) game.field(__VA_ARGS__)
#else
/* ARM64: the Playables and Director bindings run under FEX; doubles travel in xmm0. */
#define PLAY(field, ...) play_##field((uintptr_t)game.api.field, __VA_ARGS__)
#define GAME_CALL(field, ...) game_##field((uintptr_t)game.field, __VA_ARGS__)
#define ARG(x) ((uint64_t)(uintptr_t)(x))
static uint64_t ints(uintptr_t fn, const uint64_t *args, unsigned count) { return guest_call(fn, args, count); }
static double real(uintptr_t fn, const uint64_t *args, unsigned count) {
    uint64_t xmm[2];
    guest_call_full(fn, args, count, NULL, 0, xmm);
    double value;
    memcpy(&value, &xmm[0], sizeof(value));
    return value;
}
static bool play_handle_valid(uintptr_t fn, const Handle *h) { return (ints(fn, (uint64_t[]){ARG(h)}, 1) & 0xff) != 0; }
static void play_get_graph(uintptr_t fn, const Handle *h, Handle *out) { ints(fn, (uint64_t[]){ARG(h), ARG(out)}, 2); }
static bool play_graph_valid(uintptr_t fn, const Handle *h) { return (ints(fn, (uint64_t[]){ARG(h)}, 1) & 0xff) != 0; }
static bool play_graph_playing(uintptr_t fn, const Handle *h) { return (ints(fn, (uint64_t[]){ARG(h)}, 1) & 0xff) != 0; }
static int play_root_count(uintptr_t fn, const Handle *h) { return (int)ints(fn, (uint64_t[]){ARG(h)}, 1); }
static void play_get_root(uintptr_t fn, const Handle *h, int index, Handle *out) {
    ints(fn, (uint64_t[]){ARG(h), (uint64_t)(int64_t)index, ARG(out)}, 3);
}
static uintptr_t play_get_resolver(uintptr_t fn, const Handle *h) { return (uintptr_t)ints(fn, (uint64_t[]){ARG(h)}, 1); }
static double play_get_speed(uintptr_t fn, const Handle *h) { return real(fn, (uint64_t[]){ARG(h)}, 1); }
static void play_set_speed(uintptr_t fn, const Handle *h, double speed) {
    uint64_t xmm;
    memcpy(&xmm, &speed, sizeof(xmm));
    guest_call_full(fn, (uint64_t[]){ARG(h)}, 1, &xmm, 1, NULL);
}
static double play_get_duration(uintptr_t fn, const Handle *h) { return real(fn, (uint64_t[]){ARG(h)}, 1); }
static void play_director_graph(uintptr_t fn, uintptr_t director, Handle *out) { ints(fn, (uint64_t[]){director, ARG(out)}, 2); }
static double play_get_time(uintptr_t fn, const Handle *h) { return real(fn, (uint64_t[]){ARG(h)}, 1); }
static double play_director_time(uintptr_t fn, uintptr_t director) { return real(fn, (uint64_t[]){director}, 1); }
static uintptr_t play_get_script(uintptr_t fn, const Handle *h) { return (uintptr_t)ints(fn, (uint64_t[]){ARG(h)}, 1); }
static uintptr_t play_reference(uintptr_t fn, uintptr_t director, const int32_t *name, bool *valid) {
    return (uintptr_t)ints(fn, (uint64_t[]){director, ARG(name), ARG(valid)}, 3);
}
static int play_component_count(uintptr_t fn, uintptr_t object) { return (int)ints(fn, (uint64_t[]){object}, 1); }
static uintptr_t play_component_at(uintptr_t fn, uintptr_t object, int index) {
    return (uintptr_t)ints(fn, (uint64_t[]){object, (uint64_t)(int64_t)index}, 2);
}
static uintptr_t play_playable_asset(uintptr_t fn, uintptr_t director) { return (uintptr_t)ints(fn, (uint64_t[]){director}, 1); }
static uintptr_t play_object_name(uintptr_t fn, uintptr_t object) { return (uintptr_t)ints(fn, (uint64_t[]){object}, 1); }
static bool game_paused(uintptr_t fn, const void *method) { return (ints(fn, (uint64_t[]){ARG(method)}, 1) & 0xff) != 0; }
static uintptr_t game_resolve(uintptr_t fn, const char *name) { return (uintptr_t)ints(fn, (uint64_t[]){ARG(name)}, 1); }
#endif

enum { LineActive = 1, Requested = 2, MailboxStep = 4, TimeoutMs = 3000, RecentMs = 1000 };
static const double scene_speed = 10.0, minimum_duration = 15.0;
static const double first_frame = 1.0 / 30, frame_margin = 2.0, clip_epsilon = 0.001;
static atomic_uint skips_used;

unsigned sos_skip_dialogue_uses(void) { return atomic_load(&skips_used); }

static const char *const hook_names[HookCount] = {
    "ConversationController.Initialize", "ConversationController.Close", "ConversationView.StartSubtitle",
    "ConversationController.OnFinishedSubtitle", "ConversationView.StartResponses", "ConversationView.Update",
    "ConversationView.Update return", "FMODWait", "Subsystem tick", "scene change", "scene unload", "save load",
    "title menu", "DialogueSystemController.OnDestroy", "menu open", "menu close", "ConversationMixer",
    "ContinueConversationMixer", "mixer graph stop", "before continue", "after continue", "timeline evaluate",
};
/* The hooks that carry a skip; the others only end one. */
static const unsigned logged_hooks = 1u << Initialize | 1u << StartSubtitle | 1u << Update | 1u << UpdateReturn | 1u << Finish |
                                     1u << ConversationMixer | 1u << ContinueMixer | 1u << BeforeContinue;

enum { OriginCount = 3 };
static const char *const origin_names[OriginCount] = {"keyboard", "gamepad", "on-screen controller"};
static struct {
    atomic_uint_fast64_t runs[HookCount];
    atomic_uint presses[OriginCount], blocked, no_line, lines, requests, rejected, skipped, scenes;
} activity;

static bool first(atomic_uint *count) { return atomic_fetch_add_explicit(count, 1, memory_order_relaxed) == 0; }

static void note_run(unsigned hook) {
    if (atomic_fetch_add_explicit(&activity.runs[hook], 1, memory_order_relaxed) == 0 && (logged_hooks >> hook & 1u))
        printf("Skip Dialogue: %s hook executed\n", hook_names[hook]);
}

static void note_presses(int pressed, int blocked, bool line) {
    if (!pressed) return;
    for (int i = 0; i < OriginCount; ++i)
        if ((pressed >> i & 1) && first(&activity.presses[i]))
            printf("Skip Dialogue: button first pressed on the %s\n", origin_names[i]);
    if (blocked) {
        if (first(&activity.blocked)) printf("Skip Dialogue: press ignored (an overlay, the focus or a button held since one)\n");
    } else if (!line && first(&activity.no_line)) {
        printf("Skip Dialogue: press ignored (no spoken line active)\n");
    }
}

void sos_skip_dialogue_report(void) {
#define TOTAL(field) atomic_load_explicit(&activity.field, memory_order_relaxed)
    unsigned hooks = 0;
    for (unsigned i = 0; i < HookCount; ++i) hooks += TOTAL(runs[i]) != 0;
    printf("Skip Dialogue: presses keyboard=%u gamepad=%u on-screen=%u (blocked=%u, no spoken line=%u), spoken lines=%u, "
           "requests=%u, skipped=%u, rejected=%u, fast forwards=%u, hooks run=%u/%d\n",
           TOTAL(presses[0]), TOTAL(presses[1]), TOTAL(presses[2]), TOTAL(blocked), TOTAL(no_line), TOTAL(lines),
           TOTAL(requests), TOTAL(skipped), TOTAL(rejected), TOTAL(scenes), hooks, HookCount);
#undef TOTAL
}

/* At most one line per scene that had a spoken line; a process killed by Android never reaches the exit report. */
static void report_scene(void) {
    static unsigned reported;
    const unsigned lines = atomic_load_explicit(&activity.lines, memory_order_relaxed);
    if (lines == reported) return;
    reported = lines;
    sos_skip_dialogue_report();
}

static void reject(const char *reason) {
    atomic_fetch_add_explicit(&activity.rejected, 1, memory_order_relaxed);
    printf("Skip Dialogue: request rejected (%s)\n", reason);
}
static atomic_uint_fast64_t mailbox;
static atomic_bool input_blocked;
static atomic_uint input_focus;
static _Thread_local bool game_thread;
static struct {
    bool released, sampled;
    int down;
    uint64_t source;
} input;

static uint64_t monotonic_ms(void) {
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (uint64_t)time.tv_sec * 1000 + (uint64_t)time.tv_nsec / 1000000;
}

static uintptr_t pointer_field(uintptr_t object, size_t offset) {
    uintptr_t value = 0;
    if (object) memcpy(&value, (const void *)(object + offset), sizeof(value));
    return value;
}

static int32_t int_field(uintptr_t object, size_t offset) {
    int32_t value = -1;
    if (object) memcpy(&value, (const void *)(object + offset), sizeof(value));
    return value;
}

static double double_field(uintptr_t object, size_t offset) {
    double value = NAN;
    if (object) memcpy(&value, (const void *)(object + offset), sizeof(value));
    return value;
}

static bool flag(uintptr_t object, size_t offset) {
    return object && *(const uint8_t *)(object + offset) != 0;
}

static bool string_matches(uintptr_t string, const char *text, bool exact) {
    const int32_t length = int_field(string, StringLength);
    const int32_t count = (int32_t)strlen(text);
    if (length < count || length > 16384 || (exact && length != count)) return false;
    const uint16_t *chars = (const uint16_t *)(string + StringChars);
    for (int32_t start = 0; start <= length - count; ++start) {
        int32_t i = 0;
        while (i < count && chars[start + i] == (uint8_t)text[i]) ++i;
        if (i == count) return true;
    }
    return false;
}

void sos_skip_dialogue_input(int down, int blocked, uint64_t source) {
    const bool changed = input.sampled && source != input.source;
    input.source = source;
    input.sampled = true;
    uint_fast64_t state = atomic_load(&mailbox);
    note_presses(down & ~input.down, blocked, (state & LineActive) != 0);
    input.down = down;
    atomic_store_explicit(&input_focus, (uint32_t)(source >> 32), memory_order_relaxed);
    atomic_store_explicit(&input_blocked, blocked != 0, memory_order_relaxed);
    if (blocked || changed) {
        input.released = !blocked && !down;
        atomic_fetch_and(&mailbox, ~(uint_fast64_t)Requested);
        return;
    }
    if (!down) {
        input.released = true;
        return;
    }
    if (!input.released) return;
    input.released = false;
    // The same generation must still be active when the input thread publishes.
    if ((state & (LineActive | Requested)) == LineActive &&
        atomic_compare_exchange_strong(&mailbox, &state, state | Requested))
        atomic_fetch_add_explicit(&activity.requests, 1, memory_order_relaxed);
}

static bool input_available(void) {
    const uint32_t focus = dcpgpu_input_focus();
    return (focus & 1u) && focus == atomic_load_explicit(&input_focus, memory_order_relaxed) &&
           !atomic_load_explicit(&input_blocked, memory_order_relaxed) && !dcpgpu_overlay_captures_input();
}

static void set_line(Line line) {
    game.line = line;
    game.generation += MailboxStep;
    if (line.spoken) atomic_fetch_add_explicit(&activity.lines, 1, memory_order_relaxed);
    atomic_store(&mailbox, game.generation | (line.spoken ? LineActive : 0));
}

static bool same_handle(Handle a, Handle b) {
    return a.pointer == b.pointer && a.version == b.version;
}

static bool get_graph(Handle playable, Handle *graph) {
    if (!playable.pointer || !PLAY(handle_valid, &playable)) return false;
    *graph = (Handle){0};
    PLAY(get_graph, &playable, graph);
    return graph->pointer && PLAY(graph_valid, graph);
}

static bool ready_playables(void) {
    if (game.playables_state) return game.playables_state > 0;
    if (!game.resolve) return false;
#define GRAPH "UnityEngine.Playables.PlayableGraph"
#define HANDLE "UnityEngine.Playables.PlayableHandle"
#define DIRECTOR "UnityEngine.Playables.PlayableDirector"
#define RESOLVE(field, name) do {                                                                               \
    game.api.field = (__typeof__(game.api.field))GAME_CALL(resolve, name);                                              \
    if (!game.api.field) {                                                                                      \
        game.playables_state = -1;                                                                             \
        printf("Cutscene Fast Forward: unavailable (internal call %s)\n", name);                               \
        return false;                                                                                         \
    }                                                                                                        \
} while (0)
    RESOLVE(handle_valid, HANDLE "::IsValid_Injected(" HANDLE "&)");
    RESOLVE(get_graph, HANDLE "::GetGraph_Injected(" HANDLE "&," GRAPH "&)");
    RESOLVE(graph_valid, GRAPH "::IsValid_Injected(" GRAPH "&)");
    RESOLVE(graph_playing, GRAPH "::IsPlaying_Injected(" GRAPH "&)");
    RESOLVE(root_count, GRAPH "::GetRootPlayableCount_Injected(" GRAPH "&)");
    RESOLVE(get_root, GRAPH "::GetRootPlayableInternal_Injected(" GRAPH "&,System.Int32," HANDLE "&)");
    RESOLVE(get_resolver, GRAPH "::GetResolver_Injected(" GRAPH "&)");
    RESOLVE(get_speed, HANDLE "::GetSpeed_Injected(" HANDLE "&)");
    RESOLVE(set_speed, HANDLE "::SetSpeed_Injected(" HANDLE "&,System.Double)");
    RESOLVE(get_duration, HANDLE "::GetDuration_Injected(" HANDLE "&)");
    RESOLVE(director_graph, DIRECTOR "::GetGraphHandle_Injected(" GRAPH "&)");
    RESOLVE(get_time, HANDLE "::GetTime_Injected(" HANDLE "&)");
    RESOLVE(get_script, HANDLE "::GetScriptInstance_Injected(" HANDLE "&)");
    RESOLVE(reference, DIRECTOR "::GetReferenceValue_Injected(UnityEngine.PropertyName&,System.Boolean&)");
    RESOLVE(component_count, "UnityEngine.GameObject::GetComponentCount()");
    RESOLVE(component_at, "UnityEngine.GameObject::QueryComponentAtIndex(System.Int32)");
    game.api.director_time = (__typeof__(game.api.director_time))GAME_CALL(resolve, DIRECTOR "::get_time()");
    game.api.playable_asset = (__typeof__(game.api.playable_asset))GAME_CALL(resolve, DIRECTOR "::Internal_GetPlayableAsset()");
    game.api.object_name = (__typeof__(game.api.object_name))GAME_CALL(resolve, "UnityEngine.Object::GetName(UnityEngine.Object)");
#undef RESOLVE
#undef DIRECTOR
#undef HANDLE
#undef GRAPH
    game.playables_state = 1;
    printf("Cutscene Fast Forward: playable API ready\n");
    return true;
}

static bool playback_root_valid(const Playback *playback) {
    Handle graph;
    return get_graph(playback->root, &graph) && same_handle(graph, playback->graph);
}

static double director_time(const Playback *playback) {
    if (!game.api.director_time || !PLAY(graph_valid, &playback->graph)) return NAN;
    const uintptr_t director = PLAY(get_resolver, &playback->graph);
    if (director != playback->director || !pointer_field(director, ObjectNative)) return NAN;
    return PLAY(director_time, director);
}

static void restore_speed(const char *reason) {
    if (!game.acceleration.active) return;
    const Acceleration scene = game.acceleration;
    game.acceleration = (Acceleration){0};
    if (!playback_root_valid(&scene.playback)) {
        printf("Cutscene Fast Forward: ended (%s, invalid root handle)\n", reason);
        return;
    }
    const double current = PLAY(get_speed, &scene.playback.root);
    if (current != scene.applied_speed) {
        printf("Cutscene Fast Forward: ended (%s, current speed=%.3gx)\n", reason, current);
        return;
    }
    const double time = PLAY(get_time, &scene.playback.root);
    game.observed_time = isfinite(time) ? time : scene.last_time;
    PLAY(set_speed, &scene.playback.root, scene.original_speed);
    printf("Cutscene Fast Forward: original speed restored (%.3gx, %s, root %.3fs -> %.3fs, director %.3fs, pending=%u)\n",
           scene.original_speed, reason, scene.initial_time, game.observed_time, director_time(&scene.playback),
           scene.pending);
}

static void invalidate_advance(void) {
    if (!game.manual.return_slot || game.manual.invalidated) return;
    game.manual.invalidated = true;
}

static bool timeline_still_playing(const Playback *playback);

static void check_acceleration(uint64_t now) {
    const Playback *playback = &game.acceleration.playback;
    Handle mixer_graph;
    if (!game.acceleration.active) return;
    if (now >= game.acceleration.deadline) {
        restore_speed("timeout");
    } else if (!playback_root_valid(playback) || !timeline_still_playing(playback) ||
               !get_graph(playback->mixer, &mixer_graph) || !same_handle(mixer_graph, playback->graph))
        restore_speed("graph stopped or invalid");
    else if (PLAY(get_speed, &playback->root) != game.acceleration.applied_speed)
        restore_speed("speed changed by game");
    else if (game.menu_open || !input_available() || GAME_CALL(paused, NULL))
        restore_speed("input paused");
}

static void reset_context(const char *reason) {
    restore_speed(reason);
    report_scene();
    game.observed = (Playback){0};
    memset(game.conversations, 0, sizeof(game.conversations));
    memset(game.mixers, 0, sizeof(game.mixers));
    game.conversation_overflow = false;
    game.mixer_overflow = 0;
    game.origin_frame = 0;
    invalidate_advance();
    set_line((Line){0});
}

static Conversation *conversation_for(uintptr_t view) {
    Conversation *found = NULL;
    for (size_t i = 0; i < sizeof(game.conversations) / sizeof(*game.conversations); ++i) {
        Conversation *entry = &game.conversations[i];
        if (entry->controller && entry->view == view) {
            if (found) return NULL;
            found = entry;
        }
    }
    return found;
}

static bool unique_conversation(const Conversation *owner) {
    if (!owner || game.conversation_overflow) return false;
    for (size_t i = 0; i < sizeof(game.conversations) / sizeof(*game.conversations); ++i)
        if (&game.conversations[i] != owner && game.conversations[i].controller) return false;
    return true;
}

static bool live_line(const Conversation *owner, const Line *line) {
    return owner && owner->view == line->view && flag(owner->controller, ControllerActive) &&
           pointer_field(owner->controller, ControllerView) == line->view &&
           pointer_field(line->view, ViewLastSubtitle) == line->subtitle &&
           flag(line->view, ViewNotify) && !flag(line->view, ViewResponseSequence);
}

static bool recent(uint64_t now, uint64_t seen) {
    return seen && now - seen <= RecentMs;
}

static bool timeline_still_playing(const Playback *playback) {
    Handle root = {0}, graph = {0};
    const uintptr_t director = PLAY(get_resolver, &playback->graph);
    if (!director || director != playback->director || !pointer_field(director, ObjectNative) ||
        !PLAY(graph_playing, &playback->graph) || PLAY(root_count, &playback->graph) != 1) return false;
    PLAY(director_graph, director, &graph);
    PLAY(get_root, &playback->graph, 0, &root);
    return same_handle(graph, playback->graph) && same_handle(root, playback->root) && playback_root_valid(playback);
}

static const char *classify_playback(const Conversation *owner, uint64_t now, Playback *result) {
    if (!owner) return "conversation owner absent";
    if (!owner->origin.pointer) return "conversation owner has no ConversationMixer";
    if (!ready_playables()) return "internal calls unavailable";
    if (!PLAY(handle_valid, &owner->origin)) return "ConversationMixer handle invalid";
    PLAY(get_graph, &owner->origin, &result->graph);
    if (!result->graph.pointer || !PLAY(graph_valid, &result->graph)) return "graph invalid";
    if (!PLAY(graph_playing, &result->graph)) return "graph stopped";
    const int roots = PLAY(root_count, &result->graph);
    if (roots != 1) {
        printf("Cutscene Fast Forward: graph playing, root count=%d\n", roots);
        return "expected exactly one root";
    }
    PLAY(get_root, &result->graph, 0, &result->root);
    if (!playback_root_valid(result)) return "root handle invalid";
    result->director = PLAY(get_resolver, &result->graph);
    if (!result->director || !pointer_field(result->director, ObjectNative)) return "director absent or destroyed";
    Handle graph = {0};
    PLAY(director_graph, result->director, &graph);
    if (!same_handle(graph, result->graph)) return "director graph differs";
    if (recent(now, game.mixer_overflow)) return "continue mixer registry saturated";
    unsigned candidates = 0;
    for (size_t i = 0; i < sizeof(game.mixers) / sizeof(*game.mixers); ++i) {
        const Mixer *mixer = &game.mixers[i];
        if (!recent(now, mixer->seen) || !get_graph(mixer->playable, &graph) ||
            !same_handle(graph, result->graph)) continue;
        ++candidates;
        result->mixer = mixer->playable;
        result->mixer_object = mixer->object;
    }
    if (candidates != 1) {
        printf("Cutscene Fast Forward: graph playing, roots=1, director present, continue mixers=%u\n", candidates);
        return "expected exactly one recent ContinueConversationMixer";
    }
    const double speed = PLAY(get_speed, &result->root);
    result->duration = PLAY(get_duration, &result->root);
    if (!isfinite(result->duration) || result->duration < minimum_duration) return "root duration below 15s or invalid";
    if (!isfinite(speed) || speed <= 0) return "invalid root speed";
    return NULL;
}

static double least(double a, double b) { return a < b ? a : b; }
static double most(double a, double b) { return a > b ? a : b; }

static bool class_text_is(uintptr_t type, size_t field, const char *text) {
    const char *value = (const char *)pointer_field(type, field);
    return value && !strcmp(value, text);
}

static bool instance_of(uintptr_t object, const char *name) {
    uintptr_t type = pointer_field(object, 0);
    for (unsigned depth = 0; type && depth < 16; ++depth, type = pointer_field(type, ClassParent))
        if (class_text_is(type, ClassName, name)) return true;
    return false;
}

static bool alive(uintptr_t object) { return pointer_field(object, ObjectNative) != 0; }

static const char *real_time_modules(uintptr_t array, unsigned depth);

/* Forces and coroutines advance with the game's clock, not with the timeline's. */
static const char *real_time_module(uintptr_t module, unsigned depth) {
    const uintptr_t type = pointer_field(module, 0);
    if (!type) return NULL;
    if (class_text_is(type, ClassNamespace, "EventModules.PhysicsEventModules") ||
        class_text_is(type, ClassName, "EventModule_RunCoroutineModule") ||
        class_text_is(type, ClassName, "EventModule_DoCineMovement")) return (const char *)pointer_field(type, ClassName);
    if (class_text_is(type, ClassName, "EventModule_ModuleList"))
        return real_time_modules(pointer_field(module, ModuleListItems), depth);
    return NULL;
}

static const char *real_time_modules(uintptr_t array, unsigned depth) {
    const int32_t count = array ? int_field(array, ArrayLength) : 0;
    for (int32_t i = 0; depth < 4 && i < count && i < 64; ++i) {
        const char *cause = real_time_module(pointer_field(array, ArrayItems + (size_t)i * sizeof(uintptr_t)), depth + 1);
        if (cause) return cause;
    }
    return NULL;
}

/* The game's own order: the clip's override, then the track's binding, then the director's object. */
static uintptr_t clip_target(uintptr_t asset, uintptr_t behaviour, uintptr_t director) {
    const int32_t name = int_field(asset, InvokerOverrideName);
    bool valid = false;
    uintptr_t target = name ? PLAY(reference, director, &name, &valid) : 0;
    if (!valid || !alive(target)) target = pointer_field(asset, InvokerOverrideDefault);
    if (!alive(target)) target = pointer_field(behaviour, BehaviourTarget);
    if (!alive(target)) target = pointer_field(behaviour, BehaviourOwner);
    return alive(target) ? target : 0;
}

static const char *real_time_clip(uintptr_t asset, uintptr_t behaviour, uintptr_t director) {
    const uintptr_t module = pointer_field(asset, InvokerModule);
    const char *cause = real_time_module(module, 0);
    if (cause || !instance_of(module, "EventModule_SetGameObjectActive") || !flag(module, ModuleActivates)) return cause;
    const uintptr_t target = clip_target(asset, behaviour, director);
    const int count = target ? PLAY(component_count, target) : 0;
    for (int i = 0; i < count && !cause; ++i) {
        const uintptr_t component = PLAY(component_at, target, i);
        if (instance_of(component, "ApplyForceToEntity")) cause = "ApplyForceToEntity";
        else if (instance_of(component, "EventModuleInvoker") && flag(component, EnableInvokerOnEnable))
            cause = real_time_modules(pointer_field(component, EnableInvokerModules), 0);
    }
    return cause;
}

/* Overlapping clips are one authored beat; the gap to the next one is the time the game gave its movement to finish. */
static void widen_hold(Pacing *pacing) {
    for (bool changed = true; changed;) {
        changed = false;
        for (unsigned i = 0; i < pacing->count; ++i) {
            const GameplayClip clip = pacing->clips[i];
            if (clip.start > pacing->hold_end + clip_epsilon || clip.end < pacing->hold_start - clip_epsilon) continue;
            if (clip.start < pacing->hold_start) { pacing->hold_start = clip.start; changed = true; }
            if (clip.end > pacing->hold_end) { pacing->hold_end = clip.end; changed = true; }
        }
    }
    double next = INFINITY;
    for (unsigned i = 0; i < pacing->count; ++i)
        if (pacing->clips[i].start > pacing->hold_end) next = least(next, pacing->clips[i].start);
    pacing->hold_end = next;
}

static const char *read_pacing(const Playback *playback, Pacing *pacing) {
    *pacing = (Pacing){.hold_start = INFINITY, .hold_end = -INFINITY};
    const uintptr_t timeline = PLAY(get_script, &playback->root);
    if (!instance_of(timeline, "TimelinePlayable")) return "root is not a timeline";
    const uintptr_t entries = pointer_field(pointer_field(timeline, TimelineTree), TreeEntries);
    const uintptr_t items = pointer_field(entries, ListItems);
    const int32_t count = entries ? int_field(entries, ListSize) : -1;
    if (!items || count < 0 || count > int_field(items, ArrayLength)) return "timeline clips unreadable";
    for (int32_t i = 0; i < count; ++i) {
        const uintptr_t element = pointer_field(items, ArrayItems + (size_t)i * TreeEntrySize + TreeEntryItem);
        if (!instance_of(element, "RuntimeClip")) continue;
        const uintptr_t clip = pointer_field(element, RuntimeClipSource), asset = pointer_field(clip, ClipAsset);
        const bool invoker = instance_of(asset, "ModuleInvokerClip");
        if (!invoker && !instance_of(asset, "TeleporterClip")) continue;
        const double start = double_field(clip, ClipStart), end = start + double_field(clip, ClipDuration);
        if (!isfinite(start) || !isfinite(end)) return "gameplay clip time invalid";
        if (pacing->count == MaxGameplayClips) return "too many gameplay clips";
        pacing->clips[pacing->count++] = (GameplayClip){start, end};
        if (!invoker) continue;
        Handle handle;
        memcpy(&handle, (const void *)(element + RuntimeClipPlayable), sizeof(handle));
        const uintptr_t behaviour = PLAY(handle_valid, &handle) ? PLAY(get_script, &handle) : 0;
        const char *cause = real_time_clip(asset, behaviour, playback->director);
        if (!cause) continue;
        if (start < pacing->hold_start) pacing->hold_cause = cause;
        pacing->hold_start = least(pacing->hold_start, start);
        pacing->hold_end = most(pacing->hold_end, end);
    }
    if (pacing->hold_cause) widen_hold(pacing);
    return NULL;
}

static bool in_hold(double time) {
    return game.pacing.hold_cause && time >= game.pacing.hold_start && time < game.pacing.hold_end;
}

/* The timeline samples one instant per frame and runs the clips found there in track order: a step past the end of a clip
   that has not started drops its event, and a step over two starts can swap them. */
static double paced_speed(double time, double frame, double original) {
    const Pacing *pacing = &game.pacing;
    if (in_hold(time)) return original;
    double limit = pacing->hold_cause && time < pacing->hold_start ? pacing->hold_start : INFINITY, next = INFINITY;
    for (unsigned i = 0; i < pacing->count; ++i)
        if (pacing->clips[i].start > time) {
            next = least(next, pacing->clips[i].start);
            limit = least(limit, pacing->clips[i].end);
        }
    for (unsigned i = 0; i < pacing->count; ++i)
        if (pacing->clips[i].start > next + clip_epsilon) limit = least(limit, pacing->clips[i].start);
    const double speed = least(scene_speed, (limit - time) / (frame * frame_margin));
    return most((int)speed, original);
}

static void note_hold(double time) {
    Acceleration *scene = &game.acceleration;
    const bool held = in_hold(time);
    if (held == scene->held) return;
    scene->held = held;
    if (held)
        printf("Cutscene Fast Forward: original speed kept for real-time gameplay (%s, timeline %.3fs, clips %.3fs -> %.3fs, "
               "pending=%u)\n", game.pacing.hold_cause, time, game.pacing.hold_start, game.pacing.hold_end, scene->pending);
    else
        printf("Cutscene Fast Forward: real-time gameplay finished (timeline %.3fs, pending=%u)\n", time, scene->pending);
}

static void timeline_name(const Playback *playback, char *name, size_t size) {
    const uintptr_t asset = game.api.playable_asset ? PLAY(playable_asset, playback->director) : 0;
    const uintptr_t string = game.api.object_name && alive(asset) ? PLAY(object_name, asset) : 0;
    const int32_t length = string ? int_field(string, StringLength) : 0;
    size_t used = 0;
    for (int32_t i = 0; i < length && used + 1 < size; ++i) {
        uint16_t c;
        memcpy(&c, (const void *)(string + StringChars + (size_t)i * sizeof(c)), sizeof(c));
        name[used++] = c >= 0x20 && c < 0x7f ? (char)c : '?';
    }
    name[used] = '\0';
}

static bool same_playback(Playback a, Playback b) {
    return a.director == b.director && a.mixer_object == b.mixer_object && same_handle(a.graph, b.graph) &&
           same_handle(a.root, b.root) && same_handle(a.mixer, b.mixer);
}

static void advance_scene(Playback playback, uintptr_t controller, Line source, bool closed, uint64_t now) {
    Handle graph;
    if (!PLAY(graph_valid, &playback.graph) || !timeline_still_playing(&playback) ||
        !get_graph(playback.mixer, &graph) || !same_handle(graph, playback.graph)) {
        printf("Cutscene Fast Forward: rejected (playback changed during continue)\n");
        return;
    }
    Acceleration *scene = &game.acceleration;
    if (scene->active) {
        if (!same_playback(playback, scene->playback)) return;
        ++scene->pending;
        scene->controller = controller;
        scene->conversation = source.conversation;
        scene->entry = source.entry;
        scene->source_closed = closed;
        scene->deadline = now + TimeoutMs;
        printf("Cutscene Fast Forward: queued continue (pending=%u, source closed=%d)\n", scene->pending, closed);
        return;
    }
    const double original = PLAY(get_speed, &playback.root);
    const double time = PLAY(get_time, &playback.root);
    if (!isfinite(original) || original <= 0 || original == scene_speed || !isfinite(time)) {
        printf("Cutscene Fast Forward: rejected (speed=%.3gx, timeline time=%.3fs after continue)\n", original, time);
        return;
    }
    char name[64];
    timeline_name(&playback, name, sizeof(name));
    const char *unreadable = read_pacing(&playback, &game.pacing);
    if (unreadable) {
        printf("Cutscene Fast Forward: rejected (%s, timeline %s)\n", unreadable, name);
        return;
    }
    const double requested = paced_speed(time, first_frame, original);
    double applied = original;
    if (requested != original) {
        PLAY(set_speed, &playback.root, requested);
        applied = PLAY(get_speed, &playback.root);
    }
    if (applied != requested) {
        if (applied != original && playback_root_valid(&playback))
            PLAY(set_speed, &playback.root, original);
        printf("Cutscene Fast Forward: rejected (requested=%.3gx, readback=%.3gx)\n", requested, applied);
        return;
    }
    atomic_fetch_add(&skips_used, 1u);
    atomic_fetch_add_explicit(&activity.scenes, 1, memory_order_relaxed);
    *scene = (Acceleration){
        .playback = playback, .controller = controller, .conversation = source.conversation, .entry = source.entry,
        .deadline = now + TimeoutMs, .pending = 1, .original_speed = original,
        .applied_speed = applied, .frame = first_frame, .initial_time = time, .last_time = time, .active = true, .source_closed = closed,
    };
    game.observed = playback;
    game.observed_time = time;
    printf("Cutscene Fast Forward: started timeline %s (original=%.3gx, applied=%.3gx, root=%.3fs, "
           "director=%.3fs, duration=%.3fs, source closed=%d, gameplay clips=%u)\n",
           name, original, applied, time, director_time(&playback), playback.duration, closed, game.pacing.count);
    note_hold(time);
}

static bool called_from(const SosCheatContext *context, uintptr_t expected_frame, const uintptr_t *returns, size_t count) {
    const uintptr_t rsp = sos_cheat_guest_rsp(context);
    const uintptr_t high = runtime_thread_stack_end();
    if (high < rsp || high - rsp < 2 * sizeof(uintptr_t)) return false;
    const uintptr_t limit = high - 2 * sizeof(uintptr_t);
    if (expected_frame < rsp || expected_frame > limit) return false;
    uintptr_t frame = context->rbp;
    uintptr_t ret = pointer_field(rsp, 0);
    for (unsigned i = 0; i < 16; ++i) {
        if (frame == expected_frame) {
            for (size_t j = 0; j < count; ++j)
                if (ret == returns[j]) return true;
            return false;
        }
        if (frame < rsp || frame > limit || frame - rsp > 0x10000 || frame % sizeof(uintptr_t)) break;
        const uintptr_t parent = pointer_field(frame, 0);
        if (parent <= frame) break;
        ret = pointer_field(frame, sizeof(uintptr_t));
        frame = parent;
    }
    return false;
}

static Handle context_playable(const SosCheatContext *context) {
    return (Handle){context->rsi, (uint32_t)context->rdx, 0};
}

static Handle frame_handle(uintptr_t frame, size_t pointer_offset, size_t version_offset) {
    return (Handle){pointer_field(frame - pointer_offset, 0),
                    (uint32_t)int_field(frame - version_offset, 0), 0};
}

static bool mixer_matches(const Playback *playback, uintptr_t mixer, Handle handle) {
    return playback->mixer_object == mixer && same_handle(playback->mixer, handle);
}

static bool gameplay_caller(const SosCheatContext *context) {
    const uintptr_t rsp = sos_cheat_guest_rsp(context), high = runtime_thread_stack_end();
    if (high < rsp || high - rsp < 2 * sizeof(uintptr_t)) return false;
    const uintptr_t base = (uintptr_t)game.image;
    uintptr_t frame = context->rbp;
    uintptr_t ret = pointer_field(rsp, 0);
    for (unsigned depth = 0; depth < 8; ++depth) {
        const uintptr_t rva = ret - base;
        for (size_t i = 0; i < sizeof(game.profile->scripted) / sizeof(*game.profile->scripted); ++i) {
            const SosCheatRange range = game.profile->scripted[i];
            if (rva >= range.begin && rva < range.end) return false;
        }
        for (unsigned hook = ConversationMixer; hook <= ContinueMixer; ++hook) {
            const SosCheatRange range = game.profile->hooks[hook].method;
            if (rva >= range.begin && rva < range.end) return false;
        }
        if (frame < rsp || frame > high - 2 * sizeof(uintptr_t) || frame % sizeof(uintptr_t)) break;
        const uintptr_t parent = pointer_field(frame, 0);
        if (parent <= frame) break;
        ret = pointer_field(frame, sizeof(uintptr_t));
        frame = parent;
    }
    return true;
}

#define HANDLER(name) static ABI int name(SosCheatContext *context, SosCheatVector *vectors __attribute__((unused)))

HANDLER(on_initialize) {
    if (!game_thread) return 0;
    invalidate_advance();
    Conversation *available = NULL;
    for (size_t i = 0; i < sizeof(game.conversations) / sizeof(*game.conversations); ++i) {
        Conversation *entry = &game.conversations[i];
        if (entry->controller == context->rdi) {
            available = entry;
            break;
        }
        if (!entry->controller && !available) available = entry;
    }
    const uintptr_t begin = (uintptr_t)game.image + game.profile->hooks[ConversationMixer].rva;
    const uintptr_t timeline_returns[] = {begin + 0x58a, begin + 0x805};
    const bool from_timeline = called_from(context, game.origin_frame, timeline_returns,
                                           sizeof(timeline_returns) / sizeof(*timeline_returns));
    if (game.acceleration.active && !from_timeline) {
        if (game.manual.dispatched && game.manual.controller == game.acceleration.controller)
            restore_speed("conversation replaced during click");
        else if (game.acceleration.source_closed && gameplay_caller(context))
            restore_speed("gameplay conversation started");
    }
    if (available) {
        *available = (Conversation){.controller = context->rdi, .view = context->rdx};
        if (from_timeline)
            available->origin = game.origin_playable;
    } else {
        game.conversation_overflow = true;
    }
    set_line((Line){0});
    return 0;
}

HANDLER(on_close) {
    if (!game_thread) return 0;
    for (size_t i = 0; i < sizeof(game.conversations) / sizeof(*game.conversations); ++i) {
        Conversation *entry = &game.conversations[i];
        if (entry->controller != context->rdi) continue;
        if (game.manual.return_slot && game.manual.controller == context->rdi) {
            if (!game.manual.finished) invalidate_advance();
            game.manual.closed = true;
        }
        if (game.acceleration.active && game.acceleration.controller == context->rdi) {
            game.acceleration.source_closed = true;
        }
        if (game.line.view == entry->view) set_line((Line){0});
        *entry = (Conversation){0};
    }
    return 0;
}

HANDLER(on_start_subtitle) {
    if (!game_thread) return 0;
    const uintptr_t view = context->rbx, subtitle = context->r14;
    const uintptr_t entry = pointer_field(subtitle, SubtitleEntry);
    if (game.manual.return_slot && (game.manual.line.view != view ||
        game.manual.line.conversation != int_field(entry, EntryConversation)))
        invalidate_advance();
    const Conversation *owner = conversation_for(view);
    const uintptr_t sequencer = pointer_field(view, ViewSequencer);
    set_line((Line){
        .view = view, .subtitle = subtitle, .sequencer = sequencer,
        .conversation = int_field(entry, EntryConversation), .entry = int_field(entry, EntryId),
        .spoken = sequencer && entry && unique_conversation(owner) &&
                  string_matches(pointer_field(subtitle, SubtitleSequence), "FMODWait(", false),
    });
    return 0;
}

HANDLER(on_finish) {
    if (!game_thread || context->rsi != game.line.view) return 0;
    const Conversation *owner = conversation_for(context->rsi);
    if (!owner || context->rdi != owner->controller) return 0;
    ManualAdvance *manual = &game.manual;
    if (manual->dispatched && manual->controller == context->rdi && manual->line.view == context->rsi) {
        if (manual->finished || manual->invalidated || game.line.subtitle != manual->line.subtitle ||
            game.generation != manual->line_generation) {
            invalidate_advance();
            restore_speed("subtitle advanced independently");
        } else {
            manual->finished = true;
        }
    }
    set_line((Line){0});
    return 0;
}

HANDLER(on_responses) {
    if (!game_thread) return 0;
    if (game.manual.line.view == context->rdi) invalidate_advance();
    restore_speed("response menu");
    if (context->rdi == game.line.view) set_line((Line){0});
    return 0;
}

HANDLER(on_voice) {
    if (!game_thread || !game.line.spoken || int_field(context->rdi, IteratorState) != 1) return 0;
    const uintptr_t command = pointer_field(context->rdi, IteratorCommand);
    if (pointer_field(command, CommandSequencer) == game.line.sequencer) {
        Line line = game.line;
        line.spoken = false;
        set_line(line);
    }
    return 0;
}

static bool advance_on_stack(const SosCheatContext *context, uintptr_t slot) {
    const uintptr_t rsp = sos_cheat_guest_rsp(context);
    const uintptr_t high = runtime_thread_stack_end();
    if (slot <= rsp || slot >= high || high - slot < sizeof(uintptr_t)) return false;
    uintptr_t frame = context->rbp;
    while (frame >= rsp && frame < slot && frame % sizeof(uintptr_t) == 0) {
        if (slot - frame == sizeof(uintptr_t)) return true;
        const uintptr_t parent = pointer_field(frame, 0);
        if (parent <= frame) break;
        frame = parent;
    }
    return false;
}

static void complete_advance(const SosCheatContext *context, uint64_t now) {
    const ManualAdvance manual = game.manual;
    if (!manual.return_slot || advance_on_stack(context, manual.return_slot)) return;
    game.manual = (ManualAdvance){0};
    if (!manual.dispatched) return;
    if (!manual.finished) {
        if (!manual.invalidated) reject("game ignored continue");
        return;
    }
    atomic_fetch_add(&skips_used, 1u);
    atomic_fetch_add_explicit(&activity.skipped, 1, memory_order_relaxed);
    printf("Skip Dialogue: spoken line skipped (waitForContinue=%d)\n", manual.waited);
    if (manual.invalidated) return;
    if (manual.rejected) {
        printf("Cutscene Fast Forward: rejected (%s)\n", manual.rejected);
        return;
    }
    advance_scene(manual.playback, manual.controller, manual.line, manual.closed, now);
}

HANDLER(on_update) {
    if (!game_thread) return 0;
    if (game.manual.return_slot) complete_advance(context, monotonic_ms());
    if (context->rdi != game.line.view || !game.line.spoken || game.manual.return_slot ||
        !(atomic_fetch_and(&mailbox, ~(uint_fast64_t)Requested) & Requested)) return 0;
    const Line line = game.line;
    const Conversation *owner = conversation_for(line.view);
    if (!unique_conversation(owner) || !live_line(owner, &line) || game.menu_open || GAME_CALL(paused, NULL) ||
        !input_available()) {
        reject("dialogue context changed or paused");
        return 0;
    }
    game.manual = (ManualAdvance){.line = line, .controller = owner->controller,
        .return_slot = sos_cheat_guest_rsp(context), .line_generation = game.generation};
    return 0;
}

HANDLER(on_update_return) {
    ManualAdvance *manual = &game.manual;
    if (!game_thread || !manual->return_slot || manual->return_slot != sos_cheat_guest_rsp(context) + 16 ||
        manual->dispatched || manual->invalidated || manual->line_generation != game.generation) return 0;
    const Conversation *owner = conversation_for(manual->line.view);
    if (!unique_conversation(owner) || owner->controller != manual->controller || !live_line(owner, &manual->line) ||
        game.menu_open || !input_available()) return 0;
    const uint64_t now = monotonic_ms();
    check_acceleration(now);
    manual->rejected = classify_playback(owner, now, &manual->playback);
    manual->waited = flag(manual->line.view, ViewWait);
    manual->dispatched = true;
    context->rdi = manual->line.view;
    context->rsi = 0;
    return 1;
}

HANDLER(on_tick) {
    if (game_thread && (game.manual.return_slot || game.acceleration.active)) {
        const uint64_t now = monotonic_ms();
        complete_advance(context, now);
        check_acceleration(now);
    }
    return 0;
}

HANDLER(on_scene_change) {
    (void)context;
    if (game_thread) reset_context("scene changed");
    return 0;
}

HANDLER(on_save_load) {
    (void)context;
    if (game_thread) reset_context("save loading");
    return 0;
}

HANDLER(on_title) {
    (void)context;
    if (game_thread) reset_context("title menu");
    return 0;
}

HANDLER(on_menu_changed) {
    if (!game_thread) return 0;
    game.menu_open = int_field(pointer_field(context->rbx, MenuOpenList), ListSize) != 0;
    atomic_fetch_and(&mailbox, ~(uint_fast64_t)Requested);
    if (game.menu_open) {
        invalidate_advance();
        restore_speed("menu opened");
    }
    return 0;
}

HANDLER(on_conversation_mixer) {
    if (game_thread) {
        game.origin_frame = sos_cheat_guest_rsp(context) - sizeof(uintptr_t);
        game.origin_playable = context_playable(context);
    }
    return 0;
}

HANDLER(on_continue_mixer) {
    if (!game_thread) return 0;
    const uint64_t now = monotonic_ms();
    if (game.manual.dispatched) complete_advance(context, now);
    Mixer *available = NULL;
    const Handle handle = context_playable(context);
    for (size_t i = 0; i < sizeof(game.mixers) / sizeof(*game.mixers); ++i) {
        Mixer *mixer = &game.mixers[i];
        if (mixer->object == context->rdi && same_handle(mixer->playable, handle)) {
            available = mixer;
            break;
        }
        if (!available && !recent(now, mixer->seen)) available = mixer;
    }
    if (available) *available = (Mixer){context->rdi, handle, now};
    else game.mixer_overflow = now;
    if (game.acceleration.active) {
        Handle graph;
        if ((!available || !mixer_matches(&game.acceleration.playback, context->rdi, handle)) &&
            get_graph(handle, &graph) && same_handle(graph, game.acceleration.playback.graph))
            restore_speed("ambiguous continue mixer");
        else
            check_acceleration(now);
        if (game.acceleration.active && mixer_matches(&game.acceleration.playback, context->rdi, handle)) {
            game.acceleration.mixer_frame = sos_cheat_guest_rsp(context) - sizeof(uintptr_t);
            game.acceleration.consumed_in_frame = false;
        }
    }
    return 0;
}

HANDLER(on_graph_stop) {
    if (!game_thread) return 0;
    const Handle handle = context_playable(context);
    if (game.manual.dispatched && game.manual.playback.mixer_object == context->rdi &&
        same_handle(handle, game.manual.playback.mixer))
        invalidate_advance();
    if (game.acceleration.playback.mixer_object == context->rdi && same_handle(handle, game.acceleration.playback.mixer))
        restore_speed("timeline stopped");
    game.observed = (Playback){0};
    for (size_t i = 0; i < sizeof(game.mixers) / sizeof(*game.mixers); ++i)
        if (game.mixers[i].object == context->rdi) game.mixers[i] = (Mixer){0};
    return 0;
}

static void log_continue(const char *outcome, unsigned pending_after) {
    printf("Cutscene Fast Forward: %s (pending=%u)\n", outcome, pending_after);
}

HANDLER(on_before_continue) {
    Acceleration *scene = &game.acceleration;
    if (!game_thread || !scene->active || !scene->pending || !scene->mixer_frame || (uint32_t)context->rax != 0 ||
        scene->mixer_frame != context->rbp || scene->consumed_in_frame ||
        !mixer_matches(&scene->playback, context->r15, frame_handle(context->rbp, 0x60, 0x54))) return 0;
    if (game.manual.dispatched && advance_on_stack(context, game.manual.return_slot)) {
        invalidate_advance();
        restore_speed("reentrant native continue");
        return 0;
    }
    const uint64_t now = monotonic_ms();
    check_acceleration(now);
    if (!scene->active) return 0;
    // The native weight/Contains gate and Add have run; take its loop branch before BroadcastMessage.
    scene->consumed_in_frame = true;
    --scene->pending;
    log_continue("continue suppressed after the manual advance", scene->pending);
    if (scene->pending) scene->deadline = now + TimeoutMs;
    else restore_speed("pending continues consumed");
    return 1;
}

HANDLER(on_after_broadcast) {
    if (game_thread && game.acceleration.active && game.observed.mixer_object && context->r15 == game.observed.mixer_object &&
        mixer_matches(&game.observed, context->r15, frame_handle(context->rbp, 0x60, 0x54)))
        log_continue("continue delivered by the native mixer", game.acceleration.pending);
    return 0;
}

HANDLER(on_timeline_evaluate) {
    const Playback *playback = &game.acceleration.playback;
    if (!game_thread || !game.acceleration.active || !same_handle(context_playable(context), playback->root)) return 0;
    check_acceleration(monotonic_ms());
    if (!game.acceleration.active) return 0;
    const double time = PLAY(get_time, &playback->root);
    if (!isfinite(time) || time < game.acceleration.last_time) {
        restore_speed("timeline rewound or time invalid");
        return 0;
    }
    Acceleration *scene = &game.acceleration;
    const double elapsed = (time - scene->last_time) / scene->applied_speed;
    if (scene->evaluated && elapsed > 0) scene->frame = most(elapsed, (scene->frame + elapsed) / 2);
    scene->evaluated = true;
    if (time > scene->last_time && scene->applied_speed < scene_speed) scene->deadline = monotonic_ms() + TimeoutMs;
    scene->last_time = time;
    game.observed_time = time;
    const double speed = paced_speed(time, scene->frame, scene->original_speed);
    if (speed != scene->applied_speed) {
        PLAY(set_speed, &playback->root, speed);
        scene->applied_speed = speed;
    }
    note_hold(time);
    return 0;
}

#undef HANDLER

#define HOOKS(X)                                                                                                         \
    X(Initialize, on_initialize) X(Close, on_close) X(StartSubtitle, on_start_subtitle) X(Finish, on_finish)            \
    X(Responses, on_responses) X(Update, on_update) X(UpdateReturn, on_update_return) X(Voice, on_voice)                \
    X(Tick, on_tick) X(SceneChange, on_scene_change) X(SceneUnload, on_scene_change) X(SaveLoad, on_save_load)          \
    X(Title, on_title) X(Destroy, on_scene_change) X(MenuOpen, on_menu_changed) X(MenuClose, on_menu_changed)           \
    X(ConversationMixer, on_conversation_mixer) X(ContinueMixer, on_continue_mixer) X(GraphStop, on_graph_stop)         \
    X(BeforeContinue, on_before_continue) X(AfterBroadcast, on_after_broadcast)                                         \
    X(TimelineEvaluate, on_timeline_evaluate)
#define RUN(hook, handler)                                                                                               \
    static ABI int run_##hook(SosCheatContext *context, SosCheatVector *vectors) {                                       \
        note_run(hook);                                                                                                  \
        return handler(context, vectors);                                                                                \
    }
#define ENTRY(hook, handler) [hook] = run_##hook,
HOOKS(RUN)
static const SosCheatHandler handlers[HookCount] = {HOOKS(ENTRY)};
#undef ENTRY
#undef RUN
#undef HOOKS

static bool fingerprint(const uint8_t *image, uint64_t size, SosCheatFunction code) {
    if (code.begin >= code.end || code.end > size) return false;
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (uint32_t at = code.begin; at < code.end; ++at)
        hash = (hash ^ image[at]) * UINT64_C(0x100000001b3);
    return hash == code.hash;
}

static const char *prepare_hooks(uint8_t *image, uint64_t size, const Profile *profile, uint8_t *stubs, size_t capacity,
                                 SosCheatDetour *detours, unsigned start, unsigned end) {
    if (!stubs || capacity < end * SOS_CHEAT_STUB_SIZE || (uintptr_t)stubs < (uintptr_t)image ||
        (uintptr_t)stubs - (uintptr_t)image < size ||
        (uintptr_t)stubs - (uintptr_t)image > INT32_MAX - SOS_SKIP_DIALOGUE_STUB_BYTES)
        return "unavailable (stub space)";
    for (unsigned i = start; i < end; ++i) {
        const SosCheatSite *hook = &profile->hooks[i];
        if (!fingerprint(image, size, (SosCheatFunction){hook->method.begin, hook->method.end, hook->method_hash}))
            return "unavailable (build fingerprint mismatch)";
        if (hook->rva < hook->method.begin || hook->rva + hook->length > hook->method.end ||
            memcmp(image + hook->rva, hook->original, hook->length))
            return "unavailable (original hook instructions differ)";
        for (unsigned j = 0; j < i; ++j) {
            const SosCheatSite *other = &profile->hooks[j];
            if (hook->rva < other->rva + other->length && other->rva < hook->rva + hook->length)
                return "unavailable (overlapping hooks)";
        }
        uint8_t *stub = stubs + i * SOS_CHEAT_STUB_SIZE;
        size_t emitted;
        if (i == UpdateReturn) {
            // Let the click inherit Update's original guest caller and unwind chain.
            emitted = sos_cheat_stub_build_with_tail(stub, SOS_CHEAT_STUB_SIZE, image, hook, handlers[i],
                                                      image + profile->click.begin);
        } else if (i == BeforeContinue) {
            emitted = sos_cheat_stub_build_with_branch(stub, SOS_CHEAT_STUB_SIZE, image, hook, handlers[i]);
        } else {
            emitted = sos_cheat_stub_build(stub, SOS_CHEAT_STUB_SIZE, image, hook, handlers[i]);
        }
        if (!emitted ||
            !sos_cheat_detour_prepare(&detours[i], image, hook, stub))
            return "unavailable (hook detour)";
    }
    return NULL;
}

SosSkipDialogueInstall sos_skip_dialogue_install(uint8_t *image, uint64_t size, const char *key,
                                                  uint8_t *stubs, size_t capacity, int enabled) {
    SosSkipDialogueInstall result = {.dialogue_status = "off", .scene_status = "off"};
    if (!enabled) return result;
    result.scene_status = "unavailable (Skip Dialogue unavailable)";
    const Profile *profile = NULL;
    for (size_t i = 0; key && i < sizeof(profiles) / sizeof(*profiles); ++i)
        if (!strcmp(key, profiles[i].key)) profile = &profiles[i];
    if (!image || !profile || size != profile->size || !fingerprint(image, size, profile->click) ||
        !fingerprint(image, size, profile->pause)) {
        result.dialogue_status = "unavailable (build fingerprint mismatch)";
        return result;
    }
    SosCheatDetour detours[HookCount];
    const char *failure = prepare_hooks(image, size, profile, stubs, capacity, detours, 0, ConversationMixer);
    if (failure) {
        result.dialogue_status = failure;
        return result;
    }
    failure = fingerprint(image, size, profile->resolve) ?
        prepare_hooks(image, size, profile, stubs, capacity, detours, ConversationMixer, HookCount) :
        "unavailable (resolver fingerprint mismatch)";
    const unsigned count = failure ? ConversationMixer : HookCount;
    game.profile = profile;
    game.image = image;
    game.paused = (__typeof__(game.paused))(image + profile->pause.begin);
    if (!failure) game.resolve = (__typeof__(game.resolve))(image + profile->resolve.begin);
    game_thread = true;
    // Before guest entry, preparation can fail without writing any hook site.
    for (unsigned i = 0; i < count; ++i)
        memcpy(detours[i].at, detours[i].patched, detours[i].length);
    result.dialogue_hooks = ConversationMixer;
    result.scene_hooks = count - ConversationMixer;
    result.dialogue_status = "enabled";
    result.scene_status = failure ? failure : "enabled";
    return result;
}
