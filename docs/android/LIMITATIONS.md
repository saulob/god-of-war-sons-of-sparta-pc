# Android: real limitations

What is not possible, not done or not proven, as of v0.3.0.

| Limitation | Kind | Details |
|---|---|---|
| Changes after the last device run | Not compiled | The later fixes to leaving and returning to the game, Exit Game, configuration changes and audio recovery have not been compiled into an APK or tried on a phone |
| Guest signals inside translated code | Implemented, not built, not validated on a device | On ARM64 a guest signal stops translated code at its next check (block entry or backward jump), not between any two instructions; up to v0.3.0 it waited for the thread's next runtime call, which could leave the game frozen when the collector stopped its threads ([GUEST_ABI.md](GUEST_ABI.md#signals-on-arm64)). What the checks cost is not measured |
| One phone, one GPU family | Partly proven | Release builds of 0.3.0 ran the game and its videos in sessions of several minutes on one motorola edge 30 (Adreno 642L, Android 14, Turnip, game build 1.00). Mali is unproven: an earlier APK stopped before the first frame on a realme RMX3630 ([VULKAN.md](VULKAN.md#adreno-and-mali)), and the fix has not been tried there |
| Frame rate in the Pit | Below 30 FPS, last change not measured | On the motorola edge 30, limited by the GPU: 18 to 19 FPS in one release build, 24 to 28 in the next, which keeps the driver's image tiling and compression ([VULKAN.md](VULKAN.md#image-layout-on-adreno)); the rooms were not the same, so the gain of a single change is unknown. Shared render passes and the smaller SMAA result ([VULKAN.md](VULKAN.md#render-passes-and-memory-on-tiled-gpus)) came later and are unmeasured |
| Time to the first video | Partly the game's own | About 17 s after PLAY on the same phone, most of it the game's own loading on its main thread. The part the port adds (code translation) is prepared on a background thread from the second start of a game build on; the gain is unmeasured |
| First start: controller icons | Not measured after the fix | The first start of a build prepares the controller icons; the game screen now shows a measured progress bar and Back cancels it. On those phones it took about 14 s and 29 s in a Debug APK whose icon code was unoptimised; the icon sources now get the same optimisation as the installer and a redundant verification pass was removed. The new time is unmeasured |
| Mobile launcher | Seen on one phone | Portrait, landscape and rotation with Dragon's mobile layout; checked headless (`mobile-launcher` group) and used on the motorola edge 30 only |
| 16 KiB-page kernels | Structural (FEXCore) | The APK is 16 KiB-aligned; the translator needs 4 KiB pages and refuses to start ([MEMORY_PAGES.md](MEMORY_PAGES.md)) |
| Vulkan below 1.1 | Structural | No profile below 1.1; the message names what is missing ([VULKAN.md](VULKAN.md)) |
| Fallback cost | Not measured | CPU-read indirect counts, descriptor sets, classic render passes and lowered int64 cost GPU and CPU time; how much on Mali is unknown |
| Swapchain pre-rotation | Seen on one phone | Ported from Dragon: the swapchain follows the display's `currentTransform` and the frame, overlay, ultrawide mask and Remote Play picture are drawn turned ([VULKAN.md](VULKAN.md#swapchain-pre-rotation)); the motorola edge 30 ran the game with a turned swapchain. Ultrawide masks and Remote Play turned are unproven |
| GPU shader harness | Not run | `vulkan-compat-gpu` needs the product build's sirit and a Vulkan device; it has not been compiled or run on this tree |
| Game Storage (storage volumes, moving the game files) | Implemented, not built, not validated on a device | SD card and USB behaviour depends on the device and file system ([STORAGE.md](STORAGE.md#game-storage-where-the-game-is-installed)) |
| Hosting performance | Encoders measured on one phone, without the game | On the motorola edge 30 MediaCodec holds 1080p60 on average and x264 about 20 fps; hosting while the game runs, and temperature, are not measured ([ENCODERS.md](ENCODERS.md)) |
| Key frames on request | Costs a codec restart | MediaCodec through FFmpeg cannot be asked for a key frame, so the encoder is opened again; a guest that loses a picture waits a few frames longer than with a PC host |
| Crossplay | Network proven, partly played | Every combination of host, guest and game version (1.00, 1.01) on Windows, Linux and Android passes with real processes and a test picture on one local network; co-op has been played between a phone and a Windows PC on 1.00 and with 1.00 against 1.01, never with Linux ([ONLINE.md](ONLINE.md)) |
| Controller family | Not implemented | Automatic prompts stay PlayStation on Android; Xbox prompts can be chosen by hand ([INPUT.md](INPUT.md)) |
| Light bar | No Android equivalent | Ignored; does not block the release |
| Keyboard player, mouse, window modes | Desktop-only | Keyboard only types in text fields |
| Release key | Outside the repository | Its certificate digest is pinned in `android\release-certificate.txt` ([SIGNING.md](SIGNING.md)); without the keystore, `-RequireSigned`, the signed step of `-AndroidAll` and `tools\build-android-device.ps1` fail |
| x86-64 package and builds without the video core | Not buildable | `-Gpu` is arm64-v8a only and the native library needs it, so `-AndroidAll` reports the x86-64 Debug and the ARM64 Debug builds without `-Gpu` as skipped ([BUILD.md](BUILD.md#build-and-test-reports)) |
| USB copy to a device | Tested with a simulated `adb` only | `tools\build-android-device.ps1` has not copied an APK to a real device yet; the media index behaviour varies by device ([BUILD.md](BUILD.md#build-and-copy-to-a-device)) |
| Worker statistics | Cosmetic | The admin statistics count Android as `Other`; play is not affected and the Worker was not changed |
