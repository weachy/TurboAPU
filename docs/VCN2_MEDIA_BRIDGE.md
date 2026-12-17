# VCN2 Hardware Media Bridge (`Subsystems/Media/VcnMediaController`)

## 1. Architecture Overview
Apple's `AMDRadeonX5000` (GFX9) lacks native VCN2 support, whereas `AMDRadeonX6000` (Navi10) ships `AMDVCN2HWEngine`, `AMDVCN2DecChannel`, and `AMDVCN2EncChannel`. `VcnMediaController` bridges X5000's accelerator/shared-memory lifecycle to X6000's VCN2 engine:

1. **Engine & Context Bridging**:
   - `AccelX5000::wrapAllocateHWEngines` attaches `AMDRadeonX6000_AMDVCN2HWEngine` at hardware engine slot 8 (`0x3F8`) and advertises `hasVCN0` (`0xB7`).
   - `OSMetaClassBase::safeMetaCast` bridges `AMDGraphicsAccelerator`, `AMDAccelVideoContext`, `AMDAccelChannel`, and `IAMDHWChannel` between X5000 and X6000.
   - `createSMLInterface`, `newVideoContext`, `newShared`, `newSharedUserClient`, and `SurfaceCopy` route VCN2 sessions to X6000's VCN2 implementation.
2. **X6000 -> X5000 Vtable Alignment**:
   - `patchHwVtableSlot()` dynamically realigns shifted `AMDGFX10Hardware` -> `AMDGFX9Hardware` vtable offsets (`0x2A0->0x298`, `0x2B0->0x2A8`, `0x3B0->0x3B8`, `0x3C0->0x3C8`, `0x3E0->0x3E8`, `0x3E8->0x3F0`) and patches `AMDHWChannel::submitCommandBuffer` (`+0x230` -> `signalGPUWorkSubmitted` -> `AMDGFX9Hardware::notifyGfxAccess`).
3. **MMHUB Posted-Write Barriers**:
   - `patchMmhubMmioBarrier` enables MMIO REQ readback in `AMDGFX9VMM::programAndInvalidateVM` for `hubType != 0` (MMHUB).
   - `wrapInitializeVMInvalidateFrame` copies the GFXHUB `POLL_REG_MEM` REQ barrier template into the MMHUB slot in `AMDGFX9SDMAChannel::initializeVMInvalidateFrame`.
4. **Reset, Fence-Only Replay & Command Guard**:
   - `wrapEngineReset` and `wrapResetHardwareAndReplay` stop/restart companion VCN2 queues (`8`, `9`, `10`, `12`) so `HWLibs` `active_queue_count` drops to 0 and performs a full reset, clearing any matching MMHUB VM fault.
   - `wrapCommitVcn2Dec` / `wrapCommitVcn2Enc` replay fence-only / zero-IB submissions as NOP + fence packets.
   - `installVideoCommandGuard` redirects failed `fetchResource` branches in `AMDAccelVideoContext::processCommand` to the error completion path.

## 2. User-Space `AMDRadeonVADriver2` & `AppleGVA` Patches (`DisplayPatches`)
- `AppleGVA` accelerator check (`VT_slotted` / `AppleGVA_accelerators`) and `AMDRadeonVADriver`/`VADriver2` family checks (`0x8D` -> `0x8E`, `Addr::Lib::Create` non-destructive `cmp reg, reg`).
- VCN2 Encode command/feedback stride fixes: `Vcn2EncCommand::getFeedbackSize` (`0x28 -> 0x30`), `Vcn2EncCommand::C2Ev` (`+0xDC -> +0x80`, `0x4E8 -> 0x544`), `ProcessEncodeStatus` stride (`0x28/0xA4 -> 0x30`), and `Vcn2Encoder::setEncodeParams` source pitch.
- `IOGVACodec` is published as `"AMDVCN2"`.

## 3. Known Status (macOS 13 & 14 Encode)
- **macOS 15.8.3 / 26.x**: VCN2 H.264 & HEVC hardware decode and encode work.
- **macOS 13.6.7 & 14.6.1**: VCN2 hardware decode works; hardware encode fails (`-12704`).
  - Live `lldb` + kernel diagnostics on Sonoma `14.6.1` confirmed all `AMDRadeonVADriver2` patches are active in `VTEncoderXPCService`, `MMHUB` reports zero VM faults (`mmFault=0`), and Enc Ring fences retire in 3–8 ms, yet VCN2 does not overwrite `fb[3]` (`0x10000001` `NOT_READY`).
  - Next investigation step: dump and compare the `ibSize=0xD` (session init) and `ibSize=0x1AE` (frame encode) IBs on `14.6.1` vs `15.8.3`, and inspect `AMDRadeonX6000HWLibs` `initHardware(9/10)` differences.
