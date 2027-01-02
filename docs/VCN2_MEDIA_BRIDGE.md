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
   - `wrapResetHardwareAndReplay` checks the APU hardware, engine and channel table. The channel's ring index selects decode, encode or low-latency encode (LLQ). Scheduler IDs and queue selectors have different meanings. JPEG and foreign channels keep the native path.
   - `wrapEngineReset` restores queues and timestamp interrupts while the scheduler is paused. Starting a queue after replay can erase newly submitted descriptors. With one user, the driver stops and starts the encoder once for both encode rings. With multiple users, it releases and initializes each active hardware ring directly to preserve reference counts.
   - Even on partial failure the driver attempts to restore every queue it stopped. It clears the MMHUB fault only after successful restoration and a second matching read of address, status, VMID, client and access. If either hardware helper is unavailable, the original reset handles the requested ring.
   - `wrapCommitVcn2Dec` and `wrapCommitVcn2Enc` always forward every commit to the original driver (local 0.7.8 VCN1 fix): the earlier synthetic fence-only replay frames desynchronised the channel ring/timestamps and left `VCN0Dec`/`VCN0EncLLQ` stuck. They only keep live diagnostics counters and trace. Completion requires independent evidence.
   - `installVideoCommandGuard` redirects failed `fetchResource` branches in `AMDAccelVideoContext::processCommand` to the error completion path.

### Shared-client stable clocks

During a profiling request on macOS 26.7.5, the X6000 client's first clock query dispatched
to the X5000 hardware method that changes clock state. The two methods have different arguments.
The resulting page fault occurred in `requestStablePState`. The discrepancy is independent of
the chosen SMU12 minimum clock and the UMA cache size.

| Hardware method | X5000 Vega10 virtual offset | X6000 GFX10 virtual offset |
| --- | ---: | ---: |
| `getStableClockMode` | `0x408` | `0x400` |
| `requestStablePState` | `0x400` | `0x3f8` |

`wrapSetStableClockMode` uses the retained parent of the client in the IOService plane.
The original metaclass cast distinguishes the two providers even when the media bridge aliases
their classes. X5000 providers use the complete X5000 client method, including its access checks,
all three queries, both requests and cleanup. Native X6000 providers use their saved original.
The table above is used only in offline tests. The running driver resolves both method symbols.

If provider identity is missing or ambiguous, the X5000 target is unavailable, or the client
sizes disagree, the mixed request returns `kIOReturnUnsupported`. If the X6000 entry cannot
be guarded, the bridge remains disabled. See [diagnostics](TESTING_AND_DEBUGGING.md#stable-clock-routing).

### Decode ring reuse on Tahoe

On a Ryzen 7 PRO 4750U with macOS 26.7.5 (25G450), repeated short hardware
decode sessions alongside H.264 encoding could stall VCN0Dec within seconds.
The X5000HWLibs ring on this system has 256 slots of 256 bytes. Each slot
holds a frame descriptor with a GPU address.

Two observations explain why both clears are needed.

- A session that submitted two frames left the previous session's third
  descriptor intact. The MMHUB client 29 read fault matched the old indirect
  buffer address in that slot. Clear the ring after successful initialization.
- With only the initialization clear, a reset could still replay the current
  session's first descriptor. The hardware writeback stamp moved backwards
  and the fault matched a support buffer released at teardown. Clear before
  the native reset when the submitted and completed stamps match. Skip this
  clear during engine or group recovery.

Both clears require Tahoe, VCN 2.2, enabled hardware video and matching
HWLibs and X6000 layouts. The APU engine and first decode channel must share
the TTL service and instance zero. Its VCN decode handle must point to the
callback queue. Only matching submitted and completed stamps permit a clear,
including across 32-bit wraparound. The driver also checks the kernel pointer,
alignment, slot count, stride and allocation length before writing.

Clearing and recovery use the same nonblocking reservation. The clear holds
it through the last write. Init also requires a zero write index and skips a
clear if recovery was active on entry or started during the native call.
These checks protect replayed descriptors even when the native init returns
success. The test unit reports PCI `0x1636` revision `0xD1`, classified as
Lucienne by TurboAPU.

The [isolated test procedure](TESTING_AND_DEBUGGING.md#vcn2-decode-ring-regression)
checks both live clear counters. These checks cover the two observed read
faults. Other fault types and recovery after a fault need separate validation.

## 2. User-Space `AMDRadeonVADriver2` & `AppleGVA` Patches (`DisplayPatches`)
- `AppleGVA` accelerator check (`VT_slotted` / `AppleGVA_accelerators`) and `AMDRadeonVADriver`/`VADriver2` family checks (`0x8D` -> `0x8E`, `Addr::Lib::Create` non-destructive `cmp reg, reg`).
- VCN2 Encode command/feedback stride fixes: `Vcn2EncCommand::getFeedbackSize` (`0x28 -> 0x30`), `Vcn2EncCommand::C2Ev` (`+0xDC -> +0x80`, `0x4E8 -> 0x544`), `ProcessEncodeStatus` stride (`0x28/0xA4 -> 0x30`), and `Vcn2Encoder::setEncodeParams` source pitch.
- `IOGVACodec` is published as `"AMDVCN2"`.

## 3. Known Status (macOS 13 & 14 Encode)
- **macOS 15.8.3 / 26.x**: VCN2 H.264 & HEVC hardware decode and encode work.
- **macOS 13.6.7 & 14.6.1**: VCN2 hardware decode works; hardware encode fails (`-12704`).
  - Live `lldb` + kernel diagnostics on Sonoma `14.6.1` confirmed all `AMDRadeonVADriver2` patches are active in `VTEncoderXPCService`, `MMHUB` reports zero VM faults (`mmFault=0`), and Enc Ring fences retire in 3–8 ms, yet VCN2 does not overwrite `fb[3]` (`0x10000001` `NOT_READY`).
  - Next investigation step: dump and compare the `ibSize=0xD` (session init) and `ibSize=0x1AE` (frame encode) IBs on `14.6.1` vs `15.8.3`, and inspect `AMDRadeonX6000HWLibs` `initHardware(9/10)` differences.

## 4. VCN 1.0 (Raven / Picasso / Raven2) Decode & Encode Port

Raven-family APUs use VCN 1.0 (`turboapu-vcn=VCN 1.0`), which Apple's `AMDRadeonX5000` does not drive on macOS. TurboAPU implements VCN 1.0 support in `VcnMediaController` and the `DisplayPatches` rule engine.

### 4.1 Boot Arguments
| Flag | Effect |
| :--- | :--- |
| `-tavcn1` | Master opt-in for the VCN 1.0 path (requires VDA enabled; suppressed by `-tanovda` and, without `-taforcevda`, when an external AMD GPU owns VDA) |
| `-tavcn1hevc` | HEVC Main 8-bit decode (requires `-tavcn1`, not `-tanohevc`) |
| `-tavcn1hevc10` | HEVC Main 10 decode (requires `-tavcn1`) |
| `-tavcn1avcenc` | AVC/H.264 encode (requires `-tavcn1` and the H.264 encode capability) |
| `-tavcn1hevcenc` | HEVC Main 8-bit encode (requires `-tavcn1` and `!-tanohevc`) |

### 4.2 Decode
- 5 `vcn1-uvd-*` rules (`gpcom-data0`, `gpcom-data1`, `gpcom-cmd`, `engine-start`, `noop`) remap `AMDRadeonVADriver2`/`VADriver` UVD register writes to VCN 1.0 registers (`PatchParamKind::Vcn1DecodeGate`, `darwin 22–99`, `max_hits=2`).
- `VcnCodecCapabilities` for VCN 1.0 advertises AVC decode plus HEVC Main / Main 10 decode only when the matching flags are set; Main Still Picture is not advertised. AVC/HEVC encode capabilities follow `-tavcn1avcenc` / `-tavcn1hevcenc`.
- `publishAcceleratorProperties` and the cloned `AMDRadeonX5000` personality publish `IOGVACodec="AMDVCN2"`, `IOGVAH264EncodeCapabilities`, `IOGVAHEVCDecode*`, and `IOGVAHEVCEncode*` consistently with the selected capabilities (removing stale properties when disabled).

### 4.3 Encode (VCN1 Port + Bug Fixes)
The original Raven2 encode path was gated on device ID `0x15D8`, macOS build `23J631`, and `DeviceProfile::isRaven2()` (`devRevision >= 8`), making it unreachable on Picasso (`devRevision 2`) and on macOS 26. This port removes those hard gates and fixes the encoder patches:
- 9 AVC/common `vcn1-enc-pkt-*` rules (`Vcn1EncodeGate`): input/output format and EFC packets return 0 (`noop-*`), slice-header / intra-refresh / context-buffer / feedback-buffer / bitstream-buffer / encode packets are converted to linear pitch addressing.
- 4 HEVC `vcn1-enc-hevc-*` rules (`Vcn1HevcEncodeGate`): skip-hw-instruction branch taken (`74 -> EB`), build-config misc-size and deblock-size packet fields patched (`BA 1C -> 18`), and the hardware-instruction hook returns 0 (`xor eax, eax; ret`).
- Pitch page: source pitch fixed by `vda-enc-source-pitch`; circular pitch forced to linear (`48 C7 02 01... -> 00...`, absent on macOS 26 and skipped).
- Status stride: `vda-enc-status-stride` fixes both `ProcessEncodeStatus` strides (`max_hits=2`: AVC + HEVC, `0xA4 -> 0x30`); `vda-enc-feedback-stride` fixes both `getFeedbackSize` copies (`max_hits=2`: `Vcn2EncCommand` + `Vcn3EncCommand`, `0xA4 -> 0x30`).
- All 13 encode rules use `file_page_offset=0x10B4B000` and `darwin_min/max=25` so they only match the macOS 26 VA2 page and never collide with VA1 (`0x10A48000`-region) or Vcn3 (`0x10B50000`) copies.
- 11 VCN 1.0 H.264 rate-control stub rules (`vda-probe-pkt-hook`, `vda-probe-pkt-stub-1..4`, `vda-rc-probe-logger`, `vda-rc-probe-path`, `vda-rc24-code-1..4`) use `PatchParamKind::Vcn1AvcEncodeGate` (`dynamic_param: vcn1_avc_encode`, `darwin 25–25`, `file_page_offset` `0x10B40000` for the `addPacket` hook and `0x10B96000` for the cave). They are enabled only when `Media::isVcn1AvcEncodeEnabled()` is true (`profile.vcn == Vcn10` + `-tavcn1` + `-tavcn1avcenc`, no external AMD GPU without `-taforcevda`), so on VCN 2.x APUs and on VCN 1.0 decode-only / HEVC-encode-only systems `Vcn2EncCommand::addPacket` (`VA2+0x40b1c`) and the cave are never touched. They are excluded from `vcn1EncoderRuleStats()`'s required-rule set so the lazily validated cave page cannot block encode context acceptance.
- Additional rule sets: 6 `vda-cap-*` rules widen `AvdCapability::checkCapabilityList` (max dimensions, level field, HEVC 8K) and 2 `vda-enc-hevc-slice-delta-*` rules zero the HEVC Cb/Cr slice delta fields in `Vin2`/`Vcn2`/`Vcn3` encode setup (VA1 + VA2).
- Page scanning is no longer suspended once `PagePatchCache` discovery completes: rules living on lazily validated `VADriver2` pages (encoder command page `0x10B4B000`, HEVC status page, Vcn2 feedback page) are still applied — or counted through the post-patch idempotent path when a previous boot already persisted the bytes — when their page is validated. Already-recorded pages keep the O(1) `reapplyCachedSite` fast path. Without this, a system whose shared cache was partially patched on an earlier boot reported `vcn1-enc-rules-applied=0/13` and rejected every encode context.

### 4.4 Runtime Gating & Diagnostics
`wrapInitVcnContext` (installed only when `gVcn1Mode` is active) intercepts `AMDAccelVCNContext::init` on both X5000 and X6000:
- AV1 (type 5) is always rejected.
- AVC encode (type 6) requires `caps.h264Encode && UserPatchEngine::vcn1EncoderRulesReady(false)`.
- HEVC encode (type 7) requires `caps.hevcEncode && UserPatchEngine::vcn1EncoderRulesReady(true)`.
- Non-VCN1 modes pass through untouched.

`UserPatchEngine::vcn1EncoderRuleStats()` / `DisplayPatches::vcn1EncoderRuleStats()` report per-gate rule hit counts; `vcn1EncoderPatchesReady(hevc)` is true only when every enabled rule for that gate has hit on the target page. While the encoder command page has not yet been validated its rules are still pending, so `vcn1EncoderRulesReady(hevc)` admits the context optimistically (the `cs_validate_page` hook applies the page before its first instruction executes); once the page has been scanned and hits are still missing, the context is rejected. Diagnostics published on the accelerator: `turboapu-vcn1-mode`, `turboapu-vcn1-avc-enc`, `turboapu-vcn1-hevc-enc`, `turboapu-vcn1-enc-rules-applied/total`, `turboapu-vcn1-enc-page-scanned`, `turboapu-vcn1-enc-ctx-ok/rejected`, `turboapu-vcn1-avc-enc-ctx-ok`, `turboapu-vcn1-hevc-enc-ctx-ok`, `turboapu-vcn1-ctx-cooldown-rejected`.

### 4.5 Self-Healing, Cooldown & Panic Mitigation
VCN 1.0 decode submissions use VCN2-format session/IB messages that the VCN1 firmware may never complete. Observed failure mode on Picasso: `VCN0Dec` (`AMDHWChannel[12]`) stops advancing `CompletedTS` on the first frame of a `VTDecoderXPCService` session, `IOAcceleratorFamily2` restarts the channel every few seconds, and the waiting threads starve other CPUs of IPIs/NMIs until the `pmap.c` watchdog panics (`IPI timeout, unresponsive CPU bitmap`). `VcnMediaController` now implements VCN 1.0 self-healing:
- `AMDHWChannel::waitForHwStamp` (stamps 12–14) always calls the original wait. Only when the original wait actually times out are pending timestamps retired lock-free (`+0x80` submitted -> `+0x84` completed and timestamp pointer `+0xC0`) and the cooldown armed.
- `AMDAccelEventMachine::waitForStamp` polls the ring's completed timestamp (`self+0x10 -> hardware`, `hardware+0x1A78+idx*8 -> HWChannel`, `channel+0x1B0 -> u32 completed`) with a bounded 2 s budget while pumping `AMDSWScheduler::checkTimestamps()` on every iteration so `AMDHWChannel::timestampUpdated()` advances the CPU-side completed timestamp. If the stamp still never completes, only that ring (stamp index 12 = `VCN0Dec`, 13 = `VCN0Enc`, 14 = `VCN0EncLLQ`) is marked stuck up to that stamp and the wait returns `kIOReturnTimeout` (never a fabricated completion), then triggers the cooldown instead of deadlocking the accelerator locks (0.7.8's unbounded wait froze `WindowServer`). Healthy rings keep waiting normally (0.7.7's global cooldown short-circuit forged encoder completions and wedged `VCN0EncLLQ` at TS `0x15a`). Stuck rings are also latched by channel-wait timeouts, `AMDHWEngine::reset` (stopped rings) and channel-group resets, and cleared when the cooldown expires after a clean `contextStop`; permanent media failure retires all VCN stamp waits.
- `AMDHWChannel::submitCommandBuffer` with the skip-guilty-CB flag (`flags & 2`) retires the skipped replay timestamp and enters the cooldown. `AMDAccelVCNContext` commit hooks (`commitIndirectCommandBuffer`) always forward to the original driver; 0.7.7's synthetic fence-only frames are gone.
- `AMDHWEngine::reset` and wait timeouts increment the consecutive-reset streak, start a 15 s cooldown during which new video contexts (`AMDAccelVideoContext::contextStart`, `AMDAccelVCNContext::init`) are rejected so VideoToolbox falls back to software decode, and withdraw all GVA/media properties (`IODVDBundleName`, `IOGVACodec`, `IOGVAHEVC*`, `IOGVAH264EncodeCapabilities`) after 3 consecutive events without a clean context stop (`failMedia`, reason 19).
- `resetHardwareAndReplay` delegates queue stop/start to the engine reset wrapper (upstream 0.7.5 redesign), which only stops/restarts the rings owned by the reset group and preserves shared reference counts. The VCN1 self-healing latches the reset channel's stamp group as stuck and arms the cooldown.
- A clean `AMDAccelVideoContext::contextStop` after the cooldown expires clears the streak.
- 1.0.1 (VagaVDA 0.7.13 -> 0.7.14 red-frame fix, ported as-is): a successful VCN1 `contextStart` clears stuck-stamp watermarks (`ctxEpoch` trace) so a new session is not swallowed by an old high watermark; a `*_1_0_wait_for_idle` timeout arms the 15 s cooldown once per window (`stopStall` / `stopStallRx` trace) so a half-stopped engine is not reused by the next decoder session. `wrapAccelWaitForStamp` already never forges the ring's completed timestamp in 1.0.x (`recoverVcnStuckStamp` never existed here).
- Diagnostics are republished at runtime (throttled 200 ms, forced on key events) instead of only at load time: `turboapu-vcn-selfheal-hooks/events/streak`, `turboapu-vcn-cooldown`, `turboapu-vcn-media-failed`, `turboapu-vcn-waits-retired`, `turboapu-vcn-wait-timeouts`, `turboapu-vcn-replays-retired`, `turboapu-vcn-last-timeout-ch/stamp/completed/count`, `turboapu-vcn-last-reset-ch/rings/ok`, `turboapu-vcn-last-groupreset-ch/mask`, `turboapu-vcn-enc-commits/commit-flags2/commit-zeroib/commit-badflags/last-flags/last-ibsize/last-ts/first-flags/first-ibsize/first-ts`, `turboapu-vcn-dec-commits/commit-flags2/commit-zeroib/last-flags/last-ibsize/last-ts`, `turboapu-vcn-enc-info-dump` (first `SubmitCmdBufInfoHeader` of an encode context, 0x50 bytes hex), `turboapu-vcn-stuck-mask` / `stamp-timeouts` / `stamp-skips` and `turboapu-vcn-trace` (ring of the last 24 event lines).
