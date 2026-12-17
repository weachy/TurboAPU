# TurboAPU

[![Release](https://img.shields.io/github/v/release/weachy/TurboAPU?include_prereleases&color=007ec6)](https://github.com/weachy/TurboAPU/releases) [![Downloads](https://img.shields.io/github/downloads/weachy/TurboAPU/total?color=brightgreen)](https://github.com/weachy/TurboAPU/releases/latest)

**TurboAPU** is a BSD-3-Clause licensed Lilu kernel extension bridging Apple's native `AMDRadeonX5000` / `AMDRadeonX6000` graphics stack to AMD Vega (GFX9) APUs—with an extensible backend architecture designed for future RDNA 2 (GFX10.3) APUs—on **macOS 13 (Ventura) through macOS 26 (Tahoe)**.

> [!NOTE]
> `TurboAPU` is in active development. See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/VEGA_GFX9_BACKEND.md](docs/VEGA_GFX9_BACKEND.md), [docs/VCN2_MEDIA_BRIDGE.md](docs/VCN2_MEDIA_BRIDGE.md), [docs/TESTING_AND_DEBUGGING.md](docs/TESTING_AND_DEBUGGING.md), and [docs/PROVENANCE.md](docs/PROVENANCE.md).

## Supported Platforms

- **macOS**: macOS 13 (Ventura) – macOS 26 (Tahoe) (`Darwin 22–25`)
- **Supported Hardware**:
  - **Vega / GCN5 (GFX9) APUs**: Raven Ridge, Picasso, Raven2 (`DCN 1.0` / `VCN 1.0`) & Renoir, Lucienne, Cezanne, Barcelo (`DCN 2.1` / `VCN 2.2`)
  - **RDNA 2 APUs**: Architectural extension point reserved (`Backends/Rdna2Gfx103/`)
  - **Out of Scope**: RDNA 3+ APUs without native Apple driver counterparts

## Boot Arguments

| Flag | Description |
| :--- | :--- |
| `-taoff` | Disable all `TurboAPU` patches |
| `-tadbg` | Enable verbose debug logging |
| `-tabeta` | Enable loading on unsupported beta macOS versions |
| `-taperf=0\|1\|2` | SMU12 minimum GFXCLK floor profile (`0`=Eco, `1`=Balanced default, `2`=Extreme) |
| `-tanovp9` | Disable VP9 user-space decode patches |
| `-tanovda` | Disable all hardware video acceleration (VCN) |
| `-tanohevc` | Restrict video acceleration to AVC/H.264 |
| `-tanoglfix` | Disable user-space OpenGL/Metal/VDA patches |
| `-taoled` | Force AUX nits backlight control for OLED panels |
| `-taforcevda` | Force iGPU VDA when an external AMD GPU is present |
| `-taforceigpu` | Force driving the AMD iGPU even when a compatible dGPU is active |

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
   make verify-kc   # Optional: macOS 13-26 SystemKernelExtensions.kc symbol check
   make verify-dyld # Optional: dyld_shared_cache & GLDriver signature check
   make debug       # Build Debug TurboAPU.kext -> build/Debug/
   make release     # Build Release TurboAPU.kext -> build/Release/
   ```

## License

- `TurboAPU` source code is licensed under the **BSD-3-Clause License** (see [LICENSE](LICENSE)).
- AMD GPU firmware files fetched at build time are redistributed under the official AMD firmware license (`LICENSE.amdgpu`) from `linux-firmware`.
