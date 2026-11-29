# GPU compatibility

The Vulkan renderer uses dynamic rendering (`vkCmdBeginRendering`) by default. Some legacy
Intel Windows Vulkan drivers crash inside `igvk64.dll` while starting a render pass. The crash has
been reproduced at the same driver offset (`igvk64.dll+0x5cfab2`) on Skylake and Gen9.5 systems,
including the SOS-FMMSGD report on an Intel HD Graphics 530 with driver 31.0.101.2115.

## Legacy Intel policy

Classic render passes (`vkCmdBeginRenderPass`) are enabled for the whole guest renderer on:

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

## Diagnostics

The first GPU log line names the selected path:

```text
GPU compatibility: Classic Render Pass enabled (legacy Intel Vulkan driver, driver family 101)
GPU compatibility: Dynamic Rendering enabled, vendor=0x10de device=... driver=...
```

Crash reports add the active mode to the rendering summary:

```text
rendering: vkCmdBeginRendering #4 IN PROGRESS ... rendering_mode=classic_render_pass
```

A pass that cannot be represented as a classic render pass is named once in the log and stays on
dynamic rendering. That is a diagnostic signal, not a silent fallback.

## Known limitations

- The HD Graphics 530 workaround has not been validated on real HD Graphics 530 hardware. The
  next release needs a Bug Report or a manual run from the reporter.
- The driver branch match is intentionally limited to Gen9/Gen9.5 Windows Intel devices. A newer
  driver for those devices is still covered by the branch match; a different Intel architecture is
  not.
- Linux Mesa ANV is not affected by this Windows driver policy and keeps dynamic rendering.
- Auxiliary host passes still use dynamic rendering as listed above.
