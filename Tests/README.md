# TurboAPU Test Suite

This directory contains host-side offline unit tests, patch codegen/compliance scripts, and cross-version macOS 13–26 binary verification tools. They maximize coverage across APU generations and topologies (Ryzen 2000–5000, Barcelo/-R, planned RDNA 2, headless desktop/mini-PC APUs, and AMD/NVIDIA dual-GPU setups) without requiring the full matrix of physical hardware.

## Quick Commands

Run from the repository root:

```bash
make test         # Run C++17 host tests and offline benchmark checks (runs gen-patches first)
SANITIZE=1 python3 -B Tests/bar5/replay.py  # Run BAR5 startup tests with ASan and UBSan
make uma-probe    # Build the optional macOS 4K hardware decode and Metal probe
make uma-textures # Build the optional private texture lifetime probe (macOS, UMA telemetry v2)
make uma-experience # Build the optional AVKit, Dock and WebKit probe (macOS 14+)
make uma-present    # Build the optional test-window motion probe (macOS 14.4+)
make gen-patches  # Regenerate UserPatchesGfx9.generated.hpp from Specs/user_patches_gfx9.json
make verify-kc    # Verify KernelCollection symbols across macOS 13 / 14 / 15 / 26
make verify-dyld  # Verify user-space dyld_shared_cache & GLDriver signatures from Specs/*.json
make audit        # Run gen-patches --check and repository hygiene/provenance audit
```

To populate read-only local samples for `verify-kc` and `verify-dyld` (ignored by Git):

```bash
python3 Tests/collect_macos_samples.py --root /
```

See the [optional benchmark guide](../docs/UMA_BENCHMARK.md) for the macOS requirements,
input checks and timing limits. The new Python checks in `make test` run offline.

The dyld and GL validator also recognizes macOS 26.7.5 samples. On a running
TurboAPU system the live driver may contain patched pages. If the cache differs,
collect a clean sample of the same build before comparing hit counts.

## File Inventory

| File | Purpose | Coverage |
| :--- | :--- | :--- |
| [`uma_frame_probe.m`](../Tools/uma_frame_probe.m) | Optional live test on macOS | 4K H.264 or HEVC hardware decode, Metal composition, offscreen pixel check, UMA and VCN deltas, [display-paced serial and pipelined tests](../docs/UMA_BENCHMARK.md#display-paced-comparison) on macOS 14+ |
| `test_uma_bench.py` | Offline benchmark checks | Display budgets, power, boot profiles, clock policy, trial order, counter availability and report aggregation |
| [`uma_experience.py`](../Tools/uma_experience.py) | [Local daily-use measurements](../docs/UMA_BENCHMARK.md#daily-use) | AVKit first-frame readiness and seeks, Dock transitions with idle controls, WebKit scrolling with and without video |
| [`uma_present.py`](../Tools/uma_present.py) | [Window motion and capture controls](../docs/UMA_BENCHMARK.md#window-motion) | Paired paused and playing trials, unobserved controls, optional Mission Control. |
| `test_uma_experience.py` | Offline checks | First open classification, seek offsets, scroll intervals, WebKit millisecond rounding, missing video counters, idle controls and failure handling |
| `test_uma_daily.py` | Offline checks | Matched daily trials, repeats, archived clock guard and VCN readiness, input fingerprints and error counters |
| [`uma_texture_probe.m`](../Tools/uma_texture_probe.m) | Optional GPU test | 720p through 4K private textures, normal and constrained native allocation, warm-up pixel checks, per-trial CSV and mapped cache telemetry |
| `test_hardware_profile.cpp` | APU family profile & dual-GPU detection | Raven / Picasso / Raven2 / Renoir / Lucienne / Cezanne / Barcelo, planned RDNA 2, Navi 10–23 dGPU |
| `test_pattern_match.cpp` | Masked byte-pattern scanner | Exact match, `0x00` wildcard mask, null-pointer & bounds guards |
| `test_vega_regs.cpp` | DCN register offsets & firmware mapping | DCN 1.0 vs. DCN 2.1 pipeline parameters, `FirmwareStore` official `linux-firmware` mapping |
| `test_backlight_vram.cpp` | Backlight & ATOMBIOS VRAM | External suppression (`None`), PWM, VESA DPCD, OLED (2% floor) & HDR AUX nits, curves, VRAM descriptors |
| `test_display_protocol.cpp` | DisplayID 1.3, eDP 1.4+ DPCD & VESA backlight | DisplayID 1.3 repair, CTA-861 HDR luminance, eDP `0x0010` rate normalization, VESA `0x0701`-`0x0726` parsing |
| `test_topology_vrr_dualgpu.cpp` | Multi-form-factor topology, VRR & dual-GPU matrix | Desktop/mini-PC (`FB0`/`FB1`/`FB2`), clamshell mode, wake retrain, VRR ranges, AMD+AMD and AMD+NVIDIA yield policies |
| `test_subsystems.cpp` | Phase 3 subsystem logic | `PagePatchCache`, VCN 1.0/2.2 codec masks, ring bounds, stamp wraparound & quota recovery, stable-clock provider selection and fallback, 512 MB UMA budget, DCN 1.0/2.1 audio |
| [`trial.py`](../Tools/vcn_repro/trial.py) | Optional VCN2 decode ring regression | Compiles by default. The [isolated 25G450 workload](../docs/TESTING_AND_DEBUGGING.md#vcn2-decode-ring-regression) checks hardware video progress and both clear counters. |
| `vcn_repro/ring.py` | Offline VCN2 decode ring hooks | TTL handle ownership, distinct queues, stamp wraparound, write index, invalid geometry, recovery during native init and both live clear counters |
| `vcn_repro/replay.py` | Offline VCN2 reset and replay | Checks a reduced 25G450 trace and runs the reset handlers with mocked queues, shared users, partial failures, interrupt restoration and MMHUB fault changes |
| `vcn_repro/fence.py` | Offline VCN2 fence packets | Checks decode, encode and low-latency submissions, native dispatch, command sizes, template preservation, short writes and failed submissions |
| `test_display_patches.cpp` | User-space Metal & GL display patches | macOS 13–26 Metal & OpenGL dual-source patching via `DisplayPatches` |
| `test_memory_fallback.cpp` | Low-UMA (`< 1 GiB`) memory fallback & GART sizing | Threshold detection, `computeLowUmaGartSize` (25% RAM, 256 MiB aligned, `[1 GiB, 4 GiB]` clamp), strict `onlyNonVisible` enforcement, visible-pool deferral on low UMA, normal-UMA ordering |
| `test_memory_policy.cpp` | X5000 unified-memory policy & GL budget patch | Placement, residency, budget limits, cache ownership, release scopes, address-space isolation, registry hashing, PTE statistics and GL signatures |
| [`bar5/replay.py`](bar5/replay.py) | Offline Vega GFX9 startup and address conversion | Simulates delayed PCI resources and offset reads, the shared retry budget, persistent read failure, valid zero offsets, invalid mappings, register bounds, caching and dual-GPU selection. |
| [`uma_dma/replay.py`](uma_dma/replay.py) | Offline X5000 DMA page-table updates | 128 cases cover batch sizes around the 256-entry limit, native fallback, pool changes, thread ownership and nested unmaps across VM contexts. |
| `bench_uma_lookup.py` | Optional host microbenchmark | Timed unmap lookup with matched synthetic mappings in the tagged and checkout implementations |
| `gen_patches.py` | Patch table generator & drift check | Compiles `Specs/user_patches_gfx9.json` into `UserPatchesGfx9.generated.hpp` (`--check` used in CI) |
| `collect_macos_samples.py` | Local macOS sample collector | Links/copies read-only KC, `dyld_shared_cache`, and GLDriver samples into `./macos-samples/` |
| `verify_kc_symbols.py` | Cross-version KernelCollection validator | Checks target kexts (incl. X6000/X6000HWServices/X6000HWLibs), C++ symbols, instruction patterns, and route prologue safety across macOS 13.6.7 / 14.3 / 14.8.9 / 15.8.1 / 26.7.1 / 26.7.4 / 26.7.5. On 26.7.5, also compares X5000/X6000 clock dispatch and checks that X5000 `unmapVA` calls `unmapVMPT` before `endDMAUpdates`. Checks VCN2 ring guards, queue reference counts and TTL fence commands on the same sample. |
| `verify_dyld_signatures.py` | Cross-version user-space signature validator | Validates `Specs/user_patches_gfx9.json` (or `--spec <path>`) against `dyld_shared_cache_x86_64h` slices (incl. `X6000MTL`/`26.7.4`) and `AMDRadeonX5000GLDriver` with full-span 4 KB page-boundary checks |
| `audit_compliance.py` | Repository hygiene & provenance audit | Verifies BSD-3-Clause SPDX headers, absence of binary firmware/system samples or local absolute paths, `LICENSE`, `Firmware/manifest.json`, and `docs/PROVENANCE.md` |

The subsystem tests cover the SMU12 clock floor, numeric and legacy profile selection, and invalid firmware bounds.

> **Note**: Behaviors involving physical hardware register timing, panel illumination, sleep/wake waveforms, and audio DMA still require final validation on real hardware.
