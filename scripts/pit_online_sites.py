import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import build_evidence as evidence
import prompt_assets_check as assets
from il2cpp_index import ROOT, open_reported, relative_calls
from prompt_dialog import fnv64

OUT = ROOT / "src" / "sos_pit_online_sites.h"
MENU = "PitPlayerSelectMiniMenu"
PLAYING = "StateMachineStateTypes.PitModeCoOpStateMachine.PitMode_Playing"
PIT_MOUTH = "StateMachineStateTypes.PitModeCoOpStateMachine.PitMode_OnPitMouth"
PLAYER_SELECTION = "StateMachineStateTypes.UI.PitModeMenu.PitMenuState_PlayerSelection"
GENERIC = "GenericMiniMenu"
SELECTOR = "UiScripts.MiniMenuButtonSelector"
EVENT_SYSTEM = "UnityEngine.EventSystems.EventSystem"
SELECTABLE = "UnityEngine.UI.Selectable"
TITLE_STATE = "StateMachineStateTypes.UI.MainMenu.MainMenuState"
RETURN_MODULE = "EventModules.EventModule_ReturnToMainMenu"
RETURN_COROUTINE = "<Coroutine_ReturnToMainMenu>d__175"
DIALOGUE = "PixelCrushers.DialogueSystem.DialogueManager"
FADER = "UiScripts.ScreenFader"
MANAGER = "PitModeManager"
FIRSTPASS = "Assembly-CSharp-firstpass.dll"
CORE = "UnityEngine.CoreModule.dll"
SITES = (
    (MENU, "OnBeforeOpen", bytes.fromhex("55 48 89 e5 41 57")),
    (MENU, "OnBeforeClose", bytes.fromhex("55 48 89 e5 41 57")),
    ("GenericMiniMenu", "OnDisable", bytes.fromhex("55 48 89 e5 41 57")),
    (PLAYING, "EnterState", bytes.fromhex("55 48 89 e5 41 56")),
    (PLAYING, "ExitState", bytes.fromhex("55 48 89 e5 53")),
    (PLAYING, "OnDisable", b"\xe9"),
    (GENERIC, "<ToggleButtonInputEvents>g__OnLeftButtonClick|65_0", bytes.fromhex("55 48 89 e5 53")),
    (GENERIC, "<ToggleButtonInputEvents>g__OnRightButtonClick|65_2", bytes.fromhex("55 48 89 e5 53")),
    (PLAYER_SELECTION, "SetPlayerSelection", bytes.fromhex("55 48 89 e5 41 56"), 1),
    (EVENT_SYSTEM, "Update", bytes.fromhex("55 48 89 e5 41 57"), "UnityEngine.UI.dll"),
    (PIT_MOUTH, "EnterState", bytes.fromhex("55 48 89 e5 41 57")),
    (TITLE_STATE, "TickState", bytes.fromhex("55 48 89 e5 41 57")),
)
FUNCTIONS = (
    ("LEFT_BUTTON", GENERIC, "get_LeftButton"),
    ("RIGHT_BUTTON", GENERIC, "get_RightButton"),
    ("GET_INTERACTABLE", SELECTABLE, "get_interactable", "UnityEngine.UI.dll"),
    ("SET_INTERACTABLE", SELECTABLE, "set_interactable", "UnityEngine.UI.dll"),
    ("SELECT_VALID_BUTTON", GENERIC, "SelectValidButton"),
    ("FOCUSED_MENU", "Subsystems.MenuSubsystem", "get_FocusedMenu"),
    ("DIALOGUE_INSTANCE", DIALOGUE, "get_instance", FIRSTPASS),
    ("IS_PIT_MODE", MANAGER, "get_IsPitMode"),
    ("DISPOSE_CHEST_VFX", "PitGameUtils", "DisposeChestVFX"),
    ("REMOVE_PLAYERS", "PitPlayerUtils", "RemovePlayers"),
    ("RETURN_TO_MAIN_MENU", RETURN_MODULE, "ReturnToMainMenu"),
    ("IS_LOADING_LEVEL", "UnityEngine.Application", "get_isLoadingLevel", CORE),
    ("ERASE_FADER", FADER, "Erase"),
)


def resolve(index, owner, method, selector="Assembly-CSharp.dll"):
    if not isinstance(selector, int):
        return index.method_address(owner, method, selector)
    matches = [index._address(row) for cls in index.type_indices(owner)
               for row, item in index.type_methods(cls) if index.meta.string(item[0]) == method]
    return matches[selector]


def body(index, address):
    begin, end = index.method_bounds(address)
    return index.boot.read(begin, end - begin)


def check(ok, message):
    if not ok:
        raise SystemExit(message)


def site_table(build, index):
    lines = [f"static const SosPitOnlineBuild kPitOnlineBuild_{build.replace('.', '_')} = {{",
             f'    "CUSA57767-{build}", 0x{index.boot.size:x}ull,', "    {"]
    ranges = []
    for owner, method, prologue, *selector in SITES:
        address = resolve(index, owner, method, *selector)
        begin, end = index.method_bounds(address)
        data = body(index, address)
        check(data.startswith(prologue), f"{build}: changed entry for {owner}::{method}")
        relative = prologue == b"\xe9"
        size = 5 if relative else len(prologue)
        if relative:
            target = index.method_address(PLAYING, "StopCurrentPitRoutine")
            check(relative_calls(data[:size], address, {target}), f"{build}: the disable hook no longer stops the Pit routine")
        check(address % 16 + size <= 16, f"{build}: unaligned detour for {owner}::{method}")
        ranges.append((begin, end))
        original = ", ".join(f"0x{byte:02x}" for byte in data[:size])
        lines.append(f"        {{0x{address:x}u, {size}, {size}, -1, {int(relative)}, {{{original}}}, "
                     f"{{0x{begin:x}u, 0x{end:x}u}}, 0x{fnv64(data):016x}ull}},")
    lines += ["    },", "    {"]
    for _, owner, method, *selector in FUNCTIONS:
        address = resolve(index, owner, method, *selector)
        begin, end = index.method_bounds(address)
        lines.append(f"        {{0x{begin:x}u, 0x{end:x}u, 0x{fnv64(body(index, address)):016x}ull}},")
    menu_subsystem = index.field_offset("MenuSystem.Menu", "menuSubsystem")
    from pit_stats_sites import class_slot
    manager_slot = class_slot(index, MANAGER, "get_CurrentRunScore")
    lines += ["    },", f"    0x{menu_subsystem:x}u,", f"    0x{manager_slot:x}u,", "};"]
    check(index.enum_values("PlayerSelection") == {"OnePlayer": 0, "TwoPlayer": 1},
          f"{build}: native challenger enumeration changed")
    config = index.field_offset(GENERIC, "currentMiniMenuButtonConfig")
    for slot, (owner, method, _, *selector) in zip(("Left", "Right"), SITES[6:8]):
        address = resolve(index, owner, method, *selector)
        slot_offset = index.field_offset("EventModules.MiniMenuButtonConfig", slot + "MenuButton")
        check(bytes.fromhex("48 8b 83") + config.to_bytes(4, "little") in body(index, address) and
              bytes.fromhex("48 8b 70") + bytes([slot_offset]) in body(index, address),
              f"{build}: {slot} confirmation no longer uses its native button configuration")
    check_selection_path(build, index)
    check_title_return(build, index)
    check_pit_fade(build, index)
    prompts = [index.method_address(menu, "InitializeMiniMenu") for menu in (MENU, "SaveMiniMenu")]
    check(all(not begin <= p < end for begin, end in ranges for p in prompts),
          f"{build}: a lifecycle hook overlaps the controller glyph hook")
    check(all(end <= after for (_, end), (after, _) in zip(sorted(ranges), sorted(ranges)[1:])),
          f"{build}: overlapping Pit lifecycle hooks")

    for before, parent, method in (("OnBeforeOpen", "GenericMiniMenu", "OnBeforeOpen"),
                                   ("OnBeforeClose", "MenuSystem.Menu", "OnBeforeClose")):
        address = index.method_address(MENU, before)
        target = index.method_address(parent, method)
        check(relative_calls(body(index, address), address, {target}), f"{build}: {before} no longer calls its base lifecycle")

    setter = index.method_address("PitModeManager", "set_IsPitMode")
    setter_body = body(index, setter)
    check(bytes.fromhex("89 fb") in setter_body and bytes.fromhex("88 18") in setter_body,
          f"{build}: IsPitMode setter register or field changed")
    for method, value in (("EnterState", 1), ("ExitState", 0)):
        address = index.method_address(PIT_MOUTH, method)
        check(bytes((0xc6, 0x00, value)) in body(index, address),
              f"{build}: the inlined IsPitMode store in {method} changed")
    check_scene(build)
    return "\n".join(lines)


# The pause menu removes the Pit's players only in The Pit; ReturnToMainMenu with a live runner starts a Task that never reads
# it and drops pending saves, waits for the save system and reloads the saves before it loads the title.
def check_title_return(build, index):
    coroutine = index.method_address(RETURN_COROUTINE, "MoveNext")
    dispose = index.method_address("PitGameUtils", "DisposeChestVFX")
    remove = index.method_address("PitPlayerUtils", "RemovePlayers")
    leave = index.method_address(RETURN_MODULE, "ReturnToMainMenu")
    code = body(index, coroutine)
    calls = {target: at for at, target in relative_calls(code, coroutine, {dispose, remove, leave})}
    check(len(calls) == 3 and calls[dispose] < calls[remove] < calls[leave],
          f"{build}: the pause menu no longer returns through DisposeChestVFX, RemovePlayers and ReturnToMainMenu")
    guard = code.find(bytes.fromhex("48 8b 87 b8 00 00 00 80 38 00"))
    check(0 <= guard < calls[dispose] - coroutine, f"{build}: the Pit players are no longer removed only in Pit mode")
    fallback = index.method_address(RETURN_MODULE, "ReturnToMainMenuFallback")
    task = index.method_address(RETURN_MODULE, "Task_ReturnToMainMenu")
    leave_code = body(index, leave)
    check(bytes.fromhex("48 85 db") in leave_code and relative_calls(leave_code, leave, {fallback}) and
          relative_calls(leave_code, leave, {task}), f"{build}: ReturnToMainMenu no longer picks its path by its runner")
    task_code = body(index, task)
    check(task_code.startswith(bytes.fromhex("55 48 89 e5 41 56 53 48 83 ec 70 4c 8b 35")) and
          task_code[0x22:0x25] == bytes.fromhex("48 8d 3d"), f"{build}: Task_ReturnToMainMenu may read its runner")
    step = index.method_address("<Task_ReturnToMainMenu>d__6", "MoveNext")
    saves = [index.method_address("PS4Controller", "DropPendingNonCriticalSaves"),
             index.method_address("PS4SaveData", "WaitForSaveSystemIdle"),
             index.method_address("SaveSystem", "TryReloadingPlatformSaveData")]
    order = {}
    for at, target in relative_calls(body(index, step), step, set(saves)):
        order.setdefault(target, at)
    check(len(order) == 3 and order[saves[0]] < order[saves[1]] < order[saves[2]],
          f"{build}: the main menu Task no longer drops pending saves, waits for the save system and reloads the saves")
    tick = index.method_address(TITLE_STATE, "TickState")
    for state in ("Intro", "WaitForInputPress", "TransitionToButtons", "Inactive", "GameModeSelection", "DifficultySelection"):
        own = index.method_address(f"{TITLE_STATE}_{state}", "TickState")
        check(relative_calls(body(index, own), own, {tick}), f"{build}: the title state {state} no longer ticks its base")


# The Pit's transition fade outlives its scene: PitGameUtils.FadeToBlack keeps a DontDestroyOnLoad fader in PitModeManager's
# ScreenFader, only a room's coroutine fades it out, and the game's next Pit start erases whatever fader is left.
def check_pit_fade(build, index):
    erase = index.method_address(FADER, "Erase")
    start = index.method_address("PitMainMenu", "PitStartRoutine")
    code = body(index, start)
    check(len(relative_calls(code, start, {erase})) == 1 and bytes.fromhex("48 8b b8 08 01 00 00") in code and
          bytes.fromhex("48 c7 80 08 01 00 00 00 00 00 00") in code,
          f"{build}: the Pit start no longer erases and clears the fader its last run left")
    fade = index.method_address("<FadeToBlack>d__33", "MoveNext")
    kept = {index.method_address(FADER, "Init"), index.method_address(FADER, "DontDestroyOnLoad")}
    fade_code = body(index, fade)
    check(len({target for _, target in relative_calls(fade_code, fade, kept)}) == 2 and
          bytes.fromhex("4c 89 b0 08 01 00 00") in fade_code,
          f"{build}: the Pit's fade to black no longer keeps a scene-surviving fader in PitModeManager")
    erase_code = body(index, erase)
    check(bytes.fromhex("4c 8b 73 18") in erase_code and bytes.fromhex("c6 43 10 01") in erase_code,
          f"{build}: ScreenFader.Erase no longer destroys its root object")


def check_selection_path(build, index):
    select = index.method_address(GENERIC, "SelectValidButton")
    code = body(index, select)
    on_select = index.field_offset(GENERIC, "onSelectButton")
    buttons = index.field_offset(GENERIC, "buttonSelectables")
    check(bytes.fromhex("48 8b 83") + on_select.to_bytes(4, "little") in code and
          bytes.fromhex("48 8b 83") + buttons.to_bytes(4, "little") in code,
          f"{build}: SelectValidButton no longer walks its buttons and notifies onSelectButton")
    handler = index.method_address(SELECTOR, "OnSelectValidButton")
    update = index.method_address(SELECTOR, "UpdateDpadSelection")
    check(relative_calls(body(index, handler)[:5], handler, {update}),
          f"{build}: the selection callback no longer refreshes the native directional indicator")
    check(index.field_offset(GENERIC, "miniMenuButtonSelector") == 0x128,
          f"{build}: the menu's selector field moved")


def check_scene(build):
    media = evidence.media(build)
    scripts = assets.named_scripts(media)
    scenes = [media / name for name in ("level4", "level120")]
    if not scripts or not all(scene.is_file() for scene in scenes):
        evidence.report_content(build, "the Select Challengers scene", read=False)
        return
    for scene in scenes:
        data, objects = assets.parse(scene)
        menus = {p for p in objects if assets.script_of(data, objects, p) in scripts[MENU]}
        check(len(menus) == 1, f"{build}: {scene} must have one {MENU}")
        check(any(b"Select Challengers" in data[o:o + size] for o, size, _ in objects.values()),
              f"{build}: {scene} is missing its Select Challengers label")
    lobby = media / "level180"
    data, objects = assets.parse(lobby)
    configs = [data[o:o + size] for p, (o, size, _) in objects.items()
               if assets.script_of(data, objects, p) in scripts["PitMenuState_PlayerSelection"]]
    check(len(configs) == 1, f"{build}: the Pit lobby challenger configuration changed")
    config = configs[0]
    calls = [m for m in re.finditer(b"SetPlayerSelection", config)]
    check(len(calls) == 2 and config[0x568:0x56c] == b"9826" and config[0x5d0:0x5d4] == b"9827" and
          config[0x4e0:0x4e8] == config[0x524:0x52c] and config[0x4f0:0x4f8] == config[0x58c:0x594] and
          config[0x56c:0x574] == config[0x5f4:0x5fc] and config[0x5d4:0x5dc] == config[0x7b8:0x7c0] and
          all(config[m.end()+54:m.end()+58] == x.to_bytes(4, "little") for x, m in enumerate(calls)),
          f"{build}: Left and Right must call SetPlayerSelection with OnePlayer and TwoPlayer respectively")
    evidence.report_content(build, "Pit lobby serializes native One and Two Challengers confirmation")


def main():
    header = [
        "// Generated by scripts/pit_online_sites.py.",
        "#ifndef SOS_PIT_ONLINE_SITES_H",
        "#define SOS_PIT_ONLINE_SITES_H",
        "",
        '#include "sos_cheat_patch.h"',
        "",
        "enum {",
        *[f"    PIT_FN_{name}," for name, *_ in FUNCTIONS],
        "    PIT_FN_COUNT,",
        "};",
        "",
        "typedef struct {",
        "    const char *build;",
        "    uint64_t image_size;",
        f"    SosCheatSite sites[{len(SITES)}];",
        "    SosCheatFunction functions[PIT_FN_COUNT];",
        "    uint32_t menu_subsystem;",
        "    uint32_t manager_slot;",
        "} SosPitOnlineBuild;",
        "",
    ]
    rows = []
    for build in evidence.versions():
        index = open_reported(build, "Pit lifecycle hooks")
        if index:
            rows.append(site_table(build, index))
            print(f"{evidence.key_of(build)}: Pit lifecycle, inlined state, method entries and glyph separation verified")
            if "--fixtures" in sys.argv:
                folder = Path(sys.argv[sys.argv.index("--fixtures") + 1])
                target = folder / f"{evidence.key_of(build)}.sites"
                with target.open("xb") as output:
                    for owner, method, _, *selector in SITES:
                        output.write(body(index, resolve(index, owner, method, *selector)))
                    for _, owner, method, *selector in FUNCTIONS:
                        output.write(body(index, resolve(index, owner, method, *selector)))
    if "--check" in sys.argv:
        existing = OUT.read_text(encoding="utf-8")
        check(all(row in existing for row in rows), "The Pit lifecycle site table is stale")
    else:
        check(len(rows) == len(evidence.versions()), "Both installed builds are required to generate the site table")
        names = [f'    &kPitOnlineBuild_{build.replace(".", "_")},' for build in evidence.versions()]
        table = ["static const SosPitOnlineBuild *const kPitOnlineBuilds[] = {", *names, "};", "", "#endif", ""]
        OUT.write_text("\n".join([*header, "\n\n".join(rows), "", *table]), encoding="utf-8")


if __name__ == "__main__":
    main()
