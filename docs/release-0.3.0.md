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
start, the Vulkan 1.1/1.2 compatibility profiles, SD card and USB storage. Co-op was played between a Windows PC and that
phone with game version 1.00 on both; a session between 1.00 and 1.01 has not been played. The `crossplay` group runs the
online runtimes of Windows, Linux and Android on that phone in every combination of host, guest and game version; the game
is not part of it.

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

**A Worker deployment is required before this release is published.** The one in service still refuses a friend whose
game version (1.00 or 1.01) is another, and does not keep an invitation accepted in the launcher: there **Accept and play**
of 0.3.0 reports that the invitation is no longer available. Deploy with `.\tools\worker.ps1 -DryRun` first and then
`.\tools\worker.ps1`; afterwards `/health/lobby` reports `worker_build` `2026-12-24-sos-invite-hold`.

No manual migration: the column of kept invitations is added to the existing table on the first start, and a Worker rolled
back afterwards ignores it. The deployment does not end the sessions of v0.2.0 beyond the reconnection of any deployment.
v0.2.0 uses the same online protocol (17): its players keep playing with each other and with 0.3.0. The launcher of v0.2.0
still compares the game versions by itself, so there a friend on the other version is shown as incompatible, and it does
not keep an accepted invitation: with it, accept from the in-game popup.
