#define _GNU_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>

#include "../src/sos_skip_dialogue.c"
#undef printf
#include "guest_start.h"
#include "sos_guest_call.h"
#include "sos_reveal_full_map.h"
#include "sos_skip_intro.h"
#include "skip_dialogue_timeline.h"
#ifdef PAD_DRIVER
#include "pad_driver.h"
#endif

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

int runtime_log_printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    const int result = vprintf(format, args);
    va_end(args);
    return result;
}

static unsigned checks, failures;
#define CHECK(test) do { ++checks; if (!(test)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #test); } } while (0)

/* What guest code calls: the mock itself natively, its veneer on FEX. */
#define GUEST_FN(fn) ((__typeof__(&fn))(uintptr_t)sos_guest_handler((const void *)fn, #fn))

static uintptr_t stack_end;
static uint32_t focus = 1;
uintptr_t runtime_thread_stack_end(void) { return stack_end; }
uint32_t dcpgpu_input_focus(void) { return focus; }
static int overlay;
int dcpgpu_overlay_captures_input(void) { return overlay; }

static const Handle graph = {11, 9, 0}, root = {12, 4, 0}, origin = {13, 2, 0}, mixer = {14, 7, 0};
static uintptr_t director[8], conversation[16], view[24], sequencer[8], subtitles[2][16], dialogue_entries[2][8];
static struct { uintptr_t header[2]; int32_t length; uint16_t chars[64]; } speech;

static bool graph_alive, playing, root_alive, mixer_alive, paused, ignore_click, final_line, refuse_speed;
static bool root_replaced, director_graph_changed, mixer_graph_changed;
static unsigned callback_scenario;
static void *destroyed_view;
static int roots, clicks, speed_writes;
static double duration, speed, playhead;

static void write_object(void *object, size_t offset, const void *bytes, size_t size) {
    memcpy((uint8_t *)object + offset, bytes, size);
}
#define SET(object, offset, value) do { __typeof__(value) data = (value); write_object(object, offset, &data, sizeof(data)); } while (0)

/* The game's timeline objects: what TimelinePlayable, its clips, their modules and the objects they switch on look like. */
typedef enum {
    ToggleFlagTrueByObject, PerformAction, RemoveEffect, ApplyEffect, DestroySelf, Screenshake, ControllerHaptics, Teleporter,
    Activate, ActivateForce, ActivateCoroutine, ActivateNested, ActivateIdleInvoker, Deactivate, DeactivateForce, Force,
    CineMovement, OverrideForce, DefaultForce, OwnerForce, KindCount
} ClipKind;

typedef struct {
    double start, duration;
    ClipKind kind;
    const char *name;
} EventClip;

typedef struct {
    uintptr_t word[12];
} Object;

typedef struct {
    Object clip, runtime, asset, module, behaviour;
} ClipObjects;

enum { MaxClips = MaxGameplayClips + 1, ClipHandle = 0x1000, OverrideName = 77 };
static struct { uintptr_t header[3], length, items[MaxClips * TreeEntrySize / sizeof(uintptr_t)]; } entries;
static struct { uintptr_t header[3], length, items[2]; } coroutine_modules, nested_modules, plain_modules;
static ClipObjects clip_objects[MaxClips];
static Object timeline_object, tree_object, entry_list;
static Object plain_target, force_target, coroutine_target, nested_target, idle_target;
static Object force_component, coroutine_component, nested_component, idle_component, plain_component;
static Object coroutine_module, plain_module, list_module;
static unsigned clip_count;
static bool timeline_unreadable;

static uintptr_t class_of(const char *space, const char *name, uintptr_t parent) {
    static Object classes[40];
    static unsigned used;
    for (unsigned i = 0; i < used; ++i)
        if (!strcmp((const char *)pointer_field((uintptr_t)&classes[i], ClassName), name)) return (uintptr_t)&classes[i];
    CHECK(used < sizeof(classes) / sizeof(*classes));
    Object *type = &classes[used++];
    SET(type, ClassName, (uintptr_t)name);
    SET(type, ClassNamespace, (uintptr_t)space);
    SET(type, ClassParent, parent);
    return (uintptr_t)type;
}

static void make_object(Object *object, const char *space, const char *name) {
    *object = (Object){{class_of(space, name, 0), 0, 1}};
}

static void make_target(Object *object, Object *component) {
    make_object(object, "UnityEngine", "GameObject");
    object->word[4] = (uintptr_t)component;
}

static void make_invoker(Object *component, void *modules, bool on_enable) {
    make_object(component, "PropScripts", "EventModuleInvoker");
    SET(component, EnableInvokerModules, (uintptr_t)modules);
    SET(component, EnableInvokerOnEnable, (uint8_t)on_enable);
}

static void make_clip(unsigned index, EventClip event) {
    static const char *const modules[KindCount] = {
        [ToggleFlagTrueByObject] = "EventModule_ToggleFlagTrueByObject", [PerformAction] = "EventModule_PerformAction",
        [RemoveEffect] = "EventModule_RemoveEffect", [ApplyEffect] = "EventModule_ApplyEffect",
        [DestroySelf] = "EventModule_DestroySelf", [Screenshake] = "EventModule_Screenshake",
        [ControllerHaptics] = "EventModule_ControllerHaptics", [CineMovement] = "EventModule_DoCineMovement",
    };
    ClipObjects *o = &clip_objects[index];
    make_object(&o->clip, "UnityEngine.Timeline", "TimelineClip");
    SET(&o->clip, ClipStart, event.start);
    SET(&o->clip, ClipDuration, event.duration);
    SET(&o->clip, ClipAsset, (uintptr_t)&o->asset);
    make_object(&o->asset, "ActionSystem.ModuleInvoker", event.kind == Teleporter ? "TeleporterClip" : "ModuleInvokerClip");
    SET(&o->asset, InvokerModule, (uintptr_t)&o->module);
    SET(&o->asset, InvokerOverrideName, (int32_t)0);
    make_object(&o->behaviour, "ActionSystem.ModuleInvoker", "ModuleInvokerBehaviour");
    Object *target = &plain_target;
    if (event.kind == Force) make_object(&o->module, "EventModules.PhysicsEventModules", "EventModule_ApplyForceAsJump");
    else if (modules[event.kind]) make_object(&o->module, "EventModules", modules[event.kind]);
    else {
        make_object(&o->module, "EventModules", "EventModule_SetGameObjectActive");
        SET(&o->module, ModuleActivates, (uint8_t)(event.kind != Deactivate && event.kind != DeactivateForce));
        if (event.kind == ActivateForce || event.kind == DeactivateForce) target = &force_target;
        if (event.kind == ActivateCoroutine) target = &coroutine_target;
        if (event.kind == ActivateNested) target = &nested_target;
        if (event.kind == ActivateIdleInvoker) target = &idle_target;
        if (event.kind == OverrideForce) SET(&o->asset, InvokerOverrideName, (int32_t)OverrideName);
        if (event.kind == DefaultForce) SET(&o->asset, InvokerOverrideDefault, (uintptr_t)&force_target);
        if (event.kind == OwnerForce) target = NULL;
    }
    SET(&o->behaviour, BehaviourTarget, (uintptr_t)target);
    SET(&o->behaviour, BehaviourOwner, (uintptr_t)(event.kind == OwnerForce ? &force_target : &plain_target));
    *(&o->runtime) = (Object){{class_of("UnityEngine.Timeline", "RuntimeClip",
                                      class_of("UnityEngine.Timeline", "RuntimeClipBase", 0))}};
    SET(&o->runtime, RuntimeClipSource, (uintptr_t)&o->clip);
    SET(&o->runtime, RuntimeClipPlayable, ((Handle){ClipHandle + index, 1, 0}));
    SET(&entries, ArrayItems + index * TreeEntrySize + TreeEntryItem, (uintptr_t)&o->runtime);
}

static void make_timeline(const EventClip *events, unsigned count) {
    clip_count = count;
    timeline_unreadable = false;
    make_object(&plain_module, "EventModules", "EventModule_UnityEvent");
    make_object(&coroutine_module, "EventModules", "EventModule_RunCoroutineModule");
    make_object(&list_module, "EventModules", "EventModule_ModuleList");
    plain_modules.length = coroutine_modules.length = nested_modules.length = 2;
    plain_modules.items[0] = coroutine_modules.items[0] = nested_modules.items[0] = (uintptr_t)&plain_module;
    coroutine_modules.items[1] = (uintptr_t)&coroutine_module;
    nested_modules.items[1] = (uintptr_t)&list_module;
    SET(&list_module, ModuleListItems, (uintptr_t)&coroutine_modules);
    make_object(&force_component, "", "ApplyForceToEntity");
    make_invoker(&plain_component, &plain_modules, true);
    make_invoker(&coroutine_component, &coroutine_modules, true);
    make_invoker(&nested_component, &nested_modules, true);
    make_invoker(&idle_component, &coroutine_modules, false);
    make_target(&plain_target, &plain_component);
    make_target(&force_target, &force_component);
    make_target(&coroutine_target, &coroutine_component);
    make_target(&nested_target, &nested_component);
    make_target(&idle_target, &idle_component);
    make_object(&timeline_object, "UnityEngine.Timeline", "TimelinePlayable");
    make_object(&tree_object, "UnityEngine.Timeline", "IntervalTree`1");
    make_object(&entry_list, "System.Collections.Generic", "List`1");
    SET(&timeline_object, TimelineTree, (uintptr_t)&tree_object);
    SET(&tree_object, TreeEntries, (uintptr_t)&entry_list);
    SET(&entry_list, ListItems, (uintptr_t)&entries);
    SET(&entry_list, ListSize, (int32_t)count);
    entries.length = MaxClips;
    for (unsigned i = 0; i < count; ++i) make_clip(i, events[i]);
}

static bool clip_handle(const Handle *handle) {
    return handle->version == 1 && handle->pointer >= ClipHandle && handle->pointer < ClipHandle + clip_count;
}
static uintptr_t ABI get_script(const Handle *handle) {
    if (clip_handle(handle)) return (uintptr_t)&clip_objects[handle->pointer - ClipHandle].behaviour;
    CHECK(same_handle(*handle, root));
    return timeline_unreadable ? 0 : (uintptr_t)&timeline_object;
}
static uintptr_t ABI get_reference(uintptr_t value, const int32_t *name, bool *valid) {
    CHECK(value == (uintptr_t)director);
    *valid = *name == OverrideName;
    return *valid ? (uintptr_t)&force_target : 0;
}
static int ABI component_count(uintptr_t object) { return ((const Object *)object)->word[4] ? 2 : 1; }
static uintptr_t ABI component_at(uintptr_t object, int index) {
    static Object transform;
    make_object(&transform, "UnityEngine", "Transform");
    CHECK(index >= 0 && index < component_count(object));
    return index ? ((const Object *)object)->word[4] : (uintptr_t)&transform;
}

static bool ABI handle_valid(const Handle *handle) {
    return clip_handle(handle) || (root_alive && same_handle(*handle, root)) || same_handle(*handle, origin) ||
           (mixer_alive && same_handle(*handle, mixer));
}
static bool ABI graph_valid(const Handle *handle) { return graph_alive && same_handle(*handle, graph); }
static bool ABI graph_playing(const Handle *handle) { return graph_valid(handle) && playing; }
static void ABI get_graph_mock(const Handle *handle, Handle *out) {
    *out = handle_valid(handle) && !(mixer_graph_changed && same_handle(*handle, mixer)) ? graph : (Handle){0};
}
static int ABI root_count(const Handle *handle) { return graph_valid(handle) ? roots : 0; }
static void ABI get_root(const Handle *handle, int index, Handle *out) {
    *out = graph_valid(handle) && index == 0 && !root_replaced ? root : (Handle){0};
}
static uintptr_t ABI resolver(const Handle *handle) { return graph_valid(handle) ? (uintptr_t)director : 0; }
static double ABI get_speed(const Handle *handle) { CHECK(same_handle(*handle, root)); return speed; }
static void ABI set_speed(const Handle *handle, double value) {
    CHECK(same_handle(*handle, root));
    ++speed_writes;
    if (!refuse_speed) speed = value;
}
static double ABI get_duration(const Handle *handle) { CHECK(same_handle(*handle, root)); return duration; }
static void ABI director_graph(uintptr_t value, Handle *out) { *out = value == (uintptr_t)director && !director_graph_changed ? graph : (Handle){0}; }
static double ABI get_time(const Handle *handle) {
    CHECK(same_handle(*handle, root) || same_handle(*handle, origin));
    return same_handle(*handle, root) ? playhead : 0.047;
}
static double ABI get_director_time(uintptr_t value) { CHECK(value == (uintptr_t)director); return playhead; }
static bool ABI is_paused(const void *unused) { (void)unused; return paused; }

static void subtitle(unsigned index) {
    SET(view, ViewLastSubtitle, (uintptr_t)subtitles[index]);
    on_start_subtitle(&(SosCheatContext){.rbx = (uintptr_t)view, .r14 = (uintptr_t)subtitles[index]}, NULL);
}

static void ABI click(uintptr_t sender, const void *unused) {
    CHECK(unused == NULL);
    CHECK(sender == (uintptr_t)(destroyed_view ? destroyed_view : (void *)view));
    ++clicks;
    if (ignore_click) return;
    if (callback_scenario == 1) {
        handlers[Destroy](&(SosCheatContext){0}, NULL);
        free(destroyed_view);
        destroyed_view = NULL;
        return;
    }
    on_finish(&(SosCheatContext){.rdi = (uintptr_t)conversation, .rsi = sender}, NULL);
    if (callback_scenario == 2) {
        on_initialize(&(SosCheatContext){.rdi = (uintptr_t)conversation, .rdx = sender}, NULL);
        subtitle(0);
        return;
    }
    if (callback_scenario == 3)
        on_responses(&(SosCheatContext){.rdi = sender}, NULL);
    if (callback_scenario == 4)
        root_alive = false;
    if (final_line) {
        on_close(&(SosCheatContext){.rdi = (uintptr_t)conversation}, NULL);
        return;
    }
    subtitle(pointer_field(view[ViewLastSubtitle / 8], SubtitleEntry) == (uintptr_t)dialogue_entries[0]);
    if (callback_scenario == 5)
        on_finish(&(SosCheatContext){.rdi = (uintptr_t)conversation, .rsi = sender}, NULL);
}

static void make_string(uint16_t *chars, int32_t *length, const char *s) {
    *length = (int32_t)strlen(s);
    for (int32_t i = 0; i < *length; ++i) chars[i] = (uint8_t)s[i];
}

#ifdef PAD_DRIVER
static PadDriverOrigin origin_used;
static void sample(int down) {
    pad_driver_hold(origin_used, PAD_DRIVER_SKIP, down);
    /* A released on-screen button still owes the game the reads of its tap latch. */
    for (int reads = down ? 1 : 4; reads > 0; --reads) pad_driver_read();
}
#else
static void sample(int down) { sos_skip_dialogue_input(down ? RUNTIME_SKIP_FROM_GAMEPAD : 0, 0, (uint64_t)focus << 32); }
#endif

static void setup(void) {
    free(destroyed_view);
    destroyed_view = NULL;
    game.acceleration = (Acceleration){0};
    game.manual = (ManualAdvance){0};
    reset_context("test");
    game.profile = &profiles[0];
    game.image = NULL;
    game.paused = GUEST_FN(is_paused);
    game.playables_state = 1;
    game.menu_open = false;
    game.api = (Playables){GUEST_FN(handle_valid), GUEST_FN(get_graph_mock), GUEST_FN(graph_valid), GUEST_FN(graph_playing),
        GUEST_FN(root_count), GUEST_FN(get_root), GUEST_FN(resolver), GUEST_FN(get_speed), GUEST_FN(set_speed),
        GUEST_FN(get_duration), GUEST_FN(director_graph), GUEST_FN(get_time), GUEST_FN(get_director_time),
        GUEST_FN(get_script), GUEST_FN(get_reference), GUEST_FN(component_count), GUEST_FN(component_at), 0, 0};
    make_timeline(NULL, 0);
    game_thread = true;
    input.source = 0;
    input.released = input.sampled = false;
    focus = 1;
    overlay = 0;
    sample(0);
    graph_alive = playing = root_alive = mixer_alive = true;
    paused = ignore_click = final_line = refuse_speed = false;
    root_replaced = director_graph_changed = mixer_graph_changed = false;
    callback_scenario = 0;
    roots = 1;
    clicks = speed_writes = 0;
    duration = 30;
    speed = 0.75;
    playhead = 1;
    make_string(speech.chars, &speech.length, "FMODWait(voice)");
    for (unsigned i = 0; i < 2; ++i) {
        SET(subtitles[i], SubtitleSequence, (uintptr_t)&speech);
        SET(subtitles[i], SubtitleEntry, (uintptr_t)dialogue_entries[i]);
        SET(dialogue_entries[i], EntryId, (int32_t)i);
        SET(dialogue_entries[i], EntryConversation, (int32_t)123);
    }
    SET(conversation, ControllerActive, (uint8_t)1);
    SET(conversation, ControllerView, (uintptr_t)view);
    SET(view, ViewSequencer, (uintptr_t)sequencer);
    SET(view, ViewNotify, (uint8_t)1);
    SET(view, ViewWait, (uint8_t)0);
    SET(view, ViewResponseSequence, (uint8_t)0);
    SET(director, ObjectNative, (uintptr_t)1);
    game.conversations[0] = (Conversation){(uintptr_t)conversation, (uintptr_t)view, origin};
    const uint64_t now = monotonic_ms();
    game.mixers[0] = (Mixer){123, mixer, now};
    subtitle(0);
}

static void update(void) {
    SosCheatContext entry = {.rdi = game.line.view ? game.line.view : (uintptr_t)view};
    on_update(&entry, NULL);
    SosCheatContext epilogue = {0};
    if (game.manual.return_slot == sos_cheat_guest_rsp(&entry))
        game.manual.return_slot = sos_cheat_guest_rsp(&epilogue) + 16;
    if (on_update_return(&epilogue, NULL)) click(epilogue.rdi, (const void *)epilogue.rsi);
    if (game_thread) complete_advance(&entry, monotonic_ms());
}
static void press(void) { sample(0); sample(1); update(); }

static void *input_worker(void *unused) {
    (void)unused;
    sample(0);
    sample(1);
    update();
    return NULL;
}

static void test_input_and_dialogue(void) {
    setup();
    game.conversations[0].origin = (Handle){0};
    const unsigned uses = sos_skip_dialogue_uses();
    press();
    CHECK(clicks == 1 && game.line.entry == 1 && speed_writes == 0);
    CHECK(sos_skip_dialogue_uses() == uses + 1);
    sample(1);
    update();
    CHECK(clicks == 1 && game.line.entry == 1);
    press();
    CHECK(clicks == 2 && game.line.entry == 0);

    sample(0); sample(1);
    subtitle(1);
    update();
    CHECK(clicks == 2);
    on_responses(&(SosCheatContext){.rdi = (uintptr_t)view}, NULL);
    press();
    CHECK(clicks == 2);
    SET(subtitles[0], SubtitleSequence, (uintptr_t)0);
    subtitle(0);
    press();
    CHECK(clicks == 2);
    SET(subtitles[0], SubtitleSequence, (uintptr_t)&speech);
    subtitle(0);
    ignore_click = true;
    const unsigned before_ignored = sos_skip_dialogue_uses();
    press();
    CHECK(clicks == 3 && game.line.entry == 0 && speed_writes == 0);
    CHECK(sos_skip_dialogue_uses() == before_ignored);
    ignore_click = false;
    paused = true;
    press();
    CHECK(clicks == 3);
    paused = false;
    uintptr_t menu[5] = {0}, menus[5] = {0};
    menu[4] = (uintptr_t)menus;
    SET(menus, ListSize, (int32_t)2);
    on_menu_changed(&(SosCheatContext){.rbx = (uintptr_t)menu}, NULL);
    press();
    CHECK(clicks == 3);
    SET(menus, ListSize, (int32_t)0);
    on_menu_changed(&(SosCheatContext){.rbx = (uintptr_t)menu}, NULL);
    sample(0); sample(1);
    focus = 3;
    update();
    CHECK(clicks == 3);
    sample(0); sample(0); sample(1);
    sos_skip_dialogue_input(1, 0, ((uint64_t)focus << 32) | 987);
    update();
    CHECK(clicks == 3);

    pthread_t worker;
    const int launched = pthread_create(&worker, NULL, input_worker, NULL);
    CHECK(launched == 0);
    if (launched == 0) CHECK(pthread_join(worker, NULL) == 0);
    CHECK(clicks == 3);
    update();
    CHECK(clicks == 4);
    on_close(&(SosCheatContext){.rdi = (uintptr_t)conversation}, NULL);
    press();
    CHECK(clicks == 4);
    setup();
    game.conversations[1] = (Conversation){999, 888, {0}};
    press();
    CHECK(clicks == 0);
}

#ifndef PAD_DRIVER
static void test_input_gate(void) {
    setup();
    press();
    CHECK(clicks == 1);
    setup();
    sos_skip_dialogue_input(1, 0, (uint64_t)focus << 32);
    sos_skip_dialogue_input(1, 1, (uint64_t)focus << 32);
    update();
    CHECK(clicks == 0);
    sos_skip_dialogue_input(0, 0, (uint64_t)focus << 32);
    press();
    CHECK(clicks == 1);

    setup();
    press();
    CHECK(clicks == 1);
    sos_skip_dialogue_input(1, 0, (uint64_t)focus << 32);
    update();
    CHECK(clicks == 1);
    sos_skip_dialogue_input(0, 0, (uint64_t)focus << 32);
    press();
    CHECK(clicks == 2);
}
#endif

static void test_diagnostics(void) {
#define COUNT(field) atomic_load(&activity.field)
    setup();
    const unsigned requests = COUNT(requests), skipped = COUNT(skipped), no_line = COUNT(no_line), scenes = COUNT(scenes);
    const uint64_t updates = COUNT(runs[Update]);
    press();
    CHECK(COUNT(requests) == requests + 1 && COUNT(skipped) == skipped + 1 && COUNT(scenes) == scenes + 1);
    handlers[Update](&(SosCheatContext){0}, NULL);
    CHECK(COUNT(runs[Update]) == updates + 1);
    on_responses(&(SosCheatContext){.rdi = (uintptr_t)view}, NULL);
    press();
    CHECK(COUNT(no_line) == no_line + 1 && COUNT(requests) == requests + 1);
    sos_skip_dialogue_report();
#undef COUNT
}

#ifdef PAD_DRIVER
/* From the control the player holds, through the game's own pad read, to the line and the scene speed. */
static void test_pad(PadDriverOrigin used) {
    const unsigned origin_count = atomic_load(&activity.presses[used]);
    origin_used = used;
    setup();
    press();
    CHECK(clicks == 1 && speed == 10 && atomic_load(&activity.presses[used]) == origin_count + 1);
    update();
    sample(1);
    update();
    CHECK(clicks == 1);

    setup();
    pad_driver_hold(used, PAD_DRIVER_CONFIRM, 1);
    CHECK(pad_driver_read() != 0);
    update();
    CHECK(clicks == 0);
    pad_driver_hold(used, PAD_DRIVER_CONFIRM, 0);
    while (pad_driver_read()) {}

    if (used != PAD_DRIVER_KEYBOARD) {
        setup();
        pad_driver_bind(1);
        press();
        CHECK(clicks == 0);
        sample(0);
        pad_driver_hold(used, PAD_DRIVER_WEST, 1);
        CHECK(pad_driver_read() != 0);
        update();
        CHECK(clicks == 1);
        pad_driver_hold(used, PAD_DRIVER_WEST, 0);
        while (pad_driver_read()) {}
        pad_driver_bind(0);
        press();
        CHECK(clicks == 2);
    }

    setup();
    overlay = 1;
    sample(1);
    update();
    overlay = 0;
    pad_driver_read();
    update();
    CHECK(clicks == 0);
    sample(0);
    overlay = 1;
    sample(1);
    overlay = 0;
    sample(0);
    update();
    CHECK(clicks == 0);
    press();
    CHECK(clicks == 1);

    setup();
    focus = 2;
    sample(0);
    sample(1);
    update();
    CHECK(clicks == 0);
    focus = 1;
    sample(0);
    press();
    CHECK(clicks == 1);

    setup();
    if (used == PAD_DRIVER_SCREEN) {
        pad_driver_hold(used, PAD_DRIVER_SKIP, 1);
        pad_driver_hold(used, PAD_DRIVER_SKIP, 0);
        pad_driver_read();
        update();
        CHECK(clicks == 1);
        sample(0);
        pad_driver_gamepad(0);
        sample(0);
        press();
        CHECK(clicks == 2);
        pad_driver_gamepad(1);
        sample(0);
    }
    handlers[SceneChange](&(SosCheatContext){0}, NULL);
    press();
    CHECK(clicks == (used == PAD_DRIVER_SCREEN ? 2 : 0));
    setup();
    press();
    CHECK(clicks == 1);
    handlers[SaveLoad](&(SosCheatContext){0}, NULL);
    CHECK(speed == 0.75);
    setup();
    press();
    CHECK(clicks == 1 && speed == 10);
    sample(0);
}
#endif

static void test_timeline(void) {
    setup();
    game.conversations[0] = (Conversation){0};
    struct {
        SosCheatContext context;
        uint8_t red_zone[128];
        uintptr_t return_address, intermediate[2];
        SosCheatContext mixer_context;
        uint8_t mixer_red_zone[128];
        uintptr_t top;
    } stack = {0};
    stack.context.rdi = (uintptr_t)conversation;
    stack.context.rdx = (uintptr_t)view;
    stack.context.rbp = (uintptr_t)stack.intermediate;
    stack.intermediate[0] = sos_cheat_guest_rsp(&stack.mixer_context) - sizeof(uintptr_t);
    stack.intermediate[1] = game.profile->hooks[ConversationMixer].rva + 0x58a;
    stack_end = (uintptr_t)&stack + sizeof(stack);
    stack.mixer_context.rsi = origin.pointer;
    stack.mixer_context.rdx = origin.version;
    on_conversation_mixer(&stack.mixer_context, NULL);
    on_initialize(&stack.context, NULL);
    CHECK(same_handle(game.conversations[0].origin, origin));
    subtitle(0);
    const unsigned before_scene = sos_skip_dialogue_uses();
    press();
    CHECK(game.acceleration.active && speed == 10 && clicks == 1);
    CHECK(sos_skip_dialogue_uses() > before_scene);
    press();
    CHECK(clicks == 2 && game.acceleration.pending == 2);
    check_acceleration(game.acceleration.deadline - 1);
    CHECK(speed == 10);
    game.acceleration.deadline = monotonic_ms();
    on_tick(NULL, NULL);
    CHECK(!game.acceleration.active && speed == 0.75 && speed_writes == 2);

    setup();
    press();
    speed = 2.0;
    on_tick(NULL, NULL);
    CHECK(speed == 2 && speed_writes == 1 && !game.acceleration.active);
    setup();
    press();
    root_alive = false;
    on_tick(NULL, NULL);
    CHECK(speed_writes == 1 && !game.acceleration.active);

    setup();
    final_line = true;
    press();
    mixer_alive = false;
    on_tick(NULL, NULL);
    CHECK(speed_writes == 2 && speed == 0.75 && !game.acceleration.active);

    for (int changed = 0; changed < 4; ++changed) {
        setup();
        press();
        if (changed == 0) root_replaced = true;
        if (changed == 1) director_graph_changed = true;
        if (changed == 2) mixer_graph_changed = true;
        if (changed == 3) SET(director, ObjectNative, (uintptr_t)0);
        on_tick(NULL, NULL);
        CHECK(!game.acceleration.active && !game.acceleration.pending && speed == 0.75 && speed_writes == 2);
        root_replaced = director_graph_changed = mixer_graph_changed = false;
        SET(director, ObjectNative, (uintptr_t)1);
        press();
        CHECK(game.acceleration.active && game.acceleration.pending == 1 && speed == 10);
    }

    const SosCheatHandler end[] = {on_scene_change, on_save_load, on_title, on_graph_stop};
    for (unsigned i = 0; i < sizeof(end) / sizeof(*end); ++i) {
        setup();
        press();
        const uintptr_t target = i == 3 ? 123 : (uintptr_t)conversation;
        end[i](&(SosCheatContext){.rdi = target, .rsi = mixer.pointer, .rdx = mixer.version}, NULL);
        CHECK(speed == 0.75 && !game.acceleration.active);
    }
    setup();
    press();
    playhead += speed * 0.05;
    on_timeline_evaluate(&(SosCheatContext){.rsi = root.pointer, .rdx = root.version}, NULL);
    CHECK(game.acceleration.last_time == 1.5);
    playhead += 1;
    on_timeline_evaluate(&(SosCheatContext){.rsi = root.pointer, .rdx = root.version}, NULL);
    CHECK(game.acceleration.last_time == 2.5);
    playhead = 0;
    on_timeline_evaluate(&(SosCheatContext){.rsi = root.pointer, .rdx = root.version}, NULL);
    CHECK(!game.acceleration.active && speed == 0.75);

    setup();
    refuse_speed = true;
    press();
    CHECK(clicks == 1 && speed == 0.75 && speed_writes == 1 && !game.acceleration.active);

    for (int condition = 0; condition < 12; ++condition) {
        setup();
        switch (condition) {
        case 0: duration = 14; break;
        case 1: game.conversations[0].origin = (Handle){0}; break;
        case 2: graph_alive = false; break;
        case 3: playing = false; break;
        case 4: roots = 2; break;
        case 5: SET(director, ObjectNative, (uintptr_t)0); break;
        case 6: game.mixers[0].seen = 0; break;
        case 7: game.mixers[1] = game.mixers[0]; break;
        case 8: ++game.mixers[0].playable.version; break;
        case 9: root_alive = false; break;
        case 10: ++game.conversations[0].origin.version; break;
        case 11: game.playables_state = -1; break;
        }
        press();
        CHECK(clicks == 1 && speed_writes == 0 && !game.acceleration.active);
    }
}

static void test_invalidation(void) {
    for (unsigned scenario = 1; scenario <= 5; ++scenario) {
        setup();
        if (scenario != 4) press();
        if (scenario == 1) {
            destroyed_view = malloc(sizeof(view));
            CHECK(destroyed_view != NULL);
            if (!destroyed_view) return;
            memcpy(destroyed_view, view, sizeof(view));
            game.line.view = game.conversations[0].view = (uintptr_t)destroyed_view;
            SET(conversation, ControllerView, (uintptr_t)destroyed_view);
        }
        callback_scenario = scenario;
        press();
        CHECK(game.manual.return_slot == 0 && !game.acceleration.active && speed == 0.75);
        CHECK(clicks == (scenario == 4 ? 1 : 2));
    }
}

typedef struct {
    unsigned played, broadcasts;
} MixerFixture;

static bool evaluate_continue(MixerFixture *fixture, unsigned input, unsigned operation, uintptr_t object,
                              Handle handle) {
    struct {
        SosCheatContext context;
        uint8_t red_zone[128];
        uintptr_t return_address;
    } entry = {.context = {.rdi = object, .rsi = handle.pointer, .rdx = handle.version}};
    on_continue_mixer(&entry.context, NULL);
    if (fixture->played & (1u << input)) return false;
    fixture->played |= 1u << input;

    const uintptr_t frame = sos_cheat_guest_rsp(&entry.context) - sizeof(uintptr_t);
    SET((void *)(frame - 0x60), 0, handle.pointer);
    SET((void *)(frame - 0x54), 0, handle.version);
    SET((void *)(frame - 0x50), 0, origin.pointer);
    SET((void *)(frame - 0x48), 0, origin.version);
    SosCheatContext context = {.rbp = frame, .r13 = input, .r15 = object, .rax = operation};
    if (on_before_continue(&context, NULL)) return false;
    ++fixture->broadcasts;
    if (operation == 0) on_after_broadcast(&context, NULL);
    return true;
}

static void test_intro_replay(void) {
    setup();
    duration = 70.200;
    speed = 1;
    playhead = 5.300;
    MixerFixture replay = {0};
    const double authored[] = {6.900, 9.817, 12.033, 17.683, 21.217, 24.450, 31.333, 36.886,
                               38.836, 41.452, 45.767, 48.550, 54.367};

    press();
    playhead = 6.965;
    CHECK(!evaluate_continue(&replay, 0, 0, 123, mixer));
    CHECK(speed == 1 && !game.acceleration.active);

    playhead = 7.049;
    for (unsigned i = 1; i <= 5; ++i) {
        press();
        press();
        playhead = authored[i] + 0.02;
        CHECK(!evaluate_continue(&replay, i, 0, 123, mixer) && speed == 10);
    }
    press();
    final_line = true;
    press();
    CHECK(clicks == 13 && game.acceleration.source_closed && game.acceleration.pending == 7 && !game.line.view);

    playhead = 31.380;
    CHECK(evaluate_continue(&replay, 13, 1, 123, mixer));
    CHECK(game.acceleration.pending == 7 && speed == 10);
    game.acceleration.deadline = monotonic_ms() + 1000;
    const uint64_t deadline = game.acceleration.deadline;
    CHECK(!evaluate_continue(&replay, 6, 0, 123, mixer));
    CHECK(game.acceleration.pending == 6 && game.acceleration.deadline > deadline && speed == 10);
    CHECK(!evaluate_continue(&replay, 6, 0, 123, mixer) && game.acceleration.pending == 6);

    for (unsigned i = 7; i < sizeof(authored) / sizeof(*authored); ++i) {
        playhead = authored[i] + 0.02;
        on_timeline_evaluate(&(SosCheatContext){.rsi = root.pointer, .rdx = root.version}, NULL);
        CHECK(!evaluate_continue(&replay, i, 0, 123, mixer));
        CHECK(game.acceleration.pending == 12 - i);
        CHECK(speed == (i < 12 ? 10 : 1));
    }
    CHECK(replay.played == ((1u << 14) - 1) && replay.broadcasts == 1 && speed_writes == 4);
    CHECK(evaluate_continue(&replay, 14, 0, 123, mixer));
    CHECK(replay.broadcasts == 2 && !game.acceleration.active);
    playhead = duration;
    playing = false;
    on_graph_stop(&(SosCheatContext){.rdi = 123, .rsi = mixer.pointer, .rdx = mixer.version}, NULL);
    CHECK(!game.observed.mixer_object && speed == 1);
}

/* One run of a timeline frame by frame: the hooks see each frame as in the game, the clips are sampled at one instant, and the
 * launcher's force and the scripted walk advance with the frame time, not with the timeline. */
typedef struct {
    double frame, start, stop_at;
    const EventClip *events;
    unsigned event_count;
    const double *presses;
    unsigned press_count;
    void (*interrupt)(void);
} Scenario;

typedef struct {
    unsigned order[2 * MaxClips], played, times[MaxClips];
    unsigned delivered, consumed, clicks, original_frames;
    double force_seconds, walk_seconds, walk_before_fight, fastest, elapsed;
    bool interrupted;
} Run;

static void evaluate_timeline(void) {
    on_timeline_evaluate(&(SosCheatContext){.rsi = root.pointer, .rdx = root.version}, NULL);
}

static Run play(const Scenario *scenario) {
    static const double continues[] = {
#define X(start) start,
        PORT3_S040_CONTINUES(X)
#undef X
    };
    Run run = {0};
    bool inside[MaxClips] = {false}, force = false, walking = false;
    unsigned pressed = 0;
    MixerFixture mixer_state = {0};
    setup();
    make_timeline(scenario->events, scenario->event_count);
    duration = PORT3_S040_DURATION;
    speed = 1;
    playhead = scenario->start;
    while (playhead < duration && run.elapsed < 60) {
        if (scenario->stop_at && playhead >= scenario->stop_at) {
            scenario->interrupt();
            run.interrupted = true;
            break;
        }
        if (pressed < scenario->press_count && playhead >= scenario->presses[pressed]) {
            ++pressed;
            press();
        }
        on_tick(NULL, NULL);
        run.elapsed += scenario->frame;
        if (force) run.force_seconds += scenario->frame;
        if (walking) run.walk_seconds += scenario->frame;
        if (speed == 1) ++run.original_frames;
        if (speed > run.fastest) run.fastest = speed;
        playhead += speed * scenario->frame;
        evaluate_timeline();
        for (unsigned i = 0; i < scenario->event_count; ++i) {
            const EventClip *event = &scenario->events[i];
            const bool now = playhead >= event->start && playhead < event->start + event->duration;
            if (now && !inside[i]) {
                run.order[run.played++] = i;
                ++run.times[i];
                if (event->kind == ActivateForce) force = true;
                if (event->kind == Deactivate) force = false;
                if (event->kind == ActivateCoroutine) walking = true;
                if (!strcmp(event->name, "StartFight")) run.walk_before_fight = run.walk_seconds;
            }
            inside[i] = now;
        }
        for (unsigned i = 0; i < sizeof(continues) / sizeof(*continues); ++i)
            if (playhead >= continues[i] && playhead < continues[i] + 1 && !(mixer_state.played & (1u << i))) {
                if (evaluate_continue(&mixer_state, i, 0, 123, mixer)) ++run.delivered;
                else ++run.consumed;
            }
    }
    run.clicks = (unsigned)clicks;
    return run;
}

static bool same_events(const Run *a, const Run *b, unsigned count) {
    bool same = a->played == b->played && a->played == count;
    for (unsigned i = 0; same && i < count; ++i) same = a->times[i] == 1 && b->times[i] == 1 && a->order[i] == b->order[i];
    return same;
}

static const EventClip port3_s040[] = {
#define X(start, duration, kind, name) {start, duration, kind, name},
    PORT3_S040_CLIPS(X)
#undef X
};
enum { Port3Clips = sizeof(port3_s040) / sizeof(*port3_s040) };

static void test_port3_launch(void) {
    static const struct { double at[8]; unsigned count; } presses[] = {
        {{4.467}, 1}, {{7.333, 7.6}, 2}, {{8.233, 8.5}, 2}, {{18.569}, 1}, {{4.467, 7.333, 7.6}, 3}, {{0.6, 3.6, 7.0, 17.0}, 4},
        {{12.0}, 1}, {{13.0, 13.2}, 2}, {{8.0, 9.0}, 2},
    };
    static const double frames[] = {1.0 / 60, 1.0 / 30};
    for (unsigned f = 0; f < sizeof(frames) / sizeof(*frames); ++f) {
        Scenario scenario = {.frame = frames[f], .events = port3_s040, .event_count = Port3Clips};
        const Run plain = play(&scenario);
        CHECK(plain.played == Port3Clips && plain.delivered == 4 && plain.clicks == 0 && plain.fastest == 1);
        CHECK(plain.force_seconds > 1.5 && plain.force_seconds < 1.65);
        for (unsigned i = 0; i < sizeof(presses) / sizeof(*presses); ++i) {
            scenario.presses = presses[i].at;
            scenario.press_count = presses[i].count;
            const Run skipped = play(&scenario);
            CHECK(same_events(&skipped, &plain, Port3Clips));
            CHECK(fabs(skipped.force_seconds - plain.force_seconds) <= 2 * frames[f]);
            CHECK(fabs(skipped.walk_before_fight - plain.walk_before_fight) <= 2 * frames[f]);
            CHECK(skipped.clicks == presses[i].count && skipped.consumed == skipped.clicks);
            CHECK(skipped.delivered + skipped.consumed == 4);
            CHECK(!game.acceleration.active && speed == 1);
            if (presses[i].at[0] < 5) CHECK(skipped.fastest > 5 && skipped.elapsed < plain.elapsed - 1);
        }
    }
    CHECK(game.pacing.hold_cause && game.pacing.hold_start == 8.667 && game.pacing.hold_end == 20.933);
}

static void leave_scene(void) { on_scene_change(&(SosCheatContext){0}, NULL); }
static void load_save(void) { on_save_load(&(SosCheatContext){0}, NULL); }
static void return_to_title(void) { on_title(&(SosCheatContext){0}, NULL); }
static void stop_graph(void) {
    on_graph_stop(&(SosCheatContext){.rdi = 123, .rsi = mixer.pointer, .rdx = mixer.version}, NULL);
}
static void destroy_director(void) {
    SET(director, ObjectNative, (uintptr_t)0);
    on_tick(NULL, NULL);
}
static void rewind_timeline(void) {
    playhead = 0;
    evaluate_timeline();
}

static void test_port3_interruptions(void) {
    static void (*const interrupts[])(void) = {leave_scene, load_save, return_to_title, stop_graph, destroy_director, rewind_timeline};
    static const double early[] = {4.467, 4.6}, during[] = {7.333, 7.6};
    Scenario scenario = {.frame = 1.0 / 60, .events = port3_s040, .event_count = Port3Clips};
    const Run plain = play(&scenario);
    for (unsigned i = 0; i < sizeof(interrupts) / sizeof(*interrupts); ++i)
        for (unsigned held = 0; held < 2; ++held) {
            scenario.presses = held ? during : early;
            scenario.press_count = 2;
            scenario.stop_at = held ? 13 : 5.5;
            scenario.interrupt = interrupts[i];
            CHECK(play(&scenario).interrupted);
            CHECK(!game.acceleration.active && game.acceleration.pending == 0 && speed == 1);
            SET(director, ObjectNative, (uintptr_t)1);

            scenario.stop_at = 0;
            const Run again = play(&scenario);
            CHECK(same_events(&again, &plain, Port3Clips) && again.consumed == 2);
            CHECK(fabs(again.force_seconds - plain.force_seconds) <= 2 * scenario.frame);
        }
}

static void test_port3_pending(void) {
    setup();
    make_timeline(port3_s040, Port3Clips);
    duration = PORT3_S040_DURATION;
    speed = 1;
    playhead = 7.333;
    MixerFixture state = {.played = 3};
    press();
    press();
    CHECK(game.acceleration.pending == 2 && speed > 1);
    playhead = 9;
    evaluate_timeline();
    CHECK(game.acceleration.held && speed == 1);
    const int writes = speed_writes;
    press();
    CHECK(clicks == 3 && game.acceleration.pending == 3 && speed == 1);

    game.acceleration.deadline = monotonic_ms() + 1000;
    playhead = 9.1;
    evaluate_timeline();
    CHECK(game.acceleration.deadline > monotonic_ms() + 2000 && speed_writes == writes);
    const uint64_t deadline = game.acceleration.deadline = monotonic_ms() + 1000;
    evaluate_timeline();
    CHECK(game.acceleration.deadline == deadline);

    playhead = 16.4;
    evaluate_timeline();
    CHECK(!evaluate_continue(&state, 2, 0, 123, mixer) && game.acceleration.pending == 2);
    CHECK(!evaluate_continue(&state, 2, 0, 123, mixer) && game.acceleration.pending == 2);
    speed = 2;
    on_tick(NULL, NULL);
    CHECK(!game.acceleration.active && speed == 2);
    CHECK(evaluate_continue(&state, 3, 0, 123, mixer));
}

static void test_short_and_close_clips(void) {
    static const EventClip events[] = {
        {5.150, 0.050, PerformAction, "second"}, {5.100, 0.500, PerformAction, "first"}, {6.000, 0.034, ToggleFlagTrueByObject, "flag"},
        {4.840, 0.500, RemoveEffect, "after"}, {4.800, 0.500, ApplyEffect, "before"}, {9.000, 0.050, Activate, "door"},
    };
    static const double frames[] = {1.0 / 60, 1.0 / 30};
    for (unsigned phase = 0; phase < 20; ++phase) {
        Scenario scenario = {.frame = frames[phase & 1], .events = events, .event_count = 6};
        const Run plain = play(&scenario);
        const double presses[] = {3.6 + 0.017 * phase, 4};
        scenario.presses = presses;
        scenario.press_count = 2;
        const Run skipped = play(&scenario);
        CHECK(skipped.consumed == 2 && skipped.fastest == 10 && skipped.elapsed < plain.elapsed);
        CHECK(same_events(&skipped, &plain, 6));
        CHECK(!game.pacing.hold_cause);
    }
}

static void test_real_time_clips(void) {
    static const struct { ClipKind kind; bool held; } kinds[] = {
        {ActivateForce, true}, {ActivateCoroutine, true}, {ActivateNested, true}, {Force, true}, {CineMovement, true},
        {OverrideForce, true}, {DefaultForce, true}, {OwnerForce, true}, {Activate, false}, {ActivateIdleInvoker, false},
        {DeactivateForce, false}, {Teleporter, false}, {PerformAction, false}, {DestroySelf, false},
    };
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(*kinds); ++i) {
        const EventClip events[] = {{0.500, 0.200, PerformAction, "earlier"}, {1.800, 0.400, PerformAction, "overlap"},
                                    {2.000, 1.000, kinds[i].kind, "subject"}, {6.000, 1.000, PerformAction, "next"}};
        setup();
        make_timeline(events, 4);
        speed = 1;
        press();
        CHECK(game.acceleration.active && game.pacing.count == 4 && speed > 1);
        CHECK((game.pacing.hold_cause != NULL) == kinds[i].held);
        playhead = 2.5;
        evaluate_timeline();
        CHECK((speed == 1) == kinds[i].held);
        if (kinds[i].held) CHECK(game.pacing.hold_start == 1.8 && game.pacing.hold_end == 6);
        playhead = 6;
        evaluate_timeline();
        CHECK(speed == 10 && game.acceleration.active);
    }

    static EventClip many[MaxClips];
    for (unsigned i = 0; i < MaxClips; ++i) many[i] = (EventClip){20 + i * 0.01, 1, PerformAction, "many"};
    for (unsigned refused = 0; refused < 5; ++refused) {
        setup();
        make_timeline(many, refused == 0 ? MaxClips : MaxGameplayClips);
        if (refused == 1) timeline_unreadable = true;
        if (refused == 2) SET(&tree_object, TreeEntries, (uintptr_t)0);
        if (refused == 3) SET(&clip_objects[7].clip, ClipStart, (double)NAN);
        press();
        CHECK(clicks == 1 && (speed_writes == 0) == (refused < 4) && game.acceleration.active == (refused == 4));
    }
}

static void test_conversation_boundaries(void) {
    setup();
    final_line = true;
    press();
    CHECK(game.acceleration.source_closed && speed == 10);

    struct {
        SosCheatContext context;
        uint8_t red_zone[128];
        uintptr_t ret, mixer_rbp[2];
    } stack = {.context = {.rdi = (uintptr_t)conversation, .rdx = (uintptr_t)view}};
    stack_end = (uintptr_t)&stack + sizeof(stack);
    game.origin_frame = (uintptr_t)stack.mixer_rbp;
    game.origin_playable = origin;
    stack.context.rbp = game.origin_frame;
    stack.ret = game.profile->hooks[ConversationMixer].rva + 0x58a;
    on_initialize(&stack.context, NULL);
    CHECK(game.acceleration.active && same_handle(game.conversations[0].origin, origin));
    SET(dialogue_entries[0], EntryConversation, (int32_t)456);
    subtitle(0);
    press();
    CHECK(game.acceleration.conversation == 456 && game.acceleration.source_closed &&
          game.acceleration.pending == 2 && speed_writes == 1);

    stack.context.rbp = 0;
    stack.ret = game.profile->scripted[0].begin + 4;
    on_initialize(&stack.context, NULL);
    CHECK(game.acceleration.active);
    stack.ret = game.profile->hooks[Update].rva + 4;
    on_initialize(&stack.context, NULL);
    CHECK(!game.acceleration.active && !game.acceleration.pending && speed == 0.75);
    MixerFixture other = {0};
    CHECK(evaluate_continue(&other, 0, 0, 123, mixer));
    game.conversations[0].origin = origin;
    SET(dialogue_entries[0], EntryConversation, (int32_t)123);
    subtitle(0);
    final_line = false;
    press();
    CHECK(game.acceleration.active && game.acceleration.pending == 1 && speed == 10);
}

static int return_from_stub;
static int ABI stub_handler(SosCheatContext *context, SosCheatVector *vectors) {
    (void)vectors;
#if defined(__x86_64__)
    __asm__ __volatile__("vxorps %%ymm15, %%ymm15, %%ymm15" ::: "xmm15");
#endif
    CHECK(context->rdi != 0);
    return return_from_stub;
}

static const uint8_t *native_return;

static int call_guest(const uint8_t *code, uint64_t first, uint64_t second) {
    return (int)sos_guest_call_ints(code, (const uint64_t[]){first, second}, 2);
}

static void ABI native_click(uintptr_t view_arg, const void *method, uintptr_t entry_rsp) {
    CHECK(*(const uint8_t *const *)entry_rsp == native_return);
    CHECK(game.manual.return_slot == entry_rsp && (entry_rsp & 15) == 8);
    CHECK(game.manual.dispatched && !game.manual.finished);
    click(view_arg, method);
}

static void test_native_stub(void) {
    if (!sos_guest_avx()) {
        printf("  native stub: NOT RUN, no AVX\n");
        return;
    }
    enum { Page = 4096, Code = 64, Stub = 128, UpdateCode = 768, UpdateExit = 784, Caller = 832,
           UpdateStub = 1024, ExitStub = 1536, ClickCode = 2048, MixerCode = 2176, MixerStub = 2304, AbiCheck = 2816 };
#ifdef _WIN32
    uint8_t *memory = VirtualAlloc(NULL, Page, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
    uint8_t *memory = mmap(NULL, Page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) memory = NULL;
#endif
    CHECK(memory != NULL);
    if (!memory) return;
    const uint8_t write_value[] = {0xc7, 0x07, 0x07, 0, 0, 0, 0xc3};
    memcpy(memory + Code, write_value, sizeof(write_value));
    const SosCheatSite site = {.length = 5, .executed = 5, .rip_displacement = 1,
                              .original = {0xe9, Code - 5, 0, 0, 0}};
    SosCheatDetour detour;
    CHECK(sos_cheat_stub_build_with_return(memory + Stub, SOS_CHEAT_STUB_SIZE, memory, &site, stub_handler));
    const int prepared = sos_cheat_detour_prepare(&detour, memory, &site, memory + Stub);
    CHECK(prepared);
    const SosCheatSite update_site = {.rva = UpdateCode, .length = 6, .executed = 6, .rip_displacement = -1,
                                     .original = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50}};
    const SosCheatSite exit_site = {.rva = UpdateExit, .length = 5, .executed = 3, .rip_displacement = -1,
                                   .original = {0x5b, 0x5d, 0xc3}};
    const uint8_t update_body[] = {0x48, 0x8d, 0x64, 0x24, 0x08, 0xeb, 0x03};
    memcpy(memory + UpdateCode + update_site.length, update_body, sizeof(update_body));
    const uint8_t caller[] = {0x48, 0x83, 0xec, 0x08, 0xe8, 0xb7, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4, 0x08, 0xc3};
    memcpy(memory + Caller, caller, sizeof(caller));
    const uint8_t click_code[] = {
        0x55, 0x48, 0x89, 0xe5, 0x57, 0x56,           // push rbp; mov rbp,rsp; push rdi; push rsi
        0xe8, 0xf5, 0xfa, 0xff, 0xff,                 // call Update again
        0x5e, 0x5f, 0x5d, 0x48, 0x89, 0xe2,           // pop rsi; pop rdi; pop rbp; mov rdx,rsp
        0xff, 0x25, 0, 0, 0, 0,
    };
    const uint64_t target = sos_guest_handler((const void *)native_click, "native_click");
    memcpy(memory + ClickCode, click_code, sizeof(click_code));
    memcpy(memory + ClickCode + sizeof(click_code), &target, sizeof(target));
    CHECK(sos_cheat_stub_build(memory + UpdateStub, SOS_CHEAT_STUB_SIZE, memory, &update_site, handlers[Update]));
    CHECK(sos_cheat_stub_build_with_tail(memory + ExitStub, SOS_CHEAT_STUB_SIZE, memory, &exit_site,
                                        handlers[UpdateReturn], memory + ClickCode));
    SosCheatDetour update_detour, exit_detour;
    const bool native_prepared =
        sos_cheat_detour_prepare(&update_detour, memory, &update_site, memory + UpdateStub) &&
        sos_cheat_detour_prepare(&exit_detour, memory, &exit_site, memory + ExitStub);
    CHECK(native_prepared);
    if (native_prepared) {
        memcpy(update_detour.at, update_detour.patched, update_detour.length);
        memcpy(exit_detour.at, exit_detour.patched, exit_detour.length);
    }
    const uint8_t mixer_code[] = {
        0x85, 0xf6,                               // test esi, esi
        0x0f, 0x85, 0x07, 0, 0, 0,               // jne native loop
        0xc7, 0x07, 0x07, 0, 0, 0, 0xc3,         // broadcast side effect
        0xc7, 0x07, 0x09, 0, 0, 0,               // native loop side effect
        0x0f, 0x94, 0xc0, 0x0f, 0xb6, 0xc0, 0xc3,
    };
    const SosCheatSite mixer_site = {.rva = MixerCode + 2, .length = 6, .executed = 6, .rip_displacement = 2,
        .original = {0x0f, 0x85, 0x07, 0, 0, 0}, .method = {MixerCode, MixerCode + sizeof(mixer_code)}};
    memcpy(memory + MixerCode, mixer_code, sizeof(mixer_code));
    SosCheatDetour mixer_detour;
    const bool branch_prepared =
        sos_cheat_stub_build_with_branch(memory + MixerStub, SOS_CHEAT_STUB_SIZE, memory, &mixer_site, stub_handler) &&
        sos_cheat_detour_prepare(&mixer_detour, memory, &mixer_site, memory + MixerStub);
    CHECK(branch_prepared);
    SosCheatSite invalid_branch = mixer_site;
    invalid_branch.method.end = MixerCode + 15;
    CHECK(!sos_cheat_stub_build_with_branch(memory + MixerStub, SOS_CHEAT_STUB_SIZE, memory, &invalid_branch, stub_handler));
    if (branch_prepared) memcpy(mixer_detour.at, mixer_detour.patched, mixer_detour.length);
    // Check RBX, the high half of YMM15, and a word in the mixer's red zone across the trampoline.
    const uint8_t abi_check[] = {
        0x53, 0xbb, 0xdf, 0x9b, 0x57, 0x13,
        0xc7, 0x44, 0x24, 0xe0, 0xc7, 0x5e, 0xa0, 0x53,
        0xc4, 0x41, 0x01, 0x76, 0xff, 0xc4, 0x43, 0x05, 0x18, 0xff, 0x01,
        0xe8, 0x62, 0xfd, 0xff, 0xff, 0x89, 0xc2,
        0xc4, 0x43, 0x7d, 0x19, 0xff, 0x01, 0xc5, 0x79, 0x7e, 0xf8, 0x83, 0xf0, 0xff,
        0x81, 0xf3, 0xdf, 0x9b, 0x57, 0x13, 0x09, 0xd8,
        0x81, 0x7c, 0x24, 0xe0, 0xc7, 0x5e, 0xa0, 0x53, 0x0f, 0x95, 0xc1, 0x0f, 0xb6, 0xc9, 0x09, 0xc8,
        0xd1, 0xe0, 0x09, 0xd0, 0x5b, 0xc3,
    };
    memcpy(memory + AbiCheck, abi_check, sizeof(abi_check));
    if (prepared) {
        memcpy(detour.at, detour.patched, detour.length);
#ifdef _WIN32
        DWORD old;
        const bool executable = VirtualProtect(memory, Page, PAGE_EXECUTE_READ, &old) != 0;
        FlushInstructionCache(GetCurrentProcess(), memory, Page);
#else
        const bool executable = mprotect(memory, Page, PROT_READ | PROT_EXEC) == 0;
#endif
        sos_guest_code_changed(memory, Page);
        CHECK(executable);
        if (executable) {
            int value = 0;
            return_from_stub = 1;
            call_guest(memory, SOS_GUEST_ARG(&value), 0);
            CHECK(value == 0);
            return_from_stub = 0;
            call_guest(memory, SOS_GUEST_ARG(&value), 0);
            CHECK(value == 7);
            if (branch_prepared) {
                const uint64_t out = SOS_GUEST_ARG(&value);
                call_guest(memory + MixerCode, out, 0);
                CHECK(value == 7);
                CHECK(call_guest(memory + MixerCode, out, 1) == 0 && value == 9);
                return_from_stub = 1;
                CHECK(call_guest(memory + MixerCode, out, 0) == 1 && value == 9);
                CHECK(call_guest(memory + AbiCheck, out, 0) == 1 && value == 9);
            }
            if (native_prepared) {
                setup();
#if defined(__x86_64__)
                __asm__ __volatile__("mov %%rsp, %0" : "=r"(stack_end));
                stack_end += sizeof(uintptr_t);
#else
                uint64_t low, high, exit_address;
                guest_cpu_call_info(&low, &high, &exit_address);
                stack_end = (uintptr_t)high;
#endif
                native_return = memory + Caller + 9;
                call_guest(memory + Caller, (uintptr_t)view, 0);
                CHECK(!game.manual.return_slot && clicks == 0);
                sample(0);
                sample(1);
                call_guest(memory + Caller, (uintptr_t)view, 1);
                CHECK(game.manual.finished && !game.acceleration.active && clicks == 1);
                on_tick(&(SosCheatContext){0}, NULL);
                CHECK(!game.manual.return_slot && game.acceleration.pending == 1 && speed == 10);
                sample(0);
            }
        }
    }
#ifdef _WIN32
    VirtualFree(memory, 0, MEM_RELEASE);
#else
    munmap(memory, Page);
#endif
}

#ifndef PAD_DRIVER
static void test_image(const Profile *profile, const char *path) {
    if (!path || !*path) return;
    enum { ExistingSpace = SOS_SKIP_INTRO_STUB_BYTES + 32 };
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    if (!file) return;
    uint64_t size = 0;
    char magic[8];
    CHECK(fread(magic, sizeof(magic), 1, file) == 1 && !memcmp(magic, "SOSBOOT1", sizeof(magic)));
    CHECK(fread(&size, sizeof(size), 1, file) == 1 && size == profile->size);
    uint8_t *image = calloc(1, profile->size + ExistingSpace + SOS_SKIP_DIALOGUE_STUB_BYTES);
    CHECK(image != NULL);
    if (!image) { fclose(file); return; }
    CHECK(fseek(file, -(long)profile->size, SEEK_END) == 0);
    CHECK(fread(image, (size_t)profile->size, 1, file) == 1);
    fclose(file);
    uint8_t *stubs = image + profile->size + ExistingSpace;
    const SosSkipDialogueInstall off = sos_skip_dialogue_install(image, size, profile->key, stubs, SOS_SKIP_DIALOGUE_STUB_BYTES, 0);
    CHECK(!off.dialogue_hooks && !strcmp(off.dialogue_status, "off") && !stubs[0]);
    image[profile->hooks[Destroy].rva] ^= 1;
    CHECK(!sos_skip_dialogue_install(image, size, profile->key, stubs, SOS_SKIP_DIALOGUE_STUB_BYTES, 1).dialogue_hooks);
    for (unsigned i = 0; i < HookCount; ++i)
        if (i != Destroy) CHECK(image[profile->hooks[i].rva] == profile->hooks[i].original[0]);
    image[profile->hooks[Destroy].rva] ^= 1;
    CHECK(!sos_skip_dialogue_install(image, size, profile->key, image, SOS_SKIP_DIALOGUE_STUB_BYTES, 1).dialogue_hooks);
    CHECK(!sos_skip_dialogue_install(image, size, profile->key, stubs, 10, 1).dialogue_hooks);
    CHECK(!sos_skip_dialogue_install(image, size, profiles[profile == profiles].key, stubs,
                                     SOS_SKIP_DIALOGUE_STUB_BYTES, 1).dialogue_hooks);
    CHECK(!strcmp(sos_reveal_full_map_apply(image, size, profile->key, 1), "enabled"));
    char status[128];
    CHECK(sos_skip_intro_apply(image, size, profile->key, image + size, SOS_SKIP_INTRO_STUB_BYTES, status, sizeof(status)));
    image[profile->hooks[BeforeContinue].rva] ^= 1;
    SosSkipDialogueInstall result = sos_skip_dialogue_install(image, size, profile->key, stubs, SOS_SKIP_DIALOGUE_STUB_BYTES, 1);
    CHECK(result.dialogue_hooks == ConversationMixer && result.scene_hooks == 0);
    for (unsigned i = 0; i < ConversationMixer; ++i) {
        CHECK(image[profile->hooks[i].rva] == 0xe9);
        memcpy(image + profile->hooks[i].rva, profile->hooks[i].original, profile->hooks[i].length);
    }
    CHECK(image[profile->hooks[ConversationMixer].rva] == profile->hooks[ConversationMixer].original[0]);
    image[profile->hooks[BeforeContinue].rva] ^= 1;
    result = sos_skip_dialogue_install(image, size, profile->key, stubs, SOS_SKIP_DIALOGUE_STUB_BYTES, 1);
    CHECK(result.dialogue_hooks == ConversationMixer && result.scene_hooks == HookCount - ConversationMixer);
    for (unsigned i = 0; i < HookCount; ++i) CHECK(image[profile->hooks[i].rva] == 0xe9);
    printf("  %s: %u dialogue hooks, %u timeline hooks\n", profile->key, result.dialogue_hooks, result.scene_hooks);
    free(image);
}
#endif

static void test_all(void) {
    test_input_and_dialogue();
    test_diagnostics();
    test_timeline();
    test_invalidation();
    test_intro_replay();
    test_port3_launch();
    test_port3_interruptions();
    test_port3_pending();
    test_short_and_close_clips();
    test_real_time_clips();
    test_conversation_boundaries();
    test_native_stub();
}

int main(int argc, char **argv) {
    if (!guest_start("Skip Dialogue")) return 1;
#ifdef PAD_DRIVER
    (void)argc;
    (void)argv;
    pad_driver_start(sos_skip_dialogue_input);
    static const char *const names[] = {"keyboard", "gamepad", "on-screen controller"};
    for (PadDriverOrigin used = 0; used < PAD_DRIVER_ORIGINS; ++used) {
        if (!pad_driver_has(used)) continue;
        const unsigned before = failures;
        test_pad(used);
        test_all();
        printf("  %s: %s to the skipped line: %s\n", pad_driver_name(), names[used], failures == before ? "ok" : "FAIL");
    }
#else
    test_input_gate();
    test_all();
    if (argc == 3) {
        test_image(&profiles[0], argv[1]);
        test_image(&profiles[1], argv[2]);
    }
#endif
    printf("Skip Dialogue: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
