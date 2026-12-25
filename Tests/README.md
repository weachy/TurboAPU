# TurboAPU Test Suite

This directory contains host-side offline unit tests, patch codegen/compliance scripts, and cross-version macOS 13–26 binary verification tools. They maximize coverage across APU generations and topologies (Ryzen 2000–5000, Barcelo/-R, planned RDNA 2, headless desktop/mini-PC APUs, and AMD/NVIDIA dual-GPU setups) without requiring the full matrix of physical hardware.

## Quick Commands

Run from the repository root:

```bash
make test         # Compile and run all C++17 host unit tests (runs gen-patches first)
make gen-patches  # Regenerate UserPatchesGfx9.generated.hpp from Specs/user_patches_gfx9.json
make verify-kc    # Verify KernelCollection symbols across macOS 13 / 14 / 15 / 26
make verify-dyld  # Verify user-space dyld_shared_cache & GLDriver signatures from Specs/*.json
make audit        # Run gen-patches --check and repository hygiene/provenance audit
```

To populate read-only local samples for `verify-kc` and `verify-dyld` (ignored by Git):

```bash
python3 Tests/collect_macos_samples.py --root /
```

## File Inventory

| File | Purpose | Coverage |
| :--- | :--- | :--- |
| `test_hardware_profile.cpp` | APU family profile & dual-GPU detection | Raven / Picasso / Raven2 / Renoir / Lucienne / Cezanne / Barcelo, planned RDNA 2, Navi 10–23 dGPU |
| `test_pattern_match.cpp` | Masked byte-pattern scanner | Exact match, `0x00` wildcard mask, null-pointer & bounds guards |
| `test_vega_regs.cpp` | DCN register offsets & firmware mapping | DCN 1.0 vs. DCN 2.1 pipeline parameters, `FirmwareStore` official `linux-firmware` mapping |
| `test_backlight_vram.cpp` | Backlight (incl. OLED) & ATOMBIOS VRAM | External-display suppression (`None`), PWM, OLED AUX nits (`-taoled`), VRAM descriptors |
| `test_topology_vrr_dualgpu.cpp` | Multi-form-factor topology, VRR & dual-GPU matrix | Desktop/mini-PC (`FB0`/`FB1`/`FB2`), clamshell mode, wake retrain, VRR ranges, AMD+AMD and AMD+NVIDIA yield policies |
| `test_subsystems.cpp` | Phase 3 subsystem logic | `PagePatchCache`, VCN 1.0/2.2 codec masks & quota recovery, 512 MB UMA budget, DCN 1.0/2.1 audio |
| `test_display_patches.cpp` | User-space Metal & GL display patches | macOS 13–26 Metal & OpenGL dual-source patching via `DisplayPatches` |
| `test_memory_fallback.cpp` | Low-UMA (`< 1 GiB`) memory fallback & GART sizing | Threshold detection, `computeLowUmaGartSize` (25% RAM, 256 MiB aligned, `[1 GiB, 4 GiB]` clamp), strict `onlyNonVisible` enforcement, visible-pool deferral on low UMA, normal-UMA ordering |
| `test_memory_policy.cpp` | X5000 unified-memory policy & GL budget patch | Placement eligibility, native-small hybrid budget, residency transitions, wired/working-set budgets, carve-outs, pool buckets, telemetry buckets, GL signature uniqueness |
| `gen_patches.py` | Patch table generator & drift check | Compiles `Specs/user_patches_gfx9.json` into `UserPatchesGfx9.generated.hpp` (`--check` used in CI) |
| `collect_macos_samples.py` | Local macOS sample collector | Links/copies read-only KC, `dyld_shared_cache`, and GLDriver samples into `./macos-samples/` |
| `verify_kc_symbols.py` | Cross-version KernelCollection validator | Checks target kexts (incl. X6000/X6000HWServices/X6000HWLibs), C++ symbols, instruction patterns, and route prologue safety across macOS 13.6.7 / 14.3 / 14.8.9 / 15.8.1 / 26.7.1 / 26.7.4 |
| `verify_dyld_signatures.py` | Cross-version user-space signature validator | Validates `Specs/user_patches_gfx9.json` (or `--spec <path>`) against `dyld_shared_cache_x86_64h` slices (incl. `X6000MTL`/`26.7.4`) and `AMDRadeonX5000GLDriver` with full-span 4 KB page-boundary checks |
| `audit_compliance.py` | Repository hygiene & provenance audit | Verifies BSD-3-Clause SPDX headers, absence of binary firmware/system samples or local absolute paths, `LICENSE`, `Firmware/manifest.json`, and `docs/PROVENANCE.md` |

> **Note**: Behaviors involving physical hardware register timing, panel illumination, sleep/wake waveforms, and audio DMA still require final validation on real hardware.
