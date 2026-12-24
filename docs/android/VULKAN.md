# Vulkan on Android

## Compatibility profiles

The video core negotiates one of three profiles with the device (`gpu\shim\dcp_vulkan_compat.h`,
`gpu\shadps4\video_core\renderer_vulkan\vk_compat_device.cpp`). The layer is Dragon's Crown Pro PC's Vulkan 1.1/1.2
compatibility layer, ported whole into this video core. Android, Windows and Linux share it.

| Profile | Chosen when | What it uses |
|---|---|---|
| Vulkan 1.3 (Modern) | The device offers everything the desktop renderer used before | Dynamic rendering, synchronization2, push descriptors, extended dynamic state, robustness2, as before |
| Vulkan 1.2 | 1.3 or one of its requirements is missing, 1.2 is complete | The fallbacks below where an extension is missing |
| Vulkan 1.1 | 1.2 is not complete; the device and loader offer 1.1 | The same fallbacks, with 1.1 feature structures (KHR extensions for what 1.2 made core) |

**Auto** tries 1.3, then 1.2, then 1.1, and uses the first that holds. It never goes below 1.1: a device without a
Vulkan 1.1 loader and device stops, and the message names the missing items. The negotiation runs at three points with
the same rules: the launcher's GPU check (`gpu\shim\dcp_gpu_list.cpp`), instance creation and device creation
(`vk_instance.cpp`).

### Fallback paths

Each missing capability has a measured replacement. The run's choice is printed in the session log
(`enabled fallback paths: ...`) and written to `user\gpu_runtime.txt` (`profile`, `requested`, `missing`, `fallbacks`).

| Missing | Fallback | Log name |
|---|---|---|
| Dynamic rendering | Classic render passes and framebuffers, cached by attachment layout (`vk_compat_render_pass.h`) | `render_passes` |
| Synchronization2 | Vulkan 1.0 pipeline barriers (`vk_compat_sync.h`) | `legacy_barriers` |
| Push descriptors | Descriptor sets from per-frame pools | `descriptor_sets` |
| Extended dynamic state 1 / 2 | The state baked into the pipeline key | `static_extended_dynamic_state`, `static_extended_dynamic_state2` |
| Vertex attribute divisor | Instance index divided in the vertex shader | `vertex_divisor_fallback` |
| Draw indirect count | The count read back on the CPU, then a plain indirect draw | `indirect_draw_count_cpu` |
| robustness2 null descriptors | Dummy buffers and images bound in empty slots, with core robust buffer access | `robustness_dummy_descriptors` |
| Shader demote to helper | A deferred `kill` at the end of the fragment shader | `shader_demote_deferred_kill` |
| shaderInt64 | 64-bit integers lowered to 32-bit pairs (`lower_int64_to_int32.cpp`) | `shader_int64_lowered32` |

Optional extensions (pipeline binaries, maintenance5, attachment feedback loop, device fault, provoking vertex, vertex
input dynamic state) are enabled only when reported, and some are left out under classic render passes, as in Dragon.
BC textures fall back to a CPU decoder (`texture_cache\bc_decoder.cpp`, BC1-BC7 including both BC6H subset layouts)
when the format is not sampleable. 8-bit storage is emulated with 32-bit words when it is missing. Host shaders are
compiled twice at build time, for SPIR-V 1.6 and for Vulkan 1.1 SPIR-V (`*_compat.h`), and the right set is chosen at run
time.

### Memory and caches

- Buffer arenas are fully resident (`arena_layout.h`, as before) on every platform, so sparse binding is never required.
- The pipeline and shader cache gets a folder suffix per profile: none for 1.3 (desktop caches stay where they were),
  `-vk12` or `-vk11` otherwise. On Android the driver adds `-drv-<key>-<digest>`
  (`pipeline_cache_policy.h`, `DriverCacheNamespace`), so changing driver never reuses another driver's pipelines.
  `Storage::DataBase::SetNamespace` applies the suffix to the shader store and to `PipelineBinaryDirectory`; a store
  with a namespace never adopts the legacy single-folder store, whose SPIR-V belongs to the default profile.
- `TextureCache::RefreshImage` stays `void`: Dragon's `bool` result only feeds its character highlight. A BC image the
  compatibility layer decodes still returns early so the compressed bytes are not uploaded again.
- The pipeline key version is 7. Caches written by older builds are rebuilt, not reused.

### Development switches

`SOS_VULKAN_PROFILE=auto|vulkan13|vulkan12|vulkan11` forces a profile, and `SOS_VULKAN_FALLBACKS=<names>` forces
fallbacks on a device that does not need them. Both are for testing. A forced profile the device cannot run stops with
the reason. The player's settings do not change: no launcher option selects a profile.

## Image layout on Adreno

The video core may read one image through several formats, so it creates images with `MUTABLE_FORMAT`. Turnip on
Adreno 6xx stores such an image linearly, without tiling or compression (UBWC), when the formats are not declared, and
leaves compression out when the image may be written by a compute shader. Every render target then costs far more memory
bandwidth per pixel.

On Android the renderer therefore creates each colour image with the list of formats it is viewed through (its own and
its sRGB form) and without storage use. An image that later needs another format or storage is created again with it and
its contents are copied on the GPU; the log names the first 24 of them (`GPU: image ... recreated: views ..., storage
...`). The picture, the resolution and the effects are unchanged. Desktop images are created as before.

`GPU: image view formats declared|not declared` in the log says what a session used. To compare both on the same APK:

```powershell
adb shell setprop debug.sos.image_layout 0
```

before the game starts brings the old layout back; `1`, or a restart of the phone, restores the new one. On other
platforms `SOS_IMAGE_LAYOUT=1` turns it on. The effect on the frame rate is not measured on a device yet.

## Render passes and memory on tiled GPUs

Adreno and Mali draw in tiles: each time a render pass ends, every attachment is written to memory, and the next pass
on the same targets reads it back. On Android the renderer keeps consecutive draws in one pass where the game's own
work allows it. The order of the draws, every barrier between a write and a later read, and the picture stay the same.

- A depth target keeps one layout while draws only test it or write it, instead of a layout per draw
  (`vk_pass_merge.h`).
- A draw that uses only some of the open pass's targets records into that pass, when the driver has
  `VK_EXT_dynamic_rendering_unused_attachments` and the draw does not read the targets it leaves out. Multisampled
  targets, feedback loops, clears and other sizes still start a pass of their own.
- A compute shader ends the open pass once, before its barriers.
- SMAA's result has the bits per channel of its input (8-bit sRGB or 10-bit) instead of 16-bit floats, and its passes
  load nothing they overwrite.
- The GPU command thread sleeps while it waits longer than 0.1 ms for the draw recording thread; it used to spin on a
  core.
- The pipeline warm-up goes on while the game loads and submits nothing, on threads that give way to the game's.
- GPU times are measured on one frame in 64 without waiting for the GPU.

On every platform with an integrated GPU, the texture cache no longer counts memory that evicted images already left
free: it used to go on evicting images although nothing was gained.

The changes with a switch are on by default on Android only. For a comparison, set one to `0` before the game starts
(`1`, or a restart of the phone, brings it back); on other platforms the variable set to `1` turns it on.

| Property | Variable | What it switches |
|---|---|---|
| `debug.sos.pass_merge` | `SOS_PASS_MERGE` | Shared render passes |
| `debug.sos.smaa_compact` | `SOS_SMAA_COMPACT` | SMAA's smaller result |
| `debug.sos.drain_sleep` | `SOS_DRAIN_SLEEP` | The sleeping wait |
| `debug.sos.warmup_idle` | `SOS_WARMUP_IDLE` | The warm-up during the game's loading |
| `debug.sos.gpu_time` | `SOS_GPU_TIME` | GPU times in the `Performance:` lines |

`GPU: draws share render passes (unused attachments on)` in the log says what a session used. The effect on the frame
rate is not measured on a device yet.

## Differences from Dragon's Crown Pro PC's video core

The two video cores come from the same shadPS4 fork. Sons of Sparta's copy split off before Dragon's compatibility
layer and was merged with it in v0.3.0.

| Area | Sons of Sparta | Dragon's Crown Pro PC |
|---|---|---|
| Compatibility profiles, fallbacks, BC decoder, int64 lowering | Ported, same rules | Original |
| Buffer arenas | Fully resident arenas (`arena_layout.h`) on every platform | Committed arenas on Android |
| Intel Gen9 Classic Render Pass and `SOS_EMULATE_GPU=intel-gen9` | Kept; the emulation also hides extensions from the compatibility negotiation | Not present |
| Android swapchain and presenter | Sons of Sparta's own (`game_surface.cpp`, `gpu_window_android.cpp`) | Dragon's presenter |
| Swapchain pre-rotation | Ported (see below) | Present |
| Pixel diagnostics | Ported (`SOS_PIXEL_DIAG`, Capture next start) | Present |
| Render passes | Consecutive draws share one on Android (see above) | One per change of depth layout or targets |
| Image view formats | Declared on Android, images recreated when a view needs more (see above) | Undeclared, storage use on every image |
| Runtime record | `user\gpu_runtime.txt` from `SOS_GPU_RUNTIME_RECORD`, read by the launcher and Share Device Diagnostics | Same keys, sent to the lobby when sharing is on |
| Environment variables | `SOS_VULKAN_PROFILE`, `SOS_VULKAN_FALLBACKS` | `DCP_` names |

## Swapchain pre-rotation

On Android the swapchain takes the display's `currentTransform` when the surface supports it (desktop keeps identity),
so SurfaceFlinger does not rotate every frame and does not report `VK_SUBOPTIMAL_KHR` for it. With a quarter turn the
swapchain image has the display's axes swapped (a 2161x1080 landscape display gets a 1080x2161 image).

- The game frame, or the host's picture while watching Remote Play, is drawn once into the turned rectangle by a small
  pass (one sampled draw in place of the blit; no extra copy). Identity keeps the blit.
- The game, the overlay and the destination rectangle are laid out in the upright display size; the overlay's vertices
  and clip rectangles are turned after ImGui has built them, so touch and menu input keep their upright coordinates.
- The ultrawide side mask is computed upright and turned with the picture.
- Remote Play captures the game image before presentation, so the stream is never rotated and keeps its proportions.
- Pixel diagnostics log `pre_transform` and the display size; the final-image PNG is the swapchain image as presented,
  so on a turned swapchain it is rotated.
- `VK_SUBOPTIMAL_KHR` recreates the swapchain only when the surface size or orientation changed; otherwise the frame is
  treated as presented. `VK_ERROR_OUT_OF_DATE_KHR` and a lost surface recreate as before. The Realme surface wait and
  the null `ANativeWindow` guard are unchanged.

## Driver selector

The launcher's **Display** page has a **GPU Driver** section (Android only), Dragon's Crown Pro PC's own page
(`launcher\android_driver_page.cpp`, the only driver page and policy in this port): a selector, a shortcut on **Play**
when the last start needs attention, and a details dialog with the drivers, failure recovery and the last game start
(rating and **Capture next start**, [DIAGNOSTICS.md](DIAGNOSTICS.md#capture-next-start-pixel-diagnostics)):

| Choice | Meaning |
|---|---|
| **Automatic (Recommended)** | Turnip (Mesa) on Adreno 6xx/7xx with Android 14+, Turnip Legacy (Mesa) on Android 11-13 or after Turnip failed, Stable Turnip v2 with SYSMEM on Adreno 830 with Android 14+; the phone's driver everywhere else |
| **System Driver** | Always the phone's own Vulkan driver |
| A bundled driver | One of the seven below, chosen by hand, listed by name after Automatic and System; only drivers that fit the GPU family, Android version and page size are listed |
| An imported driver | A driver package (`.zip` with `meta.json`) the player imports; validated before use |

**Restore Automatic** and **Restore System Driver** undo a choice. A driver that fails at startup is recorded
(`DriverHealth`) and Automatic falls back to the next candidate on the following start, ending at the system driver;
the failure is shown on the page. A GPU library assertion before the first frame records a fatal stop for the loaded
driver (exit status 23); a process killed from outside (by the player or for memory) blames no driver.

**Picture at the last start** names the driver of the last start: **Correct** or **Problem** records the player's word
on its picture, because a first frame only proves that a driver starts. On one exact device Automatic prefers a bundled
driver (`DriverRecommendation.java`): the realme RMX3630 with Android 14 and a Mali-G57 MC2 gets PanVK Faux123, from
Dragon's Crown Pro PC's hardware test on the same video core (the system driver showed a black picture); the page
says that this evidence comes from Dragon's Crown Pro PC. A picture marked as a problem drops that recommendation.
Sons of Sparta itself has not reached a frame on that phone yet. Choices saved by earlier builds keep working, and old
launcher settings never overwrite the touch controller's opacity or layout.

The choice is stored in the app's private storage, applied by `android\native\vulkan_driver.cpp` through
libadrenotools before the video core creates its instance, and written to the session log.

## Bundled drivers

Identical to Dragon's Crown Pro PC: same packages, versions, SHA-256 of the package and of the library, metadata and
licenses (`android\drivers\*.txt`, `android\licenses\drivers\`). `tests\android\android_package_tests.ps1` pins every
hash.

| Id | Name | Version | GPU | Min. Android API | Limited testing |
|---|---|---|---|---|---|
| `turnip` | Turnip (Mesa) | 26.3.1 | Adreno 6xx/7xx | 34 | no |
| `turnip-legacy` | Turnip Legacy (Mesa) | 26.3.1 | Adreno 6xx/7xx | 29 | no |
| `turnip-faux123` | Turnip Faux123 | 1.3.1 | Adreno 6xx/7xx/8xx | 30 | no |
| `turnip-stable-v2` | Stable Turnip v2 | 26.2.3 | Adreno 6xx/7xx/8xx (812 limited testing; 710, 720, 722 unstable) | 34 | yes |
| `panvk-faux123` | PanVK Faux123 | 2.0.0 | Mali G57 G77 G610 G615 G710 (4 KiB pages only) | 29 | yes |
| `panvk-jimvulkan` | PanVK JimVulkan | r10 | Mali G31 G51 G52 G71 G72 G76 G57 G68 G77 G78 G610 G615 G710 G715 G720 G925 G1-Ultra | 31 | yes |
| `panvk-kbase` | PanVK Kbase | 26.3.1 | Mali G72 G52 G57 G78 G710 G615 G715 G720 G925 G1-Ultra | 29 | yes |

Automatic selects PanVK only through the device recommendation above, Stable Turnip v2 only on Adreno 830 (below), and
never selects Turnip Faux123. The packages are downloaded once at build time (`cache\deps`), verified, and stored in the APK; nothing is
downloaded on the phone.

### Stable Turnip v2 and GPU Memory Mode

**Stable Turnip v2** is whitebelyash's community build of Mesa 26.2.3 (`fbc44a3bcc`, the plain `stu_v2` package, not the
*sync* variant), taken from Dragon's Crown Pro PC 2.1.0. It has had limited device testing. Its `meta.json` states API 28, but the
library needs Android 14 (API 34), so the app requires that. Its author reports a broken picture on Adreno 830 with GMEM
(tile memory) rendering and advises `TU_DEBUG=sysmem`; a Dragon's Crown Pro PC player reported its Issue #84 layer
corruption gone on one Adreno 830 phone with this driver and SYSMEM. As with the realme recommendation above, that
evidence comes from Dragon's Crown Pro PC on the same video core; it is not confirmed for Sons of Sparta or for other
Adreno 830 phones.

**Automatic loads Stable Turnip v2 with SYSMEM on Adreno 830** with Android 14 or newer, by the `auto-gpus 830` line of
its descriptor (`android\drivers\turnip-stable-v2.txt`). The app reads the model from the KGSL chip id, and only when the
kernel gives none from the Vulkan name an earlier start stored, so the rule follows the GPU and not the phone model; the
game process checks the model again before it loads the package. Other Adreno 8xx models keep the System Driver. A start
that fails before the first frame blocks the driver until **Retry**, a picture marked as a problem makes Automatic skip
it, and **System Driver** stays available by hand. The driver list still marks Stable Turnip v2 as *(suggested for this
GPU)* when Automatic does not load it, and while Automatic is selected the page shows the memory mode the next start
uses.

**GPU Memory Mode** is the list below the driver selection, shown when the selected driver is a bundled Turnip. The
**i** beside **GPU Driver** explains it.

| Mode | Effect |
|---|---|
| Automatic (Recommended) | SYSMEM where the driver's descriptor requires it (Stable Turnip v2 on Adreno 830, 710, 720 and 722); otherwise nothing is set and the driver chooses |
| GMEM (GPU Internal Memory) | asks the driver to render in the GPU's internal (tile) memory; not offered where the driver cannot use it |
| SYSMEM (System Memory) | asks the driver to render in system memory |

The choice belongs to the selected driver: choosing another one starts at Automatic, and it does not apply to Automatic
driver selection or to the recovery start after a failure. The game process sets `TU_DEBUG` before the driver library
opens, keeping any other flag already there, and only for that driver; the System Driver, PanVK and imported drivers
get nothing. Turnip does not report the mode it used, so the log and the driver details state what was requested.
Shader and pipeline caches are unchanged by the mode.

### Quad Rendering and Android Performance Hints

Both come from Dragon's Crown Pro PC 2.1.0:

- **Quad Rendering** (a **Display** row, Android only, applied at the next game start; `quad_list_route` in
  `sons_of_sparta.ini`): **Default** keeps the proven tessellation route. **Tessellation** names it explicitly.
  **Geometry Shader** and **Indexed Triangles** are alternative routes with limited device testing for GPUs that draw some quads
  as flat triangles; the triangles route expands direct quad list draws into an index list (indirect draws stay on
  tessellation). Neither is confirmed on a device. The log shows `quad lists: ... route` and the video core's `Quad
  lists: ... route requested, using ...` line.
- **Android Performance Hints** (automatic on Android 13 or newer, no option; an `android_performance_hints` line of
  an older `sons_of_sparta.ini` is ignored): an ADPF session tells Android how long the game tick (the game's boot
  thread) and the frame threads (Unity's `UnityGfxDeviceWorker` and `Gfx Task Executor`, the present, recorder and
  command processor threads) take per frame. No clocks, priorities or cores are forced, so Android's thermal and
  battery limits still decide, and FFmpeg threads are not registered. Sessions close in the background and open again
  on return. To compare without them, run `adb shell setprop debug.sos.adpf 0` before the game starts (`1`, or a
  restart of the phone, brings them back). The phone's Power HAL must support hint sessions, which Android 13 does not
  guarantee (a Motorola Edge 30 on Android 14 has none). The log then says `not supported by this device` and the game
  runs without them; `adb shell dumpsys performance_hint` shows the same as `HAL Support`. A refused session is tried
  again a few times, never on every frame. Without a session the work is only sampled, once a second, for the log. Its
  effect on stutter or heat is not measured on a device.

## Adreno and Mali

- **Adreno** with Turnip normally offers Vulkan 1.3 and every extension, so the 1.3 profile is expected. The vendor
  driver of older phones may land on 1.1 or 1.2.
- **Mali-G57 (realme 10, the priority device)**: the system driver that Dragon's Crown Pro PC recorded on that phone
  reports Vulkan 1.1.177 without `VK_EXT_vertex_attribute_divisor`, `VK_EXT_robustness2`, draw indirect count, extended
  dynamic state 1 and 2, and shader demote. All six now have a fallback, so the 1.1 profile covers that driver on
  paper. **Not confirmed**: Sons of Sparta has not run on the device, and the fallback cost on that GPU is unmeasured.
  The PanVK drivers that list G57 are an alternative chosen by hand.
- **Depth-stencil state**: `pDepthStencilState` is left out only when every depth-stencil state, depth bounds
  included, is dynamic (VUID-VkGraphicsPipelineCreateInfo-renderPass-09033). Mali has no depth bounds and dereferences
  the missing state, as Dragon's Crown Pro PC saw on the realme 10.
- **Adreno with Qualcomm's driver**: no `shaderInt64`, so the fault buffer shader writes 64-bit page addresses as two
  32-bit halves. A full fault report keeps the remaining pages for the next pass, fault bits are set atomically, and a
  guest pointer past the 40-bit page tables reads as missing instead of indexing past them.
- **Surface**: the first swapchain waits until the game screen has a surface. The activity destroys it whenever the
  game screen leaves the foreground, and the realme RMX3630 crashed in `vkCreateAndroidSurfaceKHR` on a null window when
  the player switched away during the first start's controller icon preparation.

## State

Implemented and statically validated (`vulkan-compat`, `gpu-compat`, `pipeline-cache`, `buffer-arena`,
`android-package`, `android-parity` and the Intel groups of `tools\test.ps1`). Two devices first ran an earlier 0.3.0 APK
and stopped before the first frame: the realme RMX3630 (Mali-G57, system driver) at the surface described above, and a
motorola edge 30 (Adreno 642L, Turnip) on a guest fault in the game's garbage collector ([GUEST_ABI.md](GUEST_ABI.md#stack-bounds-under-fex)).
Later builds ran the game on the motorola edge 30 with Turnip (Mesa) 26.3.1 and Vulkan 1.3; the realme has not run them.

## Troubleshooting

- *The game stops before the first picture with a Vulkan message*: the message lists the physical device, its API, the
  selected profile, the fallbacks and the remaining blockers. Open **Display > GPU Driver** and try another driver, or
  **Restore System Driver**.
- *Black screen after changing driver*: close the game from the touch menu, choose **Restore Automatic**.
- Use **Share device diagnostics** in **Recovery tools** ([DIAGNOSTICS.md](DIAGNOSTICS.md)) or the Bug Report when
  reporting a driver problem. Both name the driver and the profile, never game files.
