@RELEASE_NOTES@

@RECOMPLAUNCHER_UPGRADE@

### Windows 10 / 11 x64

[Download @WINDOWS_ASSET@](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@WINDOWS_ASSET@)

[Windows SHA-256 file](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@WINDOWS_ASSET@.sha256)

Extract the ZIP into a writable folder and run **sons_of_sparta.exe**

### Linux x86-64 / Steam Deck

[Download @LINUX_ASSET@](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@LINUX_ASSET@)

[AppImage SHA-256 file](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@LINUX_ASSET@.sha256)

Make the AppImage executable and run it. It falls back to extract-and-run automatically where FUSE is not available

### Android ARM64

[Download @ANDROID_ASSET@](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@ANDROID_ASSET@)

[APK SHA-256 file](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/download/v@VERSION@/@ANDROID_ASSET@.sha256)

Install the APK, open **Sons of Sparta PC** and install the game from your own PS4 package on the **Play** page

Full installation and configuration information is in the [README](https://github.com/saulob/god-of-war-sons-of-sparta-pc#readme)

### SHA-256

| File | SHA-256 |
| --- | --- |
| `@WINDOWS_ASSET@` | `@WINDOWS_SHA256@` |
| `@LINUX_ASSET@` | `@LINUX_SHA256@` |
| `@ANDROID_ASSET@` | `@ANDROID_SHA256@` |
| `sons_of_sparta.exe` | `@WINDOWS_EXE_SHA256@` |
| `trg-updater.exe` | `@UPDATER_EXE_SHA256@` |

The `.sha256` files attached to the release contain the ZIP, AppImage and APK hashes in the form `<sha256> <file name>`

## VirusTotal

- Windows ZIP: @WINDOWS_VIRUSTOTAL@
- Linux AppImage: @LINUX_VIRUSTOTAL@
- Android APK: @ANDROID_VIRUSTOTAL@

## Credits

The video core is derived from [shadPS4](https://github.com/shadps4-emu/shadPS4), and the loader, runtime and launcher grew from the earlier PS4 ports listed in the [README credits](https://github.com/saulob/god-of-war-sons-of-sparta-pc#credits). Thank you to everyone who sent Bug Reports and logs, opened issues, suggested improvements and tested earlier releases: this release is built on them
