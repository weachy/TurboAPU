# TurboAPU Architecture

## 1. Design Principles
- **Independent Interoperability Implementation**: Implemented from public AMD hardware specifications, reverse-engineering of Apple's macOS kernel/user-space binaries (documented in [PROVENANCE.md](PROVENANCE.md)), and BSD-3-Clause open-source SDKs (`Lilu` and `MacKernelSDK`).
- **macOS 13 – 26 Compatibility**: Targets Darwin 22 (macOS 13 Ventura) through Darwin 25 (macOS 26 Tahoe) exclusively, with runtime `KernelVersion` dispatch and graceful fallback.
- **Multi-Form-Factor & Dual-GPU Support**:
  - **Laptops**: Internal eDP + external displays, Clamshell Mode (lid closed promotes external display to primary).
  - **Desktops / Mini PCs**: No assumption of an internal panel or `FB0`; supports headless/external-only output across any framebuffer index.
  - **Dual-GPU Arbitration**: Yields to an active Apple `AMDRadeonX6000` AMD dGPU or active NVIDIA dGPU driver unless `-taforceigpu` is set.

## 2. Four-Layer Decoupled Architecture

```text
TurboAPU/
├── Specs/                        # Per-architecture data-driven user-space patch specs (user_patches_gfx9.json)
├── TurboAPU/
│   ├── Core/                     # Boot-args (-ta*), PCI discovery, HardwareProfile, PatternMatch
│   ├── Subsystems/
│   │   ├── Memory/               # X5000 UMA placement/residency policy, pageable backing, GL budget
│   │   ├── UserSpace/            # Spec-driven UBC page transaction engine + generated constexpr tables
│   │   └── Media/                # VCN2 X5000<->X6000 hardware video decode/encode bridge
│   ├── Backends/
│   │   ├── VegaGfx9/             # Raven..Barcelo (AccelX5000, HwLibsPatcher, X5000MemoryFallback, DcnSurfaceAbi, BacklightPanelData, AudioDcn)
│   │   └── Rdna2Gfx103/          # Reserved extension point for RDNA 2 APUs (reuses UserPatchEngine + Specs/user_patches_gfx103.json)
│   └── Firmware/                 # linux-firmware manifest & build-time fetcher (zero blobs in Git)
├── Tests/                        # Host C++17 unit tests, gen_patches.py, audit, and KC/dyld verifiers
└── .github/workflows/            # CI build/test, artifact upload, and tagged Release automation
```

### Data-Driven Patch Pipeline (Single Source of Truth)
- User-space binary signatures (Metal, OpenGL/OpenCL, VDA/VideoToolbox) are declared once per GPU architecture in `Specs/user_patches_<arch>.json`.
- `Tests/gen_patches.py` compiles each JSON manifest into a `constexpr` C++ table (`UserPatchesGfx9.generated.hpp`) verified by `make audit` (`--check`), while `Tests/verify_dyld_signatures.py` validates the exact same JSON signatures offline against `dyld_shared_cache` and `GLDriver.bin`.
- Future RDNA 2 support can reuse `UserPatchEngine` and `DisplayPatches::resetFromSpecs` directly by adding `Specs/user_patches_gfx103.json`, paired with a dedicated `AMDRadeonX6000` kernel backend under `Backends/Rdna2Gfx103/`.

See [PROVENANCE.md](PROVENANCE.md) for per-module binary provenance and [INTEROP_NOTES.md](INTEROP_NOTES.md) for empirical macOS 13–26 ABI and hardware bring-up findings.

## Unified Memory Path
- `-tauma` is opt-in and limited to hardware profiles with `supportsUnifiedMemory` (Renoir / Lucienne / Cezanne / Barcelo). The native allocator remains the default when the flag is absent.
- `X5000Memory` verifies the IOAcceleratorFamily2 and AMDRadeonX5000 binary ABIs before installing routes, then uses pageable system-memory backings for eligible resources while keeping scanout, special, and auxiliary allocations native.
- `-tauma` turns on the complete path at once: native-small placement (96 MiB carve-out budget), hot backing cache (256 MiB), PTE map/release coalescing, pooled hand-back, and dynamic Metal/OpenGL budgets. There are no separate tuning switches. IOAccelerator hooks and user-space budget sites are only installed/exposed after the device profile and both ABI checks allow the path.
- `UserPatchEngine` discovers the Metal and OpenGL budget sites through its existing UBC page/cache path, so APFS verification restores the original bytes.

## 3. Core Boot-Arg & Diagnostic Reference
- User-facing flags are documented in [README.md](../README.md).
- Developer/A/B diagnostic flags (not intended for normal use):
  - `-tanopsp`: bypass PSP TA/ASD payload replacement.
  - `-tasmustub`: force legacy `isSMURunning` stub instead of live SMU probe.
  - `-tasuppressgpu`: log and return from `doGPUPanic` / missing-accel IRI3 instead of panicking.
  - `-tadump`: panic inside `wrapPowerUp` with accelerator/HWServices probe state.
