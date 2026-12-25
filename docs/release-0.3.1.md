# 0.3.1 release: manual Windows upgrade, Android package and online service

The release notes of v0.3.1 carry this warning, which `tools/package-release.ps1` copies from the line below into the
`@RECOMPLAUNCHER_UPGRADE@` placeholder of `packaging/release-notes.md`:

> **Windows users upgrading from v0.1.0, v0.1.1 or v0.1.2:** The built-in updater in those versions cannot install v0.3.1. Download the v0.3.1 Windows ZIP from the release page and extract it over your existing installation. Keep your `game`, `user` and `logs` folders; they contain your installed game files, settings, saves and logs. Users of v0.2.0 and v0.3.0 can update with the built-in updater.

## Android package

`tools/package-release.ps1` does not build the Android package and stops when `dist` has none, or one older than the
sources. Build it first with `.\tools\build-android.ps1 -Configuration Release -Fex -Gpu -RequireSigned`; only an APK signed
by the certificate pinned in `android/release-certificate.txt` is copied to
`dist/SonsOfSpartaPC-v0.3.1-android-arm64.apk` with its `.sha256`. The application ID and the certificate are those of
v0.3.0 and the versionCode is 301, so it installs over v0.3.0 and keeps the saves.

`-Fex` is required: `android/fex/patches/fex-0006-suspend-check-on-conditional-back-edges.patch` is part of the freeze correction and is
compiled into FEXCore. A FEXCore built before it is rebuilt by that command, and a build that finds one without the patch stops.

The freeze correction has not run on the devices of the reports. Before publishing, play the tutorial on a phone with the
final APK and compare the frame rate of the same scene with v0.3.0: the cost of the new checks in translated code is not measured.

## Graphics memory

Above 1920 x 1080 the graphics heap and the direct memory of the game grow with the render target. 720p and Native
(1080p) keep the size of v0.3.0. Saves, settings and shader caches keep their formats.

## Online service

The online protocol (17) and the lobby protocol (1) are those of v0.3.0, so both versions play together.

**A Worker deployment is required before this release is published.** The one released with v0.3.0 refuses the log name of
an Android session (`sos_android_NNN.log`), so no Bug Report of the app can be stored. Deploy with
`.\tools\worker.ps1 -DryRun` first and then `.\tools\worker.ps1`; afterwards `/health/lobby` reports `worker_build`
`2026-12-25-sos-android-reports`.

No manual migration: the reports already stored are classified again in small batches after the start. v0.2.0 and v0.3.0
keep working with the new Worker, and reports from the app of v0.3.0 are accepted too.
