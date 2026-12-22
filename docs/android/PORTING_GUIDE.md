# Reuse guide: bringing this Android infrastructure to another port

This guide is for a port of the same lineage as Sons of Sparta PC and Dragon's Crown Pro PC: a PS4 title whose x86-64
code runs natively on the desktop with a C runtime replacing the PS4 libraries and the shadPS4-derived Vulkan video
core. It lists what to copy, what to adapt and what to check, in the order that worked for this port.

## 1. Start from the newest Android tree

Copy from the port whose Android code is most recent, including uncommitted work if that is where the latest driver or
lifecycle fixes are. Then compare every copied file with its source again before the first build: this port found
its Java driver classes copied from an older snapshot than its native driver code, which would have broken the
driver descriptor exchange (`tests\android\android_native_tests.ps1` now checks that contract).

## 1b. Port these groups together

Each group builds, checks and tests itself only as a whole. Copy every file of a row, then run its tests before moving on.

| Group | Files | Also needs | Tests |
|---|---|---|---|
| Gradle project | `android\build.gradle`, `settings.gradle`, `gradle.properties`, `app\build.gradle`, manifest, `res\`, `app\branding\`, `tools\make-android-icon.ps1` | the `project(... VERSION x.y.z)` line of `CMakeLists.txt`, license and asset folders the Gradle tasks read | `android-package` |
| Build and package checks | `tools\build-android.ps1`, `_android_package.ps1`, `_android_verify.ps1` | build log, MSYS2 and toolchain helpers of `tools\_common.ps1`; `android\deps.txt`; the version marker in the native library | `tools\test_android.ps1`, `tests\android\android_package_tests.ps1`, the groups in `tools\test.ps1` |
| Native library | `android\native\CMakeLists.txt`, `gpu.cmake`, JNI bridge and `NativeBridge.java` | every system library of the link lines in the validator's list | `android-native`, `android-link` with `tools\android_link_model.ps1` and `android-link-audit.ps1` |
| Guest CPU | `android\fex\` (flags, patches, probe), `guest_cpu*` | the probe runner `Invoke-BoundedProcess`, the FEX notices the build writes | `android-package`, `android-native` |
| Vulkan drivers | `android\drivers\*.txt`, `android\licenses\drivers\`, `tools\build-turnip-android.sh`, `vulkan_*`, Java `Driver*` | libadrenotools and its two hook libraries, pinned downloads | `android-package`, `android-java` |
| TLS | `tools\build-openssl-android.sh`, symbol table | the Android CA directory in every TLS client | `android-package`, `android-parity` |
| FFmpeg, when the game needs it | `tools\build-ffmpeg-android.sh`, `gpu\ffmpeg.txt` | `bzip2` and `pkgconf` in MSYS2, `--host-cc`, `mediandk`, the FFmpeg and x264 license texts required in the APK | `android-native`, `android-package` |
| Logs | `tools\android-logs.ps1`, `_android_logs.ps1`, `_android_adb.ps1`; `LogCopy.java`, `LogCopies.java`, `nativeScrubLog` | `Get-AndroidSdk` and `Get-FileSha256` in `tools\_common.ps1`, `Get-Adb` and `Invoke-Adb` in `_android_adb.ps1`, the log tag, package ids, file names and Download folder of the app, the Bug Report scrubber | `android-logs`, which runs the entry point itself against a fake `adb`; `android-java` and `android-package` for the copies; `crash-dump` for the scrubber |
| Validation and device copy | `tools\_validation.ps1`, `_validation_project.ps1`, `_validation.sh`, `_test_runner.ps1`, `build-android-device.ps1`, `_android_device.ps1`, `_android_signing.ps1` | the compact wrappers at the top of `build.ps1`, `test.ps1` and `tools/build.sh`; `Find-LinuxDistro` and `Get-AndroidSdk` in `tools\_common.ps1`; the project values (application ID, APK names, report title, `SOS_*` variables, Android configurations) at the top of `_validation_project.ps1` and `build-android-device.ps1` | `validation`, `test-runner`, `android-device`; `tests/validation_sh_tests.sh` on Linux |
| Game Storage | `game_storage.*`, `android_storage_page.*`, `install_lock.*`, `FinishInterruptedInstalls`, `StorageVolumes.java`, the storage paths of `GameImporter`, `LauncherActivity`, `GameActivity`, `launcher_host_android.cpp`, `jni_bridge.cpp` and `launcher.cpp` | every reader of the game folder resolving the same record; saves and settings left on internal storage; an installation without a record used in place | `android-storage`, `mobile-launcher`, `install`, `android-java` |
| Swapchain pre-rotation | the transform helpers of `dcp_present.h`, the transform and extent choice and the suboptimal filter of `vk_swapchain.*`, the pre-rotate pass of `vk_presenter.*`, `OrientDrawData` in `dcp_overlay.*` | every pass of the port's own present path drawn upright and turned: overlay, side masks, a stream view (it needs a sampled view), diagnostics, and the touch area reading the upright size | `pre-rotation` |
| GPU shader harness | `tests\vulkan_compat_gpu_tests.cpp`, `tests\shaders\compat_*` | `vk_compat_device.*`, `emit_spirv_quad_rect.*`, `emit_spirv_bda.*`, `fault_report.h` and `fault_buffer_process.comp` at the same version as the other port; glslang and sirit | `vulkan-compat-gpu` |
| Picked PKG | Java `pickedPackage` (`detachFd`), JNI `nativeLauncherPickPackage`, `PickedDescriptor` and `StartInstall` in the launcher, `Package::OpenDescriptor` and the `pread` reader in `pkg_extract`, `InstallPackageDescriptor` in `game_install`, the descriptor branches of `install_session.cpp` and `install_benchmark.cpp` | nothing else; the port's own installer only needs the descriptor entry points | `android-native` (source contract), `TestDescriptors` in the Linux run of the installer tests |

Order for a first package:

1. Run the host groups above; none of them compiles the Android library.
2. `tools\build-android.ps1 -Check`, then the build with the port's flags.
3. If only a package check fails and the fix touches the tools alone, run the same command with `-VerifyOnly`: it checks
   the APK the build left and finalizes it, without Gradle or a compiler. A fix in native, Java, manifest or Gradle files
   needs a build.
4. Before the first install, check that the APK carries the name without `-unverified`.

Two defects came from porting a row in part: the log collector was copied without the helpers it calls from
`_common.ps1`, and the Java picker was copied while the installer reopened the descriptor as `/proc/self/fd/N`, which a
device refuses with `EACCES` (the app holds the document's descriptor, not access to its path). A port with its own
installer keeps its installer and adds Dragon's descriptor entry points to it; it never turns the descriptor into a path.
Before copying a script, list every command it calls and the files it loads; `android-logs` does this for the collector.

## 1c. Resolving conflicting launcher patches

When the other port's trg-launcher patches conflict with this port's own, rebuild the chain in a scratch copy of the
pinned commit: apply this port's patches, then each new patch with `git apply --3way`, resolve keeping this port's
behaviour (colours, sponsor card, action edge), and record every stage with `git add -A` before
`git diff` (`git commit -a` misses new files, which then appear as created twice). Number the results after this
port's last patch and check the chain with `tools\test_trg_patches.ps1`.

Resolving the conflicts is not enough: lines a patch adds apply cleanly even when they call the other port's API. Read
every added line against this port's signatures, theme fields and `PushAccent`/`PopAccent` pairing, then compile the
launcher (`mobile-launcher`) before calling the port done.

Store every patch with LF endings, as `.gitattributes` does for the repository. A patch whose working copy gained CRs
(an editor, a copy through a CRLF tool) applies only to a CRLF checkout and fails on Linux or with `core.autocrlf=false`;
the test refuses any CR and compares each patch with its committed blob. Never edit `.sos_commit` by hand: a changed
patch changes its fingerprint and the next build re-patches the checkout.

## 2. Rename mechanically, then review by hand

| Item | Sons of Sparta values |
|---|---|
| Java package and application id | `io.github.sonsofspartapc` (`.dev` for debug, `.dev.x86_64` for the x86_64 package) |
| Native library and CMake target | `libsos_android.so`, `sos_android` |
| Macro and Gradle property prefix | `SOS_`, `sos.` |
| Log tag, session log names | `SOS`, `sos_android_NNN.log` |
| Settings file | `sons_of_sparta.ini` |

Keep shared `dcp_` file and function names that both ports use (the video core, `dcp_touchscreen.c`, the driver
catalog, `android\fex\dcp_flags.cmake`): renaming them only makes later syncs harder. Keep version-neutral wording in
comments copied from another port (this port replaced Dragon's "2.0.0 format" comments with "first format").

## 2a. Cross-compiling FFmpeg on Windows

FFmpeg's configure compiles for the build machine as well as for the phone. Give it `--host-cc` explicitly (MSYS2 has
no `gcc` in its MSYS shell) and pick it before the NDK is on `PATH`, so it is never the NDK's `clang`. When configure
fails, read `ffbuild/config.log` from the end: its summary message ("Host compiler lacks C11 support") hid
`gcc: command not found`. Check component switches in `config_components.h`.

## 2b. Measure the drift before every sync

Compare each Android file with the source port's working tree after replacing names (`dragonscrownpropc` →
`sonsofspartapc`, `dcp_android_` → `sos_android_`, `dcp_diag_` → `sos_diag_`, the product names). Files that come
out identical need nothing; for the others, every remaining line must be a difference listed in
[REFERENCES.md](REFERENCES.md) ("Kept different on purpose"), or it is drift to take from the source. When the same
replacements turn the source's committed file into this port's file exactly, its newer working-tree file can be
taken with those replacements alone, as the log collector was.

A fix in the source's working tree may not have reached every copy of the same pattern there: the source's
`build-android.ps1` still had the FEX marker form fixed in its log collector. Search this port for the pattern, not
only for the lines the source changed.

## 2c. PowerShell rules the Android scripts follow

- `Set-StrictMode -Version Latest` stays on (`_common.ps1`). `$x = if (...) { @(...) } else { @() }` returns `$null`
  for an empty array and a scalar for one element, and their `.Count` throws under StrictMode. Write
  `$x = @(); if (...) { $x = @(...) }` instead. `android-package` rejects the first form in the Android scripts.
- Windows PowerShell 5.1 has no `ProcessStartInfo.ArgumentList` and no `Process.Kill($true)`: build the quoted
  `Arguments` string and stop a process tree with `taskkill /T /F`, as `Invoke-BoundedProcess` does.
- Run the host groups in both shells when a script changes.

## 3. Replace only what is platform-specific

Compile the desktop loader and runtime unchanged and replace only:

- libScePad with an Android adapter that keeps the port's own pad rules (remote players, overlays, prompts);
- SDL audio with the AAudio sink, notification sounds included: each plays on its own sink sized for the whole sound,
  flushes and queues from one thread, and follows the ring's memory contract ([ARCHITECTURE.md](ARCHITECTURE.md));
- the SDL window, PNG and fault-handler code with the Android shims and the JNI bridge;
- the x86-64 red-zone rewriter with a no-op on arm64.

Keep the list in `android\native\CMakeLists.txt` derived from the desktop runtime list, and let a test compare them
(`android-native` does).

Before the first build, list what the replaced desktop files and libraries provided and account for each symbol:

- every `extern "C"` function of a replaced file that other sources call has an Android definition;
- every third-party library the desktop links (SDL here) is either linked or replaced, function by function;
- each NDK API used has its library in `target_link_libraries` (`jnigraphics` for `AImageDecoder`, `mediandk`), and
  each of those system libraries is in the package validator's list (`tools\_android_package.ps1`): the link succeeds
  without it and the APK is rejected afterwards;
- a reference project that compiles may still stub a feature (Dragon's trophy sound is silent on Android): read the
  Android branch before copying it.

A static library hides missing symbols until the final link. Once objects exist, `tools\android-link-audit.ps1` lists
all of them, including transitive ones, without linking.

## 4. Route every guest call through one header

Hooks that call guest functions or patch guest code must use one header that is direct on x86-64 and goes through
`guest_cpu` on arm64 (`src\sos_guest_call.h` here), and must report patched ranges so FEXCore drops stale
translations. Search the port for inline assembly and direct function-pointer calls into guest code before the first
arm64 build.

Lessons from the first arm64 builds of this port ([GUEST_ABI.md](GUEST_ABI.md)):

- `cpuid.h` does not exist for ARM64. Define the guest's CPUID bits once, next to the code that reads the guest CPUID,
  and test them against the x86 header;
- exclude `void` results with `if constexpr` before naming any trait of the result type;
- include the guest call header in every file that uses its macros. A C++ compiler may report only the inner macro
  (`SOS_GUEST_ARG`) when both are missing;
- once shared code calls `guest_call`, link the native backend into every x86-64 target and test executable, as
  Dragon's `CMakeLists.txt` does;
- a direct call of a guest pointer is not a compile error. Look at thread exit, `atexit`, `once`, TLS destructors,
  pthread cleanup routines and callbacks stored by the game;
- run `ninja -k 0` once, so every ARM64 error shows together instead of one per build.

## 5. Decide early which features cannot exist on Android

State each one in the code and in the documentation, with a visible message instead of a silent stub. Here:

- Remote Play hosting depends on an encoder, so it is refused in the invite picker by a capability check
  (`EncoderCandidates()` empty), not an `#ifdef`. With MediaCodec and x264 in the Android FFmpeg, the check passes;
- no keyboard player, mouse or desktop window modes;
- no game on a 16 KiB-page kernel while FEXCore assumes 4 KiB pages ([MEMORY_PAGES.md](MEMORY_PAGES.md)), stated at
  start-up, separately from the APK's 16 KiB alignment.

## 5b. Port the Vulkan compatibility layer whole

Phones often ship Vulkan 1.1 drivers without robustness2 or dynamic rendering. Dragon's Crown Pro PC's layer
(profiles, fallbacks, BC decoder, int64 lowering, compat host shaders, per-profile and per-driver cache folders) moves
as one piece: `dcp_vulkan_compat.h`, `vk_compat_device.*`, `vk_compat_render_pass.h`, `vk_compat_sync.h`,
`vk_host_shader.h`, `bc_decoder.*`, `lower_int64_to_int32.cpp`, then the renderer edits that consult `Compat::Active()`.
Merge `vk_instance.cpp` by hand: keep the port's own fixes (here the Intel Gen9 emulation and Classic Render Pass) and
take Dragon's negotiation. Keep the Modern profile's cache folder unchanged so desktop players keep their caches. Then
generate the host test from Dragon's `vulkan_compat_tests.cpp` and add mutations for every rule.

## 6. Keep the online service untouched

The lobby protocol carries a platform label; adding `Android` there is the only online change needed. Do not change
the server or the protocol for a new platform.

## 7. Package and sign deliberately

- Pin every downloaded input (drivers, FFmpeg, OpenSSL, FEX) by URL and SHA-256, and make the package validator check
  the APK for game data, alignment, fingerprints and the version marker.
- Create the release key outside the repository before the first public APK, pin its certificate digest, and never
  change it: Android refuses updates signed by another key.

## 7b. Before the first full native build

Gradle stops at the first failing source, so whole files can stay uncompiled for ARM64 until `ninja -k 0` runs
([GUEST_ABI.md](GUEST_ABI.md#checking-every-arm64-source-at-once)). Compare `compile_commands.json` with `.ninja_log` to
list them. The errors found that way in this port, and the rule each one gives:

| Error | Cause | Rule |
|---|---|---|
| `DataBase` undeclared in `cache_storage.cpp` | A merged `} // namespace` that closes an anonymous namespace in Dragon closed `Storage` here | Merge whole functions, then count namespace openings and closings |
| `__rdtsc` undeclared | x86 intrinsic in shared timing code | Use the shared counter header (`dcp_cpu.h`: `DcpCpuTicks` with `DcpCpuTickHz`, never a second counter) |
| `void` function returns a value (`RefreshImage`) | Dragon's `bool` result copied without its only consumer | Keep the target port's contract unless its callers need the result |
| `VulkanCompat` undeclared in `dcpgpu.cpp` | Code merged without its include | Port the include with the code |
| `audio_frames.h` not found | A Dragon source taken without the header it shares with `runtime_audio.c` | Port the dependency and switch the desktop file to it |
| `cstdint` not found from `game_boot.c` | A C++-only header included by C | `<stdint.h>`, C++ parts and `extern "C"` under `#ifdef __cplusplus` |
| `InstallFileWriter` unknown | The benchmark taken without the writer | Port the writer and its test |
| `GuestThread` static asserts | Host fields inserted before guest-visible fields | Host-only fields after the guest region; never change the asserts |
| `gregs` in `struct sigcontext` | x86-64 `ucontext` code compiled on ARM64 | Guard host-register code with `defined(__x86_64__)`; take guest state from the guest CPU |
| `IPPROTO_TCP` undeclared | glibc's `<netinet/tcp.h>` pulls in `<netinet/in.h>`, bionic's does not | Include what is used |
| `0xC0000005` in the threaded ring test, only some runs | The consumer read the queued level twice in `a < n ? a : n`; the second, larger value overran its stack buffer | Pass the buffer's size to `audio_ring_take`; copy a shared level to a local before testing it |
| `system_ca_directory` missing | A caller ported without the function | Port the function, and check every TLS client loads it |

A source that only reports a missing header was never checked beyond it: review it again after the header exists.

## 8. Test in layers

Every new group goes into `tools\test.ps1` and, with the same test source, into `tools/build.sh --test`; a list both
need (the Java classes) lives in one file both read. A tool the run lacks is printed as `[skip]` and counted as
skipped. Tests that create scratch repositories or folders work only inside the folder `New-SosTestDirectory` made;
`Remove-SosTestDirectory -ClearReadOnly` clears the read-only attribute Git puts on its objects only for files found
under that validated folder.

1. Host-side scripts without a build: package rules, log collection, native contracts (`android-*` groups).
2. Pure Java logic on a desktop JDK.
3. The first device run with the development package and `tools\android-logs.ps1`.
4. The manual checklist in [TESTING.md](TESTING.md), recorded per device and driver.

Never describe a step as working before the layer that proves it has run.
