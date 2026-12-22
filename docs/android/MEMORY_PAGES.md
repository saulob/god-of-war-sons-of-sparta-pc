# Memory pages: 4 KiB and 16 KiB

Two separate questions, with two separate answers:

| Question | Answer |
|---|---|
| Is the APK aligned for 16 KiB pages? | **Yes.** `libsos_android.so` links with `-Wl,-z,max-page-size=16384`; native libraries are stored so that `zipalign -c -P 16` passes; `tools\build-android.ps1` checks every `LOAD` segment of every packaged library (alignment at least 0x4000) and stops otherwise. The package installs and its launcher starts on a 16 KiB-page kernel |
| Does the game run on a 16 KiB-page kernel? | **No.** The CPU translator, FEXCore, needs 4 KiB pages. `guest_cpu_init` (`src\guest_cpu_fex.cpp`) refuses other page sizes with "FEXCore needs 4 KiB pages; this kernel uses N-byte pages", before any game code starts |

The device report in **Recovery tools** and Share Device Diagnostics show the page size, and say whether only the APK
or also the translator fits.

## Why FEXCore cannot be adapted safely

Investigated in the pinned FEX source (`f2b679f6`) and in Dragon's Crown Pro PC's notes:

- `FEXCore/include/FEXCore/Utils/TypeDefines.h` defines `constexpr size_t FEX_PAGE_SIZE = 4096` and
  `FEX_PAGE_SHIFT = 12`, documented as "FEX assumes an operating page size of 4096". It is a compile-time constant
  used at about 150 places.
- `Utils/Allocator/64BitAllocator.cpp` keeps one bit per 4 KiB page, rejects addresses and file offsets that are not
  4 KiB-aligned, and asserts `sizeof(LiveVMARegion) == FEX_PAGE_SIZE`.
- `Interface/Core/LookupCache.cpp/.h` sizes its page table as one entry per 4 KiB of guest address space.
- `Interface/Core/CodeCache.cpp` finalizes, relocates and marks executable code page by page in 4 KiB units.

On a 16 KiB kernel, `mmap`, `mprotect` and `munmap` refuse 4 KiB-aligned ranges that are not 16 KiB-aligned, so each
of these paths would fail or protect too much. Changing the constant would change FEX's code cache format, its
self-modifying-code tracking and its allocator together. That is a FEX fork, not a patch. Emulating 4 KiB granularity
on top of 16 KiB pages (protecting a whole 16 KiB page for a 4 KiB request) is the unsafe workaround the project rules
exclude: it would let guest writes reach memory meant to be read-only, or fault on memory meant to be writable.

Upstream FEX has no 16 KiB support at this pin. The path forward is an upstream FEX change or a later pin that has one.

## Other parts

| Part | 16 KiB state |
|---|---|
| JNI and Java | Page-size neutral |
| Native libraries (`libsos_android.so`, `libc++_shared.so`, libadrenotools hooks) | 16 KiB-aligned, checked at build time |
| Guest memory runtime (`src\runtime_*`) | Reached only after `guest_cpu_init`, so never on a 16 KiB kernel |
| Bundled drivers | Each pin declares the page size it loads on (`page-size` in `android\drivers\*.txt`); the selector lists only fitting drivers |

## Tests

`android-package` checks the alignment rules of the build script and the driver pins' page sizes;
`AndroidDiagnosticsTests` checks that a 4 KiB-segment driver is refused on 16 KiB pages. There is nothing to test for
16 KiB execution, because it is refused.
