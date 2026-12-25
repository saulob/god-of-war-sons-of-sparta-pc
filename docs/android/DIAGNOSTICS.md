# Diagnostics on Android

## Share device diagnostics

**Recovery tools > Share device diagnostics** builds one plain-text report and opens Android's share sheet. The player
picks where it goes (an e-mail app, a chat, a file manager). The app sends nothing itself and has no endpoint for it.

The report (`DeviceReport.java`, built from Dragon's Crown Pro PC's device report without its queue, report id and upload) holds:

| Section | Source |
|---|---|
| Port | Version and build fingerprint |
| Device | `DeviceFacts`: Android version and API, manufacturer and model, ABIs, SoC, CPU cores, Adreno model when readable, memory, display, APK version |
| Native checks | The worker's device report: page size, CPU features, address-space width, `MAP_FIXED_NOREPLACE`, storage space |
| Graphics (last run) | `user\gpu_runtime.txt`: device, driver and family, driver version, Vulkan API, Turnip flag, profile, requested profile, missing capabilities, fallbacks |
| Last game session | Only the outcome lines of the newest game session log (session start and end, result, exit record, `STOP:` lines) |

### What is left out or masked

- Never collected: serial numbers, IMEI, phone numbers, Android ID, advertising or account identifiers, the online
  player id, friends, saves or game files.
- Masked before sharing: file paths under `/data`, `/storage`, `/sdcard`, `/mnt` and system folders; e-mail
  addresses; IPv4 and IPv6 addresses; hardware (MAC) addresses.
- Every line is limited to 240 characters and the whole report to 16 KiB, with a marker when something was cut.
- The driver cache key and library hashes from the GPU record are not included.

## Capture next start (pixel diagnostics)

**Display > GPU Driver > details > Last game start > Capture next start** asks for one sampled start. The request is a
file in the driver folder; the next game start removes it and sets `SOS_PIXEL_DIAG=1` for that process only (on
Windows and Linux the same variable is set by hand). Nothing is captured otherwise.

At 1, 5, 15 and 30 s after the first guest flip the renderer reads four images: the guest colour target
(`guest_rt`), the VideoOut buffer (`videoout_src`), the post-processed frame (`post_process`) and the swapchain image
just before presenting (`swapchain_final`). Each gives one `PixelDiag:` line in the session log (size, format, layout,
checksum and whether it changed, darkest and brightest colour, the share of non-black pixels, alpha range) and a PNG in
`logs/diag`, named after the session log's number (`sos_diag_015_s2_swapchain_final.png`). The samples stop after
the first visible final image; at most 16 PNGs are written. `PixelDiag: present_geometry` names the swapchain size, the pre-rotation, the display size and
format and where the frame lands. The boot heartbeat adds draw, shader, pipeline and texture upload counts and the
non-black sample counts.

The same start also writes one `AvPlayer frame:` line for each of the first 120 video frames the game takes: its
timestamp, guest buffer, a sampled luma hash (equal frames give equal values), the frames the GPU thread had prepared,
the held, decoded and free buffers and the GPU uploads of the video buffers so far. A repeated or out-of-order frame
shows as a hash or timestamp going back; an upload of a reused buffer shows in the last counter.

What it tells: a black `swapchain_final` with a visible `post_process` points at presenting; a black `guest_rt` points
at the game's rendering or a shader; no `PixelDiag` line at all means no guest flip happened. The PNGs show the game's
own picture and nothing else; the folder is collected by `tools\android-logs.ps1` (newest session only). Each sample
waits for the GPU, so a captured start is slower. Driver and surface state of the start are in the same log and in
`user\gpu_runtime.txt`.

## Other tools

| Tool | What it gives |
|---|---|
| Bug Report page (launcher) | The desktop Bug Report flow over `files/logs`: the `sos_android_NNN.log` game sessions with how each ended (the `[outcome] failed:` and `result:` lines), the newest failed one selected first. A clipped log keeps its `[session]`/`[device]` facts and the latest `AvPlayer stats`, heartbeat and startup time lines, the newest six `Performance:` lines and, after a freeze, the stall report with its semaphores and threads. No crash dump goes with it. Never sent without the player |
| `AvPlayer stats:` log lines | Every 5 s of video playback and at its end: codec, decoder, size, nominal rate, decoder threads and their kind, the AVIO buffer size, guest host-thread records (live, released), guest CPU contexts and call-return imbalances and re-centrings, decoded and shown frames a second, empty polls (the game showed the previous frame again), longest gap between shown frames and the part of it in which the game asked and the decoder had no frame (the rest is the game not asking), decode and convert times, queue depths, the game's read callbacks (rate, bytes, average and peak time, busy share), audio frames and empty polls, the a/v drift and loops, then the GPU image uploads of the video buffers (all, of a buffer the game had moved past and of one the decoder owned), the buffers held for the GPU and those given back early. The game keeps about two seconds of audio in a buffer of its own, so the audio frame it takes last is always ahead of the picture: "game buffers N ms of audio" is that buffer and no delay. "drift" is the average change of that lead since the buffer filled, "worst" the largest; above zero the picture runs ahead of the sound. The last line covers the time up to the last frame |
| `Frame stall cause:` and `Frame stall so far:` log lines | After a stall of three seconds or more without a game frame (and in its report): the likely cause, then what the game's main thread did in that time: CPU time and share, file reads, module loads (their reads and maps are also in the other counts), memory maps, sleeps, GPU faults and, with FEX, guest code translation. "the game's own work on its main thread" is a busy main thread with no host service or translation above two fifths of the stall |
| `Frame stall` report | At 3 and 20 seconds without a game frame. The game's main thread comes first, then the threads that have not taken a signal sent to them, then the longest waits: up to 16 threads, each with what it waits for (semaphore or event flag by name, what it needs and what is there), its last host call and the guest address that made it, whether it stands in guest code, and its guest call stack or why there is none. The semaphores follow with who created them and who signalled them last. `Frame stall ended` means the game presented again; `Frame stall unresolved` that it was hidden or closed first |
| `Performance:` log lines | One line per 30 s in which the game presented frames, from counters that already run (no wait for the GPU, nothing logged per frame); a window also ends when the game is hidden. **Frames:** presented FPS, frame time mean, median, 95th and 99th percentile (within 0.25 ms up to 100 ms, 10 ms above) and maximum, and the share of frames shown for 1, 2, 3, 4 and more refreshes of a 60 Hz screen: an even 30 FPS is all at 2, a mix of 2 and 4 is stutter at the same average. **CPU:** CPU time per frame of the game's main thread, the GPU command thread, the draw recording and Vulkan recorder threads and the whole process. **Waits:** wall time per frame the GPU command thread waited for draw recording and for the game, and any thread for the GPU, the wait for the frame before apart; waits overlap, so they do not add up to the frame time. **GPU:** time per frame and SMAA's part of it, from timestamps on one frame in 64, read once that frame is done; `not measured` when the driver has none. **Work:** draws, dispatches, game submissions, render passes, how many of them had the targets of the pass before, draws that kept a pass open, and why passes ended. **Memory:** resident memory with its lowest and highest reading (once a second), GPU memory held, the part of it freed images left free, the size in use above which images are evicted, images evicted, evicted images that were needed again, images recreated. **Device:** Android's thermal status, the fastest CPU core's clock (mean, lowest and highest of one reading a second), GPU busy share and clock where the phone gives them. What the phone refuses to an app reads `unavailable`. A lower clock with thermal status `none` is not proof of throttling: Android also lowers it when the threads sleep |
| `Startup:` and `Performance timeline:` log lines | The way from PLAY to the title: GPU ready, first game frame, `video N started` and `video N ended` (first four), and `title menu built (nearest marker to its first frame)`, which the game reports shortly before that frame. `Performance timeline:` repeats them all in seconds since PLAY when one is added and every five minutes, so a clipped log still has them |
| `Guest CPU (FEX): N of M blocks of earlier sessions translated ahead of use` | At its end a session keeps the addresses of the game code it translated (`translated_blocks.bin` in the game's `user` folder, under 100 KB, no code); the next start of the same game build translates them on a background thread while the game loads. `adb shell setprop debug.sos.translate_ahead 0` before the game starts turns it off. The file can be deleted at any time |
| `performance hints:` and `android_performance_hints:` log lines | Android Performance Hints: the device's answer (`not supported by this device` when its Power HAL has no hint sessions), every session opened, closed or refused with its threads, target and preferred rate (24 lines at most). The summary line comes after 30 s, every 5 minutes and at the end of the run, on every phone: whether they are on, device support, status or the reason they are not used, open and created sessions, threads (now/most), target and measured CPU work, reports, errors, the last error and the fallback. A clipped Bug Report log keeps the first line and the newest summary. `adb shell setprop debug.sos.adpf 0` turns them off for a comparison |
| `Map input:` log lines | The touchpad click (the game's Map) reaching the game: each press with its source (`gamepad`, `on-screen-touchpad-button`, `screen-tap`), touch id, buttons, on-screen controller and focus state, its release time, presses an overlay or online viewing kept from the game, and screen taps that did not click because the on-screen controller is shown. The first 16 of each kind, then each power of ten; `SOS_INPUT_DIAG=1` logs up to 500 |
| `Tiling pipeline ... uses 32-bit word access` | Once per 8 or 16 bpp tiling shader on a driver without 8-bit or 16-bit storage buffers (Turnip on the Adreno A635 family) |
| Recovery tools > Export diagnostic log | The newest session logs, the worker exit history and this app's logcat, saved where the player chooses |
| Recovery tools > Device diagnostics / Vulkan capability report | The same native reports, shown on screen |
| `tools\android-logs.ps1` (PC, adb) | Read-only collection for the Release, Debug and x86-64 packages: session logs (`run-as` for Debug, the log copies for Release), exported diagnostic logs, its logcat by uid, crash buffer, system lines, `exit-info`, dropbox crashes, driver records and, for Debug, diagnostic images, into `build\logs\android\android_NNN` and `android_NNN.zip` with the SHA-256 of every file. Credential-like values are redacted. Finds `adb` in `ANDROID_HOME`, `ANDROID_SDK_ROOT`, the Android Studio default SDK, then `PATH`; never starts, clears, installs or uninstalls anything |

### Release log copies

Release packages are not debuggable, so `run-as` cannot read their private `files/logs`. The app keeps copies for
`tools\android-logs.ps1`: the newest 10 session logs and the GPU driver records (`LogCopy.java`, `LogCopies.java`).
They are refreshed every few seconds while the game runs and completed after a game, when the launcher stops and at
the next launcher start, so a crash loses at most the last seconds. Every copied line passes the Bug Report's privacy
filter (`nativeScrubLog`, the same `ScrubText` and `GatherPrivateFacts`, which also removes the online identity token);
the private originals keep their permissions and are never changed.

- `Android/data/<package>/files/logs`: automatic. Some devices still deny adb access to it; the collector then reports
  the refused reads and uses the next source.
- `Download/SonsOfSpartaPC/Logs/<package>/<install time>/`: off by default. Turn it on in launcher Settings, "Open
  recovery tools", "Log copy for USB (Download)", then return to the launcher. Other apps that can open Downloads can
  read it, so turning it off removes the copy. It is written through MediaStore; this route is not yet proven on a
  real device.

No copy contains saves, game data, keys or credentials, and nothing is sent anywhere.

### Reading a startup crash

- A guest fault under FEX names its place: `FEX guest fault: rip 0x8026c4088 (guest image+0x26bc088,
  <module path>+0xc088) ...` with the module's path as the session log lists it at load; the module offset is what a
  disassembly of that module needs.
- `first graphics pipeline sent to the driver` without `first graphics pipeline created` points at the driver's
  pipeline compiler.
- `game surface: none while the game screen is away` means the video core waits for the game screen to return
  before creating its swapchain.
- The game screen logs the connected gamepads by vendor, product and sources (never their names) and the
  on-screen controller state, at start and whenever either changes.

### Reading an installation failure

The session log names the stage and the system error of a failed installation:

```text
Launcher: game install failed: Could not read the game files (cannot open /proc/self/fd/126: Permission denied)
Launcher: install failure: status=read_failed stage=Checking the package progress=unknown
Launcher: install filesystem error: open file failed: path=/proc/self/fd/126 path_length=17 error=13 ...
```

This is what 0.3.0 logged on a realme RMX3630 (Android 14) for every PKG chosen with the picker: the installer
reopened the descriptor's `/proc/self/fd` path and the system refused it. The package is now read through the
descriptor itself; a stream that cannot seek is refused as `... is not a seekable file`.

## Tests

`pixel-diagnostics` (`tests\pixel_diag_tests.cpp`) checks the statistics, conversions, schedule, PNG budget, names and
the integration in the boot, loader and presenter. It compiles a host test.

`AndroidDiagnosticsTests` (Java, part of `android-native` through `tools\test_android.ps1`) checks the masking, the
bounds, the fixed sections, the GPU keys kept and dropped, and that only outcome lines are taken from a session log.
`android-native` checks that `DeviceReport.java` has no network code and that the report leaves only through the share
sheet the player opens.
