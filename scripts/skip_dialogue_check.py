"""Read-only PS4 metadata, PRX and boot image checks for the Skip Dialogue detours."""

import re
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_evidence as evidence
from cheat_sites import Build, decode, fnv1a, sweep
from prompt_assets_check import object_name, parse
from ps4_module import nid, read_module


GAME = "Assembly-CSharp.dll"
DIALOGUE = "Assembly-CSharp-firstpass.dll"
UNITY = "UnityEngine.CoreModule.dll"
PIXEL = "PixelCrushers.DialogueSystem."
METHODS = {
    "Initialize": (PIXEL + "ConversationController", "Initialize", DIALOGUE),
    "Close": (PIXEL + "ConversationController", "Close", DIALOGUE),
    "StartSubtitle": (PIXEL + "ConversationView", "StartSubtitle", DIALOGUE),
    "Finish": (PIXEL + "ConversationController", "OnFinishedSubtitle", DIALOGUE),
    "Responses": (PIXEL + "ConversationView", "StartResponses", DIALOGUE),
    "Update": (PIXEL + "ConversationView", "Update", DIALOGUE),
    "Voice": ("<Start>d__16", "MoveNext", GAME),
    "Tick": ("SubsystemHook", "Update", GAME),
    "SceneChange": ("UnityEngine.SceneManagement.SceneManager", "Internal_ActiveSceneChanged", UNITY),
    "SceneUnload": ("UnityEngine.SceneManagement.SceneManager", "Internal_SceneUnloaded", UNITY),
    "SaveLoad": ("PS4SaveData", "Load", GAME),
    "Title": ("StateMachineStateTypes.UI.MainMenu.MainMenuState_TransitionToButtons", "EnterState", GAME),
    "Destroy": (PIXEL + "DialogueSystemController", "OnDestroy", DIALOGUE),
    "MenuOpen": ("Subsystems.MenuSubsystem", "OnOpenMenu", GAME),
    "MenuClose": ("Subsystems.MenuSubsystem", "OnCloseMenu", GAME),
    "ConversationMixer": (PIXEL + "ConversationMixerBehaviour", "ProcessFrame", DIALOGUE),
    "ContinueMixer": (PIXEL + "ContinueConversationMixerBehaviour", "ProcessFrame", DIALOGUE),
    "GraphStop": (PIXEL + "ContinueConversationMixerBehaviour", "OnGraphStop", DIALOGUE),
    "TimelineEvaluate": ("UnityEngine.Timeline.TimelinePlayable", "Evaluate", "Unity.Timeline.dll"),
}
METHODS["BeforeContinue"] = METHODS["AfterBroadcast"] = METHODS["ContinueMixer"]
METHODS["UpdateReturn"] = METHODS["Update"]

SCRIPTED = (
    ("EventModules.EventModule_StartConversation", "ApplyModule", GAME),
    ("EventModules.EventModule_InvokeBark", "ApplyModule", GAME),
    ("EventModules.BarkRandomEntryData", "PlayRandomBark", GAME),
    ("LivingIchorBossScript", "PlayBark", GAME),
    (PIXEL + "DialogueSystemTrigger", "DoConversationAction", DIALOGUE),
    (PIXEL + "ConversationStarter", "StartConversation", DIALOGUE),
    (PIXEL + "StartConversationOnDialogueEvent", "DoAction", DIALOGUE),
    (PIXEL + "Sequencer", "HandleContinueInternally", DIALOGUE),
    ("<TeleportToPosition>d__201", "MoveNext", GAME),
    ("<StartSavedConversation>d__6", "MoveNext", DIALOGUE),
)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def profile(source, version):
    return source.split(f'.key = "{evidence.key_of(version)}",', 1)[1].split('.key =', 1)[0]


def relative_target(build, address, opcode):
    instruction = build.read(address, 5)
    require(instruction[0] == opcode, f"unexpected branch instruction at {address:#x}")
    return address + 5 + struct.unpack_from("<i", instruction, 1)[0]


def intro_clips(data, objects, key):
    at, size, cls = objects[key]
    name = object_name(data, at, size, cls)
    table = (32 + len(name) + 3 & ~3) + 56
    count, = struct.unpack_from("<I", data, at + table)
    require(0 < count <= (size - table - 4) // 316, f"{name}: clip table")
    clips = []
    for index in range(count):
        start, _, file, clip, duration = struct.unpack_from("<ddiqd", data, at + table + 8 + index * 316)
        require(file == 0 and clip in objects and duration == 1, f"{name}: authored clip reference")
        clips.append((start, objects[clip]))
    return clips


def check_intro_tracks(version):
    scene = evidence.game_file(version, "Media/level8")
    assets = evidence.game_file(version, "Media/sharedassets8.assets")
    database = evidence.game_file(version, "Media/sharedassets4.assets")
    if scene is None or assets is None or database is None:
        evidence.report("content", version, evidence.NOT_INSTALLED, "IntroCinematic scene or tracks unavailable")
        return
    scene_data, scene_objects = parse(scene)
    asset_data, asset_objects = parse(assets)
    db, db_objects = parse(database)
    try:
        objects = {key for key, (at, size, cls) in scene_objects.items()
                   if cls == 1 and b"\x0e\x00\x00\x00IntroCinematic\x00" in scene_data[at:at+size]}
        directors = [at for at, size, cls in scene_objects.values()
                     if cls == 320 and size >= 40 and struct.unpack_from("<iq", scene_data, at) in
                     {(0, key) for key in objects}]
        require(len(directors) == 1, "IntroCinematic: expected one PlayableDirector")
        file, timeline_id = struct.unpack_from("<iq", scene_data, directors[0] + 16)
        require(file != 0 and timeline_id in asset_objects, "IntroCinematic: timeline reference")
        start, size, cls = asset_objects[timeline_id]
        title = object_name(asset_data, start, size, cls)
        require(title == "CINE_Act1_Laconia1_s010_EricEdit", "IntroCinematic: timeline asset")
        tracks_at = (32 + len(title) + 3) & ~3
        count, = struct.unpack_from("<I", asset_data, start + tracks_at + 4)
        require(0 < count <= (size - tracks_at - 8) // 12, "IntroCinematic: track table bounds")
        tracks = {}
        for index in range(count):
            file, key = struct.unpack_from("<iq", asset_data, start + tracks_at + 8 + 12 * index)
            if file == 0 and key in asset_objects:
                tracks.setdefault(object_name(asset_data, *asset_objects[key]), []).append(key)
        require(len(tracks.get("Conversation Track", [])) == len(tracks.get("Continue Conversation Track", [])) == 1 and
                "Cinemachine Track" in tracks and "Root Motion Track" in tracks, "IntroCinematic: expected tracks")
        start, = intro_clips(asset_data, asset_objects, tracks["Conversation Track"][0])
        at, size, cls = start[1]
        name = b"CINE/act1/laconia_1/s010"
        require(round(start[0], 3) == 3.933 and object_name(asset_data, at, size, cls) == "StartConversationClip" and
                name in asset_data[at:at+size], "IntroCinematic: conversation start")
        continues = intro_clips(asset_data, asset_objects, tracks["Continue Conversation Track"][0])
        times = tuple(round(time, 3) for time, _ in continues)
        require(times == (6.900, 9.817, 12.033, 17.683, 21.217, 24.450, 31.333, 36.886, 38.836,
                          41.452, 45.767, 48.550, 54.367), "IntroCinematic: authored continue times")
        for _, (at, size, cls) in continues:
            require(size == 72 and object_name(asset_data, at, size, cls) == "ContinueConversationClip" and
                    struct.unpack_from("<i", asset_data, at + 56)[0] == 0, "IntroCinematic: Continue operation")
        conversation = next(at for at, size, cls in db_objects.values()
                            if object_name(db, at, size, cls) == "PlaceHolderDatabase")
        title_at = db.find(name, conversation)
        require(title_at != -1, "IntroCinematic: dialogue database title")
        entries = (0, *range(1, 12), 13, 14)
        offset = title_at
        for source, target in zip(entries, entries[1:]):
            link = struct.pack("<8i", 2, 1, 337, source, 337, target, 0, 2)
            offset = db.find(link, offset, title_at + 0xb000)
            require(offset != -1, f"IntroCinematic: link {source} to {target}")
        evidence.report("content", version, evidence.AVAILABLE,
                        f"IntroCinematic: {count} tracks, conversation 337 starts at {start[0]:.3f}s, "
                        f"13 Continue clips at {times}, dialogue link 11 -> 13")
    finally:
        scene_data.close()
        asset_data.close()
        db.close()

def check_layout(build):
    fields = (
        (PIXEL + "ConversationController", DIALOGUE, {"m_view": 0x18, "<isActive>k__BackingField": 0x28}),
        (PIXEL + "ConversationView", DIALOGUE, {"m_sequencer": 0x38, "lastSubtitle": 0x58, "waitForContinue": 0x78,
                                              "notifyOnFinishSubtitle": 0x79, "isPlayingResponseMenuSequence": 0x7a}),
        (PIXEL + "Subtitle", DIALOGUE, {"sequence": 0x28, "dialogueEntry": 0x38}),
        (PIXEL + "DialogueEntry", DIALOGUE, {"id": 0x10, "conversationID": 0x20}),
        (PIXEL + "ContinueConversationMixerBehaviour", DIALOGUE, {"played": 0x10}),
        (PIXEL + "ContinueConversationBehaviour", DIALOGUE, {"operation": 0x10}),
        ("UnityEngine.Playables.PlayableHandle", UNITY, {"m_Handle": 0x10, "m_Version": 0x18}),
        ("UnityEngine.Playables.PlayableGraph", UNITY, {"m_Handle": 0x10, "m_Version": 0x18}),
        ("UnityEngine.Timeline.TimelinePlayable", "Unity.Timeline.dll", {"m_IntervalTree": 0x10}),
        ("UnityEngine.Timeline.RuntimeClip", "Unity.Timeline.dll", {"m_Playable": 0x20, "m_ParentMixer": 0x30}),
        ("Subsystems.MenuSubsystem", GAME, {"openMenus": 0x20}),
    )
    for owner, assembly, expected in fields:
        for name, offset in expected.items():
            require(build.field(owner, name, assembly) == offset, f"{owner}.{name}: object layout")


def check_build(version, text):
    build = Build(version)
    check_layout(build)
    module_path = evidence.game_file(version, "Media/Modules/Il2cppUserAssemblies.prx")
    module = read_module(module_path) if module_path else None
    code_segment = next(s for s in module["ph"] if s["type"] == 1 and s["flags"] == 5) if module else None
    observed = {}
    rows = re.findall(r"\[(\w+)\s*\]\s*=\s*(?:HOOK|EPILOGUE)\(([^)]+)\)", text)
    require(len(rows) == len(METHODS), "missing dialogue profile rows")
    for name, arguments in rows:
        fields = [int(v.strip(), 0) for v in arguments.split(",")]
        if name == "UpdateReturn":
            fields += [-1, 0x5b, 0x5d, 0xc3, 0, 0]
        begin, end, at, digest, rel, *original = fields
        owner, method, assembly = METHODS[name]
        require((begin, end) == build.bounds(build.method(owner, method, None, assembly)), f"{name}: metadata address")
        data = build.read(begin, end - begin)
        require(fnv1a(data) == digest and not build.relocated(begin, end), f"{name}: fingerprint or relocation")
        if module:
            off = begin - build.module_base() + code_segment["offset"]
            require(module["elf"][off:off+len(data)] == data, f"{name}: PRX and boot image differ")
        size = len(original)
        require(build.read(at, size) == bytes(original) and at % 16 + size <= 16, f"{name}: original instruction bytes")
        local = at - begin
        starts, targets = sweep(data)
        require(local in starts and not any(local < target < local + size for target in targets),
                f"{name}: branch lands in detour or misaligned instruction")
        relative = -1
        executed = 3 if name == "UpdateReturn" else size
        while local < at - begin + executed:
            length, target = decode(data, local)
            if target is not None:
                require(relative == -1 and length >= 5, f"{name}: unsupported relative operand")
                relative = local - (at - begin) + length - 4
            local += length
        require(local == at - begin + executed and rel == relative,
                f"{name}: copied instructions or relative operand")
        require(name not in observed, f"{name}: duplicate hook")
        observed[name] = at
    update = observed["Update"]
    require(observed["UpdateReturn"] == update + 0x42 and
            build.read(update + 0x36, 13) == bytes.fromhex("48 83 c4 08 5b 5d ff e1 48 83 c4 08 5b"),
            "Update delegate tail call and normal return")
    before, after = observed["BeforeContinue"], observed["AfterBroadcast"]
    require(before + 0x5d == after and build.read(after - 2, 2) == b"\xff\xd0", "BroadcastMessage call interval")
    mixer = observed["ContinueMixer"]
    require(build.read(before - 2, 8) == bytes.fromhex("85 c0 0f 85 e5 fd ff ff") and
            before + 6 + struct.unpack("<i", build.read(before + 2, 4))[0] == mixer + 0x1b0 and
            build.read(mixer + 0x1b0, 3) == b"\x41\xff\xc5", "Continue operation and loop edge")
    contains = relative_target(build, mixer + 0x1fd, 0xE8)
    add = relative_target(build, mixer + 0x289, 0xE8)
    require(contains != add and build.read(mixer + 0x207, 4) == b"\x84\xc0\x74\x55",
            "native played.Contains gate and Add before broadcast")
    click = build.method(PIXEL + "ConversationView", "HandleContinueButtonClick", None, DIALOGUE)
    finish = build.method(PIXEL + "ConversationView", "FinishSubtitle", None, DIALOGUE)
    native_continue = build.method(PIXEL + "ConversationView", "OnConversationContinueAll", None, DIALOGUE)
    require(relative_target(build, native_continue, 0xE9) == click and
            any(build.read(at, 1) == b"\xe9" and relative_target(build, at, 0xE9) == finish
                for at in range(click, build.bounds(click)[1])), "native continue still routes to FinishSubtitle")
    scripted = text.split(".scripted = {", 1)[1]
    ranges = re.findall(r"\{(0x[\da-f]+), (0x[\da-f]+)\}", scripted)
    require([tuple(int(v, 16) for v in span) for span in ranges] ==
            [build.bounds(build.method(owner, method, None, assembly)) for owner, method, assembly in SCRIPTED],
            "scripted conversation caller ranges")
    for offset in (0x585, 0x800):
        target = relative_target(build, observed["ConversationMixer"] + offset, 0xE8)
        require(build.index.method_at(target) == PIXEL + "DialogueManager::StartConversation", "timeline conversation origin")
    if module:
        export = next(s for s in module["symbols"] if s["name"].split("#")[0] == nid("il2cpp_resolve_icall"))
        resolver = relative_target(build, build.module_base() + export["value"], 0xE9)
        require(f".resolve = CODE({resolver:#x}," in text, "internal-call resolver target")
    print(f"  {evidence.key_of(version)}: {len(rows)} instruction ranges checked against IL2CPP and boot"
          + (" and PRX" if module else ""), flush=True)


def main():
    source = (evidence.SOURCE_ROOT / "src" / "sos_skip_dialogue_sites.h").read_text(encoding="utf-8")
    paths = []
    for version in evidence.versions():
        key = evidence.key_of(version)
        boot, state = evidence.boot_image(version)
        paths.append(str(boot) if boot else "")
        require(len(re.findall(r"\]\s*=\s*(?:HOOK|EPILOGUE)", profile(source, version))) == len(METHODS), f"{key}: hook table")
        evidence.report("contract", version, evidence.SYNTHETIC, "dialogue input, timeline lifecycle and hook table")
        evidence.report("image", version, state, str(boot) if boot else "no installed boot image")
        if boot and evidence.game_file(version, "Media/Metadata/global-metadata.dat"):
            check_build(version, profile(source, version))
        check_intro_tracks(version)
    return subprocess.run([sys.argv[1], *paths], check=False).returncode


if __name__ == "__main__":
    sys.exit(main())
