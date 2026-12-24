# Android build

The Android package is built on Windows by `tools\build-android.ps1`. It discovers the Android SDK, a JDK 17 or newer
and Gradle 8.9, and installs missing SDK components (NDK, CMake, platform, build-tools, platform-tools) with the SDK
Manager without administrator rights. `-Check` only reports what is missing and writes nothing.

## Toolchain

Pinned in `android\gradle.properties`:

| Item | Value |
|---|---|
| NDK | `sos.ndkVersion` (30.0.16248370) |
| CMake | `sos.cmakeVersion` (3.30.5) |
| compileSdk / targetSdk | 35 |
| minSdk | 30 (Android 11) |
| Build tools | 35.0.0 |
| Gradle workers | 4 (`org.gradle.workers.max`) |

MSYS2 is needed for the shell steps (OpenSSL, x264, FFmpeg, glslang staging); the script installs the MSYS2 packages it
needs with `pacman` (including `bzip2` for the x264 archive and `pkgconf` for FFmpeg's x264 lookup).

## Commands

```powershell
.\tools\build-android.ps1 -Check                                # prerequisites only
.\tools\build-android.ps1 -Fex -Gpu                             # development APK (arm64-v8a, debug key)
.\tools\build-android.ps1 -Configuration Release -Fex -Gpu      # release APK
.\tools\build-android.ps1 -Configuration Release -Fex -Gpu -RequireSigned -NoDist   # signed release, dist\ untouched
.\tools\build-android-device.ps1                                # signed release copied to a USB device
```

`-Gpu` is mandatory for a runnable package: `android\native\CMakeLists.txt` refuses to configure without the video
core, because the game, the launcher and the online client all need it. `-Gpu` is arm64-v8a only (libadrenotools and
the bundled drivers are ARM64), so the x86-64 development package (`-Abi x86_64`) cannot be built at present.

| Switch | What it adds |
|---|---|
| `-Fex` | Fetches FEX at the pinned commit, applies `android\fex\patches` and builds FEXCore (arm64-v8a only). |
| `-Gpu` | Builds the desktop video core (`gpu\`) for Android, libadrenotools, the seven bundled drivers (downloaded once into `cache\deps`, checked against their SHA-256), the launcher's TRG UI and FFmpeg. |
| `-Clean` | Removes the selected ABI's Gradle and CMake output first. Not needed for normal builds. |

Each run writes a numbered log under `build\logs\build\` and shows a [progress area and report](#build-and-test-reports)
instead of the build output.

### Resuming and caches

Run the same command again after a failure; never `-Clean` to resume. Everything already fetched is reused:

| Input | Kept in | Reused when |
|---|---|---|
| FEX checkout and submodules | `build\android\fex\src` | Always. `build\android\fex\patches.applied` lists the patches already applied, one name and SHA-256 per line; a missing or partial marker means the remaining patches are applied on the next run. A marker naming a patch that differs from `android\fex\patches` stops the build: delete `build\android\fex` to refetch |
| Drivers, FFmpeg, x264 archives | `cache\deps`, `build\android\ffmpeg\work` | The file matches its pinned SHA-256 |
| OpenSSL, FFmpeg builds | `build\android\openssl`, `build\android\ffmpeg\<abi>` | Their stamp file names the same inputs |
| Android dependencies | `third_party\` (`android\deps.txt`) | The `.sos_commit` stamp or the checkout is at the pinned commit |

The scripts run under `Set-StrictMode -Version Latest` in Windows PowerShell 5.1 and PowerShell 7. The bounded
toolchain probes pass their arguments and stop a timed-out probe in a way both shells support. The MSYS2 packages are
installed before OpenSSL is built and again before FFmpeg, so an OpenSSL tree that is already current does not leave
FFmpeg without `bzip2` or `pkg-config`.

### What the native library contains

`libsos_android.so` (CMake target `sos_android`, `android\native\CMakeLists.txt`) links:

- the desktop loader (`src\loader.c`, entered as `sos_loader_main`) and the whole desktop runtime list, with three
  replacements: libScePad is `android\native\runtime_pad_android.c`, the red-zone rewriter is a no-op on arm64
  (`runtime_redzone_android.c`; FEX does not share the guest stack with host signal frames) and audio uses AAudio
  (`SOS_AUDIO_AAUDIO` in `src\runtime_audio.c`);
- the guest CPU interface (`src\guest_cpu*.c*`) with FEXCore on arm64 and the native backend on x86_64;
- the video core as the static library `sos_gpu_android` (`android\native\gpu.cmake`);
- the desktop launcher, online client, trophies and updater pages, drawn with the TRG UI on OpenGL ES 3, plus the
  Android pages `mobile_dialog`, `android_driver_page` and the mobile navigation;
- the Android pieces: JNI bridge, game surface, Vulkan driver loader and probe, AAudio sink, game import.

The Debug APK builds the native code without optimisation, except the installer and controller icon sources
(`installer_sources` in `android\native\CMakeLists.txt`), which get `-O2`: their byte loops made the first-start icon
preparation take 14 to 29 s unoptimised.

The launcher's trg-launcher dependency is fetched at the pin in `gpu\deps.txt` and patched with every file of
`gpu\patches\trg-launcher` in order (`Sync-GpuDependencies`). Every patch is LF, as the repository stores it
(`.gitattributes`), and the chain applies inside a checkout made with `core.autocrlf` `true`, `false` or `input`: `git
apply` matches the checkout's own line endings. The `trg-patches` test group checks that no patch holds a CR, that each
equals its committed blob, and the application under all three settings, in scratch repositories (no Git setting of
the machine is changed). A changed patch changes the fingerprint in `third_party\trg-launcher\.sos_commit`, so the next
build fetches and patches the checkout again; the stamp is never edited by hand.

System libraries: `aaudio`, `android`, `log`, `dl`, `m`, `z`, `EGL`, `GLESv3`, `mediandk` (with FFmpeg) and
`jnigraphics` (`AImageDecoder`, the PNG decoder of trophy images and icons). No SDL library.

All of them are public NDK libraries of the device and are never packaged. `libmediandk.so` (NDK MediaCodec, public
since API 21) is a `DT_NEEDED` of `libsos_android.so` in `-Gpu` builds because FFmpeg's `h264_mediacodec` encoder uses
it. The package check reads the `DT_NEEDED` of every packaged library and accepts only the names in
`tools\_android_package.ps1` and the APK's own libraries, so a new system library goes into both the CMake link line and
that list. The Vulkan drivers in `assets\drivers` are checked against their descriptors instead: they load through
libadrenotools and may name device libraries such as `libhardware.so`.

A rejected package keeps the `-unverified` name. `.\tools\build-android.ps1 -Fex -Gpu -VerifyOnly` (the flags of the
build that made it) runs the same checks on that APK again, builds and downloads nothing, and gives it the final name
when all pass. It checks what the last build produced, not the current sources: after a native, Java, manifest or Gradle
change, build again.

### FFmpeg

`tools\build-ffmpeg-android.sh` builds the FFmpeg release and the x264 revision pinned in `gpu\ffmpeg.txt` (same
versions, URLs and SHA-256 as the desktop) as static libraries: the H.264, HEVC and AAC decoders, the MP4 demuxer, the
file protocol, and the `h264_mediacodec` and `libx264` encoders (`--enable-gpl --enable-libx264 --enable-jni
--enable-mediacodec`) with the `h264_metadata` filter MediaCodec needs for 1080 lines. No network, no other hardware
back end. The script stops unless FFmpeg reports "GPL version 2 or later" and both encoders and the filter are configured. Game videos (AvPlayer), the Remote Play guest's decoding and the host's
encoding use it ([ENCODERS.md](ENCODERS.md)). `libsos_android.so` links x264 after libavcodec, plus `libmediandk`. The
FFmpeg and x264 licenses are copied into the APK.

#### Compilers FFmpeg needs

FFmpeg's configure uses two compilers:

| Option | Value | Used for |
|---|---|---|
| `--cc` / `--cxx` | `clang --target=<triple><api>` from the NDK | Everything linked into the APK |
| `--host-cc` | `/clang64/bin/clang` on Windows; else `clang`, else `gcc` | Configure's build-machine checks (C11) |

Without `--host-cc`, configure runs `gcc`, which the MSYS2 MSYS shell does not have, and stops with `Host compiler
lacks C11 support`. The real error is one line above it in `ffbuild/config.log`: `gcc: command not found`. The host
compiler is chosen before the NDK's `bin` folder is put on `PATH`, so a bare `clang` can never be the NDK one. It is the
CLANG64 toolchain the desktop build already requires (`tools\setup.ps1`); `-Gpu` checks for it before building.
No host program is built with these options (no hardcoded tables, no documentation tools). x264 needs no host compiler.

FFmpeg writes component switches such as `CONFIG_LIBX264_ENCODER` to `config_components.h`, not `config.h`.

The FFmpeg step keeps only its two source archives between runs, so it rebuilds x264 along with FFmpeg after a
failure. OpenSSL, FEX and the other dependencies are not rebuilt.

## Resuming after native compile errors

Once CMake is configured, fix the sources and let Ninja continue where it stopped: it recompiles only the changed and
not yet compiled sources, and `-k 0` reports every failing source instead of the first.

```powershell
$build = (Get-ChildItem build\android\cxx\Debug\*\arm64-v8a)[0].FullName
& "$env:LOCALAPPDATA\Android\Sdk\cmake\3.30.5\bin\ninja.exe" -C $build -k 0 -j 4 sos_android
.\tools\build-android.ps1 -Fex -Gpu
```

The second command packages the APK through Gradle on the same CMake tree; nothing is cleaned.

## Unresolved symbols at link time

`libsos_android.so` is linked with `--no-undefined` and `--error-limit=0`, so a failed link lists every missing symbol.
Without linking, from objects already built:

```powershell
.\tools\android-link-audit.ps1
```

It replays the link edge of `build.ninja` with `llvm-nm`: the objects, the archive members they pull in and the exports
of the NDK libraries. It reports on the objects as they are; after changing sources, build them first.

## Outputs

| File | When |
|---|---|
| `build\android\apk\sons-of-sparta-pc-android-<abi>-debug.apk` | Debug builds |
| `build\android\apk\sons-of-sparta-pc-android-arm64-v8a-release.apk` | Release builds signed with the release key |
| `build\android\apk\sons-of-sparta-pc-android-arm64-v8a-release-unsigned.apk` | Release builds without signing properties |
| `dist\SonsOfSpartaPC-v0.3.0-android-arm64.apk` and `.sha256` | Only an arm64-v8a `-Fex -Gpu` Release signed by the certificate pinned in `android\release-certificate.txt` |

Every APK gets a `.build.txt` with its build fingerprint and SHA-256. The script checks the 16 KiB alignment, the ELF
machine of every library, that the Java code and the native library carry the same build fingerprint, that the native
library's `SOS_PORT_VERSION=` marker equals the CMake version, and that no game data is packaged.

## Release identity and signing

No key is in the repository. A Release is signed only when the four Gradle properties `sosReleaseStoreFile`,
`sosReleaseStorePassword`, `sosReleaseKeyAlias` and `sosReleaseKeyPassword` are given from outside the repository,
for example in `%USERPROFILE%\.gradle\gradle.properties`.

The release key exists and its certificate is pinned. The steps that made it, for reference:

1. Create the keystore outside the repository:
   `keytool -genkeypair -v -storetype PKCS12 -keystore <path>\sons-of-sparta-release.jks -alias sos -keyalg RSA -keysize 4096 -validity 10000`
2. Put the four properties in `%USERPROFILE%\.gradle\gradle.properties`.
3. Read the certificate digest (`keytool -list -v -keystore <path>\sons-of-sparta-release.jks -alias sos`, the
   `SHA256:` line without colons) and add it to `android\release-certificate.txt`.

Every later release must be signed with the same key, or Android refuses the update over an installed copy. Keep a
backup of the keystore and its passwords; a lost key means users must uninstall (losing app data) to update. The full
procedure, with the exact commands and the checks the build makes, is in [SIGNING.md](SIGNING.md).

`-RequireSigned` (arm64-v8a Release) turns a missing or wrong signature into a failure: before anything is compiled the
script checks that the four properties are set, that the keystore exists outside the repository, that the passwords open
the key and that its certificate is the one pinned in `android\release-certificate.txt` (with the JDK's `keytool`,
passwords passed through the environment); after the build it requires `apksigner` to verify that certificate. Add
`-Check` to run only this check. Without the key, `-RequireSigned` fails by design.

`-NoDist` leaves `dist\` untouched. Without it, a Release build that is not public (for example unsigned) removes the
public APK of the same version from `dist\`.

## Build and test reports

`build.ps1`, `build-android.ps1`, `build-android-device.ps1` and `test.ps1` print a progress area (stage, running item,
elapsed time, passed and failed) and end with one report. Their output goes to log files while it is produced.

| Command | What runs |
| --- | --- |
| `.\tools\test.ps1` | the current development focus (Android, launcher, validation and packaging groups) |
| `.\tools\test.ps1 -Full` | every Windows test group |
| `.\tools\test.ps1 -AndroidTests` | the Android test groups |
| `.\tools\test.ps1 -AndroidAll` | Android prerequisites and tests, the ARM64 Debug `+GPU` and `+FEX+GPU` builds, the signed ARM64 release (`-RequireSigned -NoDist`) and the validation of its APK |
| `.\tools\test.ps1 -All` | the incremental Windows build, the Linux build and tests through WSL, the full Windows tests and the Android validation |
| `.\tools\test.ps1 -ValidationReport` | the validation report's own tests, on synthetic steps |
| `.\tools\build.ps1` | the incremental Windows build |
| `.\tools\build.ps1 -Linux` | the Linux build in `UbuntuBuild`, started from PowerShell |
| `.\tools\build.ps1 -Android` | the signed ARM64 Release with FEX and the video core (`-RequireSigned -NoDist`) and the validation of its APK |
| `.\tools\build.ps1 -All` | the three builds above, one report, the host dependencies checked first (`-Windows`, `-Linux` and `-Android` pick platforms; `-Clean` applies to Windows and Linux; `-FailFast` stops at the first failure) |
| `.\tools\test.ps1 -Linux [-Filter NAME]` | the Linux headless gate, or only the Linux suites with these names (wildcards allowed) |
| `.\tools\test.ps1 -AndroidTests -Filter NAME` | the Android groups, or the FEX programs of a feature (`native-hooks`, `cheats`, `skip-dialogue`, `reveal-full-map`, ...) on the device; `android-fex` runs them all |
| `.\tools\test.ps1 -Full -Linux -AndroidTests` | the Windows, Linux and Android tests, one report (`-Serial` picks the device) |
| `bash tools/build.sh --validate-all` | on Linux: the build and the tests, with one report; Android packages are built on Windows only |

The platform switches run each step once, in the order Windows, Linux, Android, and report it under its platform. A missing
`UbuntuBuild`, release key or Android prerequisite blocks only the steps that need it and fails the run; a filter that matches
nothing on a platform fails that step instead of passing. `.\tools\android-logs.ps1` collects the app and device logs after a
test on the phone.

The ARM64 Debug builds without `-Gpu` (with and without `-Fex`) and the x86-64 Debug build are listed in the
`-AndroidAll` report as **SKIPPED** with the reason: the native library cannot be built without the video core, and
`-Gpu` is arm64-v8a only. `-SkipLinux` leaves the WSL steps out of `-All`; without the WSL distribution `UbuntuBuild`, they are reported as
blocked.

`-AndroidAll` and `-All` need no device and copy, install or start nothing. A failed step does not stop the ones that
do not depend on it; what depends on it is reported as blocked. An APK counts only when the build that just ran wrote
it. Each step ends as PASS, FAIL, CRASH, TIMEOUT, SKIPPED, BLOCKED or INTERRUPTED. The exit code is 0 when everything
passed, 1 for a failure or an interruption and 2 for an incomplete run.

The file to attach or share is **`build\logs\validation\latest\summary.txt`**. Each run also keeps its own
`build\logs\validation\run_NNN` folder with `validation.log` (everything), `summary.txt`, `summary.json` and one log per
step; earlier runs are never overwritten. Passwords, tokens and keystore properties are masked in these files.

`-Verbose` (`--verbose` with `tools/build.sh`) prints the full output in the terminal. With the `CI` variable set, a
single build or test script is not captured. A step that times out or is interrupted stops only the processes that run
started (WSL included); nothing else is closed.

## Build and copy to a device

One command builds the signed release APK (incremental, FEXCore and video core), validates it and copies it to the
device connected over USB:

```powershell
.\tools\build-android-device.ps1
.\tools\build-android-device.ps1 -CopyOnly
.\tools\build-android-device.ps1 -Serial SERIAL
.\tools\build-android-device.ps1 -Destination /sdcard/Download/other-name.apk
```

- **Device.** USB debugging must be on and accepted on the device. With one authorized USB device it is used
  automatically; with several you pick a number (`-Serial` skips the question). Emulators and wireless connections are
  ignored, and a device that cannot run arm64-v8a or is older than Android API 30 is refused before the build.
- **Build.** It runs `build-android.ps1 -Configuration Release -Fex -Gpu -RequireSigned -NoDist` in the same PowerShell
  (5.1 or 7), so the official APK and `.sha256` in `dist\` are not replaced or removed and the version does not change.
  It needs the release key ([Release identity and signing](#release-identity-and-signing)).
- **Validation.** Only `build\android\apk\sons-of-sparta-pc-android-arm64-v8a-release.apk` is copied: it must match its
  `.build.txt`, carry the pinned certificate (also compared with the official APK of the current version when it is in
  `dist\`), application ID `io.github.sonsofspartapc`, arm64-v8a only, FEXCore, the video core and its build
  fingerprint. After a build it must be that build's APK. `-CopyOnly` skips the build and needs no key, but still
  refuses an APK that is old, unsigned or not signed by the pinned certificate.
- **Copy.** The default destination is `/sdcard/Download/SonsOfSpartaPC-test.apk`; any other must be an `.apk` under
  `/sdcard/`, outside `/sdcard/Android`. The file is pushed under a temporary name and renamed once its SHA-256 matches
  on the device. The destination itself is then checked (regular file, size, SHA-256, resolved path, active Android
  user); until it passes, an earlier copy is kept aside and put back on failure. A file that the media index attributes
  to another application is not overwritten.
- **Visibility.** A file written by `adb` can stay pending in Android's media index, which hides it from file managers.
  The script asks Android to scan the file, publishes its own entry if it is still pending, and reads the index back.
  When the index does not confirm the file, it says so instead of reporting it as visible.
- **Install.** Nothing is installed, started or uninstalled. Open the Downloads folder on the device and install the
  APK yourself; signed with the same key, it updates the installed app and keeps its saves.

The `android-device` test group covers these rules with a simulated `adb` and media index; no real device has been
used to validate them yet. The device and transfer logic is in `tools\_android_device.ps1` and the signing check in
`tools\_android_signing.ps1`.

## Install and logs

```powershell
adb install -r build\android\apk\sons-of-sparta-pc-android-arm64-v8a-debug.apk
.\tools\android-logs.ps1
```

`tools\android-logs.ps1` is read-only on the device and works with the Release (`io.github.sonsofspartapc`), Debug
(`.dev`) and x86-64 (`.dev.x86_64`) packages, whether or not the game is running. One installed package is selected
automatically; several are offered as a numbered list with configuration, version, ABI and running processes (Enter
collects all), and `-Package <id>` names one without asking. It collects the numbered session logs
(`sos_android_NNN.log`) from the first place that has them: `run-as` (Debug packages only), the app's copy in
`Android/data/<package>/files/logs`, then the optional copy in `Download/SonsOfSpartaPC/Logs/<package>/`. It also
collects logs exported with "Export diagnostic log", the app's logcat, crash-buffer entries, exit records, the system's
crash reports for the package (`dumpsys dropbox`), the GPU driver records, and diagnostic images (Debug only), into
`build\logs\android\android_NNN`, plus an `android_NNN.zip` of it. A file counts only when it was read whole; what
arrived of a broken read is kept as `.partial`. It finds `adb` the way the build finds the SDK (`Get-AndroidSdk` in
`tools\_common.ps1`: `ANDROID_HOME`, `ANDROID_SDK_ROOT`, the Android Studio default), then on `PATH`, so `adb` itself
need not be on `PATH`. Release log copies are described in [DIAGNOSTICS.md](DIAGNOSTICS.md#release-log-copies).
