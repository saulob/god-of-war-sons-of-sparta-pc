# 0.2.0 release: manual Windows upgrade and RecompLauncher

The release notes of v0.2.0 carry this warning, which `tools/package-release.ps1` copies from the line below into the
`@RECOMPLAUNCHER_UPGRADE@` placeholder of `packaging/release-notes.md`:

> **Windows users upgrading from v0.1.0, v0.1.1 or v0.1.2:** The built-in updater in those versions cannot install v0.2.0. Download the v0.2.0 Windows ZIP from the release page and extract it over your existing installation. Keep your `game`, `user` and `logs` folders; they contain your installed game files, settings, saves and logs. Later updates can use the updated built-in updater.

The Windows updaters in v0.1.0, v0.1.1 and v0.1.2 reject the manifest while extracting into staging, before copying files into the installation. The Linux updater replaces the AppImage as one file.

The Windows ZIP carries the repository's `recomplauncher.json` beside `sons_of_sparta.exe` within the release wrapper. The Linux AppImage carries it at the root beside `AppRun`. Publish the existing ZIP, AppImage and SHA-256 sidecars.

After publishing, open the [RecompLauncher submission page](https://recomplauncher.com/submit), enter `saulob/god-of-war-sons-of-sparta-pc`, confirm that it finds the manifest in v0.2.0, and review the detected programs, settings and required inputs before submitting. Confirm the game page slug after approval.

The published Worker already carries the v0.2.0 online code (peer key forwarding included): its bundle was compared with the repository sources and differs only in the `worker_build` label. No new deployment is required for this release.
