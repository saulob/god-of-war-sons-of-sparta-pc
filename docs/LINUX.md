# Linux Build & AppImage Packaging (`x86_64`)

God of War: Sons of Sparta PC targets **Linux x86_64** with a minimum baseline of **Ubuntu 20.04 (`glibc 2.31`)** so the AppImage runs across Ubuntu 20.04+, modern desktop distributions, and SteamOS / Steam Deck.

> **Runtime status (v0.3.1):** Compatibility may vary. Linux builds, headless tests, ELF/glibc checks, and AppImage extraction checks are verified automatically. The release includes fixes based on reports from real Linux and Steam Deck systems, but runtime coverage is still more limited than on Windows. Online co-op has not been played on Linux or Steam Deck (see [ONLINE.md](ONLINE.md)).

`tools/package-linux.sh` inspects the Release executable and every bundled library after packaging and refuses any
imported `GLIBC_` version above **2.31**, the baseline. The highest `GLIBC_`, `GLIBCXX_` and `CXXABI_` versions of
each release are measured on its final AppImage and listed in that release's notes. The reference values of the previous release
were `GLIBC_2.30`, `GLIBCXX_3.4.32` and `CXXABI_1.3.13`. The bundled `libstdc++.so.6` exports `GLIBCXX_3.4.35` and
`CXXABI_1.3.17`, so `AppRun` can use it on a host whose C++ runtime is older. The pinned AppImage type-2 runtime is
static musl and imports no `GLIBC_` symbols. The packaging step extracts the AppImage headlessly and audits it for game
data, local paths, debug sections and markers.

## Toolchain & Dependencies

- Compiler: Clang (C11 / C++23), CMake 3.24+, Ninja. `tools/_linux_toolchain.sh` takes `clang` when it is 20 or newer, else `clang-20`, and never falls back to `gcc` or `g++`; the tests require Clang 20 or newer, and `CC` with `CXX`, always both together, choose another compiler for the build scripts
- Libraries: SDL3, Vulkan loader/headers, VulkanMemoryAllocator, FreeType, libpng, zlib, OpenSSL (libssl/libcrypto), fmt, Boost headers, tsl::robin_map, Zydis, libxxhash, glslang
- Video: GPL-2.0-or-later FFmpeg 8.1.3 with static x264, always built from `gpu/ffmpeg.txt` by `tools/build-ffmpeg.sh` into `cache/deps/ffmpeg` and never taken from `/usr/local` or the distribution — never a GPL-3.0 distribution build. It decodes the game's videos and encodes Online play's game stream (VA-API, NVENC, x264)
- Build packages for that FFmpeg: `nasm`, `libva-dev` (VA-API 1.x; FFmpeg's configure fails with `vaapi requested but not found` without it, and VA-API is never switched off to get around that); `tools/build-ffmpeg.sh --preflight` (also the first step of `tools/test.ps1 -Preflight`, `-All`) names every missing package and the `sudo apt install` line in a second, before anything is downloaded or compiled, and installs nothing; nv-codec-headers and x264 are fetched by `tools/build-ffmpeg.sh` from the pinned URLs and SHA-256 in `gpu/ffmpeg.txt`
- Runtime: the host's `libva.so.2` and `libva-drm.so.2` are optional and never bundled (a bundled libva would miss the host's VA-API driver). The bundled FFmpeg is linked against them, so the AppImage carries an empty stand-in for each (`usr/lib/optional`, built by `tools/linux-optional-stubs.sh`) that `AppRun` offers to the loader only for a library the host lacks: the game, its videos and offline play start, VA-API reports no device, and Online play uses x264 and software decoding. NVENC is loaded from the NVIDIA driver only when present
- Packaging tools: `patchelf`, `readelf`, `objcopy`, `rsync`, pinned `appimagetool 1.9.1`, and the pinned static musl type-2 AppImage runtime (`patches/appimage-runtime/baseline.env`); `tools/package-linux.sh` downloads neither: it takes them from `build/appimage`, then from UbuntuBuild's shared `$UB_DL_CACHE` (appimagetool, named by its SHA-256) and `$UB_RUNTIME_STORE` (`<sha256>/runtime-x86_64`), then from the build trees of sibling projects, and verifies the SHA-256 of whichever it finds

## Building & Headless Tests

From Windows, PowerShell is the whole interface: it finds `UbuntuBuild` (Ubuntu 20.04, glibc 2.31), resolves the repository path and
the distribution's `ub-run`, keeps every argument as typed (spaces and wildcards included) and returns the script's exit code.
Nothing is installed or reconfigured in the distribution, and a missing `UbuntuBuild` is reported as BLOCKED with the reason.

```powershell
.\tools\build.ps1 -Linux                         # incremental Linux build (tools/build.sh)
.\tools\build.ps1 -Linux -Clean                  # clean Linux build
.\tools\test.ps1 -Linux                          # build what is stale and run the whole Linux headless gate
.\tools\test.ps1 -Linux -Filter avplayer         # only the Linux suites with these names, on the existing build
.\tools\test.ps1 -Linux -Filter vulkan-compat-gpu,lifecycle-*
.\tools\test.ps1 -Full -Linux                    # the Windows and the Linux tests, one report
.\tools\build.ps1 -All                           # Windows, Linux and Android builds, one report
```

A `-Filter` never becomes the whole gate: it runs the matching suites only and fails on a name that matches none. Each run writes its
report and one log per step under `build\logs\validation`.

From a Linux checkout (or inside `UbuntuBuild` itself) the scripts run directly:

```sh
./tools/build.sh --release --test
./tools/build.sh --validate-all
./tools/build.sh --host-tests
./tools/build.sh --only vulkan-compat-gpu,avplayer
```

`--host-tests` runs only the headless tests that need neither the product build nor its FFmpeg; the three that do (`launcher-core`, `stream` and `avplayer`) are reported as skipped.

`--only` builds nothing and runs the named suites alone; a suite that links the product fails when the library is older than its sources, and an unknown name is an error. Every `SKIPPED` line names its category: `windows-only`, `missing-dependency`, `needs-build` or `hardware`.

`sos-b8sl6n-emulation` runs the game's own allocator code from the local boot images in an emulator and is `SKIPPED` without its Python packages. They are pinned with hashes in `tests/emulation-requirements.txt` and go into the ignored folder `cache/deps/emulation-linux`, not into the system:

```sh
python3 -m pip install --no-deps --only-binary :all: --require-hashes --target cache/deps/emulation-linux -r tests/emulation-requirements.txt
```

`UbuntuBuild` is the one WSL2 distribution all projects share for their Linux steps; it is provisioned once (`ubuntu-build/docs/MIGRATION.md`, checked by `ub-doctor`) and nothing is installed in it by this project. `tools/build.sh` enters `ub-run --project gow --config test` and `tools/package-linux.sh` and `tools/package-release-linux.sh` enter `ub-run --project gow --config release`: the build directory is `/var/lib/ubuntu-build/work/gow/<config>` (`$UB_WORK`), with a private `TMPDIR`, at most 4 workers and one run per configuration. The Windows test scripts that use Linux (`tools/test_*.ps1`) call `wsl.exe -d UbuntuBuild` and report what did not run where it is not registered: a group that ran nothing is `SKIPPED`, never `PASS`.

`tools/build.sh` shows its progress and a final report and keeps the full output in `build/logs/validation`
(`run_NNN` per run, `latest/summary.txt` to share); `--verbose` prints everything, and with `CI` set the output is not
captured. `--validate-all` runs the build and the tests as one validation run; Android packages are built on Windows
only, so that step is reported as skipped ([reports](android/BUILD.md#build-and-test-reports)).

`tools/build.sh` configures a non-PIE (`-fno-pie` / `-no-pie`) `Release` CMake + Ninja build under `build/cmake/linux-release` (keeping host heap and TLS below 1 TiB for guest compatibility), compiles `sons_of_sparta` and `dcpgpu_link_smoke`, and runs the Linux headless C/C++ and Python test suites (without opening any window, GPU renderer, or audio device).

## Packaging the AppImage

```sh
./tools/package-linux.sh
```

`tools/package-linux.sh`:

1. Verifies the build host and every shipped ELF binary require no glibc symbol newer than `GLIBC_2.31`.
2. Strips debug symbols from `sons_of_sparta` into `dist/SonsOfSpartaPC-v<ver>-x86_64-symbols/`.
3. Bundles non-host shared libraries (including LGPL FFmpeg, SDL3, fmt, xxhash, Zydis, FreeType, OpenSSL) into `usr/lib/` while excluding host GPU drivers, Vulkan layers, glibc, and X11/Wayland system libraries. It stages the full component license texts under `licenses/components/` and each bundled library's package or source license under `licenses/system/`.
4. Places `libstdc++.so.6` and `libgcc_s.so.1` in `usr/lib/compat/` so `AppRun` loads them only when the host libraries are older than the build's required `GLIBCXX`/`GCC` symbol versions.
5. Removes build `RUNPATH` entries and sets `DT_RPATH` to `$ORIGIN/../lib` (`$ORIGIN` on libraries).
6. Scans the AppDir for forbidden files, game binaries, local machine paths, and debug markers.
7. Packages with pinned `appimagetool 1.9.1` and the pinned static musl type-2 runtime (which automatically falls back to extract-and-run when FUSE is unavailable).
8. Re-extracts the AppImage (`--appimage-extract`) headlessly, verifies every file matches AppDir, and generates `dist/SonsOfSpartaPC-v<ver>-x86_64.AppImage.sha256`.

## WSL Orchestration from Windows

`tools/package-release-linux.sh` mirrors the Windows working tree into `$SOS_WSL_MIRROR`, else the `ub-run` work directory `/var/lib/ubuntu-build/work/gow/release` (`$UB_WORK`), else `~/.cache/god-of-war-sons-of-sparta-pc-build` (excluding `.git`, `game`, `user`, `cache`, `build`, `dist`) via `rsync --checksum --no-times --delete`, runs `tools/build.sh --release --test` and `tools/package-linux.sh`, copies the `.AppImage`, `.AppImage.sha256`, and `-symbols/` back to `dist/`, and verifies `sha256sum -c`.

## Intentional Windows/Linux Differences

- **Classic Render Pass** is selected only for Intel Gen9/Gen9.5 Windows devices on the proprietary 101.x driver, where
  the driver crashes in `vkCmdBeginRendering`. Linux, Mesa ANV and other GPUs keep Dynamic Rendering; forcing the
  workaround there would not be parity.
- **Online play** (Remote Play of The Pit's co-op) has the same protocol, launcher pages and shortcuts on both
  platforms. Only the video back ends differ: Windows tries NVENC, AMF and Media Foundation hardware encoders and D3D11VA
  decoding, Linux and Steam Deck try NVENC and VA-API; x264 and software decoding are the fallback on both. Without the
  system's `libva.so.2` and `libva-drm.so.2` the AppImage streams with x264. Online play has not been played on Linux or
  Steam Deck, nor between a Windows and a Linux PC; see [ONLINE.md](ONLINE.md#what-has-been-validated).
- **Allow overlay programs** is a Windows process option. Linux runs the same launcher and runtime without it.
- The **updater** uses the Windows updater helper on Windows and replaces the original AppImage on Linux.
- The **installer** uses Windows long-path and reparse-point handling; Linux uses device IDs for same-filesystem
  renames and case-sensitive paths.
- **Crash diagnostics** use the Windows crash guard and minidumps on Windows, and the POSIX fatal-signal path with a
  backtrace on Linux.
- The AppImage keeps `game/`, `user/` and `logs/` outside its read-only mount; Windows keeps them beside the executable.

## Portable Data & Steam Deck

The AppImage mount itself is read-only. `sons_of_sparta` stores `game/`, `user/`, and `logs/` in the directory containing the `.AppImage` file. If that directory is not writable, it falls back to `$XDG_DATA_HOME/SonsOfSpartaPC` (`~/.local/share/SonsOfSpartaPC`). Set `SOS_PORTABLE_DIR` to choose a custom folder.

On Steam Deck, add the `.AppImage` as a non-Steam game in Desktop Mode and run it natively without forcing Proton.

In the launcher, **Start** on a controller (the Deck's ☰ button) presses PLAY from any page, as do Enter and a tap or
click on PLAY. Under Gamescope the launcher accepts controller buttons even when its window does not hold keyboard
focus. A Steam-launched game on a Wayland desktop asks SDL for X11 first, so Steam Input applies the game's own
layout; Gaming Mode (Gamescope) is left as it is.

**Touchscreen in Gaming Mode** (SteamOS, Steam Deck and other Gamescope handhelds): Gamescope turns a touch into a
mouse pointer and a left click unless its touch click mode is Passthrough, and it keeps one mode for the whole
compositor: the newest `STEAM_TOUCH_CLICK_MODE` write on any of its Xwayland roots wins, and Steam writes its own mode
on its root again. While the game window has focus the game therefore asks for Passthrough through libX11 (loaded at
run time) on its own display and on every other local Gamescope root, and rewrites it about once a second. Each root's
previous value is given back on focus loss and on every way the game ends (closing the window, Exit Game, the game's
own exit); a value Steam wrote in the meantime is left alone. A crash ends the process without that step, and Steam's
next write gives the mode back. The screen is then the DualShock 4 touch surface: up to two fingers are two touchpad
contacts with their own ids, mapped where they land on the game picture (the letterbox bars are outside it), and a
short single-finger tap also clicks the touchpad (the game's Map). A touch never also reaches the game as a mouse:
SDL's mouse copy of it is dropped for the game (the F1 menu still takes taps). The launcher never asks for
Passthrough, so its taps stay mouse clicks; Windows and desktop Linux sessions are unchanged.
`SOS_TOUCH_GAMESCOPE=0` keeps Gamescope's own touch handling. The log shows `Touchscreen telemetry:
event=touch_route_ready video=<x11|wayland> gamescope=<yes|no> routed=<yes|no> direct_devices=<n>`, then
`gamescope_touch_claim roots=<n> compositor=<yes|no>` (or `gamescope_touch_claim_failed reason=<x11|display>`), the
bounded `gamescope_touch_reassert` and `gamescope_touch_release`, and per touch `touchscreen_detected`,
`touchscreen_touchpad_used` and `touchscreen_synthetic_mouse_suppressed`.

**Display refresh changes**: when the display refresh changes while the game runs (the Steam Deck switched between 60
and 90 Hz, the window moved to another monitor) and stays changed for half a second, the guest vblank behind the Frame
rate setting follows it from the next vblank, without a burst of catch-up frames, and the log shows `VideoOut: display
refresh changed A -> B Hz, guest vblank X -> Y Hz`. The game's speed does not change: it times itself with the system
clock and steps its physics at 1/60 s; only the number of new frames a second follows the display.

## Startup diagnostics

Every log starts with `System:` lines (port version, kernel, distribution, SteamOS, Gamescope, Gaming or Desktop Mode,
display session, memory, overlays and Vulkan layers by name only). Each step from PLAY to the first frame logs a
flushed `Stage:` line with its duration and result: the input that pressed PLAY, the game files recheck, the graphics
preflight, the settings save, the launcher teardown, the runtime handoff, Vulkan instance, GPU selection, device,
swapchain, module registration, guest entry and first present. A stage that runs past its budget is reported by a
`Stage watchdog:` line at 1x, 2x, 4x and 8x the budget; the watchdog never stops the game. Launcher input events and
focus changes are logged a few times each (`Launcher input:`).

The launcher asks Vulkan for the graphics cards in a separate headless process of the same program, so a driver that is
slow, hangs or crashes does not freeze or take down the window. The `graphics probe` line reports how it ended and the
time spent loading Vulkan, creating the instance and reading the cards; `pages prepared:` reports the time of each step
before the window is shown. A probe is ended after 15 seconds. PLAY waits for a probe that is still running. The launcher
window never loads the Vulkan driver itself: if that process cannot be started (`graphics probe not_started`), the
launcher says so, keeps PLAY closed and tries again at the next PLAY.

A fatal signal (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT) writes one `CRASH: signal` report with the startup phase,
the last completed stage, the faulting thread (`Crash: thread <tid> (<name>)`, a guest thread by its guest name), the
first guest GPU operations and which one was in flight (`Crash: first GPU operations: ...`), the last guest memory
operations and PS4 calls, the GPU trace (last GPU events, unfinished submissions and their pipelines) and a host
backtrace, then the process ends by that same signal: the system's core dump policy (`ulimit -c`, `core_pattern`,
systemd-coredump) and the exit status Steam sees are unchanged. SIGTERM and SIGINT (Steam's Exit game) stay a normal
quit; SIGHUP is logged before it ends the process. A GPU library assertion (exit status 23) drains the log before the
process ends, so its message and trace reach the file.

Between the renderer's own first present and the game's first frame (`Runtime: first present`), the first guest shader
translation, SPIR-V module (with its interpolation route), graphics and compute pipeline (with every `VkResult` and
whether the pipeline binary cache is used), draw, dispatch and swapchain acquire each log one `Runtime: first <operation>
started: ...` and one `... finished: ...` line. `Window: surface ...` lines give the window's size in pixels (what the
swapchain follows), its logical size, pixel density and display scale (Wayland fractional scaling, HiDPI).
