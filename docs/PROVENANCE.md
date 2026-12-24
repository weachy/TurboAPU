# TurboAPU Provenance & Technical Sources

This document records the technical sources used to implement each module in `TurboAPU` for interoperability with macOS 13–26 (`Darwin 22–25`) on AMD Vega (GFX9) APUs.

## 1. Third-Party Open-Source Dependencies
- **Lilu** (`acidanthera/Lilu`, BSD-3-Clause): Kext patching, `KernelPatcher`, `UserPatcher`, `DeviceInfo`, and plugin entry macros.
- **MacKernelSDK** (`acidanthera/MacKernelSDK`, BSD-3-Clause): Kernel headers for cross-macOS compilation.
- **AMD GPU Firmware** (`linux-firmware`, `LICENSE.amdgpu`): Fetched at build time from `git.kernel.org` / `gitlab.com` pinned by SHA-1 commit and verified by SHA-256 in `TurboAPU/Firmware/manifest.json`. Zero firmware binaries are committed to Git.

## 2. Per-Module Technical Provenance

| Module | Primary Sources |
| :--- | :--- |
| `TurboAPU/Core/PluginEntry.cpp`, `Config.*`, `DriverMatch.*` | `Lilu` `lilu_get_boot_args`, PCI device-id/revision matching, `IOService` matching. |
| `TurboAPU/Core/HardwareProfile.*` | Public AMD Vega/GFX9 & RDNA2 PCI IDs (`0x15DD`, `0x15D8`, `0x1636`, `0x164C`, `0x1638`, `0x15E7`, `0x1681`, `0x1506`, `0x163F`) and Apple `AMDRadeonX6000Framebuffer` `AmdAsicInfo` table layout. |
| `TurboAPU/Core/PatchUtils.*`, `PatternMatch.*` | `Lilu::KernelPatcher` symbol resolution and masked byte-pattern matching. |
| `TurboAPU/Backends/VegaGfx9/VegaRegs.hpp`, `AtomVramPsp.*` | Public AMD GFX9 MMIO register offsets (`MM_INDEX`, `MM_DATA`, `BIF_FB_EN`, `NBIF_MMSCH`/`PSP` mailbox) and AtomBIOS ROM header / `VRAM_INFO` / `INTEGRATED_SYSTEM_INFO` structures. |
| `TurboAPU/Backends/VegaGfx9/AccelX5000.*`, `HwLibsPatcher.*`, `X5000MemoryFallback.hpp`, `DcnSurfaceAbi.hpp` | Disassembly of `com.apple.kext.AMDRadeonX5000`, `AMDRadeonX5000HWServices`, and `AMDRadeonX5000HWLibs` across macOS `13.6.7`, `14.3`, `14.8.9`, `15.8.1`, and `26.7.1` (`SystemKernelExtensions.kc`), including GFXOFF capability offset (`0x206A0` on macOS 13, `0x206B8` on macOS 14–26), `allocateLargeBlocks` VRAM pool fallback, PSP/SMU/GC/SDMA/DMCU/TTL patching, and DCN `Addr2` surface ABI layouts. |
| `TurboAPU/Backends/VegaGfx9/DisplayX6000.*`, `DisplayTopology.*`, `DisplayPipeVrr.*` | Disassembly of `com.apple.kext.AMDRadeonX6000Framebuffer` (`AmdRadeonControllerNavi`, `AmdRadeonFramebuffer`, `dc_link`, `dp_receiver_power_ctrl`) and `com.apple.iokit.IOAcceleratorFamily2` (`IOAccelDisplayPipe2::displayModeDidChange`). |
| `TurboAPU/Backends/VegaGfx9/Backlight.*`, `BacklightPanelData.hpp` | Disassembly of `AppleBacklight.kext` (`AppleIntelPanel::setDisplay`, `Info.plist` panel `maxPwm` profiles), `AppleMCCSControl.kext`, and `AMDRadeonX6000Framebuffer.kext` (`_dc_link_set_backlight_level*`, `_link_create`), plus computed 17-point gamma PWM curves. |
| `TurboAPU/Backends/VegaGfx9/AudioDcn.*` | Disassembly of `AppleGFXHDA.kext` (`AppleGFXHDANode::setPowerState`, probe/widget factories) and `AMDRadeonX6000Framebuffer.kext` DCN audio endpoint/codec configuration (`0x00AB..0x00AD` DCCG DTO, `0x0386` Azalia indirect index/data, `0x207C..0x20E6` AFMT, `0x212B..0x2135` DP_SEC). |
| `TurboAPU/Backends/VegaGfx9/FirmwareStore.*`, `TurboAPU/Firmware/*` | Official `linux-firmware` (`raven_*`, `picasso_*`, `renoir_*`, `green_sardine_*`) fetched via `fetch_firmware.py`, plus a standalone RFC 1951 DEFLATE decompressor (`BitReader`, `HuffTable`, uncompressed/fixed/dynamic Huffman blocks) implemented in `FirmwareStore.cpp` to unpack embedded compressed blobs at runtime. |
| `TurboAPU/Subsystems/Media/VcnMediaController.*` | Disassembly of `com.apple.kext.AMDRadeonX5000` (`AMDGFX9VMM::programAndInvalidateVM`, `AMDGFX9VMM::getVMFaultInfo`, `AMDGFX9SDMAChannel::initializeVMInvalidateFrame`, `IAMDSMLInterface::createSMLInterface` `0x43de4aa` testing `0xFFF8FFFF`, `AMDGFX9GraphicsAccelerator`, `AMDGFX9Hardware::allocateAMDHWVMM` `m_pVMM` `+0x388`, `AMDHardware::resetHardware` `m_pEngines` `+0x3B8` / `VCN0` `+0x3F8`, `AMDAccelChannel::resetHardwareAndReplay` `m_pHW` `+0x5C8` / `m_pHWChannel` `+0xE8`) and `com.apple.kext.AMDRadeonX6000` (`IAMDSMLInterface::createSMLInterface` `0xbedb2ca` testing `0xFFC0FFFF`, `AMDAccelChannel::resetHardwareAndReplay` `m_pHW` `+0x5C8` / `m_pHWChannel` `+0xE8`, `AMDVCN2HWEngine`, `AMDVCN2DecChannel`, `AMDVCN2EncChannel`, `AMDHWChannel` vtable slot alignment) across macOS `13.6.7`, `14.3`, `14.8.9`, `15.6`, `15.8.1`, and `26.7.1`. |
| `TurboAPU/Subsystems/Memory/X5000Memory.*`, `X5000MemoryPolicy.hpp`, `GLResourceBudgetPatch.hpp` | Disassembly of `com.apple.iokit.IOAcceleratorFamily2`, `com.apple.kext.AMDRadeonX5000`, `AMDRadeonX5000GLDriver`, and the Metal driver in `dyld_shared_cache_x86_64h` across macOS 13–26: allocation/factory/mapping/purgeable/pool entry points, residency and page-table structures, ivar offsets, vtable slots, and Metal/OpenGL budget sites. |
| `TurboAPU/Subsystems/UserSpace/UserPatchEngine.*`, `DisplayPatches.*`, `Specs/user_patches_gfx9.json` | Disassembly of `dyld_shared_cache_x86_64h` (`AMDRadeonX5000MTLDriver`, `AMDRadeonVADriver`, `AMDRadeonVADriver2`, `AppleGVA`, `VideoToolbox`) and `AMDRadeonX5000GLDriver` (single-source JSON spec verified by `Tests/verify_dyld_signatures.py` and compiled via `Tests/gen_patches.py`), plus `apfs.kext` `_apfs_vnop_verify` and kernel `_cs_validate_page` / `_cs_validate_range`. |

For empirical macOS 13–26 bring-up findings and ABI structure verification notes, see [INTEROP_NOTES.md](INTEROP_NOTES.md).

## 3. Verifying Against Local macOS Binaries

Apple system binaries (`SystemKernelExtensions.kc` and `dyld_shared_cache`) are not distributed with this repository. Developers can link or extract read-only samples from their own macOS installation (or a mounted macOS volume) to reproduce every signature and symbol offset documented in [Specs/README.md](../Specs/README.md) and `Specs/user_patches_gfx9.json`:

- **KernelCollection Matrix (`Tests/verify_kc_symbols.py`)**: Verified across `macOS 13.6.7`, `14.3`, `14.8.9`, `15.8.1`, and `26.7.1` (`SystemKernelExtensions.kc`) for bundle presence (`AMDRadeonX5000`, `AMDRadeonX5000HWLibs`, `AMDRadeonX6000Framebuffer`, `AMDRadeonX6000`, `IOAcceleratorFamily2`, `AppleGraphicsDevicePolicy`, `AppleGFXHDA`), symbol resolution, instruction patterns, and route prologue/length safety.
- **User-Space Matrix (`Tests/verify_dyld_signatures.py`)**: Verified directly from `Specs/user_patches_gfx9.json` across `macOS 13.6.2`, `14.6.0`, `15.8.3`, and `26.7.1` (`dyld_shared_cache_x86_64h`) and `13.6.7`–`26.7.1` (`AMDRadeonX5000GLDriver`).

```bash
python3 Tests/collect_macos_samples.py --root /
make verify-kc verify-dyld
```
