# Android testing

## Automated, host-side

All but `android-fex` run from `tools\test.ps1` without a device, an emulator or a build. `.\tools\test.ps1` alone runs the current
development focus, `-AndroidTests` the Android groups and `-Full` every group; `-AndroidAll` and `-All` also build
([reports](BUILD.md#build-and-test-reports)). `-Filter` picks groups by name in any of them.

| Group | What it checks |
|---|---|
| `android-package` | Package validator rules: packaged libraries and API 30 stubs, every system library the native CMake files link in the allowlist and private Android libraries rejected, the `NEEDED` check of every packaged library, `-VerifyOnly` sharing the build's checks and finalizing only after them, the bounded process helper, launcher icons and manifest, FFmpeg and x264 licenses, build fingerprints, release signing and the pinned certificate, no broad storage permission in the manifest, the Show Settings Button wiring and the immersive system bars (insets controller only, every game dialog, safe area untouched), the `SOS_PORT_VERSION` marker, the video core capability, libadrenotools hooks, the seven driver pins (hashes, roles, API levels, package minimum, page sizes, Mali models, memory modes and the Adreno lists of Stable Turnip v2), the GPU Memory Mode, Quad Rendering and Android Performance Hints wiring, OpenSSL cache, version, MSYS2 preflight and the FFmpeg step's own MSYS2 install, that `build-android.ps1 -Check` writes nothing, that every desktop video core source is built on Android, and StrictMode safety: no Android script reads `.Count` from an array assigned through `if`, and a FEX patch marker that is missing or holds one or two lines is counted. Passes in Windows PowerShell 5.1 and PowerShell 7 |
| `android-logs` | `tools\android-logs.ps1` without a device: device choice, Release/Debug/x86-64 package choice (numbered list, `-Package`), `run-as` only for Debug, the Android/data and Download copies for Release, the exec-out exit marker, refused and short reads kept as `.partial` and never counted, credential redaction, exported logs of the selected package only, numbered session logs, crash buffer selection, collection folders and archives, a whole collection against a scripted device with 0, 1 and 3 diagnostic images, driver records, the package's own dropbox crash reports, and a refused read that does not stop the rest; the entry point itself in a child process (every command it calls is loaded, no SDK reports the missing `adb`, a fake `adb` collection writes the summary, hashes and archive inside the test folder; Windows only, since the fake `adb` is a batch file) |
| `android-device` | `tools\build-android-device.ps1` without a device (`tests\android\android_device_tests.ps1`): the signing preflight before any build, `-RequireSigned` and `-NoDist`, the device choice and `-Serial`, the APK checks (application ID, ABI, pinned certificate, build record, SHA-256), `-CopyOnly` taking only a validated local APK and refusing an old, unsigned or foreign one, the verified transfer to `Download` through a simulated `adb` and media index (temporary name, SHA-256, earlier copy restored on failure, pending index entries), and that nothing is installed, uninstalled or started |
| `android-fex` | Guest code on the real FEXCore of a connected ARM64 device (`tools\test_android_fex.ps1`): eight plain command-line programs built with the NDK and the FEXCore of `build-android.ps1 -Fex` and started through `adb shell` in a new folder under `/data/local/tmp`, removed afterwards. The CPU self-test, guest threads stopped by the production signal layer (`interrupt`: loops without a host call, linked blocks, flags, a signal before the loop, during a stop and as the loop ends, eleven threads that acknowledge through a semaphore, and the time per turn, of a stop and of a resume; a stop that is not answered is reported with the stage it reached), the detour engine (stubs, red zone, address reuse, toggling while three threads run the code), every native hook and every instruction patch of both builds on the real game code (one by one, together and toggled on the same image), the cheats, Skip Dialogue and the map points, then mutated production sources that must fail (judged only when the unchanged program passes). Nothing is installed and no Activity, launcher or game is started, so the app's own process, sandbox, GPU and thread priorities are not covered. Without a device or a FEXCore build the results are `BLOCKED` and the group is `SKIPPED`, never passed. `-BuildOnly` compiles without a device |
| `android-tutorial-freeze` | The freeze at 10 of 11 acknowledgements when the game's collector stops its threads: `tests\translated_gc_stop_tests.cpp` reproduces it on the production thread, signal, semaphore, event flag, mutex, rwlock, timed condition and initializer code with a model of the translator (translated code that calls nothing, as on ARM64), checks that nothing releases the collector early, then requires the eleventh acknowledgement; also 200 stops with threads created and ended, masked signals, native calls, a timed wait, and leaving the game during a stop. Then the same handshake on Windows (`tools\test_gc_suspend.ps1`) and the stall report (`tools\test_frame_stall.ps1`). Mutated copies must fail with the expected text. Needs a compiler in UbuntuBuild for the first part; without it the group is SKIPPED. `-Linux` runs the unchanged first part and the stall report. The real translator is covered only by the `interrupt` program of `android-fex` |
| `android-bug-report` | An Android report from the log file to the dashboard (`tools\test_android_bug_report.ps1`): the launcher's real package of a synthetic frozen session (`tests\android_bug_report_tests.cpp`), its name, clip, privacy and outcome; the Java exit rules; the Worker's log names, refusals and dumps, with the package version 0.3.0 sends (`server\lobby\test\android_report.test.js`); and a report filed, read in the dashboard and answered against the Worker started on this PC. Mutated copies must fail. Compiles a host test; needs Node and a JDK, and a missing one is listed as skipped. `-Linux` runs the package and the way through the service with the Linux build of the test (`tests/android_bug_report_service.sh`); in WSL the service runs on the Windows Node.js, and without any Node.js only the package is tested and the suite is listed as skipped |
| `native-hooks` | The same detour engine, hook and patch tests on this machine's processor, for Windows and (through `tools/build.sh --test`) Linux: the hooks are found by comparing the patched boot image with the original, so a new one is executed without being listed |
| `skip-dialogue` | Skip Dialogue from a control to the skipped line through both production pads: keyboard and gamepad on the desktop, gamepad and on-screen controller on Android, with mutated copies (a control that never reaches it, a hook without effect, the wrong object, an ignored setting) |
| `feature-coverage` | The coverage contract `tests\feature_coverage.json` against the sources (`scripts\feature_coverage.py`): an installer, setting, launcher page, cheat, hook, test group, Linux suite, FEXCore program or source file no feature names fails. Every run writes `feature-coverage-results.txt` beside its logs, and a `-Full` run also writes `feature-coverage.md` with the result per feature and platform; `--results` joins the files of several runs, the later ones replacing earlier results |
| `android-native` | Native contracts: every `NativeBridge` method has its JNI export and no export lacks one, driver descriptors carry the 15 fields in the order the native side reads (Java arrays, JNI reader, C struct, call site and parameters, with mutated copies that must fail), every `android\native` source is built, the Android runtime is the desktop runtime list with only the documented replacements, the load-check status, the lobby label, the configurable Skip Dialogue button and the launcher keys that capture it, the FFmpeg host encoders (MediaCodec, x264, GPL check, link order, candidate order, MediaCodec options), Share Device Diagnostics without network code, that FFmpeg's configure gets a host compiler chosen before the NDK is on `PATH`, that the encoder check reads `config_components.h`, that `-Gpu` requires CLANG64 `clang`, and that the driver policy reads the Mali model from a PanVK device name (JimVulkan's `PanVK-G715 MC11`); sources making guest calls include their header, the desktop list has the native guest CPU backend, and thread destructors and pthread cleanup routines are not called directly; x86-64 `ucontext` registers only under x86-64 guards (with a self-check of that scan), guest signal context from FEX on ARM64, host-only `GuestThread` fields after the guest ones, `DataBase` inside its namespace with the per-driver cache namespace, the ARM64 cycle counter in the pipe statistics, `RefreshImage`'s `void` contract, the Vulkan compatibility include of `dcpgpu.cpp`, `runtime_online.h` valid as C, the shared `audio_frames.h`, the installer writer on both sides, every libssl function of the online client in the Android table, `IPPROTO_TCP`'s header and the Android CA directories, that every reader of a picked PKG (launcher, installer, install session, storage benchmark) takes its descriptor and never reopens `/proc/self/fd`, the FEX call-return stack (guard pages on both sides, the guard fault re-centring it before the fatal handler, the reset at the outermost entry and the restore after a nested one, no FEX thread without it) and the AvPlayer loop through the demuxer index only |
| `android-avplayer` | AvPlayer game callbacks as guest code (`tools\test_avplayer.ps1 -GuestCalls`): the libSceAvPlayer API tests built with `SOS_GUEST_TEST_TRANSLATED`, so every allocator, file and event callback must reach the test's `guest_call_full` (also from the player's worker threads, with undefined upper halves in 32-bit results and none after Close), and a copy of `avplayer_impl.cpp` that calls the open callback directly must fail; a 3 s clip larger than FFmpeg's probe buffer must loop twice with one loop warning per loop, and a copy of `avplayer_source.cpp` that seeks the file to byte 0 before looping must fail; the `AvPlayer stats` line (rates, peaks, read callbacks, a/v difference). Needs the pinned FFmpeg and generated clips. Compiles a host test |
| `android-parity` | Pieces taken from Dragon, built for the desktop host: AudioOut conversion and the AAudio ring (`tests\audio_frames_tests.c`, including that a take stays inside its destination), a source rule that no statement reads a queued audio level twice, the CA store choice of the report, online and download TLS clients, and the installer's direct file writer (`tests\android_parity_tests.cpp`, in an owned scratch directory), and the Android host model (`tests\android_host_model_tests.cpp`: game surface ownership, cancellable waits, the driver policy with the device recommendation, catalog, ratings, per-driver caches, Retroid Pocket 6 and AYN Odin3 Portal choices, pad mapping). Also run by `tools\build.sh --test` on Linux. Compiles host tests |
| `android-link` | What `libsos_android.so` takes from this project at link time: the Android system locale split, input focus changes, WAV decoding and the trophy chime on a fake AAudio sink (`tests\android_link_tests.cpp`), the window functions and touch release on Android, the input focus calls of the game screen, `libjnigraphics` and its exports (`llvm-nm`), no SDL library, and the link model of `tools\android-link-audit.ps1`. With Android objects newer than these sources it also requires no unresolved symbol; otherwise it prints `DATA UNAVAILABLE` for that check. Compiles a host test |
| `android-storage` | Game Storage on simulated volumes in temporary folders (`tests\android_storage_tests.cpp`, also run by `tools/build.sh --test`): record and legacy layout, install targets and their recovery, space plan, FAT32, moves with cancellation, corruption, I/O errors, interruption at each step, removed or swapped cards, old copies, removal safety. The Game Storage page is drawn by `mobile-launcher`; interrupted installs are covered by `install`. Compiles host tests |
| `guest-entry` | The guest entry trampoline, the register assignment of typed guest calls and cheat thunks (`void`, scalar, pointer, Vector2 and Bounds results, Vector2 and `bool?` arguments), the ARM64 guest CPUID bits and the `GuestThread` offsets the game reads, for Windows x86-64 and, with the NDK, Android ARM64 and x86-64, with a mutation ([GUEST_ABI.md](GUEST_ABI.md)). Compiles host tests |
| `android-java` | The launcher's pure Java parts (driver catalog, selection, health and store; touch layout and settings, the optional settings button and the immersive bar policy (`ImmersiveBars`); installation sources and progress; diagnostics and the Share Device Diagnostics report; Android text, including the saved `launcher_language` over the system locale) on a desktop JDK. Needs a JDK; compiles Java |
| `mobile-launcher` | The mobile launcher drawn headless on Dear ImGui (`tests\mobile_launcher_tests.cpp`): every page reachable from one tab, sheets and dialogs closed by Back, Escape, gamepad B or a tap outside, rotation keeping the page, the system font scale, touch heights, no sideways scrolling, the GPU Driver section's commands and dialogs, catalog timeouts and retry, the sponsor button and its colours, the selected page's action colours and edge in the bottom bar and its sheet, a balanced style stack after `ActionButton`, the On-screen Controller and Show Settings Button switches (writing over what the game screen saved meanwhile) and their Brazilian Portuguese text, controller navigation at 100, 150 and 225 %, and the manifest, activity and host sources. Compiles a host test |
| `cpu-tick` | The video core's host tick counter (`scripts\cpu_tick_check.py`, also run by `tools/build.sh --test`): one counter, its frequency from the same source on x86-64 and ARM64, and its header included where used. Reads sources only |
| `trg-patches` | The trg-launcher patch chain with git only (`tools\test_trg_patches.ps1`): it applies to the pinned commit and equals `third_party\trg-launcher`, the stamp, files created twice, `0026` failing without `0025`, rollback to the desktop chain, a corrupted patch refused without changes, no CR in any patch, each patch equal to its committed blob, and the chain applied in scratch checkouts made with `core.autocrlf` `true`, `false` and `input` (a CRLF copy is refused by the LF one). The patched `launcher.cpp` is also read as code: every file-local helper called with the arguments it declares, every `k` constant declared, ImGui style pushes matched by pops, `PushAccent` by `PopAccent`, and selected pages drawn with the action colours and edge; mutated copies show that each check fails. This is not a compilation: `mobile-launcher` compiles the launcher. Its scratch repositories are removed only inside the test's own validated temporary folder, read-only Git objects included |
| `pre-rotation` | Android swapchain pre-rotation without a GPU (`tests\pre_rotation_tests.cpp`): the transform choice, image and display sizes in portrait and landscape, destination rectangles and overlay points in all four turns, the Remote Play picture keeping its shape, the suboptimal policy, the overlay compiled on every platform defining each function of `dcp_overlay.h`, and the present path sources ([VULKAN.md](VULKAN.md#swapchain-pre-rotation)). Compiles a host test |
| `vulkan-compat-gpu` | Dragon's GPU shader harness on this machine's GPU, headless (`tests\vulkan_compat_gpu_tests.cpp`): Vulkan 1.1 and 1.2 profiles with and without fallbacks, the fault report, rect and quad lists through tessellation and the geometry route, quad list interpolation. Needs the product build's sirit, glslang and a Vulkan device; anything missing is listed as skipped |
| `pixel-diagnostics` | Pixel diagnostics without a GPU ([DIAGNOSTICS.md](DIAGNOSTICS.md#capture-next-start-pixel-diagnostics)). Compiles a host test |
| `issue84` | Rect and quad list compatibility without a GPU ([GPU-COMPATIBILITY.md](../GPU-COMPATIBILITY.md#rect-lists-quad-lists-and-render-target-feedback)): render target sampling with and without the feedback loop extension, provoking vertex pass breaks, cache versions, the bounded Qualcomm diagnostics and the opt-in geometry route. Compiles a host test |
| `controller-icons` | The icon preparation, including measured progress (total, monotonic, complete) and cancellation before and during the work, leaving no output, stamp or copy. Compiles a host test |
| `image-layout` | The view formats declared for the game's images, the layout Turnip derives from them, and the renderer's use of them (`tests\image_layout_tests.cpp`), with mutated copies that must fail |
| `pass-merge` | Which draws may share a render pass, depth layouts, the causes of a pass's end, the texture cache's reading of memory, the sleeping wait for the draw recording thread (live threads), GPU frame times, SMAA's output format and the desktop defaults (`tests\pass_merge_tests.cpp`), with mutated copies that must fail |
| `performance` | The `Performance:` lines, frame time percentiles, startup times, the list of guest blocks kept between sessions and their wiring (`tests\performance_tests.cpp`), with mutated copies that must fail |
| `vulkan-compat` | The Vulkan 1.1/1.2/1.3 negotiation, the Mali-G57, Turnip and proprietary Adreno profiles, the Int64-free fault shader and the bounded fault report, forced profiles, the sync and render-pass paths, the BC decoder (BC6H two-subset layouts included), and source contracts of the renderer, with 13 mutations. Compiles a host test |

```powershell
.\tools\test.ps1 -AndroidTests
.\tools\test.ps1 -Filter 'android-package','android-logs','android-native','android-device'
.\tools\test.ps1 -Filter 'mobile-launcher','trg-patches','pixel-diagnostics','issue84','pre-rotation','controller-icons'
.\tools\test.ps1 -Filter 'android-java'
.\tools\test.ps1 -Filter 'android-tutorial-freeze','android-bug-report'
.\tools\test.ps1 -Linux -Filter 'android-tutorial-freeze','android-bug-report'
.\tools\test.ps1 -Filter 'guest-entry','android-parity','android-link'
.\tools\test.ps1 -Filter 'android-avplayer'
.\tools\test.ps1 -Filter 'android-fex','native-hooks','skip-dialogue','feature-coverage'
.\tools\test.ps1 -AndroidTests -Filter native-hooks      # only the hook programs of android-fex, on the device
.\tools\test.ps1 -AndroidTests -Filter android-fex -Serial SERIAL
.\tools\test.ps1 -Filter crossplay                         # Windows, Linux and the connected device, host and guest
.\tools\test.ps1 -Linux -Filter avplayer                 # the Linux suite, started from PowerShell (UbuntuBuild)
```

With `-AndroidTests`, `-Filter` accepts Android group names and the features the device tests: `native-hooks` runs the `hooks`,
`hook-execution` and `patch-execution` programs of `android-fex`; `cheats`, `skip-dialogue`, `reveal-full-map` (`map-points`),
`guest-entry` (`selftest`, `interrupt`) and the patch features (`hermes-unlock`, `pit-unlock`, `skip-intro`, `title-patches`,
`controller-prompts`, `ultrawide`) run their program, and `android-fex` runs all eight. The run says which programs it started
and reports them as Android. A name that is neither an Android group nor such a feature is an error, never a Windows group.

The online overlay test (`online-overlay` group, `tests\online_overlay_tests.cpp`) covers the host refusal of a build
without a video encoder; it compiles a desktop test executable. `launcher-tests` checks the Skip Dialogue button's PS4
mapping; `gpu-compat`, `pipeline-cache`, `buffer-arena`, `intel-uhd630` and `intel-gen9-render` cover the desktop
side of the compatibility layer, so Windows and Linux regressions show there.

On Linux, `tools/build.sh --test` runs the same test sources for `pre-rotation`, `pixel-diagnostics`, `issue84`,
`mobile-launcher`, `controller-icons` (game files are read only when installed; the source mutations stay in
`tools\test.ps1`), `android-java` (the class list in `tests\android\java_test_sources.txt` is shared with
`tools\test_android.ps1`), `trg-patches` (through PowerShell 7) and `vulkan-compat-gpu`. A missing JDK, `pwsh`,
glslang, sirit or Vulkan device is printed as `[skip]` and counted as skipped, never as passed. With PowerShell 7 it
also runs `android-logs` (without the Windows-only entry point check) and `android-device`, and it always runs the
validation report's shell tests (`tests/validation_sh_tests.sh`) and the Linux result cache's (`tests/test_cache_sh_tests.sh`).

The validation itself is tested on synthetic steps by `validation` (`tests\validation_tests.ps1`: run folders,
statuses, result markers, masking, the `-AndroidAll` and `-All` plans, configurations that cannot be built reported as
skipped) and `test-runner` (`tests\test_runner_tests.ps1`: group status, logs, the child environment of Windows
PowerShell 5.1 started from PowerShell 7, and stopping only the processes a group started). Interruption is simulated;
a real Ctrl+C has not been tested.

Only `android-fex` uses a real device; `android-device` and `android-logs` script a simulated `adb`.

## Crossplay

`.\tools\test.ps1 -Filter crossplay` (`tools\test_crossplay.ps1`, sources in `tests\crossplay\`) builds the online side of
the game process and the launcher's online settings from the production sources for Windows, Linux (WSL `UbuntuBuild`)
and ARM64, and runs them as simultaneous processes against the lobby server of `server\lobby` on this PC. The device is
used through `adb shell` in a new folder under `/data/local/tmp`, removed afterwards: no Activity, install or launch. No
window, audio device or production service is used. It is part of the default run, of `-AndroidTests` and of `-Full`.

| Area | What it proves |
|---|---|
| `settings` | On each platform: a clean install is Off, On reaches the game process (on Android with no inherited environment), Off stays Off, and an update keeps the identity and the choices |
| `session` | The nine host and guest combinations with each of 1.00 and 1.01 on either side, 36 sessions: each player shown as compatible and with its own game version, public lobby, friend request, declined and accepted invitation, direct UDP, H.264 picture, sound, buttons, stick and trigger, the on-screen controller and a gamepad on the phone, the guest's saves held during the session, a Pit run on the Leaderboards of both players under the host's game version, a dropped lobby connection, the end of the run and a second session, ended by the host or by the guest |
| `launcher` | All nine host and guest combinations with each of 1.00 and 1.01 on either side, 36 cases: the launcher's own online client shows the friend and the invitation, accepts it by the call of **Accept and play**, and the game started afterwards joins by itself and shows the host's picture. The page's drawing and buttons are not driven |
| `handover` | On this PC, between accepting and joining: a game that starts 90 seconds later and loses its link, the loading screen left and the game closed, another player with the saved invitation, the same invitation used twice, an expired invitation, a host that ended the session or crashed |
| `hooks` | On each platform, the production installers on the real Pit methods of both boot images: each game version gets its own hooks, and the other version's name, its hooks and an unknown version are refused with every byte intact. Blocked without both boot images |
| `refused` | On each platform, against a peer of another online protocol: shown as incompatible on both sides and no invitation crosses; a game version the port does not support never signs in |
| `network` | A relay-only path is refused with its notice, x264 hosting, 3% packet loss, three seconds without a network, a host without Leaderboard participation, a guest that crashes |
| `crash` | A guest that leaves, a host that crashes |
| `codec` | `tests\stream_codec_tests.cpp` on the device with MediaCodec and with x264 |
| `mutation` | Twelve Android programs that lost one thing (the saved Online play ignored, the launcher's lock after PLAY, no encoder, no key frame at the start, no accepted invitation, no controls, another protocol build, friends or invitations of the other game version refused, always announcing 1.00, the 1.00 hooks used for 1.01, a launcher that does not ask to keep the invitation), a PC game that forgets the invitation before it is seated, and five lobby servers (equal game versions required, one direction only, only the friend list, any online protocol, a game version missing) must fail for that reason. A crash, a timeout or a program that does not build is a failure, never a detection |

The limits of a case count from the start of its programs; starting one through `wsl.exe` or `adb` has its own limit of
20 seconds. After a dropped lobby connection the player has 30 seconds to be back in the same session with a moving
picture, and the picture rate (at least 20 a second) is measured once the stream of the game's size runs. A case reports how long
the way back took. These are real-time limits: run the group with no other builds or test suites on the PC.

What it does not prove: the game is not running, so its picture capture, the execution of its native Pit hooks and real
play are outside it, and every machine is on one local network. Android with Android is two independent processes on the same device. A
Windows peer listens on the loopback address only and reaches the others through a small UDP bridge in the test, so no
firewall rule is needed. Without a device, WSL or a current ARM64 FFmpeg the affected cases are `BLOCKED` and the group
is reported as SKIPPED, never as passed. `tools\test_crossplay.ps1 -Only 'android>windows'` runs matching cases only,
`-NoMutations` leaves the mutated copies out and `-RequireAll` fails when anything was blocked.

## Manual device checklist

Use a physical arm64 phone with a 4 KiB-page kernel. Collect logs with `tools\android-logs.ps1` (Release or Debug package) or
**Bug Report** after each failure.

1. Install: `adb install -r <apk>`; the app starts to the launcher, coexisting with Dragon's Crown Pro PC if installed.
2. Game installation from a PKG and from a folder, 1.00 and 1.01; cancel once midway; insufficient space message.
2b. Game Storage: an earlier installation plays without reinstalling; install to an SD card and to a USB drive; move between them and back; cancel a move; remove the card with the launcher open and while playing, then return it; kill the app during a move and reopen.
3. First start with **Automatic** driver; switch to another app and back while the first start prepares the controller
   icons (the log shows `game surface: none while the game screen is away`, then the swapchain); then System Driver and
   each listed bundled driver; a failing driver falls back on the next start. Mark the picture **Correct** or
   **Problem** under **Picture at the last start**.
4. Title screen, a story save and load, The Pit; videos play with sound.
5. Touch controller: every button, layout editing, **On-screen Controller** Off and On from the touch menu and the
   launcher's Controls page (it stays visible with a controller connected), the Game menu entries.
5b. **Show Settings Button** Off in the game menu: the icon disappears at once and a tap there acts on the touchpad;
   Android Back (gesture or button) opens the menu; turn it On there. Turn it Off, close the game, check the launcher's
   **Controls** page shows Off, turn it On, start the game: the icon is back.
5c. Gesture navigation: no bar stays over the picture; a swipe from the bottom edge shows the handle for a moment. Repeat
   after the menu, rotation, Home and back, and connecting or disconnecting a gamepad. If a bar stays, the log names the
   navigation mode and says `the system bars stayed visible`.
6. Physical controller, a second controller in local Pit co-op, rumble.
7. Skip Dialogue (one press of Triangle per line on the on-screen controller and on a gamepad, then rebind it in
   **Controls** and press the new button), Fast Forward, cheats
   offline, cheats locked with Online Play on. Turn each cheat On from the cheat menu during play, check its effect, and
   check the log has `Cheats: <cheat> hook executed` and `Cheats: <cheat> effect applied`; turning it Off logs how often
   the hook ran (`hook never ran while On` is a defect). **Recovery tools > Run CPU self-test** must pass
   `code change, other thread` and `cheat detour, other thread`.
8. Background and return, screen rotation, lock screen, low-memory pressure, exit from the Game menu during a save.
9. Online: turn Online play On, press PLAY, leave the game and check that the page still offers the choice; friend
   request with a desktop player; join a desktop host's Pit as guest; host a Pit session from Android
   for a desktop guest and for another phone (note which encoder the log names: `h264_mediacodec` or `libx264`);
   disconnect and return.
10. Vulkan: note the profile, missing capabilities and fallbacks the log prints (the realme 10's system driver is
    expected to give Vulkan 1.1 with six fallbacks).
11. **Recovery tools > Share device diagnostics**: the share sheet opens and the text has no paths or addresses.
12. Thermal: 30 minutes of play and 30 minutes of hosting, note FPS and throttling.
12b. Frame rate comparison on one phone, driver, set of graphics settings and Pit room, two minutes standing in the room
   and two fighting, the phone cooled down before each run: once as installed, once after
   `adb shell setprop debug.sos.pass_merge 0` with the game closed (then set it back to `1`), and the same for the other
   switches of [VULKAN.md](VULKAN.md#render-passes-and-memory-on-tiled-gpus) and `debug.sos.image_layout`, one at a time.
   Compare the `Performance:` lines of the session logs. With shared passes on and off the picture must be the same. For
   the startup, compare `Performance timeline:` of the first start after an install with the second and third.
13. Uninstall and reinstall the development package; update the public package over an older one signed with the same key.

Record the device, Android version, GPU driver and result for each step; until then the port stays "not
device-tested".
