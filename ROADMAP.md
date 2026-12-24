# TurboAPU Roadmap

## `v0.7.4` — Vega / GFX9 (In Development)
- Full `AMDRadeonX6000Framebuffer` + `AMDRadeonX5000HWLibs` + `AMDRadeonX5000` bring-up across macOS 13–26 (`Darwin 22–25+`).
- Multi-form-factor display support: internal eDP + backlight PWM curve generation, external DP/HDMI hotplug, clamshell mode, ProMotion / VRR, and dual-GPU arbitration.
- DCN HDMI/DP audio (`AudioDcn`) with `AppleALC` coexistence guards.
- Data-driven user-space patch engine (`Specs/user_patches_gfx9.json` → `UserPatchesGfx9.generated.hpp`) covering Metal 1-SE/RBPlus, OpenGL dual-source/OpenCL, and VDA/VideoToolbox.
- VCN2 `X5000 <-> X6000` media bridge with `processCommand` guard and `MMHUB` `VM_FAULT_INFO` reset recovery.

## `v0.7.x` — Vega Media, Hardening & Cross-Version Polish
- Resolve VCN2 hardware encode (`H.264` / `HEVC`) on macOS 13 (`Ventura`) and macOS 14 (`Sonoma`).
- Expand live-machine test coverage across Raven / Picasso (`DCN 1.0` / `VCN 1.0`), Renoir / Lucienne, Cezanne, and Barcelo-R APUs.
- Add unit tests for dynamic `Specs/*.json` parameter injection and automate tagged Release packaging with SHA-256 checksums.
- *(Deferred / Low Priority)* VP9 hardware decode via `VADriver2` codec-slot repurposing (low ROI vs. CPU decode and potential conflict with RDNA 2 AV1 decode).
- Validate the opt-in `-tauma` unified-memory path (pageable backing, native-small placement, hot cache, Metal/OpenGL budgets, and PTE coalescing) across Renoir / Lucienne / Cezanne / Barcelo hardware and macOS 13–26.
- Keep the native low-UMA allocator as the default for `< 1 GiB` BIOS carve-outs until `-tauma` has enough hardware coverage to become the default.

## `v0.8.0` — RDNA 2 / GFX10.3 APU Support (Planned)
- Add `Specs/user_patches_gfx103.json` reusing `UserPatchEngine` and `DisplayPatches::resetFromSpecs`.
- Implement `TurboAPU/Backends/Rdna2Gfx103/` kernel backend for Rembrandt / Mendocino (`660M` / `680M`, `DCN 3.1`, `VCN 3.1`) targeting `AMDRadeonX6000`.
- Extend `Tests/verify_kc_symbols.py` and `Tests/verify_dyld_signatures.py` for GFX10.3 signatures.
