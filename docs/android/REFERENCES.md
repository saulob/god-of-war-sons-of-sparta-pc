# Android references

## Dragon's Crown Pro PC (primary source)

Guest CPU: `guest_cpu.h`, the FEX and native backends and the native backend's registration in `CMakeLists.txt` come from
Dragon. Dragon has no typed guest thunks, CPU compatibility patches, thread destructor hook or pthread cleanup list, so
those are handled by this port's own code ([GUEST_ABI.md](GUEST_ABI.md)).

The author's own port, GPL-2.0-or-later, at https://github.com/saulob/dragons-crown-pro-pc. Its Android
infrastructure, including the driver work prepared for its 2.1.0, was reused directly and adapted:

| Area | Files here | Adaptation |
|---|---|---|
| Gradle project, manifest, Java launcher shell | `android\app\` | Package `io.github.sonsofspartapc`, SoS names and icons; Share Device Diagnostics and the Comms Wheel removed (no SoS service for them); the touch menu's Options entry became **Online menu** and a **Cheats** entry was added |
| JNI bridge | `android\native\jni_bridge.cpp` | SoS namespaces and macros, `SOS_PORT_VERSION` marker, launcher wrappers; Comms Wheel, game snapshot and Direct Touch exports removed |
| Game surface, AAudio sink, touch screen, pad ownership | `android\native\game_surface*`, `aaudio_sink.c`, `dcp_touchscreen.c`, `dcp_pad_owner.c`, `dcp_pad_assign.c` | Unchanged apart from names |
| Pad adapter | `android\native\runtime_pad_android.c` | Rewritten on Dragon's adapter with SoS's pad rules: remote Pit pad, Skip Dialogue observer, viewer and overlay neutral pad, pad kind |
| Vulkan loader, probe, driver policy and selector | `android\native\vulkan_*`, `launcher\android_driver_catalog.h`, Java `Driver*` classes | Unchanged apart from names; the same seven driver pins and GPU Memory Mode (`TurnipDebugFlags`, `PlanMemory`) of Dragon 2.1.0; Dragon's PanVK device name rule (Mali model from `PanVK-G715 MC11`) |
| Game installation | `android\native\game_import.cpp`, `install_session.cpp`, `GameImporter.java` | SoS build identity (`CUSA57767` 1.00/1.01), desktop SoS installer |
| Reading a picked PKG through its descriptor (`Package::OpenDescriptor`, `InstallPackageDescriptor`, `PickedDescriptor`) and its test (`TestDescriptors` in `tests/android_install_tests.cpp`) | `launcher\pkg_extract.*`, `launcher\game_install.*`, `launcher\launcher.cpp`, `android\native\install_session.cpp`, `install_benchmark.cpp`, `tests\install_tests.cpp` | Same `pread` reader, `fstat`/`dup` and `name` in messages, on SoS's own installer; the test also reproduces the device's `EACCES` by reopening `/proc/self/fd/N` of an unreadable file |
| Launcher host | `android\native\launcher_host_android.cpp`, `launcher\launcher.cpp` Android rows | SoS pages and settings |
| Build and packaging | `tools\build-android.ps1`, `_android_package.ps1`, `_android_verify.ps1`, `build-openssl-android.sh`, `build-turnip-android.sh`, `android\fex\` | SoS names, FFmpeg step added; the checks moved to their own file so `-VerifyOnly` runs them too |
| Bounded process helper for the compiler probes (`Invoke-BoundedProcess`) and its tests | `tools\_android_package.ps1`, `tests\android\android_package_tests.ps1` | Unchanged |
| Package tests for port version, launcher icons, network permission and video core identity | `tests\android\android_package_tests.ps1` | SoS names and icon source; the identity fixture that compiles with the NDK is left out, so the group compiles nothing |
| Log collection | `tools\android-logs.ps1`, `_android_logs.ps1`, `_android_adb.ps1`, `tests\android\android_logs_tests.ps1` | Taken from Dragon's newest tree with a three-way merge (Release and Debug packages, numbered choice, exec-out exit marker, `.partial` reads, credential redaction, Android/data and Download copies, dropbox crash reports, driver records, archive); only SoS package ids, log, export and diagnostic image names and the Download folder differ. The entry-point test against a fake `adb` stays SoS's own |
| Release log copies | `LogCopy.java`, `LogCopies.java`, the log copy switch of `DevLauncherActivity`, `nativeScrubLog` in `jni_bridge.cpp` | Taken from Dragon; the JNI lives in `jni_bridge.cpp` (Dragon: `launcher_host_android.cpp`), and `GatherPrivateFacts` also reads the online identity token of `sos_online_identity.ini` (read only) so the copies never carry it. Dragon's chat-line filter is left out: SoS has no chat |
| FEX patches, flags, probe, Turnip and OpenSSL scripts, Gradle settings | `android\fex\*`, `build-turnip-android.sh`, `build-openssl-android.sh`, `android\build.gradle`, `settings.gradle`, `gradle.properties`, `android\deps.txt` | Identical after renaming |
| Tests | `tests\android\*` | SoS identities; `android_native_tests.ps1` added; Dragon's video core source check reused |
| Vulkan 1.1/1.2 compatibility layer (commits `6b94bdf`, `f453312` and later working-tree pieces: driver cache namespace, runtime record) | `gpu\shim\dcp_vulkan_compat.h`, `vk_compat_device.*`, `vk_compat_render_pass.h`, `vk_compat_sync.h`, `vk_host_shader.h`, `bc_decoder.*`, `lower_int64_to_int32.cpp`, renderer and shader recompiler edits, `tests\vulkan_compat_tests.cpp`, `tools\test_vulkan_compat.ps1` | `SOS_` environment names, resident arenas instead of committed ones, Intel Gen9 emulation kept, no pre-rotation |
| Device report (`DeviceReport.java`) | `DeviceReport.java`, Recovery tools button | Manual share only: no queue, no id, no upload; masking and bounds added |
| AudioOut conversion and the AAudio ring (`src/audio_frames.h`, `tests/audio_frames_tests.c`) | `src\audio_frames.h`, `src\runtime_audio.c`, `tests\audio_frames_tests.c` | Unchanged apart from the guard name; `runtime_audio.c` uses it on every platform as Dragon's does |
| PNG decoding library (`target_link_libraries(... jnigraphics)`, `android/native/gpu.cmake`) | `android\native\gpu.cmake` | Same link line |
| Installer direct file writer (`WriteAllWith`, `InstallFileWriter` in `pkg_extract.*`) and its test (`tests/pkg_extract_tests.cpp`) | `launcher\install_file_writer.cpp`, `launcher\pkg_extract.h`, `tests\android_parity_tests.cpp` | A file of its own: SoS's installer writes through `installfs::OutputFile`, the writer only serves the storage benchmark |
| Android CA directory (`system_ca_directory`, `LoadCaDirectory` in `src/net/`) and its test (`tests/net_tests.cpp`) | `src\net\websocket.*`, `src\net\websocket_posix.cpp`, `src\online\websocket_posix.cpp`, `tests\android_parity_tests.cpp` | `SSL_CTX_load_verify_locations` per file instead of `SSL_CTX_load_verify_file`, which OpenSSL 1.1 lacks (the desktop Linux build uses the build system's OpenSSL); the online client, which Dragon does not have, gets the same directory |
| Header organisation for C callers (`runtime_online.h`) | `src\runtime_online.h` | Same `<stdint.h>` and `__cplusplus` guards |
| Driver manager of commit `c89118c`: device recommendation (`DriverRecommendation.java`), fatal GPU stop record, picture ratings, `last_presented` record, kill detection, import answer naming the new package, `PadAxis` | Java `Driver*`, `VulkanDriverStore`, `SessionOutcome`, `PadAxis`, `LauncherActivity`, `NativeBridge`, `jni_bridge.cpp`, `vulkan_driver.*`, `vulkan_driver_policy.h`, `launcher\android_driver_catalog.h`, `android_gpu_record.h`, `gpu\shim\common\assert.cpp`, the GPU Driver rows of `launcher\launcher.cpp`, `tests\android\DriverStoreTests.java` | Taken whole apart from names. The realme RMX3630 rule's evidence says it came from Dragon on the same video core. The GPU Driver rows stay in SoS's own Display page (no mobile driver dialog); the graphics diagnostics request is not offered, as SoS has no pixel diagnostics to consume it |
| On-screen controller Off / On (commit `a0314c2`) | `TouchSettings`, `TouchMenu`, `GameActivity`, `AndroidText`, `runtime_pad_android.c`, `launcher\on_screen_controller.h`, Controls page, `tests\android\TouchControlsTests.java` | No Direct Touch (Dragon only); the launcher saves over the game screen's current file instead of a cached copy, and reloads it when the game screen changed it |
| Mali depth-stencil pipeline rule and first-pipeline milestones (commit `ca68e67`) | `vk_graphics_pipeline.cpp` | SoS chooses the state in the pipeline itself (no `ChoosePipelineState`), so the rule is written there |
| Adreno fault handling (commit `3106eaa`): Int64-free fault shader, bounded fault report, deferred faults, atomic fault bits with the guest address limit (`emit_spirv_bda.*`), cleared fault buffer, clearer allocation failures | `fault_manager.*`, `fault_report.h`, `range_set.h`, `fault_buffer_process.comp`, `emit_spirv_bda.*`, `spirv_emit_context.cpp`, `profile.h`, `buffer_cache.*`, `buffer.cpp`, `vk_rasterizer.cpp`, `tests\vulkan_compat_tests.cpp` | SoS's resident arenas keep their own allocation path; `ShaderBinaryVersion` is 12 here |
| Game Storage (Dragon working tree: `game_storage.*`, `android_storage_page.*`, `install_lock.*`, `StorageVolumes.java`, `android_storage_tests.cpp`, `GameStorageTests.java`, the page test, installer recovery) | Same names under `launcher\`, `android\native\`, Java and `tests\` | `.sos-` marker and staging names; the two builds of this game, so an update and its base share a location; an existing `files/game` installation used in place; the SoS installer and launcher |
| Android host model test (`tests/android_host_model_tests.cpp`) | `tests\android_host_model_tests.cpp`, `tools\test_android_parity.ps1` | Without the committed arena, trophy sound and driver dialog cases (SoS keeps resident arenas and the Display rows; its AAudio chime is in `tests\android_link_tests.cpp`) |
| Driver display names `Turnip Faux123`, `PanVK Faux123` | `android\drivers\*.txt` | Unchanged ids, so a saved choice keeps working |

Taken later from Dragon's newest tree (implemented and statically validated, not compiled):

| Dragon component | SoS file | Adaptation |
|---|---|---|
| Mobile launcher: trg-launcher patches `0020` to `0023` | `gpu\patches\trg-launcher\0022` to `0027` | Renumbered after SoS's own `0018` to `0021`. In `0025-mobile-layout` the segmented grid keeps SoS's `PushAccent(theme(), scale_)` and the sponsor card SoS's sponsor colours; in `0026-mobile-refinement` the card centring and the PLAY label keep SoS's `Col(t.sponsor_link)` and `Col(t.on_action)`. Code the two patches add also uses SoS's API: `PushAccent(theme(), scale_)` with `PopAccent()`, `SponsorButton` with the theme, the theme's sponsor colours, and the action colours and edge on the selected page of the bottom bar and its sheet. `tools\test_trg_patches.ps1` applies the chain to the pinned commit and checks the patched `launcher.cpp` |
| `mobile_dialog`, `mobile_nav`, `android_driver_page` | `launcher\` | `mobile_nav` maps SoS's pages to Play, Settings (Display, Graphics, Gameplay, Controls), Online (Online, Leaderboards) and More (Cheats, Trophies, Bug Report, About, Quit); the driver page replaces SoS's earlier inline GPU Driver rows, so there is one driver policy and one page; the device recommendation names the game its evidence came from |
| Dp-based launcher scale, system font scale (0.85 to 1.3), `fullUser`, `onConfigurationChanged` | `launcher_host_android.cpp`, `LauncherActivity.java`, manifest | None |
| Pixel diagnostics (`dcp_pixel_diag.h`, `vk_pixel_diag.*`) and **Capture next start** | `gpu\shim`, `gpu\shadps4\video_core\renderer_vulkan` | Variable `SOS_PIXEL_DIAG`, images `sos_diag_<session>_s<n>_<stage>.png` (the names `tools\android-logs.ps1` already collects); the present geometry line replaces Dragon's pre-rotation summary; the image folder is set by the shared loader on every platform; no `pixel_diagnostics` settings line (Android has only the one-start request) |
| Release-build optimisation of the installer sources in the Debug APK | `android\native\CMakeLists.txt` | The controller icon sources are added to the list |
| Issue #84 chain: render target feedback snapshots, rect and quad tessellation corners, clip distance forwarding, discard serialization, the opt-in quad-list geometry and indexed triangles routes, `dcp_issue84_diag.h`, NaN-safe float min/max/med3/clamp (shadPS4 #5257, `emit_spirv_nan_safe.h`) | `gpu\shadps4`, `gpu\shim`, `tests\issue84_tests.cpp` | Variables `SOS_QUAD_LIST_ROUTE=geometry|triangles` and `SOS_ISSUE84_DIAG=1`; on Android the launcher's **Quad Rendering** (`quad_list_route` in `sons_of_sparta.ini`); off by default, as in Dragon; shader binary version 13, shader meta version 10 and pipeline key version 9 (old caches rebuilt) |
| Swapchain pre-rotation (`ChoosePreTransform`, `SwapchainImageSize`, `OrientRegion`, `OrientPoint`, `SuboptimalNeedsRecreate`, the sirit pre-rotate pass, `OrientDrawData`) | `gpu\shim\dcp_present.h`, `vk_swapchain.*`, `vk_presenter.*`, `gpu\shim\dcp_overlay.*` | The pass samples either the game frame or the Remote Play picture (the guest's stream image gains a sampled view); the ultrawide side mask is laid out upright and turned; pixel diagnostics log the transform and read the real image size; the touch area gets the upright size; acquire and present share one suboptimal filter |
| GPU shader harness `tests\vulkan_compat_gpu_tests.cpp` and `tests\shaders\compat_*` | `tests\`, `tools\test_vulkan_compat_gpu.ps1`, `tests\vulkan_compat_gpu_tests.sh` | Built by a script instead of a CMake target, against the product build's sirit; `SOS_VULKAN_TEST_NO_VALIDATION`; skipped parts are reported as skipped |
| Uncaught C++ exception type in the crash report (`cxx_exception_type.h`, commit `7959b09`) | `src\cxx_exception_type.h`, `src\crash_guard.c` | Added to SoS's own crash guard line instead of Dragon's loader filter; Linux needs nothing (the C++ runtime's terminate handler names the type) |
| `MobileContentDialog` (Dragon working tree) | `launcher\mobile_dialog.*` | None; `mobile_dialog` is otherwise identical to Dragon's |
| Validation runs and compact build and test output (commits `e4d9cac`, `37be299`): progress area, `run_NNN` and `latest`, statuses, result markers, masking, owned process trees and WSL processes, `-Full`, `-AndroidTests`, `-AndroidAll`, `-All`, `-ValidationReport`, `--validate-all` | `tools\_validation.ps1`, `_validation_project.ps1`, `_validation.sh`, `_test_runner.ps1`, `build.ps1`, `test.ps1`, `tools/build.sh` | Sons groups and focus list; Android configurations that cannot be built (no `-Gpu`, x86-64) reported as skipped; the Windows runner keeps one result per group, so Dragon's `Add-FailedRow` is not needed |
| Signed device deploy (`build-android-device.ps1`, `-RequireSigned`, `-NoDist`) | `tools\build-android-device.ps1`, `_android_device.ps1`, `_android_signing.ps1`, `build-android.ps1` | Application ID, APK names, `sos*` Gradle properties and the Sons pinned certificate file |
| One allocation per read and an exception boundary on the save integrity C entry points (commit `7959b09`) | `launcher\save_integrity.cpp` | Applied to SoS's save lineage; Dragon's character integrity is not part of SoS |
| Controller identity in the launcher input log, unmapped joysticks (commit `05bb9c6`) | `launcher\launcher_input.h`, `launcher\host.cpp` | Added to SoS's existing `InputTelemetry` instead of Dragon's `InputLog` |
| Immersive system bars and the optional settings button (commit `3ae4dfb`): `ImmersiveBars.java`, `showImmersive` for every game dialog, `navigation_mode` in the log, **Show Settings Button** in the touch menu and on the launcher's Controls page | `android\app\...\GameActivity.java`, `ImmersiveBars.java`, `TouchMenu.java`, `TouchLayout.java`, `TouchControllerOverlay.java`, `TouchSettings.java`, `AndroidText.java`, `launcher\on_screen_controller.h`, `launcher\launcher.cpp` | Kept SoS's file-timestamp reload and save-over-current rule instead of Dragon's per-frame reload; no L3 + R3 Options shortcut (that pair is SoS's online menu); no Direct Touch |

Not reused, with the reason:

| Dragon component | Why not |
|---|---|
| Null presenter | SoS's presenter already skips presenting without a surface (`CanPresent`) |
| Committed buffer arenas | SoS's fully resident arenas already avoid sparse binding |
| Device report upload, session statistics | Need a server endpoint; SoS shares the report by hand instead ([DIAGNOSTICS.md](DIAGNOSTICS.md)) |
| Silent `SoundPlayer` on Android (`DCP_TROPHY_AUDIO 0` in `src/trophies/trophy_sound.h`) | SoS keeps the trophy chime: it plays through the AAudio sink |
| Input focus and touch release | Dragon has no `dcpgpu_input_focus` or `dcpgpu_touch_release`; they follow SoS's own `gpu\shim\window.cpp` |
| Comms Wheel, Direct Touch, character highlight, exit chord | Patches of Dragon's Crown's own code (an absolute touch pointer for its cursor, its party unit tick and greeting balloon); God of War: Sons of Sparta has no cursor or comms wheel |
| Portuguese table of the launcher (`pt_br` TSV) | Ported: `localization\pt_br_ui_text.inc` (Dragon rows whose English text the port shows, then the port's own rows), parsed and looked up as Dragon's `ui_text.cpp` does; `launcher_language` replaces Dragon's tie to the game's text language, since this game keeps its own |
| Dragon's boot tables and loader check | SoS has its own loader; the check runs the SoS loader's `--check-imports` |
| Dragon's Android parity tests over its loader installers, Options rows, Boss Battle and online services | They read Dragon's `game_patches_android.c` and loader features; SoS's equivalents are in `android_native_tests.ps1` |
| NDK-compiled video core identity fixture | `android-package` compiles nothing; the built library's identity is read from the APK |

### Kept different on purpose

Everything else matches Dragon's newest tree once names are replaced. The remaining differences:

| Difference | Why |
|---|---|
| `Invoke-Logged`, `Get-PinnedDownload`, `Test-PortVersionMarker`, `Sync-AndroidDependencies` live in `_android_package.ps1`, not `_common.ps1` | SoS's `_common.ps1` is the desktop helper file shared with other tools. `Get-AndroidSdk`, `Get-FileSha256` and `Test-Sha256` are in `_common.ps1`, as in Dragon: `android-logs.ps1` loads only `_common.ps1`, `_android_logs.ps1` and `_android_adb.ps1`, and failed with `Get-AndroidSdk` not recognized while they were in `_android_package.ps1` |
| FFmpeg step, `bzip2` and `pkgconf` MSYS2 packages, CLANG64 `clang` as `--host-cc` (the compiler `tools\build-ffmpeg.sh` uses on desktop), `sos.ffmpegPrefix`, FFmpeg notices | Game videos, the Remote Play guest and the Android host need FFmpeg; Dragon has no video |
| `-VerifyOnly` and `_android_verify.ps1` | Dragon has no way to check an existing APK; the name follows `tools\package.ps1 -VerifyOnly` |
| `libmediandk.so` allowed, `NEEDED` checked in every packaged library, FFmpeg and x264 licenses required | Dragon has no FFmpeg on Android and checks its main library only |
| `Get-GameDataEntries` patterns | SoS's game data names (PS4 files, `CUSA` id, Unity/IL2CPP data) |
| `Start-BuildLog`/`Close-BuildLog`, `java -XX:-UsePerfData` | SoS's build log helpers; no JVM performance files in the temporary folder |
| Icon derived from `android\app\branding\android-sos-icon-original.png`, reduced into its dark border before Dragon's generator steps; no home background | SoS branding; no SoS home background art |
| `runtime_redzone_android.c`, `game_boot.h`, `launcher_host_android.h`; no `game_patches_android.*`, `game_settings_android.*`, `game_loader_check.c` | SoS's runtime and launcher layout against Dragon's game tables |
| `GpuRecord.java` (the Vulkan device a run opened); no `SessionStats.java` | The SoS launcher reads the run's GPU record; Dragon's run statistics belong with its report upload (see above) |
| `DcpCpuTickHz` on x86-64 returns `runtime_tsc_frequency()` instead of Dragon's nominal 3 GHz | The runtime already calibrates the TSC for the guest, so the write log's ages are measured with the counter that stamped them |
| `RefreshImage` returns `void` | Dragon's `bool` result only drives its character highlight |
| Boot heartbeat reads `dcpgpu_frame_counts` | SoS has no `DcpPresentCounts`; the JNI bridge already uses the same call |
| `src\runtime_signal.c`, `GuestThread`'s guest-visible fields | Dragon's game uses neither guest signals nor a guest-read pthread handle; the ARM64 rules are this port's own ([GUEST_ABI.md](GUEST_ABI.md)) |
| `android\native\openssl_symbols_android.cpp` | SoS's online client loads libssl at run time on Linux; Dragon's calls OpenSSL directly |

## Other references

| Project | Use | License |
|---|---|---|
| FEX-Emu/FEX at `f2b679f6028ce1c38875233aecfcf5d3f8ebecec` (`tools\build-android.ps1`) with `android\fex\patches` | FEXCore, linked into `libsos_android.so` | MIT |
| shadPS4 | Origin of the desktop video core used on Android | GPL-2.0-or-later |
| libadrenotools | Loading bundled and imported drivers | BSD-2-Clause |
| Mesa Turnip / PanVK builds | Bundled drivers, see `android\licenses\drivers\` | MIT and others, per notice |
| FFmpeg (pin in `gpu\ffmpeg.txt`) | Decoders for game videos and the Remote Play guest; MediaCodec and x264 encoders for the host | GPL-2.0-or-later as built for Android (x264 linked) |
| x264 (pin in `gpu\ffmpeg.txt`) | Software H.264 encoder for hosting | GPL-2.0-or-later |
| OpenSSL | TLS and crypto, as on Linux | Apache-2.0 |

Every bundled third-party component and its notice is listed in `android\THIRD_PARTY_NOTICES.md` and copied into the
APK by the Gradle licenses task.
