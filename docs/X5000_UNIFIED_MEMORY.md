# X5000 Unified Memory (`-tauma`)

## Overview

`-tauma` enables the opt-in unified-memory path for the X5000 GPU driver. Instead of
leaving resources that are not used for scanout in the native BIOS UMA carve-out, it
routes eligible allocations to pageable system-memory backings while keeping scanout,
special, and auxiliary allocations native.

`-tauma` is the only switch. The complete path is enabled together:

- pageable system-memory backing for eligible resources
- native-small placement: up to 96 MiB of the native carve-out is reserved for small
  (<= 64 MiB) textures to keep create/use/release latency low
- hot backing cache: up to 256 MiB of recently released same-task backings are cached
- PTE mapping and release coalescing, including unmap coalescing
- pooled backing hand-back with large buffer-pool buckets on machines with enough RAM
- dynamic Metal working-set/segment budgets and OpenGL command budgets through the
  existing `UserPatchEngine` UBC page cache
- runtime residency tracking and telemetry under `debug.turboapu_uma`

The path is inactive unless `-tauma` is present and the hardware profile has
`supportsUnifiedMemory` (Renoir / Lucienne / Cezanne / Barcelo). Before installing
kernel routes, `X5000Memory` verifies the IOAcceleratorFamily2 and AMDRadeonX5000
binary ABIs. IOAccelerator routes are not installed on unsupported profiles, and the
Metal/OpenGL budget sites are only exposed to `UserPatchEngine` after both ABI checks
install successfully. APFS verification restores the original page bytes through the
same page cache.

## Telemetry

- `sysctl debug.turboapu_uma` — placement, residency, pool, hot cache, PTE, budget,
  latency and size histograms, and failure counters
- IORegistry on the GPU: `TurboAPUUnifiedMemory` (`active` or an `off: ...` reason),
  `TurboAPUUnifiedMemoryPoolBuckets`, `TurboAPUUnifiedMemoryHandBack`,
  `TurboAPUUnifiedMemoryPTECoalescing`, `TurboAPUUnifiedMemoryNativeSmall`,
  `TurboAPUUnifiedMemoryNativeSmallBudgetMiB`, `TurboAPUUnifiedMemoryUnmapCoalescing`,
  `TurboAPUUnifiedMemoryHotCache`, `TurboAPUUnifiedMemoryHotCacheBudgetMiB`

The failure counters should remain zero:

`allocation_failures`, `mapping_tracking_failures`, `mapping_va_changes`,
`native_small_tracking_failures`, `pte_fallbacks`, `pte_map_fallbacks`,
`pte_unmap_fallbacks`, and `scanout_denials`. `pool_return_skips` counts dying
backings that the hand-back checks declined and freed through the native path; it is
not an allocation failure.

## Test Coverage

Host tests in `Tests/test_memory_policy.cpp` are run by `make test`. They cover:

- primary-backing placement rules and native-small eligibility/budget checks
- residency state transitions
- alignment, wired budget, single-allocation, recommended working-set, and native/UMA
  OpenGL command budget calculations
- large pool-bucket selection and carve-out edge cases
- telemetry latency/size/lifetime/batch buckets
- unique in-page matching for the OpenGL resource-budget signature

The host tests do not exercise kernel route installation, kernel ABI checks, or live
UMA behavior. Those require on-hardware validation using the Metal/OpenGL budget probes,
resource churn/leak checks, and pressure workloads. Diagnostic logs should be checked
for `TurboAPU` messages from the `UnifiedMemory` subsystem.

## Validation Log

The current implementation has been exercised on one machine:

- Renoir `0x1636`, 64 GiB RAM, 512 MiB BIOS UMA carve-out
- macOS 26.7.4 (`25G429`), Darwin 25.6.0, x86_64

Observed on that configuration:

- `debug.turboapu_uma.active = 1`, `feature_flags = 511`
- `metal_budget_pages = 2`, `gl_budget_sites = 3`
- Metal private buffers/render targets/IOSurfaces, 4x MSAA, managed and purgeable
  probes pass, including a 36-group pressure case (> 1 GiB) and a 736-group run
  (27,686 MiB managed primary growth, 4,911 evictions, 1,472 rewires)
- OpenGL texture, MSAA/depth-stencil and 576 MiB VBO readbacks pass; the full texture
  case grows managed primary backing by ~800 MiB, beyond the 512 MiB carve-out
- resident texture read rates stay around 31-36 GiB/s from 256 MiB through 3 GiB
- concurrent GPU/CPU/memory pressure, 4K export/HEVC, and mixed UI animation stress
  completed with no new GPU resets or panics and all failure counters at zero

## Limitations

- The path remains opt-in and experimental. Only the configuration above has been
  validated end-to-end; other Renoir-family IDs and macOS versions need per-machine
  testing even though the ABI checks are implemented for macOS 13-26.
- External display hotplug, system sleep/wake, and long-duration soak tests have not
  been validated with this implementation.
- Hot-cache hit rates depend on the workload; create/release patterns that release
  resources at process teardown may not populate it.
- Unified-memory PTEs are 4 KiB, so dependent-load latency can be higher than native
  large-page carve-out mappings.
- See [PROVENANCE.md](PROVENANCE.md) for binary provenance.
