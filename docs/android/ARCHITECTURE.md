# Android architecture

## Processes and threads

| Process | Started by | Runs |
|---|---|---|
| main | Android | `DevLauncherActivity` (entry point, recovery tools, diagnostics) |
| `:launcher` | the entry activity | `LauncherActivity`: the desktop launcher in a GL surface; outlives the game |
| `:native` | the launcher | `GameActivity` (the game's Vulkan surface and the touch controller), `NativeWorkerService` (installation, validation), `VulkanSmokeActivity` (driver probe). Native crashes end only this process |

`GameActivity` calls `NativeBridge.nativeGameBoot`, which starts the thread `sos-game-boot` (8 MiB stack). That thread
runs `run_loader` in `android\native\game_boot.c`, which calls the desktop loader as `sos_loader_main` with the same
arguments the desktop launcher passes (`--app0`, `--user`, build selection).

The game ends through `runtime_exit`, which on Android is `runtime_android_exit`: it records the stop reason and code,
returns the boot thread to `run_loader` with `siglongjmp` and parks the other guest threads. `GameActivity` then waits
until no save is being written (bounded) and ends the `:native` process; the launcher in `:launcher` records the
session outcome and the next game start gets a fresh process.

## Native library layout

```
libsos_android.so
├─ android/native/             Android-only: JNI bridge, game surface, AAudio sink, touch screen,
│                              pad adapter, Vulkan loader/probe/driver policy, game import, launcher host
├─ src/loader.c + src/runtime* the desktop loader and runtime (same files as Windows and Linux)
├─ src/guest_cpu*              guest CPU interface: FEXCore (arm64), native (x86_64), none
├─ gpu/ (sos_gpu_android)      the desktop video core, with Android window/SDL/PNG shims
├─ launcher/ + src/online/     the desktop launcher pages, online client, trophies, updater
└─ third_party                 FreeType, LibAtrac9, OpenSSL (static), FFmpeg + x264 (static; decoders, MediaCodec and x264 encoders)
```

## Guest CPU

On x86-64 desktops guest code runs natively. On arm64 every host-to-guest call goes through `guest_call*` in
`src\guest_cpu.h`, and every guest-to-host call through a veneer that FEXCore traps. `src\sos_guest_call.h` gives the
port's hooks one way to call guest functions on every platform:

- x86-64 (desktop and the x86_64 dev ABI): direct calls, header-only;
- arm64: `guest_call` / `guest_call_full` through FEXCore.

CPUID, argument classes and result registers are described in [GUEST_ABI.md](GUEST_ABI.md).

Code the port patches into the guest image (the hooks of Skip Dialogue, cheats, the Pit, controller prompts, glyphs)
must call `sos_guest_code_changed` so FEXCore drops translated blocks of the patched range, from the shared block map
and from the block caches of every FEX thread: a cheat turned on from the menu thread must reach the game thread, which
would otherwise keep running its old translation. Guest faults reach FEXCore
first through the JNI fault handler; the desktop `posix_fault_handler` is compiled out on Android.

## Replacements and why

| Desktop file | Android | Why |
|---|---|---|
| `src\runtime_pad.c` (SDL gamepads) | `android\native\runtime_pad_android.c` | Android input events, the touch controller and the remote Pit pad feed the same pad slots |
| `src\runtime_redzone.c` | `android\native\runtime_redzone_android.c` (arm64 only) | FEXCore delivers signals on its own stack; no guest red zone is overwritten |
| SDL audio | AAudio in `src\runtime_audio.c` | No SDL on Android |
| SDL trophy chime (`src\trophies\trophy_sound.h`) | `src\trophies\trophy_sound_android.h` on the same AAudio sink | Pauses, mutes and reopens with the game's audio |
| `SDL_GetPreferredLocales` | `android\native\android_locale.h` (system property) | Shared by the launcher and the trophy overlay |
| SDL window focus, Gamescope touch release | `gpu_window_android.cpp` | Focus is the resumed game screen holding window focus; leaving the game releases every held input |
| `gpu\shim\window.cpp`, `dcp_png.cpp` | `gpu_window_android.cpp`, `gpu_png_android.cpp`, `gpu_sdl_android.cpp` | `ANativeWindow`, Android bitmap decoding, the few SDL calls the video core makes |
| SDL desktop window/fault handler in `src\loader.c` | JNI bridge | The Activity owns the surface and signals |
| x86-64 `ucontext` registers of guest signal delivery (`src\runtime_signal.c`) | `guest_context_get`/`guest_context_set` | The host context belongs to FEXCore; handlers see the guest state of the delivering runtime call ([GUEST_ABI.md](GUEST_ABI.md#signals-on-arm64)) |
| `dlopen("libssl.so.3")` of the online client (`src\online\websocket_posix.cpp`) | `android\native\openssl_symbols_android.cpp` | OpenSSL is linked statically with hidden symbols; the same functions come from a table |
| Distribution CA bundle | Android's system CA directory (`sos::net::system_ca_directory`) | Android has no bundle; each certificate file is loaded, peer and host name verification stay on |

AudioOut conversion and the AAudio ring are one header, `src\audio_frames.h`, used by `runtime_audio.c` on every platform
and by `aaudio_sink.c`, as in Dragon.

The ring has one producer and one consumer, and its memory contract is:

- `audio_ring_take` writes exactly the length asked, queued data first and silence after it, so the destination must
  hold that length and the length must not exceed the ring's capacity;
- the length comes from the destination (the device callback's frame count, a buffer's `sizeof`), never from a queued
  level read a second time: the other thread moves it between two reads;
- `audio_ring_put` drops what does not fit, and `audio_ring_clear` is called by the producer only.

The trophy chime's custom file (`trophy_sound.wav`) takes PCM 8, 16, 24 or 32-bit and 32-bit float WAV on Android;
SDL on the desktop also reads other WAV encodings.

Everything else (patches, cheats, Skip Dialogue, Fast Forward, trophies, saves, integrity, online, leaderboards) is
the same source compiled for Android. Android-specific branches are limited to the files above, `#if defined(__ANDROID__)`
guards in the loader's exit path, the lobby platform label and the launcher's Android rows.

## From the picked PKG to the running game

| Step | Code | Contract |
|---|---|---|
| Pick | `LauncherActivity.pickedPackage` | `ACTION_OPEN_DOCUMENT`, `openFileDescriptor(uri, "r")`, size from `getStatSize`, `detachFd()` |
| Hand-over | `nativeLauncherPickPackage` → `AndroidPick` | the launcher owns the descriptor (`PickedDescriptor`), closed after the install |
| Open | `Package::OpenDescriptor` | `fstat` must report a regular file, the descriptor is duplicated and read with `pread`; never `/proc/self/fd/N` |
| Identify | `CheckPackageIdentity` | `param.sfo` and the header's content ID: `CUSA57767` 1.00 (base) or 1.01 (update over the installed 1.00) |
| Confirm | `AnalyzePackage`, `AndroidStoragePage::InstallDialog` | metadata only; nothing is written before the player picks a location |
| Install | `InstallPackageDescriptor` → `InstallOpenedPackage` | the desktop installer: staging, extraction, boot image, activation under `prepared/<build>` and `image/<build>` of the Game Storage root |
| Select | `LastPreparedBuild` | the newest complete prepared build, the same rule as the desktop launcher |
| Check | `dcp_game_check`, `dcp_game_paths` (`game_import.cpp`) | `BuildPaths` of the same roots: `boot.bin`, `image.json`, `app0`; `user` always on internal storage |
| Boot | `dcp_game_boot` (`game_boot.c`) → `sos_loader_main` | `--sos-game <image>/boot.bin --app0 <prepared> --user <game>/user`, guest code under FEX |

Each failure is logged with its stage: `Launcher: install failure: status=... stage=...` and, for file errors,
`install filesystem error: open file failed: path=... error=<errno>`.

## Game Storage

`android\native\game_storage.*` is plain C++ (desktop tests build it): the location record, install targets, moves, recovery and old copies. `launcher\android_storage_page.*` draws the dialogs and the Play page section; the launcher runs installs and moves on worker threads. `StorageVolumes.java` lists internal storage and the app folder of each mounted volume; the listing crosses JNI as tab-separated text. The launcher resolves the record against that listing and verifies the identity file; the game and `:native` processes use the recorded root and its identity file. Installer, recovery and move share `install.lock` in the storage root. What the player sees is in [STORAGE.md](STORAGE.md#game-storage-where-the-game-is-installed).

## Lifecycle

- **Input focus**: the game screen reports it on focus changes, resume and pause. Without it (a dialog, the
  notification shade, another app) the game reads a neutral pad and Skip Dialogue is blocked, as on the desktop.
- **Pause / background**: the video core releases the destroyed surface at the next vblank, also when the game shows no
  frame, then waits for a new one and recreates the swapchain. The first swapchain also waits (`WindowSDL::WaitForSurface`) when the game screen is away before it. The AAudio sink (`aaudio_sink.c`) pauses its streams in the background and drops stale queued audio
  when the game returns.
- **Surface change / rotation**: the swapchain is recreated at the new size; the game keeps running.
- **First start of a build**: the controller icons are prepared before the game starts. The game screen shows a panel
  with a progress bar measured in bytes of work (indeterminate until the total is known), polled every 200 ms from the
  native counters, never on the UI thread's work; Back cancels it, nothing is kept and it runs again on the next start.
  The preparation time does not count against the first-frame limit. It runs while the surface is away, and the
  video core still waits for the surface (`WindowSDL::WaitForSurface`) afterwards.
- **Exit and stops**: a stop halts guest code, then ends every wait of the runtime, so the guest threads leave and the
  boot returns. The game screen ends the process when a stop takes longer than 15 s, whoever started it. The launcher
  starts the next game only after the last game process ended.
- **Configuration changes** (language, font size, theme, keyboard) never recreate the game screen.
- **Audio device lost**: the sink reopens its stream, retries for two seconds and tries again when the game returns to
  the foreground.
- **Device lost**: handled by the video core's device-lost owner as on the desktop; the session ends with its exit
  code and the launcher shows the outcome.
- **Low memory**: `onTrimMemory` levels from "running low" up are written to the session log; guest memory is reserved
  once at startup.

These paths are implemented in the copied Dragon's Crown Pro PC code and the desktop video core. Pausing, returning
and Exit Game were exercised on one phone before the latest fixes; the others have not been tried on a device.
