"""Read-only PS4 metadata, PRX and boot image checks for the Skip Dialogue detours."""

import re
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_evidence as evidence
from cheat_sites import Build, decode, fnv1a, sweep
from prompt_assets_check import components_of, named_scripts, object_name, parse
from ps4_module import nid, read_module


GAME = "Assembly-CSharp.dll"
DIALOGUE = "Assembly-CSharp-firstpass.dll"
UNITY = "UnityEngine.CoreModule.dll"
TIMELINE = "Unity.Timeline.dll"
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
    "TimelineEvaluate": ("UnityEngine.Timeline.TimelinePlayable", "Evaluate", TIMELINE),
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


REAL_TIME_TYPES = ("ApplyForceToEntity", "PropScripts.EventModuleInvoker", "EventModules.EventModule_RunCoroutineModule",
                   "EventModules.PlayerSpecific.EventModule_DoCineMovement", "EventModules.EventModule_ModuleList",
                   "ActionSystem.ModuleInvoker.ModuleInvokerClip", "ActionSystem.SceneTransform.TeleporterClip")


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


def track_clips(data, start):
    """(muted, child tracks, [(start, duration, asset, display name)]) of a serialized TrackAsset."""
    def u32(at):
        return struct.unpack_from("<I", data, at)[0]

    def text_end(at):
        return at + 4 + (u32(at) + 3 & ~3)

    at = text_end(start + 28)
    muted, at = u32(at + 20), at + 52
    children = [struct.unpack_from("<iq", data, at + 4 + 12 * i)[1] for i in range(u32(at))]
    at += 4 + 12 * len(children)
    clips, at, count = [], at + 4, u32(at)
    for _ in range(count):
        begin, _, file, asset, duration = struct.unpack_from("<ddiqd", data, at + 4)
        at += 92
        for _ in range(2):
            at += 4 + 28 * u32(at) + 12
        at += 8
        names, at = u32(at), at + 4
        for _ in range(names):
            at = text_end(at)
        at += 40
        clips.append((begin, duration, asset if file == 0 else None, data[at + 4:at + 4 + u32(at)].decode()))
        at = text_end(at)
    return muted, children, clips


def script_names(version):
    media = evidence.game_file(version, "Media/globalgamemanagers.assets").parent
    return {key: name for name, keys in named_scripts(media).items() for key in keys}


def check_port3_launch(version):
    """The regression table is the shipped timeline, and what it switches on is what the game's scene holds."""
    paths = [evidence.game_file(version, f"Media/{name}") for name in ("level28", "sharedassets28.assets", "globalgamemanagers.assets")]
    if None in paths:
        evidence.report("content", version, evidence.NOT_INSTALLED, "Port_Chunk_9 scene or timeline unavailable")
        return
    header = (evidence.SOURCE_ROOT / "tests" / "skip_dialogue_timeline.h").read_text(encoding="utf-8")
    rows = [(float(start), float(length), kind, name) for start, length, kind, name in
            re.findall(r'X\(\s*([\d.]+),\s*([\d.]+),\s*(\w+),\s*"([^"]*)"\)', header)]
    expected_continues = [float(v) for v in re.findall(r"X\(([\d.]+)\)", header)]
    scripts = script_names(version)
    scene, scene_objects = parse(paths[0])
    data, objects = parse(paths[1])
    try:
        def script(source, table, key):
            at, _, cls = table[key]
            return scripts.get(struct.unpack_from("<q", source, at + 20)[0]) if cls == 114 else None

        timelines = [key for key, (at, size, cls) in objects.items() if cls == 114 and
                     object_name(data, at, size, cls) == "CINE_Act2_Port3_s040" and script(data, objects, key) == "TimelineAsset"]
        require(len(timelines) == 1, "Port3 s040: timeline asset")
        at = objects[timelines[0]][0]
        at += 32 + (struct.unpack_from("<I", data, at + 28)[0] + 3 & ~3) + 4
        pending = [struct.unpack_from("<iq", data, at + 4 + 12 * i)[1] for i in range(struct.unpack_from("<I", data, at)[0])]
        found, continues, last = [], [], 0
        while pending:
            muted, children, clips = track_clips(data, objects[pending[0]][0])
            pending[:1] = [] if muted else children
            for start, length, asset, name in [] if muted else clips:
                last = max(last, start + length)
                if asset not in objects:
                    continue
                offset, size, _ = objects[asset]
                kind = script(data, objects, asset)
                if kind == "ContinueConversationClip":
                    continues.append(round(start, 3))
                elif kind == "TeleporterClip":
                    found.append((round(start, 3), round(length, 3), "Teleporter", name))
                elif kind == "ModuleInvokerClip":
                    module = re.search(rb"EventModule_(\w+)", data[offset + 28:offset + size])[1].decode()
                    if module == "SetGameObjectActive":
                        module = "Activate" if struct.unpack_from("<i", data, offset + size - 4)[0] else "Deactivate"
                    found.append((round(start, 3), round(length, 3), module, name))
        require(found == [(a, b, "Activate" if k in ("ActivateForce", "ActivateCoroutine") else k, n) for a, b, k, n in rows],
                "Port3 s040: gameplay clips differ from tests/skip_dialogue_timeline.h")
        require(sorted(continues) == expected_continues, "Port3 s040: Continue clips")
        require(f"DURATION {last:.3f}" in header, f"Port3 s040: duration {last:.3f}")

        def holders(name):
            text = struct.pack("<I", len(name)) + name.encode()
            return [key for key, (at, size, cls) in scene_objects.items() if cls == 1 and text in scene[at:at + size]]

        def components(name):
            return [(script(scene, scene_objects, part), scene[scene_objects[part][0]:sum(scene_objects[part][:2])])
                    for key in holders(name) for part in components_of(scene, scene_objects, key)]
        require(any(kind == "ApplyForceToEntity" for kind, _ in components("StartLauncher")), "StartLauncher applies the force")
        require(any(kind == "EventModuleInvoker" and b"EventModule_RunCoroutineModule" in body
                    for kind, body in components("YK/YD_Move")), "YK/YD_Move runs a coroutine module")
        evidence.report("content", version, evidence.AVAILABLE,
                        f"Port3 s040: {len(found)} gameplay clips, {len(continues)} Continue clips, {last:.3f}s, "
                        "StartLauncher applies a force, YK/YD_Move runs a coroutine")
    finally:
        scene.close()
        data.close()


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
        ("UnityEngine.Timeline.TimelinePlayable", TIMELINE, {"m_IntervalTree": 0x10}),
        ("UnityEngine.Timeline.RuntimeClip", TIMELINE, {"m_Clip": 0x18, "m_Playable": 0x20, "m_ParentMixer": 0x30}),
        ("UnityEngine.Timeline.TimelineClip", TIMELINE, {"m_Start": 0x18, "m_Asset": 0x28, "m_Duration": 0x30}),
        ("ActionSystem.ModuleInvoker.ModuleInvokerClip", GAME, {"EventModule": 0x18, "OptionalOverrideTarget": 0x20}),
        ("ActionSystem.ModuleInvoker.ModuleInvokerBehaviour", GAME, {"TargetGameObject": 0x20, "OwnerGameObject": 0x28}),
        ("EventModules.EventModule_SetGameObjectActive", GAME, {"isActive": 0x10}),
        ("EventModules.EventModule_ModuleList", GAME, {"modules": 0x10}),
        ("PropScripts.EventModuleInvoker", GAME, {"eventModules": 0x20, "invokeOnEnable": 0x38}),
        ("Subsystems.MenuSubsystem", GAME, {"openMenus": 0x20}),
    )
    for owner, assembly, expected in fields:
        for name, offset in expected.items():
            require(build.field(owner, name, assembly) == offset, f"{owner}.{name}: object layout")
    index = build.index
    for owner, expected in (("Entry", ["intervalStart", "intervalEnd", "item"]),
                            ("UnityEngine.Timeline.IntervalTree`1", ["m_Entries", "m_Nodes", "<dirty>k__BackingField"])):
        kind, = index.type_indices(owner, TIMELINE)
        first, count = index.types[kind][8], index.types[kind][18]
        names = [index.meta.string(index.fields[first + k][0]) for k in range(count)]
        require([name for name in names if not name.startswith("k")] == expected, f"{owner}: generic field order")
    for name in REAL_TIME_TYPES:
        require(len(list(index.type_indices(name, GAME))) == 1, f"{name}: type name")


def check_internal_calls(version):
    """Every internal call Fast Forward asks for by name is one the game's own code asks for."""
    source = (evidence.SOURCE_ROOT / "src" / "sos_skip_dialogue.c").read_text(encoding="utf-8")
    macros = {name: "UnityEngine.Playables." + value for name, value in
              re.findall(r'#define (\w+) "UnityEngine\.Playables\.(\w+)"', source)}
    calls = re.findall(r'(?:RESOLVE\(\w+, |GAME_CALL\(resolve, )((?:"[^"]*"|\w+|\s)+)\)', source)
    names = ["".join(macros[word] if word in macros else word[1:-1] for word in re.findall(r'"[^"]*"|\w+', call))
             for call in calls if call != "name"]
    image = Path(evidence.boot_image(version)[0]).read_bytes()
    require(len(names) >= 19, "internal calls listed in the source")
    for name in names:
        require(b"\0" + name.encode() + b"\0" in image, f"{name}: not an internal call of this build")


def check_class_getters(build, module):
    """The class fields the pacing reads are the ones the build's own il2cpp_class_get_* return."""
    for name, field in (("il2cpp_class_get_name", 0x10), ("il2cpp_class_get_namespace", 0x18), ("il2cpp_class_get_parent", 0x58)):
        export = next(s for s in module["symbols"] if s["name"].split("#")[0] == nid(name))
        at = build.module_base() + export["value"]
        for _ in range(3):
            if build.read(at, 1) != b"\xe9":
                break
            at = relative_target(build, at, 0xE9)
        require(bytes((0x48, 0x8b, 0x47, field)) in build.read(at, 32), f"{name}: class layout")


def check_build(version, text):
    build = Build(version)
    check_layout(build)
    check_internal_calls(version)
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
        check_class_getters(build, module)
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
        check_port3_launch(version)
    return subprocess.run([sys.argv[1], *paths], check=False).returncode


if __name__ == "__main__":
    sys.exit(main())
