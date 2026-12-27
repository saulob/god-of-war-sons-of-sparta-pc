# God of War: Sons of Sparta PC v0.3.1 - Stability and Crash Fixes

This release of the unofficial PC port contains **fixes only**, on top of v0.3.0, for Windows, Linux and Android. The port runs the PlayStation 4 version of *God of War: Sons of Sparta*. It is a fan project, not affiliated with or endorsed by Sony Interactive Entertainment, Santa Monica Studio or any other rights holder

**No game files are included.** You need your own legally obtained *God of War: Sons of Sparta* PS4 package of a supported build: `CUSA57767` USA **1.00**, or `CUSA57767` USA **1.01**

**Highlights**

- **Crash at high resolutions**: the game no longer runs out of its graphics memory when it renders above 1080p
- **Freezes on Android**: changes for the game stopping during the tutorial and in normal play
- **Bug Reports from Android** are now accepted by the online service
- **Clearer reports** of freezes, crashes and sessions closed by the player

## Stability and crash fixes

- **Graphics memory at high resolutions** (SOS-B8SL6N): the game kept its 1080p memory budget at 1440p, 1800p and 4K, so a long session could run out of it and crash. The budget now grows with the resolution and the screen shape, on both game versions and every platform. The crash was reproduced and corrected in tests that run the game's own memory code; it is **awaiting player confirmation**
- **Waits inside the game**: a wait with a time limit could end too early while the game was cleaning up its memory. It now lasts as long as the game asked for

## Android

- **Freezes during the tutorial and in play**: when the game cleaned up its memory, one of its threads could miss the request to stop, and the game waited for it forever. Threads now answer while they run translated code and while they wait. This has passed **automated tests only** and is **awaiting confirmation on the devices where it was reported**
- **Bug Reports** sent from the launcher were refused by the online service because of the name of the Android log. They are accepted now, also from v0.3.0
- **Installing**: install the new APK **over** v0.3.0. **Do not uninstall**, or your saves are deleted

## Bug fixes and diagnostics

A freeze report now lists more of the game's threads and says what each one was waiting for. A game that froze and was then closed with **Exit Game** is reported as a freeze, and a refused graphics memory request is named in the log.

"Candidate fix" means a change was made for the problem but the player has not confirmed it yet.

| Report or issue | Problem | Changes in v0.3.1 | Status |
| --- | --- | --- | --- |
| SOS-B8SL6N | Crash while playing at 4K | Graphics memory grows with the resolution | Candidate fix, awaiting player confirmation |
| Android freeze report | The game stops during the tutorial | Every thread answers the game's memory cleanup | Candidate fix, awaiting player confirmation |
| Android Bug Reports | The report could not be sent | The online service accepts the Android log | Fixed in the online service |

These reports have no new change in this version and stay open: SOS-SYM9S8, SOS-CAKPCQ, SOS-LFGPUV, SOS-L2MHVS, [SOS-T4JUYZ](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9#issuecomment-7659282088), [#2](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/2), [#4](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/4), [#9](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/9), [#10](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/10) and [#13](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/13)

## Supported platforms

| Platform | State |
| --- | --- |
| Windows 10 / 11 x64 | Main platform |
| Linux x86-64 and Steam Deck (AppImage, glibc 2.31 or newer) | Compatibility may vary |
| Android 11 or newer, ARM64 (4 KiB memory pages) | Compatibility may vary |

Both `CUSA57767` USA **1.00** and **1.01** are supported. Windows and Linux need a processor with AVX and POPCNT; AVX2 is not required

**Online co-op**: the online protocol did not change, so v0.3.0 and v0.3.1 can play together, on game versions 1.00 and 1.01 and on Windows, Linux and Android. Updating both players is recommended

## Known limitations

- **High resolutions** need more graphics memory than before. A graphics card with little memory may need a lower resolution
- **Android**: the game has been run by us on one phone, a Motorola Edge 30 running Android 14. Mali GPUs are unproven. The Pit runs below 30 FPS on that phone. No save export
- **Online co-op** has been played only with two instances on one Windows PC and the 1.01 build, and between a Windows PC and an Android phone; two separate PCs, Linux and Steam Deck are not validated by playing
- **Intel Gen9 fixes** of v0.3.0 still need confirmation on real hardware
- **Freezes in the map photo and Eikon capture screens** (SOS-8RNBA6, SOS-76NZYH) have no proven cause and no fix
- **Shapes other than 16:9** have known compatibility limitations: some 2D scenes show the edges of the original backgrounds
- **DLSS/DLAA** ([#3](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues/3)) is not implemented

## Validation

Validation: PARTIAL

- Windows: targeted automated tests passed; the full Windows test gate was skipped during final packaging
- Windows x64 ZIP: generated and verified
- Linux x86_64: 58 tests passed, 0 failed, 7 skipped
- Linux AppImage: generated and verified
- Android ARM64: signed APK generated; automated FEX interrupt tests passed on Android hardware
- Online service update: deployed
- Player confirmation of the reported gameplay fixes is still pending

## Installation and downloads

- **Windows from v0.2.0 or v0.3.0**: update with the built-in updater or extract the ZIP over the installation
- **Windows from v0.1.x**: the old updater cannot install this release; extract the ZIP over the installation
- **Linux**: download the new AppImage, make it executable and run it from the same folder
- **Android**: install the new APK **over** the installed one; **do not uninstall**, or your saves are deleted
- Game files, saves and settings are kept when updating
