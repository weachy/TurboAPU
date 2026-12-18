# TurboAPU Empirical Interoperability & ABI Notes (macOS 13–26)

This document summarizes hardware, ABI, and runtime interoperability facts verified through static `SystemKernelExtensions.kc` / `dyld_shared_cache` disassembly and live-machine bring-up across macOS 13 (`Darwin 22`) through macOS 26 (`Darwin 25`).

## 1. Cross-Version Kernel & HWLibs ABI Facts

- **SMU / HWLibs Structs**:
  - `SwIpVersion` is 12 bytes (`major`/`minor`/`patch`). SMU 12.0.1 (`_smu_get_hw_version -> 0xD`) exceeds Apple's `0..0xA` jump table, so 19-slot `kSmuDummySlots[]` fallback and IP major-version dispatch (`SMU 10` vs `SMU 12`) are required for `hw_init (+0x6C8)` and `notify_event (+0x6F0)`.
  - `DmcuFirmwareInfo` is 144 bytes (`count` @ `+0x00`, `entry[4]` @ `+0x08`, `field88` @ `+0x88`); `_dmcu_get_dcn1_fw_constants` and `_dmcu_get_dcn21_fw_constants` must retain independent original slots.
  - `CailAsicCapsEntry` is 40 bytes (`ddiCaps` @ `+0x18`), `CailAsicCapsInitEntry` is 56 bytes, and `AmdDeviceCapabilities` is 80 bytes (`+0x08` `extRevision`, `+0x10` `deviceId`, `0xDEADCAFE` wildcard), all locked with `static_assert`.
  - macOS 13 / 14 `AMDRadeonX5000HWLibs` strips local symbols (e.g. `_smu_update_function_pointers`, `_smu_cos_wait_for`), requiring masked byte-pattern matching with graceful null fallback.
- **IOKit vs Itanium Vtable Prefix (`AMDRadeonX5000`)**:
  - `AMDRadeonX5000` channel classes (`AMDGFX9PM4ComputeChannel`, `AMDPM4HWChannel`, `AMDGFX9UserQueueManager`) carry the `0x10` Itanium `offset-to-top` + `typeinfo` prefix (`[vt+0] == 0 && [vt+8] == 0`), so vtable slot indices are shifted by `+2`.
- **Route Length & Prologue Relocation Safety**:
  - Short functions (`isGfxOffSupportedEv` at 12B on macOS 13–15, `connectFlags` at 8B on macOS 13–26) must use 5-byte short routes (`longRoute = false`).
  - Functions containing `leaq disp32(%rip)` in their prologue (such as `addUserQueue` `+0x0A`, `AMDGFX9Display::init`, `getPixelMode`, `getPixelFormat`) either use short routes or direct vtable slot replacement (`__ZTV38AMDRadeonX5000_AMDGFX9UserQueueManager` slot 40) to avoid trampoline relocation corruption.
  - All routed symbols are statically checked across 5 KC samples (`13.6.7`, `14.3`, `14.8.9`, `15.8.1`, `26.7.1`) by `Tests/verify_kc_symbols.py`.

## 2. Memory, Display, and Backlight Bring-Up Findings

- **VRAM Aperture & Firmware Header Stripping**:
  - `GC_BASE_0 + MC_VM_FB_OFFSET` is `0x2000 + 0x096B` (incorrectly reading `0x099B` causes `VM Protection Fault` on `VMID=1` GFX/SDMA0).
  - Raw `linux-firmware` blobs (e.g. `green_sardine_dmcub.bin`) include a 256-byte `LinuxFwCommonHeader` that must be stripped before `PSP` `LOAD_IP_FW` submission.
- **DCN Display State & Tiling Alignment**:
  - `AMDHWDisplayState::Status` on macOS 13–26 places `AccelBacked`, `IofbFlipEnabled`, `WsaaSupported`, and `DptSupported` at bits `5..8`, paired with framebuffer attribute `'amtr'` and `DcnAddr2PrefSurfIn50::size == 0x50U`.
  - User-space `Gfx9Lib::HwlConvertChipFamily` must handle both `0x8D` (Vega10) and `0x8E` (Raven/APU) non-destructively (`cmp esi, esi` / `cmp eax, eax`) so Metal and VDA share `dyld_shared_cache` without cross-driver breakage.
- **Compute User Queue & Scheduler Initialization**:
  - `AMDGFX9UserQueueManager` receives `vmid_mask = 0xF000` (VMIDs 12–15) via `setSchedulerResources`; `0xFF` collides with GFX/Kernel VMIDs `0..7`.
- **Internal Panel Backlight (macOS 26)**:
  - `kIOFBBrightnessKey` maximum remains `0` until `AppleIntelPanelA::setDisplay` publishes `linear-brightness`, requiring lazy resolution on first `bklt` write (`resolveMaxLevelLazy`).
  - Publishing the computed 17-point curve under `"ApplePanel"` and removing `"ApplePanels"` steers `setDisplay` onto the native single-panel fallback path.
- **DP Hotplug & DCN Audio**:
  - `_dp_receiver_power_ctrl` delays (`IOSleep(250)`) are strictly gated to `powerOn` on embedded eDP (`FB0`) to avoid blocking external hotplug or `WindowServer` watchdogs.
  - DCN HDMI/DP audio programs `DCCG` DTO (`0x00AB..0x00AD`), Azalia indirect codec verbs (`0x0386`), `AFMT` (`0x207C..0x20E6`), and `DP_SEC` (`0x212B..0x2135`) on display power/topology events, with `AppleALC` coexistence guards.

## 3. VCN2 Media Bridge Findings

- **SML Configuration Mask & Vtable Alignment**:
  - `AMDRadeonX5000::IAMDSMLInterface::createSMLInterface` masks configuration with `0xFFF8FFFF` while `AMDRadeonX6000` masks `0xFFC0FFFF`; the VCN2 bridge bridges `X6000` `AMDVCN2HWEngine` / `AMDVCN2DecChannel` / `AMDVCN2EncChannel` into `X5000` and aligns `AMDHWChannel` / `AMDHWEngine` vtable slots (`0x2A0->0x298`, `0x3B0->0x3B8`, `0x3E0->0x3E8`, `0x3E8->0x3F0`).
  - `MMHUB` (`MMHubID=1`) REQ readback barriers on `AMDGFX9VMM::programAndInvalidateVM` and `AMDGFX9SDMAChannel::initializeVMInvalidateFrame` are paired with `AMDVCN2` capability advertising (`IOGVACodec = "AMDVCN2"`, `IOGVAXDecode`, H.264/HEVC encode capabilities).
- **VCN2 Encode Stride, Source Pitch & Command Zero-Init (`Specs/user_patches_gfx9.json`)**:
  - `Vcn2EncCommand::getFeedbackSize` and `AVDVcn2(Avc/Hevc)EncDataProcessor::ProcessEncodeStatus` require `0x30` (48-byte) stride instead of `0xA4`.
  - `Vcn2EncCommand` zero-initialization (`+0xDC -> +0x80`, size `0x4E8 -> 0x544`) is split into two non-page-straddling rules so `macOS 14.6.0` (where the original pair crosses a 4 KiB page boundary) patches cleanly.
  - `Vcn2Encoder::setEncodeParams` reads true texture pitch rather than 256-byte aligned width (`macOS 13–26`) to eliminate horizontal band corruption on encoded/exported HEVC streams.
- **Command Guard & MMHUB Fault Recovery**:
  - `AMDAccelVideoContext::processCommand` in `AMDRadeonX5000`/`X6000` (macOS 14–26) can jump to the success path with `commandError` cleared after `fetchResource` failure, submitting unmapped pages (`VCN0Dec` `VM Protection Fault (MM)`). Preserving `-6` error status prevents invalid command submission.
  - `AMDRadeonX6000_AMDHWEngine::reset` clears `MMHUB` (`MMHubID=1`) `VM_FAULT_INFO` before re-initializing `AMDVCN2HWEngine` and enabling timestamp interrupts, keeping Apple's native queue start/stop lifecycle intact.

## 4. Cross-Version Verification Matrix (macOS 13–26)

- **Static KC & User-Space Signature Coverage**:
  - `Tests/verify_kc_symbols.py`: verified across `SystemKernelExtensions.kc` for `macOS 13.6.7`, `14.3`, `14.8.9`, `15.8.1`, and `26.7.1`.
  - `Tests/verify_dyld_signatures.py`: verified directly from `Specs/user_patches_gfx9.json` across `dyld_shared_cache_x86_64h` (`macOS 13.6.2`, `14.6.0`, `15.8.3`, `26.7.1`) and `AMDRadeonX5000GLDriver` (`13.6.7`–`26.7.1`).
- **Live-Machine Bring-Up Status**:
  - **macOS 15 (`Sequoia`)**: full display (internal eDP + external DP/HDMI hotplug, ProMotion/120 Hz VRR), backlight, DCN HDMI/DP audio, Metal Compute, OpenGL dual-source blending, and VCN2 H.264/HEVC decode & encode verified on Barcelo-R (`7730U`) and Cezanne (`5800H` headless/dual-external-display).
  - **macOS 26 (`Tahoe`)**: boot, display, internal panel backlight slider, Metal, and VCN2 decode verified.
  - **macOS 13 (`Ventura`) & macOS 14 (`Sonoma`)**: boot, display, and VCN2 H.264/HEVC hardware decode verified; VCN2 hardware encode on `macOS 13/14` remains under investigation.
