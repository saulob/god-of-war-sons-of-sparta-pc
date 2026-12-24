# God of War: Sons of Sparta PC v0.3.0 - Official Android Release, Crossplay and Multiplayer Fixes

This release of the unofficial PC port is the **first official Android (ARM64) release**, launching together with Windows and Linux, with fixes and compatibility work on top of v0.2.0. The port runs the PlayStation 4 version of *God of War: Sons of Sparta*. It is a fan project, not affiliated with or endorsed by Sony Interactive Entertainment, Santa Monica Studio or any other rights holder

**No game files are included.** You need your own legally obtained *God of War: Sons of Sparta* PS4 package of a supported build: `CUSA57767` USA **1.00**, or `CUSA57767` USA **1.01**

**Highlights**

- **First official Android (ARM64) release**
- **Crossplay** between Windows, Linux and Android
- **Online co-op between game versions 1.00 and 1.01**
- **Gamepad and touch controls** on Android
- **Performance and compatibility improvements**, including multiplayer connection, streaming and stability
- **Fixes for reported issues and Bug Reports**, including invitations accepted in the launcher; some await player confirmation (see the table below)
- **151/151** automated test groups and **112/112** interoperability cases passed

## Android debut

Android support has been tested on a Motorola Edge 30 running Android 14, including online co-op with Windows. Compatibility and performance may vary across devices.

Device coverage is still limited: that phone (Adreno 642L) is the only one the game has been run on, with game build 1.00, in sessions of several minutes. Reports from other devices are welcome

- **What it is**: an ARM64 APK that runs the game's x86-64 code through the FEXCore translator, with the port's Vulkan renderer, launcher, settings, cheats, saves format and online client
- **Requirements**: a 64-bit ARM device with Android 11 or newer, a kernel with 4 KiB memory pages, and a Vulkan 1.1 or newer driver. Devices with 16 KiB pages can install the app but cannot start the game
- **Your game data**: install it on the device from your own PKG or extracted game folder, on the launcher's **Play** page
- **Game Storage**: install or move the game files to internal storage, a microSD card or a USB drive. Not yet tried on a real card or drive
- **Controls**: physical controllers and an on-screen touch controller
- **GPU drivers**: the phone's system driver or one of seven bundled Turnip and PanVK drivers
- **Saves stay inside the app** and cannot be exported. **Uninstalling the app deletes them**

## Graphics and compatibility

- **Intel HD and UHD graphics on Windows** (Gen9 and Gen9.5, such as HD Graphics 530 and UHD 620/630): changes aimed at missing text, menus and scenery, reported in [#2](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/2), [#9](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9), [SOS-T4JUYZ](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9#issuecomment-7659282088) and SOS-CAKPCQ. **Not confirmed on real Intel hardware yet**
- **Vulkan 1.1 and 1.2 drivers** now start through a compatibility mode. It has not been tried on real PC hardware; Vulkan 1.3 remains recommended
- **Automatic aspect ratio (Match Display)**: picks the listed screen shape closest to your monitor or phone screen
- **Shader cache**: the cache from earlier versions is not reused, so your first sessions may stutter while it is rebuilt

## Performance and stability

- **Changing VSync during play** now keeps the frame pacing in step with your display (related to the tearing report SOS-LFGPUV)
- **Windows updates** check free disk space first, and an update interrupted by a crash or power loss is undone the next time the launcher starts
- **Steam Deck Gaming Mode**: the game window no longer waits for a focus signal that may never arrive

## Gameplay fixes

- **Skip Dialogue and Cutscene Fast Forward** (SOS-SYM9S8): parts of a cutscene where characters are moved by physics or scripted walks now play at normal speed, so the next scene is not broken. This was reported as Kratos being left on the ground before the Skolopendra fight. **Awaiting player confirmation**

## Launcher and quality of life

- **Language selector**: **Settings > Language** offers English, Português (Brasil) and System language, with a much wider Portuguese translation of the launcher and the port's in-game menus. The game's own text is not changed
- New installations start in **English**; a language you saved earlier is kept. **System language** follows your system only when you choose it
- **Loading indicator** (SOS-L2MHVS): now also shown with Skip Intro off. It stays hidden while the intro video plays and keeps moving while the game loads
- **Online co-op**: Android players can join and host Pit sessions, also with players on Windows and Linux. The connections pass automated tests between the three platforms. Co-op was played by hand between Windows and Android with game version 1.00 on both
- **Game versions 1.00 and 1.01 can now play together** in online co-op, on any mix of Windows, Linux and Android. The guest keeps the installed game and saves as they are, and a run counts for the host's version. It was played in the real game between an Android phone on 1.00 and a Windows PC on 1.01; the other mixed combinations have passed **automated tests only**
- **Fixed: accepting an invitation in the launcher** never joined the session. **Accept and play** on the **Online** page now joins the friend's session: the invitation is kept for up to three minutes while your game starts, and you do not accept it again in the game. This has passed **automated tests only**
- **Online fixes on every platform**: the latency shown for the other player is now correct between two computers, a direct connection no longer fails when the other player answers first or when two network paths work at once (a home network and a VPN, for example), and the picture comes back faster after a reconnection
- Both players need **the same port version**, so both must update to v0.3.0

## Bug fixes and diagnostics

**Bug Reports** now include startup timing and the latest display information even when the log is long, and Android sessions can be reported from the phone.

"Candidate fix" means a change was made for the problem but the player has not confirmed it yet. "Diagnostics improved" is **not** a fix.

| Report or issue | Problem | Changes in v0.3.0 | Status |
| --- | --- | --- | --- |
| SOS-SYM9S8 | Skipping dialogue before the Skolopendra left Kratos on the ground | Physics and scripted-walk parts of cutscenes keep their normal speed | Candidate fix, awaiting player confirmation |
| SOS-CAKPCQ | Intel Gen9: only accented letters visible | Changed how graphics data is kept on older Intel drivers | Candidate fix, awaiting player confirmation |
| [SOS-T4JUYZ](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9#issuecomment-7659282088), [#9](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9) | Intel Gen9: text and scenery disappear | Changed how graphics data is read and kept on older Intel drivers | Candidate fix, awaiting player confirmation |
| [#2](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/2) | Intel UHD 630: missing text and scenery | Same changes as [#9](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9) | Candidate fix, awaiting player confirmation |
| SOS-LFGPUV | Screen tearing at 720p | A VSync pacing defect was fixed; it may not be what the player saw | Awaiting player confirmation |
| SOS-L2MHVS | Black screen at startup | Loading indicator and startup timing in reports. The cause of the slow load is not known | Diagnostics improved |
| [#13](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/13) | Black or wrong map; R1/R2 and L1/L2 swapped on a generic USB controller | None | Under investigation, awaiting a log |
| [#10](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/10) | Steam Deck: external controllers | None specific | Awaiting information |
| [#4](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/4) | First stage ultrawide rendering | None | Not fixed |

## Supported platforms

| Platform | State |
| --- | --- |
| Windows 10 / 11 x64 | Main platform |
| Linux x86-64 and Steam Deck (AppImage, glibc 2.31 or newer) | Compatibility may vary |
| Android 11 or newer, ARM64 | Official release |

Both `CUSA57767` USA **1.00** and **1.01** are supported. Windows and Linux need a processor with AVX and POPCNT; AVX2 is not required

## Known limitations

- **Android**: one tested phone. Mali GPUs are unproven (an earlier build did not reach the first frame on one). The Pit runs below 30 FPS on the tested phone. SD card and USB storage, hosting from a phone, and leaving and returning to the game are not fully validated. No save export
- **Online co-op** has been played only with two instances on one Windows PC and the 1.01 build, and between a Windows PC and an Android phone, both on 1.00 and with 1.00 on the phone and 1.01 on the PC; two separate PCs, Linux and Steam Deck are not validated by playing
- **Intel Gen9 fixes** need confirmation on real hardware
- **Freezes in the map photo and Eikon capture screens** (SOS-8RNBA6, SOS-76NZYH) have no proven cause and no fix
- **Controller buttons cannot be remapped one by one** in the launcher
- **Shapes other than 16:9** have known compatibility limitations: some 2D scenes show the edges of the original backgrounds
- **DLSS/DLAA** ([#3](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/3)) is not implemented

## Validation

Full validation run `run_882`, on commit `c70e9633`:

- **151/151** test groups passed
- **112/112** interoperability cases passed between Windows, Linux and Android

Release packages, built from commit `bda9e526`:

- After the full run, only names and descriptions in interface text and documentation changed. The affected test groups were run again and passed; the full run was not repeated
- **Windows x64** package validated
- **Linux x86_64** AppImage validated
- **Android ARM64** release APK signed and validated
- The online service is updated and running

**Confirmed in the real game:** co-op between an Android phone on game version 1.00 and a Windows PC on 1.01

The interoperability cases are automated network tests of the online code with a test picture, not the game. Automated checks do not replace playing: gameplay, controller, audio and interface behaviour are tested by hand

## Installation and downloads

- **Windows from v0.2.0**: update with the built-in updater or extract the ZIP over the installation
- **Windows from v0.1.x**: the old updater cannot install this release; extract the ZIP over the installation
- **Linux**: download the new AppImage, make it executable and run it from the same folder
- **Android**: install the APK and allow installation from this source. For later versions, install the new APK **over** the installed one; **do not uninstall**, or your saves are deleted
- Game files, saves and settings are kept when updating, and older `sons_of_sparta.ini` files keep working
- **Portuguese players**: if the launcher now opens in English, choose **Português (Brasil)** in **Settings > Language**
