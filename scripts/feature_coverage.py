"""The coverage matrix: every feature of the port, the tests that run it and what those tests reported.

    python -I -B scripts/feature_coverage.py --check                  the contract covers everything the sources register
    python -I -B scripts/feature_coverage.py --self-test              the check fails for what it must find
    python -I -B scripts/feature_coverage.py --results LOG [LOG ...]  the matrix of a run (--out FILE writes it and the consolidated results)
                                             --suites DIR  fails when a group the run reports passed has no result in the logs
                                             --history DIR fills what a focused run lacks from the newest earlier run of the same tree
    python -I -B scripts/feature_coverage.py --audit LOG [LOG ...] --suites DIR --out FILE  the evidence kind of every feature on each build
    python -I -B scripts/feature_coverage.py --recover RUN_DIR [--out FILE]  the results of a run rebuilt from its suite logs

tests/feature_coverage.json lists the features. The registries come from the sources: the loader's installers, the saved
settings, the launcher pages, the cheats, the hooks of tests/hook_execution_tests.cpp, the patches of
tests/patch_execution_tests.cpp, the groups of tools/test.ps1, the suites
of tools/build.sh, the programs of tools/test_android_fex.ps1 and the source files; an entry no feature names fails the check.
Results are read from logs: GROUP|name|state, LINUX-STEP|suite|..., FEX|program|state, HOOK|build|feature|...|state and
PATCHED|build|feature|checks|state lines. A later log replaces the results of an earlier one for the same test; SOURCE|name
starts a new log inside one file, and META|run=..|platform=..|tree=.. names where a log comes from. Every platform and every
step writes a results file of its own, so one never replaces the evidence of another.
A platform without a test is NOT COVERED and a test without a result is NOT RUN; neither is ever a pass.
Adapted from Stonekeep: Recompiled's feature contract (tools/linux_parity_report.py).
"""
import copy
import fnmatch
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CONTRACT = "tests/feature_coverage.json"
PLATFORMS = ("windows", "linux", "android")
WORST = ("CRASH", "TIMEOUT", "FAIL", "INTERRUPTED", "BLOCKED", "SKIPPED", "NOT RUN", "PASS")
KEPT = re.compile(r"^(META|GROUP|FEX|HOOK|PATCHED|LINUX-STEP)\||^[\w-]+: SKIPPED \(")
SUITE_END = re.compile(r"^(CACHED PASS|PASS|FAIL|SKIPPED|BLOCKED|INTERRUPTED|TIMEOUT|CRASH)(?::.*)?$")
FIELDS = {"id", "name", "area", "platforms", "sources", "hooks", "patches", "installers", "settings", "pages", "cheats", "tests", "evidence", "limits", "manual"}


def read(path):
    return (ROOT / path).read_text(encoding="utf-8-sig", errors="replace")


def tracked_sources():
    folders = ("src", "launcher", "android/native", "gpu/shim")
    files = [p.relative_to(ROOT).as_posix() for folder in folders for p in (ROOT / folder).rglob("*") if p.suffix in (".c", ".cpp")]
    return sorted(f for f in files if "/third_party/" not in f)


def registries():
    """{registry: names} as the sources define them."""
    loader = read("src/loader.c")
    runner = read("tools/test.ps1")
    linux = read("tools/build.sh")
    settings = set(re.findall(r'k[A-Za-z]+Key\[\] = "([^"]+)"', read("launcher/settings.h")))
    for header in ("src/sos_hermes_unlock.h", "src/sos_pit_unlock.h", "src/sos_keys.h", "launcher/controller_prompts.h"):
        settings |= set(re.findall(r'#define SOS_(?:HERMES_UNLOCK|PIT_UNLOCK|SKIP_DIALOGUE_BUTTON|ONLINE_CHORD|PROMPTS)_KEY "([^"]+)"', read(header)))
    settings |= set(re.findall(r'"((?:hotkey|key)_[a-z0-9_]+)"', read("src/sos_keys.c")))
    cheats = read("src/sos_cheats.h")
    settings |= set(re.findall(r'"(cheat_[a-z_]+)"', cheats))
    enums = re.findall(r"enum class (?:Toggle|Multiplier|Action) : uint8_t \{ ([^}]+) \}", cheats)
    page = re.search(r"enum class PageId \{([^}]+)\}", read("launcher/options.h"))
    fex = read("tools/test_android_fex.ps1")
    return {
        "installers": set(re.findall(r"\b(sos_[a-z_]+_(?:install|apply)|sos_apply_render_target|runtime_cheats_install|runtime_redzone_install|install_cpu_compat)\(", loader)) - {"sos_fault_install", "sos_crash_guard_install"},
        "settings": settings,
        "pages": set(re.findall(r"k\w+", page.group(1))),
        "cheats": {name.strip() for names in enums for name in names.split(",")},
        "hooks": set(re.findall(r'feature\("([^"]+)"', read("tests/hook_execution_tests.cpp"))),
        "patches": set(re.findall(r'feature\("([^"]+)"', read("tests/patch_execution_tests.cpp"))),
        "groups": set(re.findall(r"^\s*@\{ Name = '([^']+)'; Scope = ", runner, re.M)),
        "linux_suites": {re.sub(r"\$\w+", "*", name) for name in re.findall(r'(?:run|skip|product|ffmpeg)_suite "([^"]+)"', linux)} - {"*", "$@"},
        "fex": set(re.findall(r"@\{ Name = '([^']+)'", fex)),
        "sources": set(tracked_sources()),
    }


def group_scripts(runner):
    """{group: text of the scripts it runs}, for the mutation column."""
    found = {}
    for line in runner.splitlines():
        name = re.match(r"\s*@\{ Name = '([^']+)'; Scope = ", line)
        if not name:
            continue
        names = re.findall(r"'([\w.\\-]+\.(?:ps1|py))'", line.split("Block =", 1)[-1])
        paths = [ROOT / folder / n.replace("\\", "/").replace("../", "") for n in names for folder in ("tools", "scripts", ".")]
        found[name.group(1)] = "\n".join(p.read_text(encoding="utf-8-sig", errors="replace") for p in paths if p.is_file()) + line
    return found


def named(entries, pattern):
    return [entry for entry in entries if fnmatch.fnmatchcase(entry, pattern)]


def linux_sections(linux):
    """{suite: its text in tools/build.sh}."""
    marks = [(m.start(), re.sub(r"\$\w+", "*", m.group(2))) for m in re.finditer(r'(run|skip|product|ffmpeg)_suite "([^"]+)"', linux)]
    return {name: linux[at:marks[i + 1][0] if i + 1 < len(marks) else len(linux)] for i, (at, name) in enumerate(marks)}


def test_text(feature, scripts, sections, fex):
    """Everything the tests of a feature run: the scripts of its groups, its Linux suites and the FEXCore programs."""
    tests = feature["tests"]
    texts = [scripts.get(g, "") for g in tests.get("windows", []) + tests.get("android", []) + tests.get("linux", [])]
    for pattern in tests.get("linux", []):
        texts += [text for name, text in sections.items() if fnmatch.fnmatchcase(name, pattern) or fnmatch.fnmatchcase(pattern, name)]
    if tests.get("fex"):
        texts.append(fex)
    return "\n".join(texts)


def problems(contract, found):
    scripts, sections, fex = group_scripts(read("tools/test.ps1")), linux_sections(read("tools/build.sh")), read("tools/test_android_fex.ps1")
    out = []
    features = contract["features"]
    ids = [f.get("id") for f in features]
    out += [f"duplicate feature id {i}" for i in sorted({i for i in ids if ids.count(i) > 1})]
    claimed = {name: set() for name in found}
    infrastructure = contract["infrastructure"]
    claimed["groups"] |= set(infrastructure["groups"])
    claimed["linux_suites"] |= set(infrastructure["linux_suites"])
    for name in sorted(set(infrastructure["groups"]) - found["groups"]):
        out.append(f"infrastructure group {name} is not a group of tools/test.ps1")
    for name in sorted(set(infrastructure["linux_suites"]) - found["linux_suites"]):
        out.append(f"infrastructure suite {name} is not a suite of tools/build.sh")
    for f in features:
        who = f.get("id", "?")
        for field in sorted(set(f) - FIELDS):
            out.append(f"{who}: unknown field {field}")
        for field in ("installers", "settings", "pages", "cheats", "hooks", "patches", "sources"):
            for pattern in f.get(field, []):
                hits = named(found[field], pattern)
                if field == "sources" and not hits:
                    hits = [p for p in ROOT.glob(pattern) if p.is_file()]
                    if hits:
                        continue
                if not hits:
                    out.append(f"{who}: {field} {pattern} matches nothing in the sources")
                claimed[field] |= set(hits)
        tests = f["tests"]
        for kind, registry in (("windows", "groups"), ("android", "groups"), ("fex", "fex")):
            for name in tests.get(kind, []):
                if name not in found[registry]:
                    out.append(f"{who}: {kind} test {name} does not exist")
                claimed[registry].add(name)
        for name in tests.get("linux", []):
            if name not in found["linux_suites"] and name not in found["groups"]:
                out.append(f"{who}: linux test {name} does not exist")
            claimed["linux_suites"].add(name)
            claimed["groups"].add(name)
        for platform in f.get("platforms", []):
            if platform not in PLATFORMS:
                out.append(f"{who}: unknown platform {platform}")
        if (f.get("hooks") or f.get("patches")) and "android" in f["platforms"] and not tests.get("fex"):
            out.append(f"{who}: native hooks or patches that no FEXCore test runs")
        if not f.get("evidence"):
            out.append(f"{who}: no evidence")
        for path, text in f.get("evidence", []):
            if not (ROOT / path).is_file():
                out.append(f"{who}: evidence file {path} is missing")
            elif text not in read(path):
                out.append(f"{who}: {path} no longer contains {text!r}")
            else:
                name = path.rsplit("/", 1)[-1]
                blob = test_text(f, scripts, sections, fex)
                if name not in blob and name.rsplit(".", 1)[0] not in blob:
                    out.append(f"{who}: evidence {name} is not run by any test of the feature")
        uncovered = [p for p in f["platforms"] if not platform_tests(f, p)]
        if uncovered and not (f.get("limits") or f.get("manual")):
            out.append(f"{who}: no test on {', '.join(uncovered)} and no limit says why")
    for registry, what in (("installers", "the loader's installer"), ("settings", "the setting"), ("pages", "the launcher page"), ("cheats", "the cheat"),
                           ("hooks", "the hooks of"), ("patches", "the patches of"), ("groups", "the test group"), ("linux_suites", "the Linux suite"), ("fex", "the FEXCore program"),
                           ("sources", "the source file")):
        for name in sorted(found[registry] - claimed[registry]):
            out.append(f"{what} {name} belongs to no feature of {CONTRACT}")
    return out + producer_problems(read("tools/test.ps1"), read("tools/_validation_project.ps1"))


def producer_problems(runner, project):
    """What keeps one platform from replacing the results of another: a results file per invocation, read all together."""
    out = []
    if "feature-coverage-results-$label" not in runner or "'feature-coverage-results.txt'" in runner:
        out.append("tools/test.ps1 does not write a results file of its own for each invocation")
    if "META|run={0}|platform={1}|tree={2}|wsl={3}|data={4}" not in runner or "FullDigest" not in runner:
        out.append("tools/test.ps1 does not record the run, platform, tree and WSL toolchain of its results")
    if "Write-CoverageKeys $allSteps" not in runner or "'--keys'" not in runner or "|key=$(" not in runner:
        out.append("tools/test.ps1 does not give a focused run the fingerprints that decide which earlier results still hold")
    if "'feature-coverage-results-*.txt'" not in project:
        out.append("tools/_validation_project.ps1 does not read every results file of the run")
    if "'--suites'" not in project:
        out.append("tools/_validation_project.ps1 does not check the groups the run reports against the results")
    return out


def platform_tests(feature, platform):
    tests = feature["tests"]
    return tests.get("android", []) + tests.get("fex", []) if platform == "android" else tests.get(platform, [])


def worst(states):
    return next((state for state in WORST if state in states), "NOT COVERED")


def parse_results(texts):
    """{("group"|"linux"|"fex"|"hook"|"patch", name): state}, the number of hook runs per feature and build, and why a Linux suite was skipped."""
    states, hooks, reasons = {}, {}, {}

    def note(kind, name, state):
        key = (kind, name)
        found[key] = worst({found[key], state}) if key in found else state

    runs = {}
    for text in split_sources(texts):
        found = {}
        origin = (metas([text]) or [{}])[0].get("run")
        for line in text.splitlines():
            part = line.strip().split("|")
            if part[0] == "GROUP" and len(part) >= 3 and part[2] in WORST:
                note("group", part[1], part[2])
            elif part[0] == "LINUX-STEP" and len(part) >= 3:
                code = re.search(r"exit=(\d+)", line)
                state = "PASS" if part[2] != "FAIL" else "TIMEOUT" if code and code.group(1) == "124" else "CRASH" if code and int(code.group(1)) > 128 else "FAIL"
                note("linux", part[1], state)
            elif part[0] == "FEX" and len(part) >= 3 and part[2] in WORST:
                note("fex", part[1], part[2])
            elif part[0] == "PATCHED" and len(part) >= 5:
                note("patch", part[2], part[4])
            elif part[0] == "HOOK" and len(part) >= 7:
                hooks.setdefault(part[2], {}).setdefault(part[1], set()).add(part[3])
                note("hook", part[2], part[6])
            else:
                skipped = re.match(r"\s*([\w-]+): SKIPPED \((.*)\)\s*$", line)
                if skipped:
                    note("linux", skipped.group(1), "SKIPPED")
                    reasons[skipped.group(1)] = skipped.group(2)
        if origin:
            earlier = runs.setdefault(origin, {})
            for key, state in found.items():
                earlier[key] = worst({earlier[key], state}) if key in earlier else state
            found = {key: earlier[key] for key in found}
        states.update(found)
    return states, hooks, reasons


def split_sources(texts):
    """The logs inside the files: SOURCE| lines start a new one, so what a later log says replaces an earlier one."""
    logs = []
    for text in texts:
        current = []
        for line in text.splitlines():
            if line.startswith("SOURCE|"):
                logs.append("\n".join(current))
                current = []
            else:
                current.append(line)
        logs.append("\n".join(current))
    return logs


def metas(texts):
    return [dict(item.split("=", 1) for item in line.strip().split("|")[1:] if "=" in item) for text in texts for line in text.splitlines() if line.startswith("META|")]


def distill(text):
    return "\n".join(line.strip() for line in text.splitlines() if KEPT.match(line.strip()))


def executed_groups(suites):
    """{group: state} of the groups a run reports, from the last line of each suite log."""
    found = {}
    for path in sorted(Path(suites).glob("*.log")):
        lines = [line.strip() for line in path.read_text(encoding="utf-8-sig", errors="replace").splitlines() if line.strip()]
        end = SUITE_END.match(lines[-1]) if lines else None
        if end:
            found[path.stem] = (end.group(1), lines)
    return found


def inconsistencies(states, executed, groups):
    """The groups a run reports as run whose result is missing or different in the matrix inputs."""
    out = []
    for name, (state, _) in sorted(executed.items()):
        if name not in groups:
            continue
        got = states.get(("group", name))
        passed = state in ("PASS", "CACHED PASS")
        if got is None:
            out.append(f"group {name}: the run reports {state}, the results hold no line for it")
        elif passed != (got == "PASS"):
            out.append(f"group {name}: the run reports {state}, the results say {got}")
    return out


def recover(run_dir, groups):
    """The results of a run whose results file was lost, rebuilt from its suite logs; the tree it ran on is not known."""
    run = Path(run_dir)
    lines = [f"META|run={run.name}|platform=recovered|tree=unrecorded"]
    for name, (state, text) in sorted(executed_groups(run / "suites").items()):
        if name not in groups:
            continue
        extra = ""
        if state == "CACHED PASS":
            origin = re.search(r"evidence of (\S+?), (\d{4}-\d\d-\d\d \d\d:\d\d UTC)", text[-1])
            extra = f"|cached={origin.group(1)}|at={origin.group(2)}" if origin else "|cached=an earlier run"
        lines.append(f"GROUP|{name}|{'PASS' if state == 'CACHED PASS' else state}{extra}")
        lines += [line for line in text if re.match(r"(HOOK|FEX|PATCHED)\|", line)]
    return "\n".join(lines) + "\n"


def group_fields(part):
    return dict(item.split("=", 1) for item in part[3:] if "=" in item)


def import_history(text, keys, current):
    """The logs of an earlier run that are still true now. A group result stays only when its fingerprint is the one the group has today
    (and a pass only when the result cache would reuse it); Linux results only when the whole tree, the WSL toolchain and the real game data are the same.
    Device results (FEX) are never imported. What stays is marked as reused from that run."""
    now = {(m.get("tree"), m.get("wsl"), m.get("data")) for m in current}
    logs = []
    for source in split_sources([text]):
        meta = (metas([source]) or [{}])[0]
        if not meta:
            continue
        kept, keep = [], False
        for raw in source.splitlines():
            line = raw.strip()
            part = line.split("|")
            if part[0] == "META":
                kept.append(line)
            elif part[0] == "GROUP" and len(part) >= 3:
                extra = group_fields(part)
                known = keys.get(part[1])
                keep = meta.get("platform") in ("windows", "android") and bool(extra.get("key")) and known is not None and known[0] == extra["key"] and (part[2] != "PASS" or known[1])
                if keep:
                    kept.append(line if part[2] != "PASS" or "cached" in extra else f"{line}|cached={meta.get('run', 'an earlier run')}|at={meta.get('at', '')}")
            elif part[0] in ("HOOK", "PATCHED"):
                if keep:
                    kept.append(line)
            elif part[0] == "LINUX-STEP" or re.match(r"[\w-]+: SKIPPED \(", line):
                identity = (meta.get("tree"), meta.get("wsl"), meta.get("data"))
                same = identity in now and "unrecorded" not in identity and None not in identity
                if meta.get("platform") == "linux" and same:
                    kept.append(line)
        if len(kept) > 1:
            logs.append("\n".join(kept))
    return logs


def read_keys(text):
    """{group: (fingerprint key, the result cache would reuse a pass)} from the KEY|group|key|reusable lines a run writes."""
    keys = {}
    for line in text.splitlines():
        part = line.strip().split("|")
        if part[0] == "KEY" and len(part) >= 4:
            keys[part[1]] = (part[2], part[3] == "1")
    return keys


def newest_merged(history, exclude):
    runs = sorted((p for p in Path(history).glob("run_*") if p.name not in exclude and p.name[4:].isdigit() and (p / "feature-coverage-merged.txt").is_file()), key=lambda p: -int(p.name[4:]))
    return (runs[0].name, (runs[0] / "feature-coverage-merged.txt").read_text(encoding="utf-8-sig", errors="replace")) if runs else (None, "")


def cached_groups(texts):
    """{group: "run NNN, timestamp"} for the GROUP lines that carry cached=: results reused from earlier evidence, not run by this run."""
    origin = {}
    for text in texts:
        for line in text.splitlines():
            part = line.strip().split("|")
            if part[0] == "GROUP" and len(part) >= 4 and part[2] == "PASS":
                extra = dict(item.split("=", 1) for item in part[3:] if "=" in item)
                if "cached" in extra:
                    origin[part[1]] = extra["cached"] + (f" at {extra['at']}" if "at" in extra else "")
    return origin


def feature_states(feature, states):
    tests = feature["tests"]

    def of(kind, names):
        return [states.get((kind, name), "NOT RUN") for name in names]

    def linux_state(name):
        found = {state for (kind, suite), state in states.items() if kind == "linux" and fnmatch.fnmatchcase(suite, name)}
        return worst(found) if found else states.get(("group", name), "NOT RUN")

    linux = [linux_state(name) for name in tests.get("linux", [])]
    row = {"windows": of("group", tests.get("windows", [])), "linux": linux, "android": of("group", tests.get("android", [])), "fex": of("fex", tests.get("fex", []))}
    hook = [states[(kind, name)] for kind, names in (("hook", feature.get("hooks", [])), ("patch", feature.get("patches", []))) for name in names if (kind, name) in states]
    if row["windows"] and hook:
        row["windows"] += hook
    result = {}
    for column, found in row.items():
        platform = "android" if column == "fex" else column
        if platform not in feature["platforms"] or (column == "fex" and not found and not (feature.get("hooks") or feature.get("patches"))):
            result[column] = "-"
        elif column == "android" and not found and row["fex"]:
            result[column] = "-"
        else:
            result[column] = worst(set(found))
    # No test runs SteamOS, RADV or the Deck's controls: the Linux result is evidence, not a Deck pass.
    result["deck"] = "-" if "linux" not in feature["platforms"] else "MANUAL REQUIRED" if result["linux"] == "PASS" else result["linux"]
    return result


def build_evidence(suites):
    """{group: {build: kinds}} from the EVIDENCE lines a group printed: a real boot image, real content, or a synthetic contract."""
    found = {}
    for path in sorted(Path(suites).glob("*.log")):
        for line in path.read_text(encoding="utf-8-sig", errors="replace").splitlines():
            part = line.strip().split("|")
            if part[0] == "EVIDENCE" and len(part) >= 4:
                found.setdefault(path.stem, {}).setdefault(part[2], set()).add({"REAL IMAGE": "image", "SYNTHETIC CONTRACT": "contract"}.get(part[3], "content"))
    return found


def audit(contract, texts, suites):
    """One row per feature: what ran on each build and platform, of which kind, from which group, and what only a person can check."""
    states = parse_results(texts)[0]
    reused = cached_groups(texts)
    evidence = build_evidence(suites)
    builds = sorted({b for kinds in evidence.values() for b in kinds if b.startswith("CUSA")})
    lines = ["# Feature audit", "", "Per build: image = a group ran on the real boot image, contract = synthetic tables or fixtures, shared = no per-build evidence (host code).",
             "", "| Feature | " + " | ".join(builds) + " | Windows | Linux | Steam Deck | Android host | FEXCore | Groups | Reused | Manual / limits |", "|" + "---|" * (len(builds) + 8)]
    for f in contract["features"]:
        row = feature_states(f, states)
        groups = f["tests"].get("windows", []) + f["tests"].get("android", [])
        cells = []
        for build in builds:
            kinds = set().union(*[evidence.get(g, {}).get(build, set()) for g in groups]) if groups else set()
            cells.append("image" if "image" in kinds else "contract" if "contract" in kinds else "content only" if "content" in kinds else "shared")
        used = ", ".join(groups) or "-"
        again = ", ".join(g for g in groups if g in reused) or "-"
        cells += [row["windows"], row["linux"], row["deck"], row["android"], row["fex"], used, again, " ".join(x for x in (f.get("manual", ""), f.get("limits", "")) if x) or "-"]
        lines.append("| " + " | ".join([f["name"]] + cells) + " |")
    return lines


def matrix(contract, texts, notes=()):
    states, hooks, reasons = parse_results(texts)
    scripts = group_scripts(read("tools/test.ps1"))
    both = {name for name, text in scripts.items() if "Scope = 'build'" in text}
    lines = ["# Feature coverage", "", "| Feature | Builds | Hooks | Windows | Linux | Steam Deck | Android (host) | FEXCore | Mutations | Limits | Manual |",
             "|---|---|---|---|---|---|---|---|---|---|---|"]
    totals, records = {}, []
    for f in contract["features"]:
        row = feature_states(f, states)
        groups = f["tests"].get("windows", []) + f["tests"].get("android", [])
        mutated = [g for g in groups if re.search("mutat", scripts.get(g, ""), re.I)]
        mutations = worst({states.get(("group", g), "NOT RUN") for g in mutated})
        count = sum(max((len(v) for v in hooks.get(name, {}).values()), default=0) for name in f.get("hooks", []))
        builds = "1.00, 1.01" if set(groups) & both else "shared"
        cells = [f["name"], builds, str(count) if count else "-", row["windows"], row["linux"], row["deck"], row["android"], row["fex"], mutations,
                 f.get("limits", ""), f.get("manual", "")]
        lines.append("| " + " | ".join(cells) + " |")
        records.append("COVERAGE|" + "|".join([f["id"], builds, *(f"{k}={row[k]}" for k in ("windows", "linux", "deck", "android", "fex")), f"mutations={mutations}",
                                                f"manual={'MANUAL REQUIRED' if f.get('manual') else '-'}"]))
        for column, state in row.items():
            totals.setdefault(column, {}).setdefault(state, 0)
            totals[column][state] += 1
    summary = [f"{column}: " + ", ".join(f"{n} {state}" for state, n in sorted(totals[column].items(), key=lambda i: -i[1]) if state != "-")
               for column in ("windows", "linux", "deck", "android", "fex")]
    reused = cached_groups(texts)
    if reused:
        lines += ["", "## Evidence reused from earlier runs (CACHED PASS, not run now)", ""] + [f"- {name}: {origin}" for name, origin in sorted(reused.items())]
    if notes:
        lines += ["", "## Earlier results that still hold", ""] + [f"- {note}" for note in notes]
    skipped = sorted(name for (kind, name), state in states.items() if kind == "linux" and state == "SKIPPED")
    if skipped:
        lines += ["", "## Linux suites that did not run", ""] + [f"- {name}: {reasons.get(name, 'no reason given')}" for name in skipped]
    return lines + [""] + summary, records, summary


def self_test():
    contract, found = json.loads(read(CONTRACT)), registries()
    base = problems(contract, found)
    failures = 0

    def check(ok, what):
        nonlocal failures
        failures += not ok
        print(f"  [{'ok' if ok else 'fail'}] {what}")

    check(not base, "the contract of this repository has no problem")
    for registry, name in (("installers", "sos_new_hook_install"), ("settings", "new_setting"), ("pages", "kNew"), ("cheats", "NewCheat"), ("hooks", "New Hook"), ("patches", "New Patch"),
                           ("groups", "new-group"), ("linux_suites", "new-suite"), ("fex", "new-program"), ("sources", "src/new_feature.c")):
        changed = copy.deepcopy(found)
        changed[registry].add(name)
        check(any(name in p and "belongs to no feature" in p for p in problems(contract, changed)), f"a new entry without coverage is found: {registry}")
    changed = copy.deepcopy(found)
    changed["groups"].discard("cheats")
    check(any("test cheats does not exist" in p for p in problems(contract, changed)), "a feature whose test group was removed is found")
    stale = copy.deepcopy(contract)
    stale["features"][0]["evidence"] = [["tests/cheats_tests.cpp", "no such text in the test"]]
    check(any("no longer contains" in p for p in problems(stale, found)), "evidence that left its test is found")
    unrun = copy.deepcopy(contract)
    coop = next(f for f in unrun["features"] if f["id"] == "local-coop")["tests"]
    coop["windows"].remove("online")
    coop["linux"].remove("pad-input")
    check(any("remote_users_tests.c is not run by any test" in p for p in problems(unrun, found)), "evidence that none of the feature's tests runs is found")
    bare = copy.deepcopy(contract)
    for kind in ("hooks", "patches"):
        bare = copy.deepcopy(contract)
        feature = next(f for f in bare["features"] if f.get(kind) and not (kind == "patches" and f.get("hooks")))
        feature["tests"]["fex"] = []
        check(any("no FEXCore test runs" in p for p in problems(bare, found)), f"{kind} no FEXCore test runs are found")

    feature = {"id": "x", "name": "x", "area": "x", "platforms": ["windows", "linux", "android"], "hooks": ["X"],
               "tests": {"windows": ["a", "b"], "linux": ["s"], "android": [], "fex": ["p"]}}

    def states(*lines):
        return feature_states(feature, parse_results(["\n".join(lines)])[0])

    good = ("GROUP|a|PASS", "GROUP|b|PASS", "LINUX-STEP|s|ms=5", "FEX|p|PASS|1 check", "HOOK|b|X|0x1|5|engine|PASS")
    row = states(*good)
    check((row["windows"], row["linux"], row["fex"], row["deck"]) == ("PASS", "PASS", "PASS", "MANUAL REQUIRED"), "passing results, and no Deck pass without a Deck")
    check(states(*good[1:])["windows"] == "NOT RUN", "a group without a result is NOT RUN, not a pass")
    for state in ("CRASH", "TIMEOUT", "FAIL", "BLOCKED", "SKIPPED"):
        check(states(good[0], f"GROUP|b|{state}", *good[2:])["windows"] == state, f"{state} is kept")
        check(states(*good[:3], f"FEX|p|{state}|x")["fex"] == state, f"{state} under FEXCore is kept")
    check(states(*good[:4], "HOOK|b|X|0x1|5|engine|FAIL")["windows"] == "FAIL", "a failing hook fails its feature")
    check(states(*good[:2], "LINUX-STEP|s|FAIL|exit=124|ms=5")["linux"] == "TIMEOUT" and states("LINUX-STEP|s|FAIL|exit=139|ms=5")["linux"] == "CRASH" and
          states("s: SKIPPED (no tool)")["linux"] == "SKIPPED", "Linux exit codes: timeout, crash and skip")
    check(cached_groups(["GROUP|a|PASS|cached=run_001|at=t", "GROUP|b|PASS", "GROUP|c|FAIL|cached=x"]) == {"a": "run_001 at t"}, "only a passing group with cached= is reused evidence")
    later = parse_results(["GROUP|a|PASS\nGROUP|b|FAIL", "GROUP|b|PASS", "LINUX-STEP|s|FAIL|exit=1\nLINUX-STEP|s|ms=5"])[0]
    check(later[("group", "a")] == "PASS" and later[("group", "b")] == "PASS" and later[("linux", "s")] == "FAIL", "a later log replaces a result, a repeated line of one log does not")
    check(parse_results(["  s: SKIPPED (missing-dependency: no javac)"])[2] == {"s": "missing-dependency: no javac"}, "the reason of a skipped suite is kept")
    feature["tests"]["linux"] = []
    check(states(*good)["linux"] == "NOT COVERED" and states(*good)["deck"] == "NOT COVERED", "a platform without a test is NOT COVERED")
    consolidation_checks(check)
    print(f"Feature coverage self-test: {failures} failure(s)")
    return 1 if failures else 0


def consolidation_checks(check):
    """Small fixtures of how the results of the platforms and steps of one run combine, and the mutations that must be told apart."""
    feature = {"id": "x", "name": "x", "area": "x", "platforms": ["windows", "linux", "android"], "hooks": ["X"],
               "tests": {"windows": ["a", "b"], "linux": ["s"], "android": ["c"], "fex": ["p"]}}
    windows = "META|run=r1|platform=windows|tree=T\nGROUP|a|PASS\nGROUP|b|PASS\nGROUP|c|PASS\nHOOK|b|X|0x1|5|engine|PASS"
    android = "META|run=r1|platform=android|tree=T\nGROUP|c|PASS\nFEX|p|BLOCKED|no device is connected and authorized"
    linux = "LINUX-STEP|s|ms=5"

    def row(*texts):
        return feature_states(feature, parse_results(list(texts))[0])

    def columns(result):
        return tuple(result[c] for c in ("windows", "linux", "android", "fex"))

    check(columns(row(windows)) == ("PASS", "NOT RUN", "PASS", "NOT RUN"), "Windows alone: the other platforms are NOT RUN")
    check(columns(row(linux)) == ("NOT RUN", "PASS", "NOT RUN", "NOT RUN"), "Linux alone: the other platforms are NOT RUN")
    check(columns(row(android)) == ("NOT RUN", "NOT RUN", "PASS", "BLOCKED"), "Android alone: Windows and Linux are NOT RUN, no device stays BLOCKED")
    check(columns(row(windows, linux)) == ("PASS", "PASS", "PASS", "NOT RUN"), "Windows then Linux: both are kept")
    check(columns(row(windows, android)) == ("PASS", "NOT RUN", "PASS", "BLOCKED"), "Windows then Android: Windows is kept")
    check(columns(row(windows, android, linux)) == ("PASS", "PASS", "PASS", "BLOCKED"), "all three together: a missing device is never a pass")
    check(columns(row(android, windows, linux)) == columns(row(windows, android, linux)), "the order of independent platforms does not change the matrix")
    lost = parse_results([android, linux])[0]
    expected = {name: ("PASS", []) for name in ("a", "b", "c")}
    check(len(inconsistencies(lost, expected, {"a", "b", "c"})) == 2, "run_420: groups the run reports that the results lost are found")
    check(not inconsistencies(parse_results([windows, android, linux])[0], expected, {"a", "b", "c"}), "complete results leave nothing unexplained")
    check(not inconsistencies(lost, {"zz": ("PASS", [])}, {"a"}), "a log that is no group of the runner is not a result to find")
    check(len(inconsistencies(parse_results([windows])[0], {"a": ("FAIL", [])}, {"a"})) == 1, "a failed group the results call a pass is found")
    check(columns(row(windows.replace("GROUP|b|PASS\n", "")))[0] == "NOT RUN", "partial run: the group that did not run is NOT RUN")
    check(columns(row(windows.replace("GROUP|b|PASS", "GROUP|b|FAIL")))[0] == "FAIL", "a failed group fails its feature")
    check(columns(row(windows.replace("GROUP|b|PASS", "GROUP|b|INTERRUPTED")))[0] == "INTERRUPTED", "an interrupted group stays INTERRUPTED")
    check(columns(row(windows + "\nGROUP|a|PASS|cached=run_001|at=t"))[0] == "PASS" and cached_groups([windows + "\nGROUP|a|PASS|cached=run_001|at=t"]) == {"a": "run_001 at t"}, "a cached pass counts as a pass and keeps its origin")
    check(columns(row(windows + "\nGROUP|a|PASS"))[0] == "PASS", "a group reused in the same run counts once")
    check(columns(row("GROUP|a|FAIL\nSOURCE|2\nGROUP|a|PASS\nGROUP|b|PASS\nGROUP|c|PASS\nHOOK|b|X|0x1|5|engine|PASS"))[0] == "PASS", "a later log inside one file replaces an earlier one")
    check(len(split_sources([windows + "\nSOURCE|1\n" + android])) == 2, "SOURCE lines split the logs of a consolidated file")
    check(distill(windows + "\nnoise\n  padded line").count("\n") == 4 and "noise" not in distill(windows + "\nnoise"), "only evidence lines are kept in the consolidated file")

    import tempfile
    base = "META|run=run_001|platform=windows|tree=T|wsl=W|data=D|at=t1\nGROUP|a|PASS|key=ka\nGROUP|b|PASS|key=kb\nHOOK|b|X|0x1|5|engine|PASS\nGROUP|c|PASS|key=kc"
    baseline_android = "META|run=run_001|platform=android|tree=T|wsl=W|data=D|at=t1\nGROUP|d|PASS|key=kd\nFEX|p|BLOCKED|no device is connected and authorized"
    baseline_linux = "META|run=run_001|platform=linux|tree=T|wsl=W|data=D|at=t1\nLINUX-STEP|s|ms=5\ns2: SKIPPED (no tool)"
    old = "\nSOURCE|1\n".join((base, baseline_android, baseline_linux))
    focused = "META|run=run_002|platform=android|tree=T|wsl=W|data=D|at=t2\nGROUP|d|PASS|key=kd\nFEX|p|PASS|7 checks"
    keys = {"a": ("ka", True), "b": ("kb", True), "c": ("kc", True), "d": ("kd", True)}
    now = metas([focused])

    def imported(text, key_table, current=now):
        return import_history(text, key_table, current)

    def merged_row(key_table, current_text=focused, current=now):
        return columns(feature_states(feature, parse_results(imported(old, key_table, current) + [current_text])[0]))

    check(merged_row(keys) == ("PASS", "PASS", "PASS", "PASS"), "a focused device run replaces BLOCKED and keeps what is still valid of the earlier run")
    check(all("cached=run_001|at=t1" in log for log in imported(old, keys) if "GROUP|a" in log), "a result taken from an earlier run is marked as reused, with its origin")
    check(cached_groups(imported(old, keys)).get("a") == "run_001 at t1", "the origin of a reused result is reported")
    check(columns(feature_states(feature, parse_results(imported(old, {**keys, "a": ("changed", True)}) + [focused])[0]))[0] == "NOT RUN", "a group whose inputs changed since is NOT RUN, not an old pass")
    check(columns(feature_states(feature, parse_results(imported(old, {**keys, "a": ("ka", False)}) + [focused])[0]))[0] == "NOT RUN", "a pass the result cache would not reuse is not imported")
    failed_old = old.replace("GROUP|b|PASS|key=kb", "GROUP|b|FAIL|key=kb")
    check(columns(feature_states(feature, parse_results(imported(failed_old, {**keys, "b": ("kb", False)}) + [focused])[0]))[0] == "FAIL", "an earlier failure of the same inputs stays visible")
    fresh_fail = "META|run=run_002|platform=windows|tree=T|wsl=W|at=t2\nGROUP|a|FAIL|key=ka"
    check(columns(feature_states(feature, parse_results(imported(old, keys) + [fresh_fail])[0]))[0] == "FAIL", "a recent failure is not hidden by an older pass")
    fresh_skip = "META|run=run_002|platform=windows|tree=T|wsl=W|at=t2\nGROUP|a|SKIPPED|key=ka"
    check(columns(feature_states(feature, parse_results(imported(old, keys) + [fresh_skip])[0]))[0] == "SKIPPED", "a recent skip is not turned into a pass by the reuse of an older result")
    check(columns(feature_states(feature, parse_results(imported(old, keys) + [windows.replace("GROUP|b|PASS", "GROUP|b|FAIL")])[0]))[0] == "FAIL", "a failed group of this run replaces the same group of an earlier one")
    check(not [log for log in imported(old, keys) if "FEX|" in log], "device results are never imported")
    check(not any("LINUX-STEP|" in log for log in imported(old, keys, metas([focused.replace("tree=T", "tree=U")]))) and any("LINUX-STEP|" in log for log in imported(old, keys)), "Linux results need the same tree and the same WSL toolchain")
    check(not any("LINUX-STEP|" in log for log in imported(old, keys, metas([focused.replace("wsl=W", "wsl=X")]))), "another WSL toolchain imports no Linux result")
    check(not any("LINUX-STEP|" in log for log in imported(old, keys, metas([focused.replace("data=D", "data=E")]))), "other real game data imports no Linux result")
    check(not any("GROUP|a" in log for log in imported(old.replace("platform=windows", "platform=recovered"), keys)), "results of a platform that is not a test step (recovered logs) are never imported")
    check(not any("GROUP|" in log for log in imported(old.replace("|key=ka", ""), {})), "results without fingerprints are never imported")
    partial = "META|run=run_002|platform=windows|tree=T|wsl=W|at=t2\nGROUP|b|PASS|key=kb"
    check(columns(feature_states(feature, parse_results(imported(old, keys) + [partial])[0]))[0] == "PASS" and ("group", "a") in parse_results(imported(old, keys) + [partial])[0], "a partial run does not erase the valid results it did not repeat")
    same_run = parse_results(["META|run=r|platform=windows\nGROUP|a|FAIL", "META|run=r|platform=android\nGROUP|a|PASS"])[0]
    check(same_run[("group", "a")] == "FAIL", "inside one run a failure is not replaced by a pass of another step")
    other_run = parse_results(["META|run=r|platform=windows\nGROUP|a|FAIL", "META|run=s|platform=windows\nGROUP|a|PASS"])[0]
    check(other_run[("group", "a")] == "PASS", "a later run replaces the result of an earlier run")
    with tempfile.TemporaryDirectory() as folder:
        history = Path(folder)
        for number, text in ((1, old), (2, old.replace("run_001", "run_002")), (3, "x")):
            (history / f"run_00{number}").mkdir()
            (history / f"run_00{number}" / "feature-coverage-merged.txt").write_text(text + "\n", encoding="utf-8")
        (history / "run_004").mkdir()
        check(newest_merged(history, {"run_004"})[0] == "run_003" and newest_merged(history, {"run_003", "run_004"})[0] == "run_002", "the newest earlier run with a consolidated matrix is used, never the run itself")
        check(newest_merged(history, {"run_001", "run_002", "run_003"})[0] is None, "no earlier run, no history")
        check(read_keys("KEY|a|ka|1\nKEY|b|kb|0\nnoise") == {"a": ("ka", True), "b": ("kb", False)}, "the fingerprints of a run are read from its KEY lines")
        run = history / "run_005"
        (run / "suites").mkdir(parents=True)
        (run / "suites" / "a.log").write_text("HOOK|b|X|0x1|5|engine|PASS\nPASS\n", encoding="utf-8")
        (run / "suites" / "b.log").write_text("updater tests\nCACHED PASS: evidence of run_419, 2026-12-20 20:33 UTC; same inputs, not run now\n", encoding="utf-8")
        (run / "suites" / "c.log").write_text("SKIPPED: no device\n", encoding="utf-8")
        (run / "suites" / "d.log").write_text("still running\n", encoding="utf-8")
        rebuilt = recover(run, {"a", "b", "c", "d"})
        states = parse_results([rebuilt])[0]
        check(states[("group", "a")] == "PASS" and states[("group", "b")] == "PASS" and states[("group", "c")] == "SKIPPED" and ("group", "d") not in states and "tree=unrecorded" in rebuilt and "cached=run_419|at=2026-12-20 20:33 UTC" in rebuilt, "a lost results file is rebuilt from the suite logs, with the cache origin and no tree")

    runner, project = read("tools/test.ps1"), read("tools/_validation_project.ps1")
    check(not producer_problems(runner, project), "the runner and the validation step keep a results file for every invocation")
    check(producer_problems(runner.replace("feature-coverage-results-$label", "feature-coverage-results"), project) and producer_problems(runner, project.replace("'feature-coverage-results-*.txt'", "'feature-coverage-results.txt'"))
          and producer_problems(runner, project.replace("'--suites'", "'--nothing'")) and producer_problems(runner.replace("META|run={0}", "META|"), project) and producer_problems(runner.replace("'--keys'", "'--none'"), project) and producer_problems(runner.replace("FullDigest", "Digest"), project), "each way of losing evidence between platforms is found")


def main(argv):
    if argv[:1] == ["--self-test"]:
        return self_test()
    contract = json.loads(read(CONTRACT))
    if argv[:1] == ["--check"]:
        found = registries()
        wrong = problems(contract, found)
        for problem in wrong:
            print(f"  [fail] {problem}")
        print(f"Feature coverage: {len(contract['features'])} features; " + ", ".join(f"{len(v)} {k.replace('_', ' ')}" for k, v in found.items()) + f"; {len(wrong)} problem(s)")
        return 1 if wrong else 0
    if argv[:1] == ["--recover"] and len(argv) > 1:
        text = recover(argv[1], registries()["groups"])
        out = argv[argv.index("--out") + 1] if "--out" in argv else None
        if out:
            Path(out).write_text(text, encoding="utf-8", newline="\n")
        print(f"Recovered {text.count('GROUP|')} group results of {Path(argv[1]).name}" + (f" into {out}" if out else ""))
        return 0
    if argv[:1] == ["--audit"] and len(argv) > 1:
        options, files = {}, []
        for at, item in enumerate(argv[1:], 1):
            if item in ("--out", "--suites"):
                continue
            if argv[at - 1] in ("--out", "--suites"):
                options[argv[at - 1]] = item
            else:
                files.append(item)
        lines = audit(contract, [Path(f).read_text(encoding="utf-8-sig", errors="replace") for f in files], options.get("--suites", "."))
        if "--out" in options:
            Path(options["--out"]).write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
        print(f"Feature audit: {len(lines) - 5} features" + (f" in {options['--out']}" if "--out" in options else ""))
        return 0
    if argv[:1] == ["--results"] and len(argv) > 1:
        options, files, at = {}, [], 1
        while at < len(argv):
            if argv[at] in ("--out", "--suites", "--history", "--keys") and at + 1 < len(argv):
                options[argv[at]] = argv[at + 1]
                at += 2
            else:
                files.append(argv[at])
                at += 1
        texts = [Path(f).read_text(encoding="utf-8-sig", errors="replace") for f in files]
        notes = []
        current = metas(texts)
        if "--history" in options:
            keys = read_keys(Path(options["--keys"]).read_text(encoding="utf-8-sig", errors="replace")) if "--keys" in options else {}
            run, found = newest_merged(options["--history"], {m.get("run") for m in current})
            kept = import_history(found, keys, current) if run else []
            if kept:
                texts = kept + texts
                notes.append(f"{run}: {sum(log.count('GROUP|') for log in kept)} group results and {sum(log.count('LINUX-STEP|') for log in kept)} Linux steps still valid for this tree and machine; the rest of its evidence was not imported")
            else:
                notes.append(f"no earlier result was imported ({run or 'no earlier run left a consolidated matrix'})")
        lines, records, summary = matrix(contract, texts, notes)
        wrong = []
        if "--suites" in options:
            wrong = inconsistencies(parse_results(texts)[0], executed_groups(options["--suites"]), registries()["groups"])
            for problem in wrong:
                print(f"  [fail] {problem}")
            lines += ["", "## Inconsistencies between the run and its results", ""] + [f"- {problem}" for problem in wrong] if wrong else []
        out = options.get("--out")
        if out:
            Path(out).write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
            merged = []
            for i, text in enumerate(split_sources(texts)):
                body = distill(text)
                if "LINUX-STEP|" in body and not metas([body]) and current:
                    body = "META|" + "|".join(f"{k}={v}" for k, v in {**current[0], "platform": "linux"}.items()) + "\n" + body
                if body.strip():
                    merged.append(f"SOURCE|{i}\n{body}")
            (Path(out).parent / "feature-coverage-merged.txt").write_text("\n".join(merged) + "\n", encoding="utf-8", newline="\n")
        print("\n".join(records if not out else []))
        print("\n".join(summary))
        return 1 if wrong else 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
