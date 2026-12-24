# Release security checks

Run these on the final artifacts, after the last package run. Repackaging changes the ZIP and AppImage hashes, so a
scan only counts for the exact file that gets published.

A clean ZIP scan does not cover the programs inside it: an engine can flag an executable in a ZIP that scanned clean.
Scan each file below on its own. Uploads stay manual: no script uploads, publishes or tags anything.

| File | Why |
| --- | --- |
| `dist\SonsOfSpartaPC-v<version>-windows-x64.zip` | What Windows players download |
| `dist\SonsOfSpartaPC-v<version>-x86_64.AppImage` | What Linux players download |
| `dist\SonsOfSpartaPC-v<version>-windows-x64\sons_of_sparta.exe` | The one program players open: launcher and game |
| `dist\SonsOfSpartaPC-v<version>-windows-x64\trg-updater.exe` | The update helper that installs a newer release |

The two executables come from the staged folder `dist\SonsOfSpartaPC-v<version>-windows-x64\`, which `tools\package.ps1`
keeps after packaging: the ZIP is made from exactly that folder, and `tools\package-release.ps1` checks both again with
`tools\package.ps1 -VerifyOnly`. Nothing has to be extracted by hand and no second copy exists. The AppImage is one file:
scan it as published. The debug symbols are in `dist\SonsOfSpartaPC-v<version>-windows-x64-symbols\`, outside the folder
and the ZIP, and are not part of the scan.

`tools\package-release.ps1` writes the SHA-256 of the packages and programs into `dist\release-notes-v<version>.md`.
The notes, `dist\virustotal-v<version>.json` and `dist\virustotal-v<version>.txt` carry a scan link only for the files
the template `packaging\release-notes.md` asks one for: the Windows ZIP, the AppImage and the Android APK. A full run writes those as
PENDING, and such notes must not be published. Keep the scans of the two programs with the release report below. After
the scans:

1. In `dist\virustotal-v<version>.json`, replace each PENDING with the URL of that file's scan,
   `https://www.virustotal.com/gui/file/<sha256>` (optionally ending in `?nocache=1`).
2. Run `tools\package-release.ps1 -NotesOnly`. It builds, tests and packages nothing and never moves or deletes an
   artifact. It checks the package checksums and that the staged folder still matches the ZIP, keeps only URLs that name
   the exact SHA-256 of their file, and rewrites the notes and both manifests.

The DLLs in the ZIP are third-party files copied unchanged; scan them separately only if an engine names one.

## Release report

Record all four values before publishing, and compare each VirusTotal hash with the SHA-256 in the release notes.

| File | SHA-256 | VirusTotal URL |
| --- | --- | --- |
| Windows ZIP | `f1ee2adb140cde7cdc14b2dae007b074ce3e02b7a62bddc86a53473be1d8d2a7` | https://www.virustotal.com/gui/file/f1ee2adb140cde7cdc14b2dae007b074ce3e02b7a62bddc86a53473be1d8d2a7?nocache=1 |
| Linux AppImage | `41011f7d0494c41833c82653589ca20277d96cdc7b31a0d72159ec21410d115e` | https://www.virustotal.com/gui/file/41011f7d0494c41833c82653589ca20277d96cdc7b31a0d72159ec21410d115e?nocache=1 |
| `sons_of_sparta.exe` | `131690935b9cf20f5e47c7b6411f89f103cae5ce447b05736fbafd0f7e9ba106` | https://www.virustotal.com/gui/file/131690935b9cf20f5e47c7b6411f89f103cae5ce447b05736fbafd0f7e9ba106?nocache=1 |
| `trg-updater.exe` | `62148298145a2663def3d5b057c3c32f254d0f173f90babfd395d11c011656c0` | https://www.virustotal.com/gui/file/62148298145a2663def3d5b057c3c32f254d0f173f90babfd395d11c011656c0?nocache=1 |

## Before publishing

Do not publish while an engine flags any of these files, unless the detection has been investigated to a conclusion
and that conclusion is written down.

Never work around a detection by packing, obfuscating or encrypting the program, by disabling a security product or
by asking players to add an exclusion.

Write no more into the release notes than the scans show: record each scan's URL, and give a detection count only when it
was read from that scan. A scan is an additional check, not a guarantee of safety.

## v0.2.0 record

The four files above were scanned on 2026-12-10 with 0 detections each (70 engines; the ZIP scan also shows 1 engine timeout). An earlier `sons_of_sparta.exe` build for v0.2.0 (SHA-256 starting `b501a34b7886`) was flagged by one engine, Microsoft Defender (`Program:Win32/Wacapew.C!ml`). The investigation found no tampering or undocumented behavior and did not establish what the model reacts to; the detection was not attributed to x264, and the vendor has not confirmed a false positive. That build was replaced by the final executable, whose Windows FFmpeg links the pinned x264 statically. The previous build's files are kept outside the published set.
