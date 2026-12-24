# 0.3.0 release: manual Windows upgrade and the Android package

The release notes of v0.3.0 carry this warning, which `tools/package-release.ps1` copies from the line below into the
`@RECOMPLAUNCHER_UPGRADE@` placeholder of `packaging/release-notes.md`:

> **Windows users upgrading from v0.1.0, v0.1.1 or v0.1.2:** The built-in updater in those versions cannot install v0.3.0. Download the v0.3.0 Windows ZIP from the release page and extract it over your existing installation. Keep your `game`, `user` and `logs` folders; they contain your installed game files, settings, saves and logs. Users of v0.2.0 can update with the built-in updater.

## Android package

`tools/package-release.ps1` does not build the Android package. Build it separately with
`.\tools\build-android.ps1 -Configuration Release -Fex -Gpu`; only an APK signed by the certificate pinned in
`android/release-certificate.txt` is copied to `dist/SonsOfSpartaPC-v0.3.0-android-arm64.apk` with its `.sha256`.
Attach both files to the release by hand. The release certificate is pinned; the keystore and its passwords stay
outside the repository ([docs/android/SIGNING.md](android/SIGNING.md)).

Release builds of 0.3.0 ran the game, with its videos, in sessions of several minutes on one motorola edge 30 (Adreno 642L, Android 14, Turnip, game build 1.00).
The final package must be tried again before it is published. Still untested on any device: Mali GPUs past the first
start, the Vulkan 1.1/1.2 compatibility profiles, SD card and USB storage, and a Pit run played between a phone and
another machine. The online runtimes of Windows, Linux and Android pass the headless `crossplay` group on that phone, in
every host and guest combination; the game is not part of it.

## Vulkan compatibility on PC

The Vulkan 1.1/1.2 compatibility layer is shared by every platform. Vulkan 1.3 drivers keep the previous path and
shader cache folder; older drivers get a `-vk12` or `-vk11` cache folder and the fallbacks listed in
[docs/android/VULKAN.md](android/VULKAN.md). The shader binary, shader metadata and pipeline key versions changed since
v0.2.0, so existing pipeline caches are rebuilt once after the update.

## Launcher language and updates

New installations start in English on every platform. **Settings > Language** offers English, Português (Brasil) and
System language; a language saved by an earlier version is kept, and an installation without a saved language now
starts in English instead of following the system.

On Windows the built-in updater checks free disk space before replacing files and records each update while it runs,
so an update interrupted by a crash or power loss is undone the next time the launcher starts. Its temporary folders
carry their own name and owner mark, and only those are cleaned up.

## Online service

The Android client uses the existing lobby protocol with the platform label `Android`, which the published Worker
accepts. The Worker's admin statistics count Android clients as `Other`.

Android packages built before the Online play correction ignored the saved choice and never started the online client.
Only an APK built after it may be tested or published: compare the build fingerprint of the game log with the one in
`build\android\apk\*.build.txt`.

A Worker deployment is not required for this release. The only Worker change since v0.2.0 lets the dashboard say that
a session was closed while the game was still loading; deploy it to see that detail, with `.\tools\worker.ps1 -DryRun`
first and then `.\tools\worker.ps1`.
