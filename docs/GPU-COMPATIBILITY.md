# GPU compatibility

The Vulkan renderer uses dynamic rendering (`vkCmdBeginRendering`) by default. Some legacy
Intel Windows Vulkan drivers crash inside `igvk64.dll` while starting a render pass. The crash has
been reproduced at the same driver offset (`igvk64.dll+0x5cfab2`) on Skylake and Gen9.5 systems,
including the SOS-FMMSGD report on an Intel HD Graphics 530 with driver 31.0.101.2115.

## Legacy Intel policy

Classic render passes (`vkCmdBeginRenderPass`) are enabled for the guest renderer on:

| Property | Value |
| --- | --- |
| Vendor | `0x8086` (Intel) |
| Driver | Intel proprietary Windows Vulkan driver (`DRIVER_ID_INTEL_PROPRIETARY_WINDOWS`) |
| Driver family | `101.x` (the `31.0.101.*` / `30.0.101.*` Intel Windows branch) |
| Architecture | Gen9 (Skylake) and Gen9.5 (Kaby Lake, Coffee Lake, Gemini Lake, Comet Lake) integrated GPUs |

The device families cover HD Graphics 510/515/520/530/P530, Iris Graphics 540/550, Iris Pro
Graphics 580, HD Graphics 610/615/620/630, UHD Graphics 600/605/610/620/630 and their Comet Lake
equivalents. Device IDs are matched directly; the GPU name string is not used. Intel Arc, Iris Xe,
modern Intel graphics, NVIDIA, AMD and Mesa ANV (including Steam Deck) keep dynamic rendering.

The common Windows driver branch is matched through `VkPhysicalDeviceProperties.driverVersion`,
not only the exact build, because the same dynamic-rendering fault appears across the branch. The
policy is applied once when the Vulkan device is created, before the first render pass.

## What uses Classic Render Pass

- Every guest graphics pass: color-only, depth-only, stencil-only, color + depth,
  color + stencil, color + depth + stencil, multiple render targets, MSAA and passes without a
  pixel shader.
- Texture-cache blit passes that use a graphics pipeline.
- The depth/stencil scene resample pass.

Pipelines are created against a render pass with the same attachment formats and sample counts as
the pass they draw into. Render passes are cached by full attachment state (formats, samples,
layouts, load/store operations, depth/stencil aspects and MRT count); framebuffers are created for
the current image views and destroyed after the GPU is done with them. Unbound color slots become
`VK_ATTACHMENT_UNUSED`, so a shader MRT mask with gaps is still representable.

Load/store operations and image layouts are not part of Vulkan render pass compatibility. The
pipeline compatibility pass fixes formats and sample counts, while the actual pass carries the
guest clears and layouts.

## What still uses Dynamic Rendering

- Presentation blits, the ultrawide side mask and the loading-screen clear. These use transfer or
  a single clear-only color attachment, with no graphics pipeline. In the SOS-FMMSGD session 291
  presents completed before the guest pass crashed.
- SMAA and the final post-processing draw, when enabled. They are single-color, single-sample
  passes. The final post-processing draw ran throughout the same 33-second session; SMAA was off.
- The Cheats menu overlay and launcher overlay.
- FSR 1 and RCAS are compute passes and are not affected by render-pass selection.

These auxiliary paths have not been converted yet. They are not on the failing guest path, but
they share the dynamic-rendering call, so they remain a documented test target rather than a
proven-safe path.

## Driver bug evidence

- SOS-FMMSGD: HD Graphics 530, 31.0.101.2115, Vulkan 1.3.215, crash in
  `igvk64.dll+0x5cfab2` inside `vkCmdBeginRendering` #4, one color attachment, no depth/stencil,
  1280x720.
- The same fault offset was reported on HD Graphics 520 with the same driver branch, and the same
  `vkCmdBeginRendering` fault family appears on UHD Graphics 620/630 systems.
- A public standalone Vulkan reproducer reports that the same color + depth dynamic-rendering pass
  hangs on an Intel UHD driver, while the equivalent classic render pass works.

The renderer does not attempt to recover from an access violation inside the driver. The safe path
is selected before the first Vulkan command of the pass.

## Missing graphics on Intel HD 530 and UHD 630 (issues #2 and #9)

Both reports ran 0.1.2. In that version a classic pass that used only the depth or only the stencil
aspect of a combined depth/stencil image declared the other aspect `DONT_CARE`, so the driver was
free to discard stencil masks after a depth-only pass and depth after a stencil-only pass. The
v0.2.0 renderer stores and loads the inactive aspect. It also decodes `B10G11R11` vertex attributes
in the shader when the device cannot fetch that format, as these drivers report, and returns the
provoking vertex for a flat attribute read through `V_INTERP_MOV_F32 P0` on every interpolation
route. Both reporters then ran v0.2.0 (SOS-T4JUYZ on HD Graphics 530, driver 101.2115, and a
UHD Graphics 630, driver 101.2145) and still lose text and scenery after a while, so these defects
were not the whole cause. One of the two sessions had Skip Dialogue off, so neither it nor Cutscene
Fast Forward is needed for the problem.

v0.3.0 leaves `VK_EXT_vertex_input_dynamic_state` off on these GPUs and drivers and keeps vertex
formats and strides in each pipeline, because yuzu refuses the extension on the same Intel Windows
drivers as broken.

SOS-CAKPCQ (UHD Graphics, Comet Lake, driver 101.2145, v0.2.0) narrows the symptom: only accented
letters are drawn. The game's main Latin font holds unaccented characters only, so accented letters
come from a fallback font with its own atlas and its own small mesh. Both atlases have the same
format (`R8Unorm`), so the format does not separate them. Mesh size can: the renderer copies vertex
data up to 16 KiB into an ordinary stream buffer and draws anything larger from a sparse buffer
arena. Text and scenery that lose their arena memory disappear while small meshes stay.

v0.3.0 therefore also uses fully resident arenas instead of sparse ones on these GPUs and drivers,
the same arenas Android and devices without sparse binding already use. Memory is allocated in
16 MiB pages on first use, so graphics memory use can be somewhat higher. The log then says
`GPU: buffer cache: legacy Intel Windows driver, using 16 MiB fully resident arenas`.
`SOS_FORCE_NON_SPARSE_ARENAS=0` brings sparse arenas back for a comparison, and `1` forces fully
resident arenas on any GPU.

Neither v0.3.0 change is confirmed on the hardware. The headless offscreen tests
(`intel-gen9-render` group) and an earlier manual run of the game under the emulated profile below
passed; they exercise the capability path, not the Intel driver.

The `R8Srgb` and `R8G8Srgb` warnings in these logs are not the cause of the missing text. These
drivers cannot sample either format, so the renderer uses `R8Unorm` and `R8G8Unorm`. Channels and
alpha are kept but the sRGB curve is not applied, which can only make a texel brighter. The atlases
of the game's menu and dialogue fonts are linear and never take that fallback.

## Emulating the legacy Intel profile

`SOS_EMULATE_GPU=intel-gen9` makes any Vulkan 1.3 GPU report only the device extensions and format
features that the HD 530 (101.2115) and UHD 630 (101.2135) drivers report, and selects Classic
Render Pass, fixed vertex input and fully resident buffer arenas. Interpolation then takes the
driver fallback route with the integer fix, without barycentrics, extended dynamic state 3, attachment feedback loops or pipeline binaries. It
reproduces the capability path, not the Intel driver itself: a problem that appears only on the
real hardware points to the driver, and its absence on another GPU does not prove the opposite.

The variable is read at startup only and changes no setting. The emulated profile keeps its
pipeline cache in a folder of its own (`<serial>-<version>-intel-gen9`), so switching it on or off
never clears or reuses the cache of the real GPU.

A flat attribute read through `V_INTERP_MOV_F32 P0` now returns the provoking vertex on every
interpolation route. Before, the barycentric and AMD routes returned the first vertex of the
primitive even when the last vertex was the provoking one.

## Diagnostics

The first GPU log line names the selected path:

```text
GPU compatibility: Classic Render Pass enabled (legacy Intel Vulkan driver, driver family 101)
GPU compatibility: emulating legacy Intel Gen9 capabilities (SOS_EMULATE_GPU=intel-gen9) on vendor=0x10de ...
GPU compatibility: Dynamic Rendering enabled, vendor=0x10de device=... driver=...
```

Crash reports add the active mode to the rendering summary:

```text
rendering: vkCmdBeginRendering #4 IN PROGRESS ... rendering_mode=classic_render_pass
```

A pass that cannot be represented as a classic render pass is named once in the log and stays on
dynamic rendering. That is a diagnostic signal, not a silent fallback.

## Rect lists, quad lists and render target feedback

None of these changes has been checked on a GPU yet.

- Vulkan has no rect or quad list. The renderer draws them as patches through generated
  tessellation shaders. The evaluation shader now picks each quad corner by comparing
  `gl_TessCoord` with 0.5 instead of truncating it, so a corner placed at 0.99999 no longer
  collapses one of the quad's two triangles. With clip distance emulation the generated stages
  forward the distances in location 0 and the other outputs one location up.
- The fragment shader that only discards (clip distances without a pixel shader) is now kept in
  the pipeline cache. These shader changes raised the pipeline key version, so existing pipeline
  caches are rebuilt once.
- Without `VK_EXT_attachment_feedback_loop_layout` (including Classic Render Pass), a draw that
  samples its own color target samples a copy taken before the draw instead of the target in
  `GENERAL` layout. Devices with the extension keep the feedback loop layout.
- Without per-pipeline provoking vertex mode, a change between first and last provoking vertex
  ends the render pass.
- `SOS_QUAD_LIST_ROUTE=geometry` is an alternative route with limited device testing: quad lists drawn by a vertex shader
  alone become four-vertex primitives that a generated geometry shader turns into two triangles
  (corners 0, 1, 3, 2), and a flat input takes the quad's provoking vertex on both triangles. On
  Android, `quad_list_route = geometry` in `sons_of_sparta.ini` sets it. It is off by default and
  needs geometry shaders; without them, for rect lists, and for draws with guest tessellation or
  geometry stages, tessellation stays.
- `SOS_QUAD_LIST_ROUTE=triangles` (Android: **Quad Rendering > Indexed Triangles**)
  is another alternative route, from Dragon's Crown Pro PC 2.1.0: a direct quad list draw is
  expanded into an index list of two triangles per quad (keeping the provoking vertex and the
  winding, primitive restart resolved during the expansion), without tessellation or geometry
  shaders. Indirect draws stay on tessellation. Off by default.
- Vertex input (from Dragon's Crown Pro PC 2.2.0): with Qualcomm's own Windows driver on the Adreno
  X2-45, the renderer leaves `VK_EXT_vertex_input_dynamic_state` off and keeps vertex formats and
  strides in each pipeline, in its own cache folder (suffix `-svi`). The legacy Intel Windows
  drivers above and their emulated profile do the same. Every other GPU and driver,
  Android and Turnip included, keeps dynamic vertex input. The log names the choice in
  `GPU: vertex input static|dynamic (...)`. `SOS_VERTEX_INPUT=static` or `dynamic` forces one for a
  comparison; `dynamic` cannot turn on an extension the driver lacks. On every GPU without the
  extension, a pipeline is reused, or loaded from disk, only when its vertex formats and strides
  still agree with its key. Not yet confirmed on X2-45 hardware.
- Float min, max, med3 and the clamp output modifier treat NaN like the GPU (shadPS4 #5257): a NaN
  operand gives the other one, and a clamped NaN becomes 0. Shader caches from earlier builds are
  rebuilt once (shader binary version 13, pipeline key version 9).
- On a Qualcomm GPU (vendor `0x5143`), or with `SOS_ISSUE84_DIAG=1`, the log starts with
  `Issue84 diag: active ...` (with the device, `vertex_input=static` or `dynamic`, and `quad_lists=`
  naming the route) and then has up to 32 unique `Issue84 diag [<category>]` draws, up to 48
  `Issue84 diag [pipeline]` first-use samples and up to five `Issue84 summary` lines, which count
  the draws and pipelines that carry their vertex formats (`fixed_vertex_input_draws=`,
  `fixed_vertex_input_pipes=`). A Bug Report with a clipped log keeps these lines.

## Known limitations

- Missing text and scenery on HD Graphics 530 and UHD 630 (issues #2 and #9) was still reported with
  v0.2.0 (also SOS-CAKPCQ), and the v0.3.0 vertex input and buffer arena changes have not been
  checked on that hardware. A Bug Report or a manual run from an affected system is still needed.
- The driver branch match is intentionally limited to Gen9/Gen9.5 Windows Intel devices. A newer
  driver for those devices is still covered by the branch match; a different Intel architecture is
  not.
- Linux Mesa ANV is not affected by this Windows driver policy and keeps dynamic rendering.
- Auxiliary host passes still use dynamic rendering as listed above.
- The rect and quad list changes, the feedback snapshot and the geometry quad route are
  implemented but not proven on any GPU in this port, Qualcomm Adreno included.
- 8 and 16 bpp tiled textures (the menu and subtitle font atlases among them) are tiled and detiled through 32-bit
  words on drivers without 8-bit or 16-bit storage buffers (Turnip on the Adreno A635 family, Motorola Edge 30): the
  byte shader those drivers cannot run is the suspected cause of text broken into vertical lines there. The log names
  each such pipeline once (`uses 32-bit word access`); the fix has a headless round-trip test but has not been seen on
  the phone yet.
