import struct
import sys
from collections import Counter

import build_evidence as evidence
from exit_game_sites import parse_serialized_bytes, parse_string_table, read_unityfs
from prompt_assets_check import object_name, parse


TRAVEL = "Media/StreamingAssets/aa/PS4/7d205cc2058b8b9db35c8ca3d9558c84.bundle"
ENGLISH = "Media/StreamingAssets/aa/PS4/localization-string-tables-english(unitedstates)(en-us)_assets_all.bundle"
LEGENDS = {
    7092: "Kratos", 8583: "The Search", 8585: "Campsite", 8586: "Temple of Olympus", 8587: "Conquest",
    8588: "Merchant", 8589: "Travel Location", 8590: "Sacred Olive Tree", 8591: "Sacred Monument",
    8592: "Eikon Reflection",
}


def serialized_files(path):
    return (data for name, data in read_unityfs(path).items() if not name.endswith((".resS", ".resource")))


def named_body(data, objects, wanted):
    matches = [data[offset:offset + size] for offset, size, kind in objects.values()
               if kind == 114 and object_name(data, offset, size, kind) == wanted]
    if len(matches) != 1:
        raise ValueError(f"{wanted}: expected one instance, found {len(matches)}")
    return matches[0]


def travel_counts(path):
    for data in serialized_files(path):
        objects = parse_serialized_bytes(data)
        body = named_body(data, objects, "FastTravelDataCollection")
        count, = struct.unpack_from("<I", body, 56)
        if len(body) != 60 + count * 12:
            raise ValueError("invalid travel collection size")
        points = {struct.unpack_from("<iq", body, at) for at in range(60, len(body), 12)}
        if len(points) != count or any(file_id != 0 for file_id, _ in points):
            raise ValueError("duplicate or unresolved travel catalog entry")
        names = [object_name(data, *objects[path_id]) for _, path_id in points]
        counts = Counter()
        for name in names:
            folded = (name or "").replace(" ", "").lower()
            if "savepoint" in folded:
                counts["save point"] += 1
            elif "temple" in folded:
                counts["temple"] += 1
            else:
                raise ValueError(f"unrecognized travel entry {name}")
        return counts
    raise ValueError("missing travel collection")


def marker_counts(body):
    count, = struct.unpack_from("<I", body, 60)
    result = Counter()
    pos = 64
    for _ in range(count):
        kind, = struct.unpack_from("<I", body, pos)
        result[kind] += 1
        pos += 20
        length, = struct.unpack_from("<I", body, pos)
        pos = ((pos + 4 + length + 3) & ~3) + 12
        length, = struct.unpack_from("<I", body, pos)
        pos = (pos + 4 + length + 3) & ~3
    if pos > len(body):
        raise ValueError("invalid marker database size")
    return result


def legend_names(path, body):
    count, = struct.unpack_from("<I", body, 60)
    ids = {int(body[80 + row * 20:84 + row * 20]) for row in range(count)}
    names = {}
    for data in serialized_files(path):
        for start, size, kind in parse_serialized_bytes(data).values():
            if kind != 114:
                continue
            try:
                _, entries = parse_string_table(data[start + 28:start + size])
            except (IndexError, struct.error, ValueError, UnicodeError):
                continue
            names.update({key: value for key, value in entries.items() if key in ids})
    return names


def check_build(version):
    key = evidence.key_of(version)
    inputs = [evidence.game_file(version, relative) for relative in (TRAVEL, ENGLISH, "Media/sharedassets4.assets")]
    if not all(inputs):
        evidence.report("content", version, evidence.NOT_INSTALLED, "map marker and legend catalog data missing")
        return True
    data, objects = parse(inputs[2])
    with data:
        markers = marker_counts(named_body(data, objects, "MapMarkerTrackingDatabase"))
        legend = legend_names(inputs[1], named_body(data, objects, "Map Legend Data"))
    travel = travel_counts(inputs[0])
    print(f"{key}: {travel['save point']} campsites, {travel['temple']} temples, "
          f"{markers[9]} NPCs, {markers[11]} olive trees, {markers[12]} sacred monuments")
    print(f"{key}: legend: {', '.join(legend[k] for k in LEGENDS if k in legend)}")
    matches = travel == {"save point": 46, "temple": 10} and markers == {9: 3, 11: 24, 12: 18} and legend == LEGENDS
    if matches:
        evidence.report("content", version, evidence.AVAILABLE, "original map legend and catalog data verified")
    return matches


if __name__ == "__main__":
    results = []
    for version in evidence.versions():
        try:
            results.append(check_build(version))
        except (OSError, ValueError, IndexError, KeyError, struct.error) as error:
            print(f"  [fail] {evidence.key_of(version)}: {error}")
            results.append(False)
    failures = results.count(False)
    print(f"{len(results)} catalog checks, {failures} failures")
    sys.exit(bool(failures))
