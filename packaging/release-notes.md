# God of War: Sons of Sparta PC v@VERSION@

@RECOMPLAUNCHER_UPGRADE@

An update of this unofficial PC port, on top of v0.1.1. It adds map and dialogue options, new cheats, configurable port hotkeys, Xbox map and Region Report prompt fixes, support for consolidated USA 1.01 packages and a candidate compatibility path for legacy Intel graphics. The port runs the PlayStation 4 version of *God of War: Sons of Sparta* natively on Windows x64 and, experimentally, on Linux x86-64 and Steam Deck. It is a fan project, not affiliated with or endorsed by Sony Interactive Entertainment, Santa Monica Studio or any other rights holder

**No game files are included.** You need your own legally obtained *God of War: Sons of Sparta* PS4 package of a supported build: `CUSA57767` USA **1.00**, or `CUSA57767` USA **1.01**. The 1.01 update can be installed over 1.00 or from a consolidated USA 1.01 package. Install it from the launcher's **Play** page

Updating from v0.1.1 keeps your installed game files, saves and settings. New settings default to Off and older `sons_of_sparta.ini` files keep working

## What's new in v0.1.2

### Gameplay

- **Reveal Full Map**: an optional **Gameplay** setting that uncovers unexplored terrain and shows the game's own undiscovered location markers, including campsites, the Temple of Olympus, NPCs, Sacred Olive Trees and Sacred Monuments
  - **Undiscovered Location Markers**: locked destinations use dimmed original icons; the game replaces them with the live marker when you discover them. Reveal Full Map never changes exploration progress, discoveries, fast travel, progression flags, saves or trophies
- **Skip Dialogue**: an optional **Gameplay** setting that advances one spoken line per press, independent of the game's confirmation and jump button
- **Cutscene Fast Forward 10x**: after an accepted press, supported cinematic timelines of at least 15 seconds can run at 10× temporarily and return to their original speed when the pending continues are handled, the timeline stops or the three-second timeout expires

### Cheats

Optional cheats for both `CUSA57767` 1.00 and 1.01. Every cheat is **Off by default**, also after updating from v0.1.1. Changes made in the F10 menu apply to the current session only and are never saved

- **Pass Through Gates**: passes through closed gates, barriers and blocks the game names as such, without global NoClip, teleports or save changes. Normal collisions stay solid, and each player-collider pair is restored to its previous state after the crossing
- **Super Armor**: takes damage normally without knockback, hit stun or knockdown. It is independent of God Mode and uses the game's native super-armor flags and reactions
- **Damage Multiplier up to 10x**: Off, 2x, 4x, 6x or 10x, applied on the hit's private damage config so shared data is never modified
- **Configurable Cheats menu hotkey**: the **Cheats menu** row under **Controls > Port hotkeys** changes the in-game menu key. **F10** remains the default

A cheat changes the game's code only while it is On; Off is the original code. When a cheat cannot be applied safely to the installed build, it is shown as unavailable instead. The run log records which cheats were active and whether any was used in the session. See [docs/CHEATS.md](https://github.com/saulob/god-of-war-sons-of-sparta-pc/blob/main/docs/CHEATS.md) for details

Requested in [Issue #7](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/7). This release adds Pass Through Gates, Super Armor, Damage Multiplier up to 10x and the configurable Cheats menu key. A Red Orb multiplier and infinite usable items are not included

### Controls and quality of life

- **Configurable port hotkeys**: the Skip Dialogue keyboard key and controller button, the Cheats menu key and the Window mode key can be changed under **Controls > Port hotkeys**
- **Configurable Skip Dialogue hotkeys**: defaults are **G** and **Y / Triangle** (the top face button on Nintendo layouts)
- **Xbox map and Region Report button prompts**: the Map and Region Report screens now show the correct **LB/RB** glyphs on Xbox controllers, in every prompt style
- **Menu shortcuts follow your settings**: the Cheats page and the in-game close hint name the saved Cheats menu key, and the Gameplay description names the saved Skip Dialogue key and button
- **Hotkey capture**: click a shortcut and press the new key or controller button. Esc or Back cancels and keeps the previous value. Reset Keys restores the defaults without changing the On/Off options
- **Build diagnostics**: failed installs and unknown builds name the expected path, the executable and module fingerprints and the supported build, both on Windows and in prepared game folders

### Compatibility

- **Consolidated USA 1.01 packages**: a package whose metadata says `APP_VER 01.00`, `VERSION 01.01` and `CATEGORY gd` is recognized as the supported 1.01 build only after its executable and every bundled module match the known fingerprints
- Both `CUSA57767` 1.00 USA and 1.01 USA are supported, including the separate 1.01 update and the consolidated 1.01 package
- Every new patch and hook is verified against the real executable of its build before anything is written. An unknown build or a changed byte refuses the feature instead of patching it
- Reveal Full Map and Skip Dialogue require AVX, as do the existing guest hooks
- Existing saves, settings and trophies are untouched. Updating from v0.1.1 needs no INI change
- **Legacy Intel graphics**: Gen9 and Gen9.5 Windows Intel GPUs on the 101.x driver branch have a candidate Classic Render Pass compatibility path; it is not confirmed fixed on the affected systems

### Default port hotkeys

| Action | Default |
| --- | --- |
| Skip Dialogue | **G** / Xbox **Y** / PlayStation **Triangle** |
| Cheats menu | **F10** |
| Window mode | **F11** |

Every shortcut can be changed under **Controls > Port hotkeys**

## What's fixed in v0.1.2

### Fixed

- **Pass Through Gates stability**: gate identification no longer reads `LazyPlayerPhysicsContactMap.cachedResults` as a `PlayerPhysicsContactMap`, which caused a read crash at `0x14`. A crossing ends safely on destroyed colliders, teleports, scene changes and `WorldTransitioning`
- **Damage Multiplier stability**: the multiplier no longer re-enters the game's damage call through a host frame that the libc unwinder cannot walk. Damage and death keep their native flow
- **Skip Dialogue stability**: the manual advance keeps the game's native caller and unwind chain, preserves the optional epilogue jump, and is cancelled by scene changes, save loads, menus and lost input focus
- **Xbox map and Region Report button prompts**: the Map and Region Report screens now use the correct LB/RB glyphs on Xbox controllers in every prompt style
- **Consolidated USA 1.01 package installation**: a consolidated package is accepted only when its executable and every bundled module match the supported 1.01 fingerprints; mismatched content is refused

### Candidate fixes

- **Legacy Intel graphics**: Gen9 and Gen9.5 Windows Intel GPUs on the 101.x driver branch use classic render passes for every guest graphics pass instead of `vkCmdBeginRendering`, targeting the `igvk64.dll` crash seen in SOS-EW84CR and SOS-FMMSGD. NVIDIA, AMD, Intel Arc, Iris Xe, other modern Intel GPUs and Mesa ANV keep dynamic rendering. **This is not confirmed fixed** on the affected systems; a new Bug Report from them is still needed

### Diagnostics improved

- **Intel startup crash diagnostics on Windows**: crashes inside a driver or other DLL now name the module, its offset and its file version, the log describes the rendering pass in progress, and renderer threads have names. This was prompted by the **Intel UHD 630** startup crash ([Issue #2](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/2)); **that crash is not confirmed fixed yet**
- **Installation diagnostics**: read failures, missing files and incompatible content now say which path failed instead of only "missing or unreadable"; a failed install logs its stage, progress, file path lengths, the failing file operation and the system error

## Bug Reports addressed

| Report | Area / symptom | Status in v0.1.2 |
| --- | --- | --- |
| **SOS-EW84CR** | Windows, Intel Gen9 graphics: the game crashed inside `igvk64.dll` while starting a render pass | **Diagnostics improved**, candidate classic render-pass path applied. **Not confirmed fixed**; a new report from the affected system is needed. Related: [Issue #2](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/2) |
| **SOS-FMMSGD** | Windows, Intel HD Graphics 530 with driver 31.0.101.2115: the same `igvk64.dll` crash inside `vkCmdBeginRendering` | **Diagnostics improved**, candidate classic render-pass path applied. **Not confirmed fixed** on that hardware; a new report is needed. Public issue: [Issue #9](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9) |

One further private report, **SOS-PN7DW2**, remains under review. It has no public URL, and no fix or confirmation is claimed for it in this release

Bug Report IDs are diagnostic references generated by the launcher's Bug Report system and do not have public URLs unless the same problem also has a GitHub Issue

## GitHub Issues addressed

| Issue | Status in v0.1.2 |
| --- | --- |
| [#2](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/2) startup crash on intel UHD 630 | **Open**, **not fixed**. Crash reports now name the host DLL and the render pass in progress, and the legacy Intel path is a candidate fix. A new log from an affected system is needed |
| [#5](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/5) Linux AppImage v0.1.0 segfaults on Steam Deck in Il2Cpp GC stack scan | **Closed** in v0.1.1. The issue author confirmed that the Steam Deck fix works. No change in v0.1.2 |
| [#6](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/6) Linux - intel 255H with 140T ARC | **Closed** in v0.1.1. The issue author confirmed that the Intel Arc fix works. No change in v0.1.2 |
| [#7](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/7) Add Cheats/Enhancements | **Closed** as completed in v0.1.1 and extended in v0.1.2. This release adds Pass Through Gates, Super Armor, Damage Multiplier up to 10x and configurable port hotkeys. **Partially addressed**: the requested Red Orb Multiplier and infinite usable items are **not implemented** |
| [#8](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/8) Unsupported God of War: Sons of Sparta build | **Open**, addressed in v0.1.2. The launcher recognizes the consolidated USA 1.01 package only after its executable and bundled modules match the supported 1.01 fingerprints. The original reporter has not confirmed the fix |
| [#9](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9) Report ID: SOS-FMMSGD | **Open**, candidate fix. The Classic Render Pass path for legacy Intel Gen9/Gen9.5 drivers targets the `igvk64.dll` crash in SOS-FMMSGD. It is not confirmed on real HD Graphics 530 hardware; a new log is needed |

## Highlights

The features of v0.1.0 and v0.1.1 are unchanged:

- **True Ultrawide Hor+**: 21:9 and 32:9 screens show more of the world at the sides with the same vertical view, without stretching the gameplay image. The HUD and menus keep their proportions
- **Up to 4K**: render at 720p, Native (1080p), 1440p, 1800p or 4K
- **High frame rates**: 30, 60 (the original), 90, **120**, 144, 165 or 240 FPS, or Unlimited, with drift-free frame pacing
- **The Pit of Agonies from the beginning**: play the game's own The Pit of Agonies without finishing the story first
- **Local two-player co-op in The Pit**: the original local co-op, with Kratos and Deimos on the same PC. The story campaign stays single-player
- **Unlock The Pit Early**: the optional launcher setting that opens The Pit of Agonies in the title menu from the start
- **Unlock Hermes Mode**: the optional launcher setting that offers the game's own Hermes Mode from the start, without finishing the campaign or entering the secret code
- **Skip Intro**: skip the startup logos and video and continue to the title screen
- **Xbox and PlayStation controllers**: DualShock 4, DualSense, Xbox and other SDL gamepads
- **Automatic controller prompts**: Xbox symbols while an Xbox controller is used and PlayStation symbols otherwise, or forced to either

Both unlock settings are optional and off by default. Your campaign save is never modified

## Also included

- **Cheats from v0.1.0 and v0.1.1**: God Mode, Infinite Spartan Spirit, Infinite Magic, Movement Speed, Jump Height, Add 1000 Blood Orbs and Add 10 Upgrade Materials. All are optional and **Off by default**; F10 menu changes are session-only
- **Display**: Windowed and Borderless Fullscreen, monitor and graphics card selection, and the standard 16:9, 16:10, 4:3 and 5:4 shapes
- **Graphics**: SMAA anti-aliasing, anisotropic texture filtering up to 16x, AMD FSR 1 upscaling and RCAS sharpening
- Local **Trophies** (`NPWR58134_00`), **SaveData** with atomic writes and backups, and **Exit Game** in the title menu
- **Bug Report** page in the launcher, sent only when you confirm, with log scrubbing, an optional crash dump and **My reports** history
- Built-in launcher with a **self-updater** that keeps your installed game files, saves and settings
- Native **Windows x64** build and native **Linux x86-64 AppImage** (no Proton or Wine)

## Validation

- The complete headless release gate has 95 groups: 94 passed in the full run, and the packaging group passed after its release-notes contract was corrected, so all 95 groups have passed
- The `CUSA57767` USA 1.00 and 1.01 parity was validated against both real boot images, including the consolidated USA 1.01 package path
- Windows and Linux feature parity was validated by code, compilation and the automated tests; gameplay, controller, audio and UI behaviour remain manual
- The Windows Release build passed. The Linux Release build passed, with the Linux headless gate at PASS=17, FAIL=0, SKIPPED=4 (Windows-only groups)
- The Linux build uses Ubuntu 20.04 and the GLIBC 2.31 baseline. The highest required symbols are GLIBC 2.30, GLIBCXX 3.4.32 and CXXABI 1.3.13
- The build had zero compiler warnings and zero build errors. The Windows ZIP and Linux AppImage were validated, their dependencies and licenses were checked, and their SHA-256 hashes were verified
- These are automated, headless checks. Linux and Steam Deck remain experimental, and runtime coverage is still more limited than on Windows; the cheats have not been gameplay-validated on Linux

## VirusTotal

@VIRUSTOTAL_STATUS@

| File | SHA-256 | VirusTotal |
| --- | --- | --- |
| `@WINDOWS_ASSET@` | `@WINDOWS_SHA256@` | @WINDOWS_VIRUSTOTAL@ |
| `@LINUX_ASSET@` | `@LINUX_SHA256@` | @LINUX_VIRUSTOTAL@ |
| `sons_of_sparta.exe` | `@WINDOWS_EXE_SHA256@` | @WINDOWS_EXE_VIRUSTOTAL@ |
| `trg-updater.exe` | `@UPDATER_EXE_SHA256@` | @UPDATER_EXE_VIRUSTOTAL@ |

## Known limitations

- **Intel HD Graphics 530**: the Classic Render Pass workaround for SOS-FMMSGD has not been confirmed on that hardware yet. NVIDIA, AMD and modern Intel GPUs are unchanged, and the automated compatibility checks pass; a new Bug Report from the affected system is still needed
- **Intel UHD 630**: the startup crash in [Issue #2](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/2) is still open. Diagnostics and a candidate legacy Intel render-pass path are in place; no fix is confirmed
- **Skip Dialogue and Y/Triangle**: the game may use Y/Triangle for its own action while a line is showing. That native action is not blocked, so the shortcut can skip the line and perform the game's action
- **Super Armor, Damage Multiplier and Pass Through Gates**: automated tests cover the native sites, damage, death, collision restoration and the menu, but special encounters, every boss and both local co-op players still need a manual session. 10x is not claimed safe for every protected or scripted encounter
- **Pass Through Gates**: only gates, barriers and blocks with the supported name families and a static non-trigger collider are recognized. A gate outside those families stays solid, and entering an area out of the intended order may make the game react unexpectedly
- **Reveal Full Map and Skip Dialogue**: both are read once when the game starts. Turn them Off and restart to return to the game's own map and dialogue behaviour
- **Ultrawide**: the first-stage rendering issues in [Issue #4](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/4) are **not fixed** in v0.1.2. True Ultrawide keeps its known limitations
- **DLSS/DLAA**: the request in [Issue #3](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/3) is not implemented
- **Processors without AVX2**: supported since v0.1.1 through the compatibility layer, but the game has not yet been played on such a processor. MOVBE and BMI1 are emulated there, which may cost performance
- **Shapes other than 16:9**: labelled experimental in the launcher; some 2D scenes may show the edges of the original backgrounds
- **4K and above**: use the game's PlayStation 4 Pro mode and need a powerful graphics card
- Linux and Steam Deck remain experimental. The headless tests cover both builds, but runtime coverage is still more limited than on Windows
- The cheats are covered by automated tests on Linux and Steam Deck; they have not been gameplay-validated there

Still open:

- [Issue #1](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/1) processors without AVX2, addressed in v0.1.1 and awaiting confirmation on the reporter's hardware
- [Issue #2](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/2) Intel UHD 630 startup crash, **not fixed**
- [Issue #3](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/3) DLSS/DLAA, not implemented
- [Issue #4](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/4) ultrawide rendering issues in the first stage, **not fixed** in v0.1.2. True Ultrawide keeps its known limitations
- [Issue #8](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/8) consolidated USA 1.01 package installation, addressed in this release and awaiting confirmation from the original reporter
- [Issue #9](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9) Intel HD Graphics 530 (SOS-FMMSGD), candidate Classic Render Pass fix, awaiting confirmation on real hardware

## Downloads

### Windows 10 / 11 x64

[Download @WINDOWS_ASSET@](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@WINDOWS_ASSET@)

[Windows SHA-256 file](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@WINDOWS_ASSET@.sha256)

Extract the ZIP into a writable folder and run **sons_of_sparta.exe**

### Linux x86-64 / Steam Deck (experimental)

[Download @LINUX_ASSET@](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@LINUX_ASSET@)

[AppImage SHA-256 file](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@LINUX_ASSET@.sha256)

Make the AppImage executable and run it. It falls back to extract-and-run automatically where FUSE is not available

Full installation and configuration information is in the [README](https://github.com/saulob/god-of-war-sons-of-sparta-pc#readme)

## SHA-256

| File | SHA-256 |
| --- | --- |
| `@WINDOWS_ASSET@` | `@WINDOWS_SHA256@` |
| `@LINUX_ASSET@` | `@LINUX_SHA256@` |
| `sons_of_sparta.exe` | `@WINDOWS_EXE_SHA256@` |
| `trg-updater.exe` | `@UPDATER_EXE_SHA256@` |

The `.sha256` files attached to the release contain the ZIP and AppImage hashes in the form `<sha256> <file name>`

## Credits

The video core is derived from [shadPS4](https://github.com/shadps4-emu/shadPS4), and the loader, runtime and launcher grew from the earlier PS4 ports listed in the [README credits](https://github.com/saulob/god-of-war-sons-of-sparta-pc#credits). Thank you to everyone who sent Bug Reports and logs, opened issues, suggested improvements and tested v0.1.0 and v0.1.1: this release is built on them
