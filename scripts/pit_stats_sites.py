"""Generates src/sos_pit_stats_sites.h: the Pit run statistics hooks of both builds, from their IL2CPP metadata and code.

Every site is a method entry with the 5 or 6 byte `push rbp; mov rbp, rsp; push reg` prologue the detours copy. The score
call sites are found by their calls to PitGameUtils::AddValueToScore and identified by the constant each one adds. Pit
progression lives in the global save (GlobalSaveDataV1.pitData), shared by every campaign slot.

    python scripts/pit_stats_sites.py            write the header (both builds required)
    python scripts/pit_stats_sites.py --check    verify the header against the installed builds
"""
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import build_evidence as evidence
from il2cpp_index import ROOT, open_reported, relative_calls
from prompt_dialog import fnv64

OUT = ROOT / "src" / "sos_pit_stats_sites.h"
STATES = "StateMachineStateTypes.PitModeCoOpStateMachine."
SITES = (
    ("RUN_SETUP", STATES + "PitMode_RunSetup", "EnterState"),
    ("VICTORY", STATES + "PitMode_Victory", "EnterState"),
    ("DEFEAT", STATES + "PitMode_Defeat", "EnterState"),
    ("RESET", STATES + "PitMode_Reset", "EnterState"),
    ("INITIAL_SETUP", STATES + "PitMode_InitialSetup", "EnterState"),
    ("STATE_MACHINE_DISABLE", STATES + "PitModeCoOpStateMachine", "OnDisable"),
    ("ADD_SCORE", "PitGameUtils", "AddValueToScore"),
    ("BANK_ASHES", "PitGameUtils", "AddScoreAsAgonyPoints"),
    ("GAMBLE_START", "GambleChallenge", "StartChallenge"),
    ("GAMBLE_RESULT", "PitMode.PitRoom", "<SetupChallengeForGambleRoom>b__135_0"),
    # Vitals.OnDead's listener: once per 0 -> 1 change of Vitals.dead, before the game's own "player died" event.
    ("PLAYER_DEAD", "EntityComponents.PlayerCharacterState", "OnDead"),
    # A partner revive: its only caller is <PlayerRevivedRoutine>d__30.MoveNext, after reviveResolved is set.
    ("REVIVE_PARTNER", "EntityComponents.PitPlayerReviveInteractable", "StopCountdownRoutine"),
    # The super move's revive of a dead player (PitSuperMove.OnEnable).
    ("REVIVE_PLAYER", "PitPlayerUtils", "RevivePlayer"),
    # Every way back to the main menu, after its confirmation (check_menu_exit).
    ("MAIN_MENU", "EventModules.EventModule_ReturnToMainMenu", "ReturnToMainMenu"),
)
PROLOGUES = (bytes.fromhex("55 48 89 e5 53"), bytes.fromhex("55 48 89 e5 41"))
MANAGER = "PitModeManager"
STATICS = ("IsPitMode", "IsCoopActive", "GeneralSaveData", "CurrentDepth", "CurrentRunTime", "AgoniesInCurrentRun", "CurrentRunScore",
           "LastVictoryState", "LastGameMode", "PlayerInstances")
# PlayerCharacterState.self (its Pawn), PlayerInstanceState.pawn and PitPlayerReviveInteractable.fallenPlayer (0 or 1).
PLAYER_FIELDS = (("EntityComponents.PlayerCharacterState", "self"), ("PlayerInstanceState", "pawn"),
                 ("EntityComponents.PitPlayerReviveInteractable", "fallenPlayer"))
SAVE_FIELDS = ("AttemptedRuns", "CompletedRuns", "HighScore")
AGONY_FIELDS = ("agonyType", "agonyEffectType", "agonyStack")
# The deltas the native constants give each call site (PitScoreConstants), which identifies it.
AGONY_NEW, AGONY_UPGRADE, PLAYER_KO = 250, 500, -500
ENUMS = {
    "StateMachineStateTypes.AgonyCoreStateMachine.AgonyType": {"Health": 0, "Magic": 1, "Spirit": 2, "Regeneration": 3, "Explosion": 4, "HealthDrain": 5, "Momentum": 6,
                  "StatusEffect": 7, "MeterGate": 8},
    "GambleChallengeType": {"Nocrates": 0, "FloorIsLava": 1, "VIP": 2, "SkyHigh": 3, "RockAndHard": 4, "Goalie": 5,
                            "Pull": 6, "EveryBreathYouTake": 7, "Chug": 8, "EyesUp": 9, "FightInTheShade": 10},
    "GambleChallengeState": {"Available": 0, "Success": 1, "Fail": 2},
}


def check(ok, message):
    if not ok:
        raise SystemExit(message)


def body(index, address):
    begin, end = index.method_bounds(address)
    return bytes(index.boot.read(begin, end - begin))


def resolve(index, owner, method):
    found = [index._address(row) for t in index.type_indices(owner) for row, item in index.type_methods(t)
             if index.meta.string(item[0]) == method]
    found = [a for a in found if a]
    check(len(found) == 1, f"{owner}::{method}: {len(found)} matches")
    return found[0]


def field(index, owner, name):
    for candidate in (name, f"<{name}>k__BackingField"):
        try:
            return index.field_offset(owner, candidate)
        except LookupError:
            continue
    raise SystemExit(f"{owner}.{name} not found")


# The class pointer slot a static getter loads with `mov rdi, [rip + x]`.
def class_slot(index, owner, getter):
    address = index.method_address(owner, getter)
    code = bytes(index.boot.read(address, 0x40))
    match = re.search(rb"\x48\x8b\x3d(....)", code, re.S)
    check(match is not None, f"{owner}::{getter} no longer loads its class")
    return address + match.start() + 7 + struct.unpack("<i", match.group(1))[0]


def score_returns(index):
    add = index.method_address("PitGameUtils", "AddValueToScore")
    start, code = index.game_code()
    found = {}
    for match in re.finditer(rb"\xe8", code):
        at = match.start()
        if at + 5 > len(code) or start + at + 5 + struct.unpack_from("<i", code, at + 1)[0] != add:
            continue
        site = start + at
        owner = index.method_at(site)
        before = code[max(0, at - 24):at]
        imm = [struct.unpack_from("<i", before, m.start() + 1)[0] for m in re.finditer(rb"\xbf", before) if m.start() + 5 <= len(before)]
        found.setdefault(owner, []).append((site + 5, imm[-1] if imm else None))
    agony = found.get("PitAgonyUtils::AddNewActiveAgony", [])
    new = [r for r, v in agony if v == AGONY_NEW]
    upgrade = [r for r, v in agony if v == AGONY_UPGRADE]
    rooms = [r for name, calls in found.items() if name.startswith("<RoomEndRoutine>") for r, _ in calls]
    ko = [r for r, v in found.get(STATES + "PitMode_Playing::OnPlayerDied", []) if v == PLAYER_KO]
    check(len(new) == 1 and len(upgrade) == 1, "the Agony score calls changed")
    check(len(rooms) == 1, "the room clear score call changed")
    check(len(ko) == 1, "the co-op KO score call changed")
    return rooms[0], new[0], upgrade[0], ko[0]


def online_ranges(index):
    import pit_online_sites as online
    ranges = []
    for owner, method, _, *selector in online.SITES:
        address = online.resolve(index, owner, method, *selector)
        ranges.append(index.method_bounds(address))
    return ranges


# The pause menu's confirmed exit and the UI event module both leave through the hooked method.
def check_menu_exit(build, index):
    target = resolve(index, "EventModules.EventModule_ReturnToMainMenu", "ReturnToMainMenu")
    routes = [address for address, name in index.all_method_names().items()
              if name == "EventModules.EventModule_ReturnToMainMenu::ApplyModule"
              or (name.startswith("<Coroutine_ReturnToMainMenu>") and name.endswith("::MoveNext"))]
    check(len(routes) == 2 and all(relative_calls(body(index, a), a, {target}) for a in routes),
          f"{build}: a main menu exit no longer goes through ReturnToMainMenu")


def site_table(build, index):
    key = build.replace(".", "_")
    lines = [f"static const SosPitStatsBuild kPitStatsBuild_{key} = {{", f'    "CUSA57767-{build}", 0x{index.boot.size:x}ull,', "    {"]
    taken = online_ranges(index)
    for name, owner, method in SITES:
        address = resolve(index, owner, method)
        begin, end = index.method_bounds(address)
        data = body(index, address)
        prologue = next((p for p in PROLOGUES if data.startswith(p)), None)
        check(prologue is not None, f"{build}: changed entry of {owner}::{method}")
        size = 5 if data[4] == 0x53 else 6
        check(size == 5 or data[5] in range(0x54, 0x58), f"{build}: unexpected push in {owner}::{method}")
        check(address % 16 + size <= 16, f"{build}: unaligned entry of {owner}::{method}")
        check(all(not (b <= address < e) for b, e in taken), f"{build}: {owner}::{method} overlaps a Pit Online hook")
        taken.append((begin, end))
        original = ", ".join(f"0x{byte:02x}" for byte in data[:size])
        lines.append(f"        {{0x{address:x}u, {size}, {size}, -1, 0, {{{original}}}, {{0x{begin:x}u, 0x{end:x}u}}, "
                     f"0x{fnv64(data):016x}ull}},")
    lines.append("    },")
    check_menu_exit(build, index)
    slot = class_slot(index, MANAGER, "get_CurrentRunScore")
    getter = body(index, index.method_address(MANAGER, "get_CurrentRunScore"))
    check(bytes.fromhex("83 bf e0 00 00 00 00") in getter and bytes.fromhex("48 8b 87 b8 00 00 00") in getter,
          f"{build}: {MANAGER} no longer keeps its statics at +0xb8 behind the +0xe0 initialisation flag")
    check(slot == class_slot(index, MANAGER, "get_IsCoopActive"), f"{build}: {MANAGER} getters disagree on its class")
    room, new, upgrade, ko = score_returns(index)
    statics = [field(index, MANAGER, f) for f in STATICS]
    save = [field(index, "PitGeneralSaveData", f) for f in SAVE_FIELDS]
    agony = [field(index, "PitMode.PitAgonyMechanic", f) for f in AGONY_FIELDS]
    gamble = field(index, "GambleChallenge", "gambleChallengeType")
    player = [field(index, owner, name) for owner, name in PLAYER_FIELDS]
    check(player[1] == 0x10, f"{build}: PlayerInstanceState.pawn moved")
    for enum, values in ENUMS.items():
        check(index.enum_values(enum) == values, f"{build}: {enum} changed")
    lines.append(f"    0x{slot:x}u,")
    lines.append(f"    {{0x{room:x}u, 0x{new:x}u, 0x{upgrade:x}u, 0x{ko:x}u}},")
    lines.append("    {" + ", ".join(f"0x{v:x}" for v in statics) + "},")
    lines.append("    {" + ", ".join(f"0x{v:x}" for v in save) + "},")
    lines.append("    {" + ", ".join(f"0x{v:x}" for v in agony) + f"}}, 0x{gamble:x},")
    lines.append("    {" + ", ".join(f"0x{v:x}" for v in player) + "},")
    lines.append("};")
    return "\n".join(lines)


def main():
    names = [name for name, _, _ in SITES]
    header = [
        "// Generated by scripts/pit_stats_sites.py.",
        "#ifndef SOS_PIT_STATS_SITES_H",
        "#define SOS_PIT_STATS_SITES_H",
        "",
        '#include "sos_cheat_patch.h"',
        "",
        "enum {",
        *[f"    PIT_STATS_{name}," for name in names],
        "    PIT_STATS_SITE_COUNT,",
        "};",
        "",
        "enum { PIT_RET_ROOM_CLEAR, PIT_RET_AGONY_NEW, PIT_RET_AGONY_UPGRADE, PIT_RET_COOP_KO, PIT_RET_COUNT };",
        "enum {",
        *[f"    PIT_STATIC_{re.sub(r'(?<!^)(?=[A-Z])', '_', f).upper()}," for f in STATICS],
        "    PIT_STATIC_COUNT,",
        "};",
        "enum { PIT_SAVE_ATTEMPTED, PIT_SAVE_COMPLETED, PIT_SAVE_HIGH_SCORE, PIT_SAVE_COUNT };",
        "enum { PIT_AGONY_TYPE, PIT_AGONY_EFFECT, PIT_AGONY_STACK, PIT_AGONY_COUNT };",
        "enum { PIT_PLAYER_CHARACTER_SELF, PIT_PLAYER_INSTANCE_PAWN, PIT_PLAYER_REVIVE_SLOT, PIT_PLAYER_COUNT };",
        "",
        "typedef struct {",
        "    const char *build;",
        "    uint64_t image_size;",
        "    SosCheatSite sites[PIT_STATS_SITE_COUNT];",
        "    uint32_t manager_slot;",
        "    uint32_t returns[PIT_RET_COUNT];",
        "    uint16_t statics[PIT_STATIC_COUNT];",
        "    uint16_t save[PIT_SAVE_COUNT];",
        "    uint16_t agony[PIT_AGONY_COUNT];",
        "    uint16_t gamble_type;",
        "    uint16_t player[PIT_PLAYER_COUNT];",
        "} SosPitStatsBuild;",
        "",
    ]
    rows = []
    for build in evidence.versions():
        index = open_reported(build, "Pit statistics hooks")
        if not index:
            continue
        rows.append(site_table(build, index))
        print(f"{evidence.key_of(build)}: Pit statistics entries, score call sites, statics, enums and Online separation verified")
        if "--fixtures" in sys.argv:
            target = Path(sys.argv[sys.argv.index("--fixtures") + 1]) / f"{evidence.key_of(build)}.stats"
            with target.open("xb") as output:
                for _, owner, method in SITES:
                    output.write(body(index, resolve(index, owner, method)))
    if "--check" in sys.argv:
        existing = OUT.read_text(encoding="utf-8")
        check(all(row in existing for row in rows), "The Pit statistics site table is stale")
        return
    check(len(rows) == len(evidence.versions()), "Both installed builds are required to generate the site table")
    names = [f'    &kPitStatsBuild_{build.replace(".", "_")},' for build in evidence.versions()]
    table = ["static const SosPitStatsBuild *const kPitStatsBuilds[] = {", *names, "};", "", "#endif", ""]
    OUT.write_text("\n".join([*header, "\n\n".join(rows), "", *table]), encoding="utf-8")


if __name__ == "__main__":
    main()
