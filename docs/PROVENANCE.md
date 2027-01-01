# TurboAPU Provenance & Technical Sources

This document records the technical sources used to implement each module in `TurboAPU` for interoperability with macOS 13–26 (`Darwin 22–25`) on AMD Vega (GFX9) APUs.

## 1. Third-Party Open-Source Dependencies
- **Lilu** (`acidanthera/Lilu`, BSD-3-Clause): Kext patching, `KernelPatcher`, `UserPatcher`, `DeviceInfo`, and plugin entry macros.
- **MacKernelSDK** (`acidanthera/MacKernelSDK`, BSD-3-Clause): Kernel headers for cross-macOS compilation.
- **AMD GPU Firmware** (`linux-firmware`, `LICENSE.amdgpu`): Fetched at build time from `git.kernel.org` / `gitlab.com` pinned by SHA-1 commit and verified by SHA-256 in `TurboAPU/Firmware/manifest.json`. Zero firmware binaries are committed to Git.

## 2. Per-Module Technical Provenance

The [VCN2 stable-clock route](VCN2_MEDIA_BRIDGE.md#shared-client-stable-clocks) is derived from
the 2026-12-27 local panic report, the IOService parent hierarchy and the matching 25G450
`SystemKernelExtensions.kc`. The X6000 `SetStableClockMode` return offset `+0x14a` follows a
query that resolved to X5000 `requestStablePState` (fault at `+0xd7`). On macOS `14.3`, `14.8.9`,
`15.8.1`, `15.8.5`, `26.7.1`, `26.7.4`, and `26.7.5`, both shared-client metaclasses report
`0x190` (400) bytes, the hardware vtables place `getStableClockMode`/`requestStablePState` at
`0x408`/`0x400` (X5000) vs. `0x400`/`0x3F8` (X6000), and the two client methods match after
accounting for relocation and five hardware dispatches. On macOS `13.6.7`, both metaclasses
report `0x188` (392) bytes and use the earlier `enableStablePState`/`disableStablePState`
API at the same shifted slots (`0x408`/`0x400` vs. `0x400`/`0x3F8`). `Tests/verify_kc_symbols.py`
checks this across all available samples.

| Module | Primary Sources |
| :--- | :--- |
| `TurboAPU/Core/PluginEntry.cpp`, `Config.*`, `DriverMatch.*` | `Lilu` `lilu_get_boot_args`, PCI device-id/revision matching, `IOService` matching. |
| `TurboAPU/Core/HardwareProfile.*` | Public AMD Vega/GFX9 & RDNA2 PCI IDs (`0x15DD`, `0x15D8`, `0x1636`, `0x164C`, `0x1638`, `0x15E7`, `0x1681`, `0x1506`, `0x163F`) and Apple `AMDRadeonX6000Framebuffer` `AmdAsicInfo` table layout. |
| `TurboAPU/Core/PatchUtils.*`, `PatternMatch.*` | `Lilu::KernelPatcher` symbol resolution and masked byte-pattern matching. |
| `TurboAPU/Backends/VegaGfx9/VegaRegs.hpp`, `AtomVramPsp.*` | Public AMD GFX9 MMIO register offsets (`MM_INDEX`, `MM_DATA`, `BIF_FB_EN`, `NBIF_MMSCH`/`PSP` mailbox) and AtomBIOS ROM header / `VRAM_INFO` / `INTEGRATED_SYSTEM_INFO` structures. |
| `TurboAPU/Backends/VegaGfx9/AccelX5000.*`, `HwLibsPatcher.*`, `X5000MemoryFallback.hpp`, `DcnSurfaceAbi.hpp` | Disassembly of `com.apple.kext.AMDRadeonX5000`, `AMDRadeonX5000HWServices`, and `AMDRadeonX5000HWLibs` across macOS `13.6.7`, `14.3`, `14.8.9`, `15.8.1`, and `26.7.1` (`SystemKernelExtensions.kc`), including GFXOFF capability offset (`0x206A0` on macOS 13, `0x206B8` on macOS 14–26), `allocateLargeBlocks` VRAM pool fallback, PSP/SMU/GC/SDMA/DMCU/TTL patching, and DCN `Addr2` surface ABI layouts. |
| `TurboAPU/Backends/VegaGfx9/DisplayX6000.*`, `DisplayTopology.*`, `DisplayPipeVrr.*` | Disassembly of `com.apple.kext.AMDRadeonX6000Framebuffer` (`AmdRadeonControllerNavi`, `AmdRadeonController::notify`, `AmdRadeonController::isHwAttached`, `AmdRegisterAccess::validateHwState`, `AmdRadeonFramebuffer`, `dc_link`, `dp_receiver_power_ctrl`) and `com.apple.iokit.IOAcceleratorFamily2` (`IOAccelDisplayPipe2::displayModeDidChange`). Across macOS `13.6.7`, `14.3`, `14.8.9`, `15.6`, `15.8.1`, and `26.7.1`, `AmdRegisterAccess::validateHwState` is the sole caller of `notify(event=7)`, which clears `m_flags` bit `0x08` (`+0x5F18`) and invokes `DAL::surpriseRemoval()` (`+0x7938`). |
| `TurboAPU/Backends/VegaGfx9/Backlight.*`, `BacklightPanelData.hpp` | Disassembly of `AppleBacklight.kext` (`AppleIntelPanel::setDisplay`, `Info.plist` panel `maxPwm` profiles), `AppleMCCSControl.kext`, and `AMDRadeonX6000Framebuffer.kext` (`_dc_link_set_backlight_level*`, `_link_create`), plus computed 17-point gamma PWM curves. |
| `TurboAPU/Backends/VegaGfx9/AudioDcn.*` | Disassembly of `AppleGFXHDA.kext` (`AppleGFXHDANode::setPowerState`, probe/widget factories) and `AMDRadeonX6000Framebuffer.kext` DCN audio endpoint/codec configuration (`0x00AB..0x00AD` DCCG DTO, `0x0386` Azalia indirect index/data, `0x207C..0x20E6` AFMT, `0x212B..0x2135` DP_SEC). |
| `TurboAPU/Backends/VegaGfx9/FirmwareStore.*`, `TurboAPU/Firmware/*` | Official `linux-firmware` (`raven_*`, `picasso_*`, `raven2_*`, `renoir_*`, `green_sardine_*`) fetched via `fetch_firmware.py`, plus a standalone RFC 1951 DEFLATE decompressor (`BitReader`, `HuffTable`, uncompressed/fixed/dynamic Huffman blocks) implemented in `FirmwareStore.cpp` to unpack embedded compressed blobs at runtime. `raven2_rlc.bin` (`headerSizeBytes=104`, `size=38324`) stores save/restore offsets `13852/14460/15772` shifted `-0x3200` bytes into `[256, 17152)`; `parseRlcV21Slices()` recomputes contiguous offsets `26652/27260/28572` from `reg_list_offset_bytes` (`+0x54`, `17412`) + `reg_list_size_bytes` (`+0x50`, `9240`), matching the trailing `srm` end (`28572 + 9752 = 38324`). |
| `TurboAPU/Subsystems/Media/VcnMediaController.*` | Disassembly of `com.apple.kext.AMDRadeonX5000` (`AMDGFX9VMM::programAndInvalidateVM`, `AMDGFX9VMM::getVMFaultInfo`, `AMDGFX9SDMAChannel::initializeVMInvalidateFrame`, `IAMDSMLInterface::createSMLInterface` `0x43de4aa` testing `0xFFF8FFFF`, `AMDGFX9GraphicsAccelerator`, `AMDGFX9Hardware::allocateAMDHWVMM` `m_pVMM` `+0x388`, `AMDHardware::resetHardware` `m_pEngines` `+0x3B8` / `VCN0` `+0x3F8`, `AMDAccelChannel::resetHardwareAndReplay` `m_pHW` `+0x5C8` / `m_pHWChannel` `+0xE8`) and `com.apple.kext.AMDRadeonX6000` (`IAMDSMLInterface::createSMLInterface` `0xbedb2ca` testing `0xFFC0FFFF`, `AMDAccelChannel::resetHardwareAndReplay` `m_pHW` `+0x5C8` / `m_pHWChannel` `+0xE8`, `AMDVCN2HWEngine`, `AMDVCN2DecChannel`, `AMDVCN2EncChannel`, `AMDHWChannel` vtable slot alignment) across macOS `13.6.7`, `14.3`, `14.8.9`, `15.6`, `15.8.1`, and `26.7.1`. The read-only VCN sysctls reference the existing driver recovery counters. No extra hook or submit-path call is needed. |
| `TurboAPU/Subsystems/Memory/X5000Memory.*`, `X5000MemoryPolicy.hpp`, `GLResourceBudgetPatch.hpp` | Disassembly of `com.apple.iokit.IOAcceleratorFamily2`, `com.apple.kext.AMDRadeonX5000`, `AMDRadeonX5000GLDriver`, and the Metal driver in `dyld_shared_cache_x86_64h` across macOS 13–26: allocation/factory/mapping/purgeable/pool entry points, residency and page-table structures, ivar offsets, vtable slots, and Metal/OpenGL budget sites. |
| `TurboAPU/Subsystems/UserSpace/UserPatchEngine.*`, `DisplayPatches.*`, `Specs/user_patches_gfx9.json`, `Specs/user_patches_gfx103.json` | Disassembly of `dyld_shared_cache_x86_64h` (`AMDRadeonX5000MTLDriver`, `AMDRadeonX6000MTLDriver`, `AMDMTLBronzeDriver`, `AMDRadeonVADriver`, `AMDRadeonVADriver2`, `AppleGVA`, `VideoToolbox`) and `AMDRadeonX5000GLDriver` (single-source JSON specs verified by `Tests/verify_dyld_signatures.py` and compiled via `Tests/gen_patches.py`), including GFX10.3 `Addr::V2::Gfx10Lib::HwlComputePipeBankXor` across macOS `13.6.2`–`26.7.4`, plus `apfs.kext` `_apfs_vnop_verify` and kernel `_cs_validate_page` / `_cs_validate_range`. |
| `TurboAPU/Firmware/manifest.json` (`yellow_carp_*`) | Official `linux-firmware` (`yellow_carp_{ce,dmcub,me,mec,mec2,pfp,rlc,sdma,toc,vcn}.bin`) pinned at commit `bccca66f16378bc0097dccadf42b64cf08afb8f5` with verified SHA-256 digests (`LICENSE.amdgpu`). Zero firmware binaries are committed to Git. |
| `TurboAPU/Backends/Rdna2Gfx103/Rdna2Accel.*`, `Rdna2Firmware.*`, `Rdna2Smu.*`, `Rdna2Gfx.*` | Disassembly of `com.apple.kext.AMDRadeonX6000` (`AMDHWMemory::adjustVRAMAddress` `+0x60/+0x40/+0x1B8`, `allocateLargeBlocks`, `allocateNonContiguous`, `AMDHardware::updateHWInfoClocks/powerUpHWEngines/startHWEngines/getHWChannel`, `AMDAccelResourceAddr2::shouldAllocScanoutDcc`, `AMDGFX10KIQHWChannel::startKIQ`), `AMDRadeonX6000Framebuffer` (`AmdAsicInfoNavi2::populateDeviceInfo/populateXGmiConfig`, `AmdRadeonController::createFbStubs/messageAccelerator`), and `AMDRadeonX6000HWLibs` (`_gc_10_3_4_*` descriptors, `_gc_get_hw_version`, `_psp_asic_type_init`, `_psp_np_fw_load_capability_check`, `_psp_tmr_init`, `_pcie_ip_sw_init`, `_vm_10_1_get_uma_physical_fb_offset` `+0x0C`, `_dmcub_dcn31_get_fw_constrant`, `_smu_sw_init/hw_init/hw_exit/sw_exit`, `_Phw_CommonDynamicState_ApplyClocksAdjustRules`, `_PEM_ExcuteEventChain`, `_execute_register_golden_settings`, `_gc_10_3_1_initialize_registers`). HWLibs symbols are present on macOS 15–26 and stripped on macOS 13–14 (graceful fallback via `PatchUtils::routeSymbolSafe`). |
| `TurboAPU/Backends/Rdna2Gfx103/Rdna2Display.*` | Disassembly of `com.apple.kext.AMDRadeonX6000Framebuffer` across macOS `13.6.7`, `15.8.1`, and `26.7.4` (`AmdRegisterAccess::hwReadReg32/writeReg32`, `AmdBiosParserHelper::initializeDmcuB`, `AmdRadeonControllerNavi2::isPoweredUp/setupBootWatermarks`, `AmdRadeonController::powerUp`, `AmdLink::detectLink/trainAttempt`), public DCN 3.0.2 → 3.1.2 dword MMIO index remap subset (DCCG, DMUB, HUBBUB, BL0 PWM, HPD), DAL SMU fast-fail (`0x16274 → 0xFF`), 5→4 pipe cap (`CC_DC_PIPE_DIS |= 0x10`), and `-tahybrid` / Navi 23 (`0x73FF`) coexistence guard. |
| `TurboAPU/Backends/Rdna2Gfx103/Rdna2Vcn31.*`, `VegaGfx9/AudioDcn.*` (DCN 3.1) | Disassembly of `com.apple.kext.AMDRadeonX6000` (`AMDMMHub_2_1_1::fillVMRegisters`, `AMDVCN3HWEngine::initHardware`, `AMDVCNHWEngine::enableTimestampInterrupt`) and `AMDRadeonX6000HWLibs` (`AmdTtlServices::getFirmware`, `_Phw_SwSmu_PowerGateVcn`, `_Phw_SwSmu_PowerGateJpeg`, `_vbs_post`; graceful fallback on macOS 13–14 stripped HWLibs), public MMHUB 2.1.1 → 2.3.0 seg 1 delta (`0x18000 → 0x1A000`), `THM_TCON_CUR_TMP` (`0x16600`), and Rembrandt HDA device ID (`1002:1640`, `DcnVersion::Dcn31`). |
| `TurboAPU/Backends/Rdna2Gfx103/Rdna2HwLibsSignatures.hpp` | Unique rel32/disp32-masked x86-64 prologue patterns extracted from `com.apple.kext.AMDRadeonX6000HWLibs` and verified across macOS `13.6.7`, `14.3`, `14.8.9`, `15.8.1`, `26.7.1`, and `26.7.4`: 5 single-pattern signatures + 9 dual-variant signatures (`primary` for `14.8.9–26` + `legacy13` for `13.6.7–14.3` register-allocation variants) plus the inlined `_psp_asic_type_init` `case 13 → 0x0D` (`11.0.11`) immediate patch (`+0xDB/+0x153/+0x164` on `13.6.7/14.3`) achieve **15/15 6/6 unique coverage**. Also includes the contiguous 56-byte `_gc_10_3_4_*` descriptor block fingerprint (6/6 unique across all samples). |
| `TurboAPU/Backends/Rdna2Gfx103/Rdna2DcnRemapTable.hpp` | Complete 299-entry DCN 3.0.2 (Navi 23) → DCN 3.1.2 (Rembrandt) dword MMIO index remap table derived from official AMD Linux kernel MIT-licensed headers (`dcn_3_0_2_offset.h`, `dcn_3_1_2_offset.h`, `dimgrey_cavefish_ip_offset.h`, and `yellow_carp_offset.h`), sharing `DCN_BASE` inst0 segments `{0x12, 0xC0, 0x34C0, 0x9000, 0x2403C00}` with zero key collisions. |

### X5000 texture reuse and unmap checks

Local disassembly of the macOS 26.7.5 (`25G450`) kernel collection confirmed
that `AMDAccelMemoryMap::releaseFromGPUPageTable` calls the task's VM context
at `task+0x260` with the VA at `mapping+0x98`. The corresponding commit uses
the same context. In `IOAcceleratorFamily2`, `IOAccelMemory::check_orphan_state`
counts bit 3 of `mapping+0x10` in the array at `memory+0x50` (count at `+0x5A`)
and compares that count with the retain count. `pruneOrphanedMappings` tests the
same bit. `IOAccelSysMemory::increment_wire_count` and `decrement_wire_count`
operate on `memory+0x14`. The optional mapped-cache check uses these instruction
sequences and the call from `IOAccelMemory::release`. It adds no kernel routes.

In the same 25G450 X5000 kernel collection, `AMDHWVMContext::unmapVA`
calls `unmapVMPT` at +0x60 and `endDMAUpdates(bool)` at +0xB2. The latter
ends the native update before `unmapVA` returns. The bridge resolves the
symbols and checks the call target at load time. The offsets describe the
sample only. `Tests/verify_kc_symbols.py` checks the `unmapVMPT` →
`endDMAUpdates` call order across all available samples (`13.6.7`, `14.3`,
`14.8.9`, `15.8.1`, `26.7.1`, `26.7.4`, and `26.7.5`; also confirmed live on
`15.8.5`). All texture-reuse symbols (`releaseFromGPUPageTable`,
`commitIntoGPUPageTable`, `check_orphan_state`, `pruneOrphanedMappings`,
`increment_wire_count`, `decrement_wire_count`, `release`) are present across
those same builds.

The three-slot and 48 MiB limits are project policy. Local Metal tests on
a Renoir APU showed repeated evictions when cycling 1080p, 1440p and 1800p
targets with two slots. The tests model the measured padded sizes.
The optional CPU benchmark extracts both implementations from this repository
and compares them with mock objects and an uncontended lock.

### VCN2 decode ring layout on macOS 26.7.5 (25G450)

The local X5000HWLibs `_queue_decode_2_0_init_ring` stores the product of
the slot count and stride (`+0x54` and `+0x58`) at `+0x18` and the CPU
mapping at `+0x38`. The hardware initialization routine tests this pointer,
uses the same geometry and returns zero on success. The reset routine
programs the decode ring registers. The X6000 engine's
`allocateHWChannels` stores its first channel at `+0xC0`.
`AMDHWChannel::submitCommandBuffer` writes the submitted stamp at `+0x80`,
and `getCommandLastReadTimestamp` reads the completed stamp at `+0x84`.

In the same sample, the normal hardware init zeroes the write index
at `+0x50`. The native routine can also return success without changing
the index. X6000's `AMDVCN2HWEngine::initHardware` and `releaseHardware`
read the TTL service at `+0x250` and instance at `+0x25c`. The decode
channel's `init` and `commitIndirectCommandBuffer` use instance `+0x138`,
TTL `+0x140` and queue type `+0x150`. For type and instance zero,
`AmdTtlServices::notifyEngine` and `submitFrame` read the handle at
`TTL+0x978`. HWLibs' `_ipi_vcn_create_queue` assigns client 9. The start,
stop and submit paths pass the pointer at `handle+8` to the native queue.

The bridge checks the corresponding instruction sequences in the loaded
images. `Tests/verify_kc_symbols.py` compares those checks with the local
kernel collection, including the entry bytes for both replacement routes.
The [decode ring investigation](VCN2_MEDIA_BRIDGE.md#decode-ring-reuse-on-tahoe)
describes the matching MMHUB read faults and the synthetic VideoToolbox workload.

Cross-version stripped fallback (macOS 13–14): `X5000HWLibs` strips `_queue_decode_2_0_*`,
`AmdTtlServices`, and `_ipi_vcn_*` symbols on `13.6.7`, `14.3`, and `14.8.9`. All four
samples (`13.6.7`, `14.3`, `14.8.9`, `15.8.1`) contain a unique paired
`(hw_init_ring, hw_reset_ring)` separated by `+0x196` (`0x8418a/0x84320` on `13.6.7`/`14.3`,
`0x91427/0x915bd` on `14.8.9`, `0x904cb/0x90661` on `15.8.1`, while VCN 3.0 has no paired
reset routine within `+0x200`). `findStrippedVcn2RingPair()` requires uniqueness plus the
6 TTL/IPI indirection signatures (all 6 match uniquely on `13.6.7`, `14.3`, and `14.8.9`,
using mutually exclusive encodings for `AmdTtlServices::submitFrame` — `add rsi, rbx` on
`13.6.7`/`14.3` vs. `add rsi, r14` on `14.8.9`+ — and `_ipi_vcn_create_queue`). `allocateHWChannels`
stores the first channel at `+0xC0` and ring table at `+0x130` across all versions using
REX-encoded `mov` (`r15/r14` on `13.6.7`, `rbx/r14` on `14.x`, `rbx/r15` on `15+/26+`).

### VCN2 recovery and fence replay on 25G450

In X6000, `AMDVCN2HWEngine::allocateHWChannels` and `AMDHWChannel::init`
associate the channel table at engine `+0xC0` with a ring index at channel
`+0x18`. `AMDVCNHWEngine::startQueue` and `stopQueue` use separate decoder
and encoder reference counts at `+0x2B8` and `+0x2BC`. The encoder owns two
rings. `AMDVCN2HWEngine::initHardware` and `releaseHardware` accept queue
selectors 8, 9 and 10. X5000's `AMDGFX9VMM::getVMFaultInfo` supplies the
MMHUB snapshot used before and after reset.

X6000's `AMDVCN2DecChannel` and `AMDVCN2EncChannel` cache the NOP width in
words at `+0x14C`. Their `generateNOPs` can return the requested word count
after a TTL failure. Replay checks the status of the TTL query, build and
submit calls directly (virtual offsets `0x90`, `0x98` and `0xA0`).
In X5000HWLibs, `AmdTtlServices::queryCommandInfo` and the decode and
encode 2.0 `get_command_size` and `build_command` tables give these layouts.
Offsets are in bytes from the start of the frame.

| Frame | NOP slot and fill | Fence slot | Fence offset | Stamp offset |
| --- | --- | --- | --- | --- |
| Decode | 0, seven register/value pairs | 2 | `0x48` | `0x4C` |
| Encode and LLQ | `0x12`, five zero words | `0x15` | `0x14` | `0x20` |

For empirical macOS 13–26 bring-up findings and ABI structure verification notes, see [INTEROP_NOTES.md](INTEROP_NOTES.md).

### SMU12 profile selection

The local macOS 26.7.5 x86_64 kernel's `_PE_parse_boot_argn` dispatches
dash-prefixed arguments to the boolean path. This matches
[Apple's XNU argument parser](https://github.com/apple-oss-distributions/xnu/blob/main/pexpert/gen/bootargs.c#L85-L116).
The local `IODeviceTree:/chosen` boot-args property was checked against
`kern.bootargs`. The compatibility reader scans that OSData within its
reported byte length. The driver retains its original SMU12 message IDs and
profile percentages. The policy diagnostic reports the existing query and
write results.

## 3. Verifying Against Local macOS Binaries

Apple system binaries (`SystemKernelExtensions.kc` and `dyld_shared_cache`) are not distributed with this repository. Developers can link or extract read-only samples from their own macOS installation (or a mounted macOS volume) to reproduce every signature and symbol offset documented in [Specs/README.md](../Specs/README.md) and `Specs/user_patches_gfx9.json`:

- **KernelCollection Matrix (`Tests/verify_kc_symbols.py`)**: Verified across `macOS 13.6.7`, `14.3`, `14.8.9`, `15.8.1`, `26.7.1`, and `26.7.4` (`SystemKernelExtensions.kc`) for bundle presence (`AMDRadeonX5000`, `AMDRadeonX5000HWLibs`, `AMDRadeonX6000Framebuffer`, `AMDRadeonX6000`, `AMDRadeonX6000HWServices`, `AMDRadeonX6000HWLibs`, `IOAcceleratorFamily2`, `AppleGraphicsDevicePolicy`, `AppleGFXHDA`), symbol resolution, instruction patterns, and route prologue/length safety.
- **RDNA 2 / Rembrandt M0 KC Audit**: Verified across `macOS 13.6.7`, `14.3`, `14.8.9`, `15.8.1`, `26.7.1`, and `26.7.4`:
  - `AMDRadeonX6000HWLibs` strips internal C/C++ symbols on macOS 13–14 (72 symbols exported), whereas macOS 15–26 retain full symbols (11,923 symbols, including all 17 `_gc_10_3_4_*` descriptors, `_psp_*`, `_dmcub_*`, `_smu_*`, `_mmhub_2_3_0_initialize_registers`, `_Phw_SwSmu_PowerGateVcn/Jpeg`, `_vbs_post`, and `_vm_10_1_get_uma_physical_fb_offset`). macOS 13–14 RDNA 2 hooks will require structural byte-pattern signatures.
  - `AMDRadeonX6000` (4,858–4,877 symbols) and `AMDRadeonX6000Framebuffer` (2,783–2,785 symbols) expose their core C++ symbols across all macOS 13–26 versions (including `AMDGFX10KIQHWChannel::startKIQ`, `AMDHWMemory::adjustVRAMAddress/allocateLargeBlocks/allocateNonContiguous`, `AMDMMHub_2_1_1::fillVMRegisters`, `AmdAsicInfoNavi2::populateDeviceInfo/populateXGmiConfig`, `dalAtomRead/WriteRegister32`, and `AmdBiosParserHelper::readAtomBios`).
- **User-Space Matrix (`Tests/verify_dyld_signatures.py`)**: Verified directly from `Specs/user_patches_gfx9.json` and `Specs/user_patches_gfx103.json` across `macOS 13.6.2`, `14.6.0`, `15.8.3`, `26.7.1`, and `26.7.4` (`dyld_shared_cache_x86_64h` slices) and `13.6.7`–`26.7.4` (`AMDRadeonX5000GLDriver`). `gfx103-addrlib-pipebankxor-zero` matches 25/25 sites (`X6000MTL`, `MTL`, `BRONZEMTL`, `VA1`, `VA2`) with zero 4 KB page straddling. (`AMDRadeonX6000GLDriver` samples are not yet collected locally; they are not required for Rembrandt 660M/680M M1.)

- **Optional local benchmarks** ([guide](UMA_BENCHMARK.md)). The probes generate synthetic
  content with the public VideoToolbox, Core Video, Metal, AppKit, AVKit and WebKit APIs.
  The optional window observer uses ScreenCaptureKit. The data includes driver counter deltas
  and display-link deadlines. The macOS 26.7.5 tests use locally collected dyld slices
  and an X5000 GL driver. No sample or firmware files are included.

```bash
python3 Tests/collect_macos_samples.py --root /
make verify-kc verify-dyld
```
