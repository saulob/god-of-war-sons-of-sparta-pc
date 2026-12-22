from pathlib import Path
import json
import os
import re
import subprocess
import sys


ANNOTATIONS = {'$schema', '$id', 'title', 'description', 'default', 'examples', 'deprecated', 'deprecationMessage',
               '$comment', 'definitions'}
KEYWORDS = {'type', 'properties', 'required', 'additionalProperties', 'enum', 'const', 'pattern', 'items', 'minItems',
            'maxItems', 'uniqueItems', 'minLength', 'minimum', 'maximum', 'exclusiveMinimum', '$ref', 'allOf', 'anyOf',
            'if', 'then', 'else', 'not', 'propertyNames'}


class UnsupportedSchema(Exception):
    pass


def json_type(value):
    if value is None:
        return 'null'
    if isinstance(value, bool):
        return 'boolean'
    if isinstance(value, int):
        return 'integer'
    if isinstance(value, float):
        return 'number'
    if isinstance(value, str):
        return 'string'
    if isinstance(value, list):
        return 'array'
    if isinstance(value, dict):
        return 'object'
    raise TypeError(value)


def json_equal(a, b):
    if json_type(a) in ('integer', 'number') and json_type(b) in ('integer', 'number'):
        return a == b
    if json_type(a) != json_type(b):
        return False
    if isinstance(a, list):
        return len(a) == len(b) and all(json_equal(x, y) for x, y in zip(a, b))
    if isinstance(a, dict):
        return a.keys() == b.keys() and all(json_equal(a[k], b[k]) for k in a)
    return a == b


def has_type(value, wanted):
    actual = json_type(value)
    return actual == wanted or (wanted == 'number' and actual == 'integer') or (
        wanted == 'integer' and actual == 'number' and float(value).is_integer())


def validate(instance, schema, root, path='$'):
    errors = []
    if schema is True:
        return errors
    if schema is False:
        return [f'{path}: not allowed']
    unknown = set(schema) - KEYWORDS - ANNOTATIONS
    if unknown:
        raise UnsupportedSchema(f'{path}: schema keywords this validator does not implement: {sorted(unknown)}')
    if '$ref' in schema:
        ref = schema['$ref']
        if not ref.startswith('#/'):
            raise UnsupportedSchema(f'{path}: external $ref {ref}')
        target = root
        for part in ref[2:].split('/'):
            target = target[part.replace('~1', '/').replace('~0', '~')]
        return validate(instance, target, root, path)
    if 'type' in schema:
        types = schema['type'] if isinstance(schema['type'], list) else [schema['type']]
        if not any(has_type(instance, t) for t in types):
            return [f'{path}: {json_type(instance)} is not {types}']
    if 'enum' in schema and not any(json_equal(instance, option) for option in schema['enum']):
        errors.append(f'{path}: {instance!r} not in {schema["enum"]}')
    if 'const' in schema and not json_equal(instance, schema['const']):
        errors.append(f'{path}: {instance!r} is not {schema["const"]!r}')
    if isinstance(instance, str):
        if 'pattern' in schema and not re.search(schema['pattern'], instance):
            errors.append(f'{path}: {instance!r} does not match {schema["pattern"]}')
        if 'minLength' in schema and len(instance) < schema['minLength']:
            errors.append(f'{path}: shorter than {schema["minLength"]}')
    if json_type(instance) in ('integer', 'number'):
        if 'minimum' in schema and instance < schema['minimum']:
            errors.append(f'{path}: below {schema["minimum"]}')
        if 'maximum' in schema and instance > schema['maximum']:
            errors.append(f'{path}: above {schema["maximum"]}')
        if 'exclusiveMinimum' in schema and instance <= schema['exclusiveMinimum']:
            errors.append(f'{path}: not above {schema["exclusiveMinimum"]}')
    if isinstance(instance, list):
        if 'minItems' in schema and len(instance) < schema['minItems']:
            errors.append(f'{path}: fewer than {schema["minItems"]} items')
        if 'maxItems' in schema and len(instance) > schema['maxItems']:
            errors.append(f'{path}: more than {schema["maxItems"]} items')
        if schema.get('uniqueItems') and any(json_equal(a, b) for i, a in enumerate(instance) for b in instance[i + 1:]):
            errors.append(f'{path}: items are not unique')
        if 'items' in schema:
            items = schema['items']
            if isinstance(items, list):
                raise UnsupportedSchema(f'{path}: tuple items')
            for i, item in enumerate(instance):
                errors += validate(item, items, root, f'{path}[{i}]')
    if isinstance(instance, dict):
        properties = schema.get('properties', {})
        for key in schema.get('required', []):
            if key not in instance:
                errors.append(f'{path}: {key} is required')
        for key, value in instance.items():
            if key in properties:
                errors += validate(value, properties[key], root, f'{path}.{key}')
            elif 'additionalProperties' in schema:
                errors += validate(value, schema['additionalProperties'], root, f'{path}.{key}')
            if 'propertyNames' in schema:
                errors += validate(key, schema['propertyNames'], root, f'{path} key {key!r}')
    for sub in schema.get('allOf', []):
        errors += validate(instance, sub, root, path)
    if 'anyOf' in schema and not any(not validate(instance, sub, root, path) for sub in schema['anyOf']):
        errors.append(f'{path}: matches none of anyOf')
    if 'not' in schema and not validate(instance, schema['not'], root, path):
        errors.append(f'{path}: matches the "not" schema')
    if 'if' in schema:
        branch = 'then' if not validate(instance, schema['if'], root, path) else 'else'
        if branch in schema:
            errors += validate(instance, schema[branch], root, path)
    return errors


ROOT = Path(__file__).resolve().parents[1]


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


def load_json(text):
    def unique(pairs):
        result = dict(pairs)
        if len(result) != len(pairs):
            raise ValueError("duplicate JSON key")
        return result
    return json.loads(text, object_pairs_hook=unique)


def test_contract(profile):
    assert profile["format"] == 1
    assert profile["repo"] == "saulob/god-of-war-sons-of-sparta-pc"
    programs = ["sons_of_sparta.exe", "SonsOfSpartaPC-x86_64.AppImage"]
    assert profile["start"] == {"program": programs, "args": ["--sos-skip-launcher"]}
    assert profile["prepare"]["program"] == programs
    assert profile["prepare"]["args"] == ["--sos-prepare", "--game={input:game}", "--update={input:update}"]
    assert [entry["id"] for entry in profile["inputs"]] == ["game", "update"]
    assert not profile["inputs"][0].get("optional") and profile["inputs"][1]["optional"]
    for entry in profile["inputs"]:
        assert entry["role"] == entry["id"]
        assert entry["formats"] == [{"type": "file", "extensions": ["pkg"]}]
        assert "CUSA57767" in entry["label"]

    assert profile["config"] == [
        {"id": "main", "format": "ini", "file": [{"path": "{data}/user/sons_of_sparta.ini"}]}
    ]
    assert profile["saves"] == ["{data}/user/data/savedata", "{data}/user/savedata"]
    assert '"/%s",writable[i]' in read("src/runtime_file.c")
    assert '%s/savedata/%d/%s' in read("src/runtime_savedata.c")
    resolution = read("launcher/resolution.cpp")
    base = read("launcher/settings.cpp")
    keys = read("launcher/settings.h")
    expected = {
        "display_mode": ("kDisplayModeKey", "windowed", ["windowed", "borderless"]),
        "render_resolution": ("kRenderResolutionKey", "native", ["native", "720p", "1440p", "1800p", "4K"]),
        "aspect_ratio": ("kAspectRatioKey", "16:9", ["auto", "16:9", "16:10", "21:9", "32:9", "4:3", "5:4"]),
        "frame_rate": ("kFrameRateKey", "60", ["30", "60", "90", "120", "144", "165", "240", "0"]),
        "controller_prompts": ("kControllerPromptsKey", "automatic", ["automatic", "playstation", "xbox"]),
    }
    for key, constant, default in [
        ("vsync", "kVSyncKey", "1"), ("fsr1", "kUpscaleKey", "0"), ("rcas", "kSharpenKey", "1"),
        ("smaa", "kAntiAliasingKey", "0"), ("skip_intro", "kSkipIntroKey", "0"),
        ("skip_dialogue", "kSkipDialogueKey", "0"), ("reveal_full_map", "kRevealFullMapKey", "0"),
        ("unlock_hermes_mode", "kUnlockHermesModeKey", "0"), ("unlock_the_pit", "kUnlockThePitKey", "0"),
        ("show_fps", "kShowFrameCounterKey", "0"),
    ]:
        expected[key] = (constant, default, ["0", "1"])
    assert len(profile["settings"]) == len(expected)
    assert {setting["id"] for setting in profile["settings"]} == expected.keys()
    source = keys + "".join(read(path) for path in (
        "launcher/controller_prompts.h", "src/sos_hermes_unlock.h", "src/sos_pit_unlock.h"))
    for setting in profile["settings"]:
        key = setting["id"]
        constant, default, choices = expected[key]
        assert f'"{key}"' in source
        assert setting["defaults"] == {key: default}, key
        assert [choice["set"] for choice in setting["choices"]] == [{key: choice} for choice in choices], key
        token = {"controller_prompts": "kDefaultControllerPrompts", "aspect_ratio": "kDefaultAspectRatio",
                 "render_resolution": "kNativeResolution"}.get(key, f'"{default}"')
        assert f"{{{constant}, {token}}}" in base, key
    for key, declaration in (("render_resolution", "sos_resolutions"), ("aspect_ratio", "sos_aspect_ratios")):
        body = re.search(declaration + r"\[[^\]]+\] = \{(.*?)\};", resolution, re.S)[1]
        assert re.findall(r'\{"([^"]+)"', body) == [choice for choice in expected[key][2] if choice != "auto"]
    assert '#define SOS_ASPECT_AUTO_KEY "auto"' in read("launcher/sos_resolution.h")
    assert "!sos_recomplauncher_managed()" in read("launcher/launcher.cpp")
    windows = read("tools/package.ps1")
    assert "Copy-Item -LiteralPath (Join-Path $root 'recomplauncher.json') -Destination $stageRoot" in windows
    assert '$rel -ceq $manifestName' in windows and 'ToBase64String([IO.File]::ReadAllBytes($reference))' in windows
    assert 'Test-ReleaseFolder $extracted' in windows
    linux = read("tools/package-linux.sh")
    assert 'cp -f "$root/recomplauncher.json" "$appdir/recomplauncher.json"' in linux
    assert 'cmp -s "$root/recomplauncher.json" "$dir/recomplauncher.json"' in linux
    assert 'check_appdir "$extract_tmp/squashfs-root"' in linux

UPDATER_TAGS = ("v0.1.0", "v0.1.1", "v0.1.2")


def tagged(tag, relative):
    result = subprocess.run(["git", "-C", str(ROOT), "show", f"{tag}:{relative}"], capture_output=True, text=True,
                            encoding="utf-8")
    return result.stdout if result.returncode == 0 else None


def cpp_strings(source, array):
    body = re.search(rf"{array}\[\] = \{{(.*?)\}};", source, re.S)
    return re.findall(r'"([^"]*)"', body.group(1)) if body else []


def legacy_refuses(source, entry):
    names = set(cpp_strings(source, "kProtectedNames") + cpp_strings(source, "kProtectedFiles"))
    path = entry.lower()
    if any(segment in names for segment in path.split("/")):
        return True
    leaf = path.rsplit("/", 1)[-1]
    return "." in leaf and leaf[leaf.rfind("."):] in cpp_strings(source, "kProtectedExtensions")


def test_legacy_updaters():
    version = re.search(r"project\(sons_of_sparta_pc VERSION ([0-9.]+)", read("CMakeLists.txt"))[1]
    wrapper = f"SonsOfSpartaPC-v{version}-windows-x64"
    others = [f"{wrapper}/{leaf}" for leaf in ("sons_of_sparta.exe", "SDL3.dll", "README.txt", "LICENSE.txt",
                                                "licenses/THIRD-PARTY-LICENSES.txt")]
    manifest = f"{wrapper}/recomplauncher.json"
    for tag in UPDATER_TAGS:
        paths, zip_source, controller = (tagged(tag, f) for f in (
            "launcher/updater/update_paths.cpp", "launcher/updater/update_zip.cpp", "launcher/updater/update_controller.cpp"))
        assert paths and zip_source and controller, f"{tag}: the shipped updater sources are not readable (git tag missing?)"
        assert ".json" in cpp_strings(paths, "kProtectedExtensions"), tag
        assert "recomplauncher" not in zip_source.lower() and "recomplauncher" not in paths.lower(), tag
        assert legacy_refuses(paths, manifest), f"{tag}: the legacy updater would install the manifest ZIP"
        for entry in others:
            assert not legacy_refuses(paths, entry), f"{tag}: the legacy updater also refuses {entry}"
        assert "ExtractZip(download_path, staging_path, limits, error)" in controller, tag
    assert "IsManifestArchivePath(normalized)" in read("launcher/updater/update_zip.cpp")
    assert "if (normalized_path == kReleaseManifest) return false;" in read("launcher/updater/update_paths.cpp")


def main():
    profile = load_json(read("recomplauncher.json"))
    test_contract(profile)
    test_legacy_updaters()
    schema_path = Path(os.environ.get("SOS_RECOMPLAUNCHER_SCHEMA",
                                     ROOT / "cache/recomplauncher/recomplauncher.schema.json"))
    if not schema_path.is_file():
        print("Manifest contract passed. Schema validation unavailable (set SOS_RECOMPLAUNCHER_SCHEMA).")
        return 0
    schema = load_json(schema_path.read_text(encoding="utf-8"))
    assert schema["$id"] == profile["$schema"]
    errors = validate(profile, schema, schema)
    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        return 1
    assert validate(dict(profile, format="1"), schema, schema)
    print("RecompLauncher manifest contract and official format 1 schema passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())


