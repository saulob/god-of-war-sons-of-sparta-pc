# Android (ARM64)

Status: **official release since v0.3.0.** Android support has been tested on a Motorola Edge 30 running Android 14, including online co-op with Windows. Compatibility and performance may vary across devices.
Device coverage is still limited to that phone. The Android package runs the game's own x86-64 code
on ARM64 through FEXCore (an embedded CPU translator), with the same PS4 runtime replacement, Vulkan video core,
launcher, settings, saves and online client as the Windows and Linux builds. It is not a PS4 emulator.

The Android infrastructure (Gradle project, JNI bridge, game screen, touch controller, Vulkan driver selector, game
installation on the device, log collection and package validation) is taken from the author's Dragon's Crown Pro PC
Android port and adapted to this game. Sons of Sparta keeps one source tree: Android is a third platform of the same
project, not a fork.

## What is true of the current source

| Area | State |
|---|---|
| Package | `arm64-v8a` APK, Android 11 (API 30) or newer, 16 KiB-aligned. Public id `io.github.sonsofspartapc`, development id `io.github.sonsofspartapc.dev`. Coexists with Dragon's Crown Pro PC (different ids, library and data). |
| Version | 0.3.0, read from the top-level `CMakeLists.txt` (`project(... VERSION ...)`); versionCode 300. |
| CPU | FEXCore translates the guest; it needs a kernel with 4 KiB pages. 16 KiB-page kernels stop at startup with a message ([MEMORY_PAGES.md](MEMORY_PAGES.md)). |
| GPU | The desktop Vulkan video core, linked into `libsos_android.so`, with Dragon's Vulkan 1.1/1.2 compatibility layer: Vulkan 1.3, 1.2 or 1.1, with fallbacks for robustness2, dynamic rendering, synchronization2 and the other missing capabilities ([VULKAN.md](VULKAN.md)). |
| Drivers | System driver plus the seven bundled drivers (Turnip (Mesa), Turnip Legacy (Mesa), Turnip faux123, Stable Turnip v2, PanVK faux123, PanVK JimVulkan, PanVK Kbase), the same pins, hashes and licenses as Dragon's Crown Pro PC 2.1.0, and a GPU Memory Mode for the bundled Turnips ([VULKAN.md](VULKAN.md#stable-turnip-v2-and-gpu-memory-mode)). |
| Game data | Installed on the device from the player's own `CUSA57767` 1.00 or 1.01 game; nothing is in the APK. |
| Launcher | Dragon's mobile layout: a bottom bar with sheets in portrait, the sidebar in landscape, rotation without losing the page, the system font size, touch-sized rows and dialogs, controller navigation ([INPUT.md](INPUT.md)) |
| Controls | Physical controllers, on-screen touch controller (same show/hide icon, scale, opacity and layout editing as Dragon), configurable Skip Dialogue button, offline cheats, keyboard only for text. |
| Online | Pit online co-op with the existing lobby and protocol. Android can **join and host**: MediaCodec H.264 first, x264 second ([ENCODERS.md](ENCODERS.md)). Crossplay with Windows and Linux passes the headless network tests, also between game versions 1.00 and 1.01; it has been played with Windows, on 1.00 and with 1.00 against 1.01 ([ONLINE.md](ONLINE.md)). |
| Diagnostics | **Share device diagnostics** in Recovery tools: a masked text report through the share sheet, no endpoint. **Capture next start** in the GPU Driver section samples the picture of one start ([DIAGNOSTICS.md](DIAGNOSTICS.md)). |
| Signing | Dragon's flow; the release certificate is pinned, the key stays outside the repository ([SIGNING.md](SIGNING.md)). |
| Tested | Host-side automated checks. Release builds ran the game and its videos in sessions of several minutes on one motorola edge 30 (Adreno 642L, Android 14, Turnip, game build 1.00). On a realme RMX3630 (Mediatek MT6789, Mali-G57, Android 14) an earlier package stopped before the first frame; the fix has not been tried there. |

## Documents

| Document | What it answers |
|---|---|
| [ARCHITECTURE.md](ARCHITECTURE.md) | Processes, threads, the native library's parts, what is shared with the desktop and what is Android-only |
| [GUEST_ABI.md](GUEST_ABI.md) | ARM64 host and x86-64 guest: CPUID, guest calls, calling convention, tests and limits |
| [BUILD.md](BUILD.md) | Toolchain, build commands, APK names, FFmpeg/FEX/OpenSSL steps, release signing, install and logs |
| [VULKAN.md](VULKAN.md) | Vulkan 1.1/1.2/1.3 profiles and fallbacks, differences from Dragon's video core, the driver selector, bundled drivers, Adreno and Mali, recovery |
| [ENCODERS.md](ENCODERS.md) | Hosting: MediaCodec and x264, licenses, FFmpeg behaviour, what is not measured |
| [MEMORY_PAGES.md](MEMORY_PAGES.md) | 16 KiB alignment of the APK and why FEXCore still needs 4 KiB pages |
| [DIAGNOSTICS.md](DIAGNOSTICS.md) | Share device diagnostics, what it masks, the other diagnostic tools |
| [SIGNING.md](SIGNING.md) | Release key creation, configuration, signed build and verification commands |
| [LIMITATIONS.md](LIMITATIONS.md) | What is not possible, not done or not proven |
| [INPUT.md](INPUT.md) | Touch controller, physical controllers, menus, shortcuts, Skip Dialogue on Android |
| [STORAGE.md](STORAGE.md) | Game installation, Game Storage (SD card and USB), layout on the device, saves, settings, logs |
| [ONLINE.md](ONLINE.md) | Hosting and joining, crossplay pairings, mobile considerations |
| [TESTING.md](TESTING.md) | Automated host-side groups and the manual device checklist |
| [REFERENCES.md](REFERENCES.md) | What was reused from Dragon's Crown Pro PC, FEX and shadPS4, and under which license |
| [PORTING_GUIDE.md](PORTING_GUIDE.md) | Reuse guide: how to bring this Android infrastructure to another port of the same lineage |

## Evidence vocabulary

These words are used with a fixed meaning in this folder:

- **implemented**: the code exists in the repository.
- **statically validated**: checked by reading the code or by a host-side script, without compiling it.
- **automatically tested**: covered by a group of `tools\test.ps1` that ran and passed.
- **compiled**: built for Android by `tools\build-android.ps1`.
- **device-tested**: run on a real Android device.

At the time of writing the Android port is implemented, statically validated and partly automatically tested
(package rules, log collection, native contracts, release notes; the Java and C++ groups were written but not run in
this change because they compile). It is neither compiled nor device-tested. The intended
first device is a realme 10 (8 GB, Mali-G57 MC2); no result on it is claimed here.
