# TurboAPU

[![Release](https://img.shields.io/github/v/release/weachy/TurboAPU?include_prereleases&color=007ec6)](https://github.com/weachy/TurboAPU/releases) [![Downloads](https://img.shields.io/github/downloads/weachy/TurboAPU/total?color=brightgreen)](https://github.com/weachy/TurboAPU/releases/latest) [![CI](https://github.com/weachy/TurboAPU/actions/workflows/ci.yml/badge.svg)](https://github.com/weachy/TurboAPU/actions/workflows/ci.yml)

**TurboAPU** is a BSD-3-Clause licensed Lilu kernel extension bridging Apple's native `AMDRadeonX5000` / `AMDRadeonX6000` graphics stack to AMD Vega (GFX9) APUs—with an extensible backend architecture designed for future RDNA 2 (GFX10.3) APUs—on **macOS 13 (Ventura) through macOS 26 (Tahoe)**.

> [!NOTE]
> `TurboAPU` is in active development. See [CHANGELOG.md](CHANGELOG.md), [ROADMAP.md](ROADMAP.md), and [CONTRIBUTING.md](CONTRIBUTING.md) for release notes, planned work, and contribution guidelines.

## Supported Platforms

- **macOS**: macOS 13 (Ventura) – macOS 26 (Tahoe) (`Darwin 22–25`)
- **Supported Hardware**:
  - **Vega / GCN5 (GFX9) APUs**: Raven Ridge, Picasso, Raven2 (`DCN 1.0` / `VCN 1.0`) & Renoir, Lucienne, Cezanne, Barcelo (`DCN 2.1` / `VCN 2.2`)
  - **RDNA 2 APUs**: Architectural extension point reserved (`Backends/Rdna2Gfx103/`)
  - **Out of Scope**: RDNA 3+ APUs without native Apple driver counterparts

## Installation

1. Download the latest `Release` build (or `Debug` for troubleshooting) from [Releases](https://github.com/weachy/TurboAPU/releases).
2. Add `TurboAPU.kext` to your OpenCore `EFI/OC/Kexts/` and `config.plist` (`Kernel -> Add`) in this load order:
   1. `Lilu.kext` (`1.6.0` or newer)
   2. `TurboAPU.kext`
   3. `AppleALC.kext` (must load **after** `TurboAPU.kext`)
3. Optional boot arguments in `config.plist` (`NVRAM -> Add -> boot-args`):
   - Add `-taoled` if your laptop uses an OLED internal panel.
   - Add `-tauma` if your BIOS UMA framebuffer size is `< 1 GiB` (experimental; see `Known Limitations` for more details).
   - Add `-tavcn1` on Raven / Picasso / Raven2 to opt in to the ported VCN 1.0 hardware decoder (optionally `-tavcn1hevc -tavcn1hevc10 -tavcn1avcenc -tavcn1hevcenc`; see [docs/VCN2_MEDIA_BRIDGE.md](docs/VCN2_MEDIA_BRIDGE.md)).

## Known Limitations

- **UMA Framebuffer Size (`< 1 GiB`)**: The default path keeps the native low-UMA allocator. The experimental `-tauma` path adds pageable system-memory backing on Renoir / Lucienne / Cezanne / Barcelo and still requires per-machine validation, especially with a `512 MiB` BIOS carve-out. See [docs/X5000_UNIFIED_MEMORY.md](docs/X5000_UNIFIED_MEMORY.md) for the enabled features, telemetry, and validation scope.
- **VCN2 Hardware Encode (macOS 13 / 14)**: `H.264` / `HEVC` hardware encoding on Ventura and Sonoma is still under active refinement.
- **VP9 Hardware Decode**: Out of scope for `TurboAPU` (not planned for this repository; may be explored as a separate standalone kext in the future).

## Boot Arguments

| Flag | Description |
| :--- | :--- |
| `-taoff` | Disable all `TurboAPU` patches |
| `-tadbg` | Enable verbose debug logging & IORegistry telemetry |
| `-tabeta` | Enable loading on unsupported beta macOS versions |
| `taperf=0\|1\|2` | SMU12 minimum GFXCLK as a fraction of the firmware maximum. Eco uses 40%, Balanced (default) uses 50%, Extreme uses 75%. See [verification and legacy spelling](docs/TESTING_AND_DEBUGGING.md#smu12-clock-policy). |
| `-tanovda` | Disable all hardware video acceleration (VCN) |
| `-tanohevc` | Restrict video acceleration to AVC/H.264 |
| `-tanoglfix` | Disable user-space OpenGL/Metal/VDA patches |
| `-taoled` | Force AUX nits backlight control for OLED panels |
| `-taedpdelay` | Enable delayed eDP power-up sequencing |
| `-taforcevda` | Force iGPU VDA when an external AMD GPU is present |
| `-taforceigpu` | Force driving the AMD iGPU even when a compatible dGPU is active |
| `-tauma` | Enable experimental pageable unified-memory backing on supported Renoir-family APUs (complete path: native-small placement, 256 MiB hot backing cache, PTE map/release coalescing, pooled hand-back, dynamic Metal/OpenGL budgets) |
| `-tavcn1` | Enable the ported VCN 1.0 decode/encode path on Raven / Picasso / Raven2 (requires VDA enabled; ignored with `-tanovda`) |
| `-tavcn1hevc` | With `-tavcn1`: enable VCN 1.0 HEVC Main 8-bit decode |
| `-tavcn1hevc10` | With `-tavcn1`: enable VCN 1.0 HEVC Main 10 decode |
| `-tavcn1avcenc` | With `-tavcn1`: enable VCN 1.0 AVC/H.264 encode |
| `-tavcn1hevcenc` | With `-tavcn1`: enable VCN 1.0 HEVC Main 8-bit encode (ignored with `-tanohevc`) |

For diagnostic/internal flags (`-tanopsp`, `-tasmustub`, `-tasuppressgpu`, `-tadump`) and log collection, see [docs/TESTING_AND_DEBUGGING.md](docs/TESTING_AND_DEBUGGING.md).

## Building

1. Place or symlink `Lilu` and `MacKernelSDK` in the repository root (and `Lilu.kext` for linking).
2. Fetch official AMD firmware from `linux-firmware` (not stored in Git):
   ```bash
   make firmware
   ```
3. Build and verify:
   ```bash
   make audit       # Repository hygiene, SPDX & provenance audit
   make test        # Host-side C++17 unit tests & topology simulations
   make uma-probe   # Optional 4K VideoToolbox/Metal timing tool
   make verify-kc   # Optional: macOS 13-26 SystemKernelExtensions.kc symbol check
   make verify-dyld # Optional: dyld_shared_cache & GLDriver signature check
   make debug       # Build Debug TurboAPU.kext -> build/Debug/
   make release     # Build Release TurboAPU.kext -> build/Release/
   ```

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — Core lifecycle, subsystem layout, and backend design
- [docs/VEGA_GFX9_BACKEND.md](docs/VEGA_GFX9_BACKEND.md) — GFX9 / DCN / SMU / PSP backend details
- [docs/VCN2_MEDIA_BRIDGE.md](docs/VCN2_MEDIA_BRIDGE.md) — `X5000 <-> X6000` VCN2 media bridge
- [docs/INTEROP_NOTES.md](docs/INTEROP_NOTES.md) — Multi-GPU and kext interoperability notes
- [docs/TESTING_AND_DEBUGGING.md](docs/TESTING_AND_DEBUGGING.md) — Boot-args, IORegistry diagnostics, and debugging
- [docs/PROVENANCE.md](docs/PROVENANCE.md) — Apple symbol/offset and hardware specification provenance
- [Tests/README.md](Tests/README.md) — Test suite overview and verification scripts

## License

- `TurboAPU` source code is licensed under the **BSD-3-Clause License** (see [LICENSE](LICENSE)).
- AMD GPU firmware files fetched at build time are redistributed under the official AMD firmware license (`LICENSE.amdgpu`) from `linux-firmware`.
