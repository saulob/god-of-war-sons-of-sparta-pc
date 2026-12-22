# God of War: Sons of Sparta PC v@VERSION@ - Android (Experimental), Online Co-op, Leaderboards and Trophies

@RECOMPLAUNCHER_UPGRADE@

This release of the unofficial PC port adds an **experimental Android (ARM64) package** to the Windows and Linux builds, with the same launcher, game, saves, cheats and online client. The Android package has **run on one phone only** (motorola edge 30, Android 14): treat it as a preview for testers. Everything else below is the feature set introduced in the previous release, whose headline is **Exclusive Online Co-op in The Pit of Agonies**: Kratos and Deimos with a friend over the internet, through an integrated Remote Play of the game's own local co-op. It also adds **Worldwide Leaderboards**, working trophy unlocks with in-game **Trophy Notifications**, friends and invitations, and RecompLauncher support. The port runs the PlayStation 4 version of *God of War: Sons of Sparta* natively on Windows x64 and, experimentally, on Linux x86-64 and Steam Deck. It is a fan project, not affiliated with or endorsed by Sony Interactive Entertainment, Santa Monica Studio or any other rights holder

**No game files are included.** You need your own legally obtained *God of War: Sons of Sparta* PS4 package of a supported build: `CUSA57767` USA **1.00**, or `CUSA57767` USA **1.01**. The 1.01 update can be installed over 1.00 or from a consolidated USA 1.01 package. Install it from the launcher's **Play** page

Updating from an earlier release keeps your installed game files, saves and settings, and older `sons_of_sparta.ini` files keep working. Online play is **Off** by default

## Release highlights

- **Android (experimental)**: an ARM64 APK for Android 11 and newer that runs the game's x86-64 code through the FEXCore translator, with the desktop Vulkan renderer, the TRG launcher, an on-screen touch controller, a GPU driver selector with the system driver and six bundled Mesa Turnip and PanVK drivers, and installation from your own PS4 package on the phone. It can join and host Pit sessions (hardware H.264 through MediaCodec, x264 as the fallback), and the renderer now negotiates Vulkan 1.3, 1.2 or 1.1 with fallbacks for older phone drivers. **Tested on one phone only**; see [docs/android](https://github.com/saulob/god-of-war-sons-of-sparta-pc/tree/main/docs/android)
- **Exclusive Online Co-op in The Pit of Agonies**: play The Pit as **Kratos and Deimos** with one invited friend. The original game offers local co-op only; this release adds online co-op through Remote Play: the host's PC runs the game and streams its picture and sound directly to the guest, whose controller plays the second character. The story campaign stays single-player
- **Integrated P2P Remote Play**: encrypted peer-to-peer video and audio streaming with hardware-accelerated encoding (NVENC, AMD AMF, Media Foundation, VA-API) and decoding (D3D11VA, VA-API), and x264 or software decoding as the fallback
- **Worldwide Leaderboards**: Pit boards, statistics and a Community page shared by every player who takes part, with Global and Friends scopes. Statistics keep solo, local co-op and online co-op apart and track deaths and revivals. Only runs that meet the Save Integrity and Fair Play rules are ranked, and participation is optional
- **Fair Play**: cheats are disabled while Online play is On, and a run touched by a cheat is never ranked
- **Trophy System and Notifications**: the game's own trophy unlock calls now reach the local trophy engine, which keeps the unlocks, and an animated in-game notification with icon, name, grade and chime is configurable on the launcher's Trophies page
- **Community**: friend codes, friend requests, invitations and an optional lobby listing
- **RecompLauncher**: the port ships its `recomplauncher.json` manifest and a headless setup, so it can be installed and started from RecompLauncher
- **Native Windows and Linux builds**: the same features on Windows x64 and the experimental Linux x86-64 AppImage, including Steam Deck
- **Since v0.1.2**: a lighter launcher startup with asynchronous GPU detection, configurable online shortcuts for keyboard and controller, an animated loading overlay, Cutscene Fast Forward and Infinite Magic fixes, Intel Gen9 graphics compatibility and shader interpolation corrections, a red-zone crash correction, and screenshot and GPU stall diagnostics
- **Unchanged from earlier releases**: True Ultrawide Hor+, up to 4K, up to 240 FPS and Unlimited, Hermes Mode and Unlock The Pit Early, Reveal Full Map, Skip Dialogue and Cutscene Fast Forward, Skip Intro, optional cheats (Off by default), Xbox and PlayStation controller support, Bug Reports, the self-updater and save backups

## Exclusive Online Co-op

Online co-op exists **only in The Pit of Agonies**. The game's original mode is local co-op on one PC; this port adds an online version of it that works as **Remote Play**. The host's PC runs the only copy of the game, with Kratos and Deimos exactly as in local co-op. The guest receives the host's picture and sound and sends its controller input back, which the host treats as the second controller. Nothing is simulated on the guest's PC

### How to start a session

1. On both PCs, open the launcher's **Online** page and turn **Online play** On (Off by default), set an **Online name** and run the **Connection test**
2. Exchange **friend codes** and add each other under **Friends**. The Pit is invitation-only: there are no public rooms and no matchmaking
3. The host enters **The Pit** and, on **Select Challengers**, presses `Y` / `Triangle` or the online menu shortcut to open **Invite Friend**
4. The guest accepts from the in-game popup or from the launcher's Online page. A guest in the middle of a game is warned first: accepting returns the guest's own game to its title screen and **unsaved progress is lost**
5. The guest sees the host's game. When the guest's controller reaches the host, the host confirms **Two Challengers**. The host plays Kratos, the guest plays Deimos

### How it works

- **Peer to peer, encrypted**: picture, sound, controller input and session control travel only over a direct UDP path between the two PCs, sealed with AES-256-GCM under keys agreed per session. The online service only introduces the two players; it never carries the game
- **Video and audio**: the host's own game image, up to 1920x1080 at 60 fps and 20 Mbit/s adapting to the connection, encoded as H.264 with a hardware encoder when available (NVENC, AMD AMF or Media Foundation on Windows; NVENC or VA-API on Linux and Steam Deck) and x264 on the CPU otherwise, plus the game's own audio
- **Remote control of the second player**: the guest's buttons, sticks and triggers drive Deimos in combat and in every native menu. Vibration is not sent to the guest
- **Entering and leaving**: the guest leaves from **ONLINE SESSION > Disconnect** and stays online for the next invitation. A session ends when a run ends or the host returns to the main menu or leaves The Pit (**SESSION ENDED**); a crash or a lost connection shows **HOST DISCONNECTED** after eight seconds of silence. Both players can start another session without restarting
- **Shortcuts**: `F9` or `L3 + R3` open the online menu. Both are configurable under **Controls** in the launcher

### Saves, trophies and cheats

- **The guest's saves are protected**: while it is a guest, a PC writes none of its own saves and unlocks none of its own trophies, and its game is never taken back into the game it left
- **Cheats are disabled while Online play is On**, on both PCs

### What is not validated

Online co-op was played with **two instances on one Windows PC with the 1.01 build**. Play between two separate computers or networks, the 1.00 build, Linux and Steam Deck has **not** been validated. The automated tests cover the protocol, the codec, the session logic and the native hooks, not a real game session between two machines

**Online service:** online play and the Leaderboards use the Worker already published for the Pit lobby. With an unavailable service the game says so, and online play stays unavailable until it is reachable

## Worldwide Leaderboards

The launcher's **Leaderboards** page has the tabs **Players**, **The Pit**, **Trophies**, **Community** and **My Records**. The game stays authoritative: every result comes from its own Pit state, and a value the game does not keep is shown as `--`, never as 0

- **Statistics**: Pit runs, clears, defeats and deaths (kept apart), rooms cleared, score, time, Agonies, challenges, play mode (solo, local co-op or online co-op) and trophy collections
- **Boards**: Highest Score, Deepest Run, Fastest Clear, Most Clears, Most Agonies, Agony Mastery, Challenges Completed, Best Duo, Trophy Collection and Trophy Hunters, by week, month and all time, Global or Friends
- **Optional**: **Leaderboard Participation** has its own switch on the Online page and a one-time notice. Turning it off hides every record of the account from every board. An online guest is published only with its own consent
- **Integrity rules**: a run is ranked only when the Pit progression has no cheat marks, no gameplay cheat or multiplier was On at its start, during it or at its end, and nothing was added by cheat during it. Marks are kept outside the saves and are never cleared. A save that existed before tracking began is shown as not certified, and only runs played afterwards are judged; an imported or externally edited save never ranks. This tracks the port's own client and is not anti-cheat
- **Delivery**: results are queued on your PC and delivered in the background, so a service outage never affects play

## Trophies and Community

- **Trophy unlocks**: the game unlocks trophies through its Toolkit2 calls, which used to fail with a signed-out error in earlier releases. They now run on the local trophy service, which keeps `NPWR58134_00` (36 trophies) on this PC
- **Trophy Notifications**: an animated in-game notice with the icon, name, grade and chime. The Trophies page sets on or off, position, duration, size, and the sound and its volume separately. The appearance of hidden trophies was refined
- **Trophy rankings**: the Trophies boards of the Leaderboards rank the collections players choose to share. A trophy earned while a cheat was On is not an unmarked unlock
- **Friends and invitations**: friend codes, requests and invitations live on the Online page. The optional **Lobby** listing is Off by default and only shows players who turned it On
- **Community page**: aggregate statistics of the ranked players, Pit runs, outcomes and trophies

## Launcher and Quality of Life

- **RecompLauncher**: `--sos-prepare --game=PATH [--update=PATH]` installs the game without opening a window, and `--sos-skip-launcher` starts it. Managed installs use the external folder RecompLauncher selects. Standalone installs keep their own launcher, updater and data folders
- **Lighter launcher startup**: graphics cards are detected in a separate process in the background, and the updater's workspace cleanup no longer runs on the window thread
- **Loading overlay**: an animated message while the game starts, with Skip Intro on or off, in the port's language and never over the intro video
- **Online settings are saved at once**: Online play, Leaderboard Participation and their notice are written when changed, without Save or Play
- **Configurable online shortcuts**: the keyboard key and the controller combination of the online menu can be changed under Controls, and **Reset Keys** restores them
- **Diagnostics**: frame-stall reports now name what the GPU queue is waiting for (see Bug Reports Addressed)

## Graphics and Compatibility

- **Legacy Intel Gen9 and Gen9.5 on Windows**: this release keeps the inactive depth or stencil aspect of a combined image in classic render passes, decodes `B10G11R11` vertex attributes in the shader where the driver cannot fetch them, returns the provoking vertex for flat attributes on every interpolation route and keeps the pipeline cache of an emulated profile apart. **None of this is confirmed on real Intel hardware yet**
- **`SOS_EMULATE_GPU=intel-gen9`**: any Vulkan 1.3 GPU can run the legacy Intel capability path for testing. It reproduces the capabilities, not the Intel driver
- **Shader cache**: the shader binary version changed, so the shader cache of earlier versions is not reused and early sessions may stutter while it is rebuilt
- NVIDIA, AMD, Intel Arc, Iris Xe and Mesa ANV keep dynamic rendering

## Gameplay Fixes

### Fixed

- **Infinite Magic** now protects the player's magic on every verified mana path, including the standalone and inlined mana updates, the event module and the per-second tick. Restoration and the game's own cast checks still run (candidate fix, awaiting confirmation from the reporter)
- **Skip Dialogue and Cutscene Fast Forward**: Cutscene Fast Forward no longer keeps ownership of a timeline the game replaced; its speed returns when the root or the mixer's graph changes. This fix is covered by automated tests; it does not belong to a Bug Report ID

### Candidate fixes

- **Temple of Nike crash**: a runtime protection for the 128 bytes below the stack pointer now also covers functions that jump through a bounded table, which the Windows exception frame could overwrite. The regression was reproduced and fixed on both builds in the automated tests. **Awaiting confirmation in the original scenario.** Five native functions without a provable table stay unprotected

### Diagnostics improved

- **Map photo and Eikon capture freezes**: the frame-stall report now names the GPU queue wait, and regression tests cover the screenshot save sequence. **The root cause is not proven** and no fix is claimed

## Bug Reports Addressed

Thank you to everyone who sent a Bug Report. The status column separates what was **proven by automated tests** from what still needs a player to confirm it:

- **Fixed and regression-tested**: the cause was reproduced or proven and the automated tests cover the fix
- **Candidate fix, awaiting player confirmation**: a fix is in place, but the original scenario has not been replayed
- **Diagnostics improved, awaiting a new report**: no fix is claimed; the next report will carry more evidence
- **Under investigation**: nothing is claimed

| Report ID | Reported problem | Changes in v@VERSION@ | Status |
| --- | --- | --- | --- |
| **SOS-76NZYH** | Game freezes when using Eikon Reflection | The frame-stall report now names what the GPU queue is waiting for, and regression tests cover the screenshot save sequence. The root cause is not proven and no fix is claimed | **Diagnostics improved, awaiting a new report** |
| **SOS-QWGKYT** | Crash when using the portal at the Temple of Nike | The runtime's protection of the 128 bytes below the stack pointer now also covers functions that jump through a bounded table, which the Windows exception frame could overwrite. The regression was reproduced and corrected in the automated tests of the 1.00 and 1.01 builds. Five native functions without a provable table stay unprotected | **Candidate fix, awaiting player confirmation** in the original scenario |
| **SOS-8RNBA6** | Freeze when viewing a map screenshot after leaving the Temple of Artemis | Frame-stall diagnostics and map screenshot regression tests were added. The root cause is not proven and no fix is claimed | **Diagnostics improved, awaiting a new report** |
| **SOS-ZT9CTQ** | Trophies not unlocking or saving | The game's Toolkit2 trophy calls used to fail with a signed-out error. They now reach the local trophy service, which stores the unlocks in a file on this PC (`NPWR58134_00`, 36 trophies), with an animated notification. Covered by the automated trophy, Toolkit2 and notification tests. No play session confirms it yet | **Candidate fix, awaiting player confirmation** |
| **SOS-BTE7YT** | Infinite Magic cheat not working | Infinite Magic now protects the balance on three mana paths instead of one: the standalone update (`OffsetMana`), the event module (`AffectMana`) and the per-second tick. All three are verified against the real executables of **both** builds, and the cheat tests carry mutations for the new paths. Restoration and the game's own cast checks still run | **Candidate fix, awaiting player confirmation** |
| **SOS-5DW7D6** | Visual glitch | The material reviewed for this report comes from v0.1.2 on an Intel HD Graphics (Gen9) system and shows parts of the map and settings screens drawn empty. The material does not carry the report's ID, and the cause is not established, so no fix is attributed to it. The Gen9 changes of this release address similar symptoms in Issues #2 and #9 | **Under investigation** |
| **SOS-EW84CR** | Windows, Intel Gen9: crash inside `igvk64.dll` while starting a render pass | The Classic Render Pass path of v0.1.2 stays, and this release adds the Gen9 depth/stencil, vertex format and interpolation changes. Related: [Issue #2](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/2) | **Candidate fix, awaiting player confirmation** on physical Intel hardware |
| **SOS-FMMSGD** | Windows, Intel HD Graphics 530: the same `igvk64.dll` crash | Same changes as above. Public issue: [Issue #9](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9) | **Candidate fix, awaiting player confirmation** on physical Intel hardware |
| **SOS-PN7DW2** | Private report, still under review | None. No public URL, and no fix or confirmation is claimed | **Under investigation** |

Reports addressed in earlier releases are not repeated here and are unchanged

Bug Report IDs are diagnostic references generated by the launcher's Bug Report system and do not have public URLs unless the same problem also has a GitHub Issue. Logs and personal data of the reports are never published

## GitHub Issues Addressed

| Issue | Status in v@VERSION@ |
| --- | --- |
| [#1](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/1) Make it work for cpu without avx2 | **Open**, addressed in v0.1.1. No confirmation from the reporter's hardware yet |
| [#2](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/2) startup crash on intel UHD 630 | **Open**. v0.1.2 starts on the reporter's system, but text, scenery and the map were reported missing. This release changes Intel Gen9 depth/stencil, vertex formats, interpolation and cache isolation. Validated with automated tests, including offscreen pixel tests on the emulated Intel Gen9 profile; **no confirmation on physical Intel hardware yet** |
| [#3](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/3) Add DLSS/DLAA | **Open**, not implemented |
| [#4](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/4) First stage ultrawide rendering issues | **Open**, **not fixed** |
| [#5](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/5) Linux AppImage segfaults on Steam Deck in Il2Cpp GC stack scan | **Closed** in v0.1.1. The issue author confirmed the fix. No change in this release |
| [#6](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/6) Linux - intel 255H with 140T ARC | **Closed** in v0.1.1. The issue author confirmed the fix. No change in this release |
| [#7](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/7) Add Cheats/Enhancements | **Closed** as completed. **Partially addressed**: a Red Orb multiplier and infinite usable items are **not implemented** |
| [#8](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/8) Unsupported God of War: Sons of Sparta build | **Closed**. Consolidated USA 1.01 packages are supported since v0.1.2, and the issue author confirmed that it works. No change in this release |
| [#9](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9) Report ID: SOS-FMMSGD | **Open**. v0.1.2 starts on the reporter's HD Graphics 530, with missing text and corrupted graphics reported. Same Intel changes as Issue #2 (Gen9 Classic Render Pass, interpolation and formats), validated with automated tests and the emulated profile; **no confirmation on physical Intel hardware yet** |
| [#10](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/10) Problemas com Controles | **Open**, **not addressed**. On Steam Deck, external controllers are not accepted and some buttons trigger menu actions. **Awaiting additional information** about the external controllers and Steam Input: a Bug Report sent right after the problem, the controller model, its connection (Bluetooth or USB) and whether Steam Input is on |

## Supported Game Builds

- `CUSA57767` USA **1.00** (base game) and `CUSA57767` USA **1.01** (the 1.01 update installed over 1.00, or a consolidated USA 1.01 package) are supported, with the same features
- The **port version** (`@VERSION@`) identifies the launcher, runtime and renderer; the **game build** (1.00 or 1.01) identifies the original game content installed from your own `.pkg` files. They are independent
- Every patch and hook is verified against the real executable of its build before anything is written. An unknown build or a changed byte refuses the feature instead of patching it
- Online co-op needs the same port version and a supported game build on both PCs
- Processors need AVX and POPCNT; AVX2 is not required

## Validation

Validation: PENDING

These results are recorded after the final packaging run. Do not publish these notes while this line says PENDING:

- Complete headless release gate (`tools\test.ps1`): PENDING
- Windows Release build, ZIP and package verification: PENDING
- Linux x86-64 Release build, headless tests and AppImage on the Ubuntu 20.04 / GLIBC 2.31 baseline, with the highest required GLIBC, GLIBCXX and CXXABI symbols: PENDING
- Android arm64-v8a Release build (`-Fex -Gpu`), APK validation, 16 KiB alignment and the pinned release certificate: PENDING
- Compiler warnings and build errors: PENDING
- Audit of every artifact for game data, saves, logs, local paths and debug tools: PENDING
- `CUSA57767` USA 1.00 and 1.01 parity against the real boot images: PENDING

Gameplay, controller, audio and UI behaviour are tested manually. Linux and Steam Deck remain experimental, and the cheats and Online play have not been gameplay-validated there. The Android package has run on one phone only, in short sessions

## Known Limitations

- **Online co-op** has been played only with two instances on one Windows PC and the 1.01 build. Two separate computers or networks, the 1.00 build, Linux and Steam Deck are not validated. It needs a direct UDP path between the players, and the host needs an encoder or enough CPU for x264
- **Leaderboards** track the port's own client and are not anti-cheat: a modified client or an editor that reproduces a recorded state is not detected
- **Intel HD Graphics 530 and UHD 630**: the Classic Render Pass path and the changes of this release are not confirmed on real hardware ([Issue #2](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/2), [Issue #9](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9))
- **Freezes in the map photo and Eikon capture screens** (SOS-8RNBA6, SOS-76NZYH) have no proven cause and no fix
- **Temple of Nike crash** (SOS-QWGKYT): the fix is awaiting confirmation, and five native functions remain without red-zone protection
- **Steam Deck controllers** ([Issue #10](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/10)): not investigated yet, waiting for the reporter's information
- **Skip Dialogue and Y/Triangle**: the game may use Y/Triangle for its own action while a line is showing. That native action is not blocked, so the shortcut can skip the line and perform the game's action
- **Super Armor, Damage Multiplier and Pass Through Gates**: special encounters, every boss and both local co-op players still need a manual session. 10x is not claimed safe for every protected or scripted encounter
- **Ultrawide**: the first-stage rendering issues in [Issue #4](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/4) are **not fixed**. True Ultrawide keeps its known limitations
- **DLSS/DLAA**: the request in [Issue #3](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/3) is not implemented
- **Processors without AVX2**: supported through the compatibility layer, but the game has not yet been played on such a processor ([Issue #1](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/1))
- **Shapes other than 16:9**: labelled experimental in the launcher; some 2D scenes may show the edges of the original backgrounds
- **4K and above**: use the game's PlayStation 4 Pro mode and need a powerful graphics card
- **Android**: not run on any device. Needs a 64-bit ARM phone with Android 11 or newer, a kernel with 4 KiB pages (the APK is 16 KiB-aligned, but the FEXCore translator is not) and a Vulkan 1.1 or newer driver. The Vulkan 1.1/1.2 fallbacks, hosting from a phone and crossplay with Android are untested
- **Vulkan 1.1 and 1.2 on PC**: the compatibility profiles also apply to Windows and Linux drivers without Vulkan 1.3, untested on real hardware. Vulkan 1.3 drivers keep the previous renderer path and shader cache
- Linux and Steam Deck remain experimental. The headless tests cover both builds, but runtime coverage is still more limited than on Windows

## Downloads

### Windows 10 / 11 x64

[Download @WINDOWS_ASSET@](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@WINDOWS_ASSET@)

[Windows SHA-256 file](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@WINDOWS_ASSET@.sha256)

Extract the ZIP into a writable folder and run **sons_of_sparta.exe**

### Linux x86-64 / Steam Deck (experimental)

[Download @LINUX_ASSET@](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@LINUX_ASSET@)

[AppImage SHA-256 file](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@LINUX_ASSET@.sha256)

Make the AppImage executable and run it. It falls back to extract-and-run automatically where FUSE is not available

### Android ARM64 (experimental, untested)

[Download SonsOfSpartaPC-v@VERSION@-android-arm64.apk](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/SonsOfSpartaPC-v@VERSION@-android-arm64.apk)

[APK SHA-256 file](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/SonsOfSpartaPC-v@VERSION@-android-arm64.apk.sha256)

Install the APK (allow installation from this source when Android asks), open **Sons of Sparta PC** and install the game from your own PS4 package on the **Play** page

Full installation and configuration information is in the [README](https://github.com/saulob/god-of-war-sons-of-sparta-pc#readme)

## SHA-256

| File | SHA-256 |
| --- | --- |
| `@WINDOWS_ASSET@` | `@WINDOWS_SHA256@` |
| `@LINUX_ASSET@` | `@LINUX_SHA256@` |
| `sons_of_sparta.exe` | `@WINDOWS_EXE_SHA256@` |
| `trg-updater.exe` | `@UPDATER_EXE_SHA256@` |

The `.sha256` files attached to the release contain the ZIP and AppImage hashes in the form `<sha256> <file name>`

## VirusTotal

@VIRUSTOTAL_STATUS@

| File | SHA-256 | VirusTotal |
| --- | --- | --- |
| `@WINDOWS_ASSET@` | `@WINDOWS_SHA256@` | @WINDOWS_VIRUSTOTAL@ |
| `@LINUX_ASSET@` | `@LINUX_SHA256@` | @LINUX_VIRUSTOTAL@ |
| `sons_of_sparta.exe` | `@WINDOWS_EXE_SHA256@` | @WINDOWS_EXE_VIRUSTOTAL@ |
| `trg-updater.exe` | `@UPDATER_EXE_SHA256@` | @UPDATER_EXE_VIRUSTOTAL@ |

## Credits

The video core is derived from [shadPS4](https://github.com/shadps4-emu/shadPS4), and the loader, runtime and launcher grew from the earlier PS4 ports listed in the [README credits](https://github.com/saulob/god-of-war-sons-of-sparta-pc#credits). Thank you to everyone who sent Bug Reports and logs, opened issues, suggested improvements and tested earlier releases: this release is built on them
