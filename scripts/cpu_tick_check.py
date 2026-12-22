"""The host tick counter of the video core: one source, its own frequency, declared where it is used.

    python scripts/cpu_tick_check.py    check the sources, then show that each check fails on a mutated copy
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CPU = "gpu/shim/dcp_cpu.h"
LOG = "gpu/shim/dcp_write_log.cpp"
RUNTIME = "src/runtime_kernel.c"
RASTERIZER = "gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp"
USE = re.compile(r"\b(DcpCpuTicks|DcpCpuTickHz|DcpCpuPause)\s*\(")


def read_sources():
    paths = [ROOT / RUNTIME]
    for folder in ("gpu/shim", "gpu/shadps4"):
        paths += [p for p in (ROOT / folder).rglob("*") if p.suffix in (".h", ".cpp", ".c", ".inc")]
    return {p.relative_to(ROOT).as_posix(): p.read_text(encoding="utf-8", errors="replace") for p in paths}


def problems(sources):
    found = []
    cpu = sources[CPU]
    x86, _, arm = cpu.partition("#elif defined(__aarch64__)")
    for name, part, counter, frequency in (("x86-64", x86, "__rdtsc()", "runtime_tsc_frequency()"),
                                           ("ARM64", arm, "cntvct_el0", "cntfrq_el0")):
        ticks = re.search(r"DcpCpuTicks\(\) \{(.*?)\n\}", part, re.S)
        hz = re.search(r"DcpCpuTickHz\(\) \{(.*?)\n\}", part, re.S)
        if not ticks or counter not in ticks[1]:
            found.append(f"{name}: DcpCpuTicks does not read {counter}")
        if not hz or frequency not in hz[1]:
            found.append(f"{name}: DcpCpuTickHz does not come from {frequency}")
        elif re.search(r"\b\d+(\.\d*)?e\d|\b\d{4,}", hz[1]):
            found.append(f"{name}: DcpCpuTickHz has a fixed rate")
    for counter in ("__rdtsc()", "cntvct_el0", "cntfrq_el0"):
        if counter not in sources[RUNTIME]:
            found.append(f"the runtime calibration no longer uses {counter}")
    for path, text in sources.items():
        if "DcpCycleCount" in text or path.endswith("/dcp_cycles.h"):
            found.append(f"{path}: a second tick counter")
        if path != CPU and USE.search(text) and '#include "dcp_cpu.h"' not in text:
            found.append(f"{path}: uses the tick counter without including dcp_cpu.h")
    mode = re.search(r"int Mode\(\) \{(.*?)\n\}", sources[LOG], re.S)
    if not mode or "DcpCpuTickHz()" not in mode[1]:
        found.append("the write log calibrates inside the fault handler")
    return found


MUTATIONS = (
    (CPU, "return static_cast<double>(runtime_tsc_frequency());", "return 3.0e9;", "x86-64: DcpCpuTickHz"),
    (CPU, ": \"=r\"(hz));", ": \"=r\"(hz)); hz = 19200000;", "ARM64: DcpCpuTickHz has a fixed rate"),
    (CPU, "mrs %0, cntvct_el0", "mrs %0, pmccntr_el0", "ARM64: DcpCpuTicks"),
    (LOG, '#include "dcp_cpu.h"', "", "without including dcp_cpu.h"),
    (LOG, "DcpCpuTickHz(); //", "; //", "calibrates inside the fault handler"),
    (RASTERIZER, "DcpCpuTicks()", "DcpCycleCount()", "a second tick counter"),
)


def main():
    sources = read_sources()
    failures = problems(sources)
    for path, old, new, expected in MUTATIONS:
        mutated = dict(sources)
        mutated[path] = sources[path].replace(old, new, 1)
        if mutated[path] == sources[path] or not any(expected in p for p in problems(mutated)):
            failures.append(f"self-test: no report of '{expected}'")
    for failure in failures:
        print(f"FAIL {failure}")
    print(f"{len(failures)} failures, {len(MUTATIONS)} mutations")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
