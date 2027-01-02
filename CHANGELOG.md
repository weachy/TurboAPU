# Changelog

All notable changes to `TurboAPU` are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.7.6] - Unreleased
### Fixed
- Recomputed RLC v2.1 save/restore slice offsets (`cntl` / `gpm` / `srm`) in `parseRlcV21Slices()` when a firmware header's offsets overlap the primary RLC ucode payload, fixing `raven2_rlc.bin` (`13852/14460/15772` shifted `-0x3200` bytes into the ucode region → `26652/27260/28572` following `reg_list`), which caused PSP `0xffff300f` (`TEE_ERROR_SIGNATURE_INVALID`) boot panics on Raven2 (e.g. Athlon Silver 3050U) APUs.
- Suppressed false-positive `AmdRadeonController::notify(7)` (`DAL::surpriseRemoval()`) on the matched integrated APU so transient pre-`TTL::powerUp()` `0xFFFFFFFF` MMIO reads after an intermediate `DarkWake` no longer latch `isHwAttached` (`0x5F18` bit `0x08`) offline (`DisplayX6000`). Other events (`doWake`, `doSleep`, `setDisplayMode`) and non-APU controllers (eGPUs / AMD dGPUs) remain unaffected.

### Added
- VCN 1.0 decode and encode support on Raven / Picasso / Raven2 APUs, ported from the local TurboAPU 1.0.3 VCN1 work:
  - VCN 2.x → VCN 1.0 UVD register-index remap and codec capability masking (`-tavcn1`, optional `-tavcn1hevc`, `-tavcn1hevc10`).
  - VCN 1.0 hardware encoding for H.264/AVC (`-tavcn1avcenc`) and HEVC Main 8-bit (`-tavcn1hevcenc`), with gated encode-context admission, VCN1 packet layouts, HEVC PPS `cu_qp_delta` fixes and per-vnode encoder-page validation.
  - VCN 1.0 H.264 rate control: QP-map / RC cave / probe rule set (from VagaVDA 0.9.34) and AppleGVA flow-13 routing, only active on VCN 1.0 with `-tavcn1 -tavcn1avcenc`.
  - VCN 1.0 self-healing: bounded `*_1_0_wait_for_idle` queue-stop timeout (250 ms), cooldown/circuit breaker, stuck-stamp retirement, and commit pass-through.
- `Vcn1PatchParams` and `PatchParamKind::{Vcn1DecodeGate, Vcn1EncodeGate, Vcn1HevcEncodeGate, Vcn1AvcEncodeGate}` gates in the user-space patch engine; new `-tavcn1*` boot arguments and IORegistry diagnostics (`turboapu-vcn1-*`).

### Changed
- VCN 1.0 user-space rules live on lazily faulted `AMDRadeonVADriver2` pages; page scanning continues after core-rule discovery so late-validated pages are still patched and counted, and persisted post-patch pages are accepted idempotently on the next boot.
- `UserPatchEngine` raises the matched-site batch to 32 sites and the rule table to 256 entries to cover the VCN 1.0 rule set.
- VCN 1.0 paths are strictly opt-in and isolated from VCN 2.x: every VCN1 rule carries a `dynamic_param` gate, all kernel self-healing and VCN1-only hooks run only when `gVcn1Mode` is true (`profile.vcn == Vcn10` with `-tavcn1*`), and `wrapCommitVcn2Dec` / `wrapCommitVcn2Enc` retain upstream 0.7.5 native fence-only replay when `gVcn1Mode` is false.

### Fixed (VCN 1.0)
- Fixed VCN 1.0 hardware H.264/HEVC encode context rejection and HEVC PPS/AVC packet layout issues on VCN 1.0 APUs.
- Fixed VCN 1.0 decode capability reporting and GVA flow-13 routing on macOS 26.
- Kept VCN 2.x behaviour unchanged: VCN1-only capability/GVA/slice-delta rules are byte-for-byte inert under the default VCN 2.x configuration, and the VCN2 fence-replay / reset tests pass unchanged.

### Tests
- Extended `Tests/test_display_patches.cpp` with VCN 1.0 decode/encode gate matrices, capability/GVA/slice-delta rule coverage and VCN 2.x isolation checks.
- Updated `Tests/test_subsystems.cpp` and `Tests/vcn_repro/fence.py` for the merged VCN1/VCN2 paths.

## [0.7.5] - 2026-12-31
### Added
- Exposed live VCN2 engine and group resets, fence replays and cleared faults through read-only `debug.turboapu_vcn` counters.

### Changed
- Embedded the first UMA mapping record in its backing and limited fixed-address pruning to tracked memory.
- Scoped `-tauma` unmap coalescing to the releasing mapping and VM context. Reduced registry contention and PTE telemetry overhead.
- Added guarded reuse of idle, same-task texture mappings with native wire accounting. Mapped textures over 4 MiB through 24 MiB share at most three slots and 48 MiB. They cannot evict 4K entries from the existing cache.

### Fixed
- Retry BAR5 mapping and framebuffer offset reads that return `0xffffffff` at startup. Both share a 255 ms sleep budget. Skip Vega GFX9 acceleration if the offset remains unavailable.
- Waited for MP1 SMU firmware readiness (`smu12WaitForFwLoaded`) and retried `smu12PowerUpConfig` once on failure during SMU12 S3 wake events (`kSmuEventPowerUp` / `kSmuEventReinitialise`), with `-tadbg` diagnostics exposed via `turboapu-s3-smu-stats` (`HwLibsPatcher`).
- Check the texture backing type before reading its alignment and reuse a single mapping count during cache admission.
- Flush pending UMA page-table clears before the native DMA update ends. Use native unmaps when the submission boundary cannot be verified.
- Routed stable-clock requests from borrowed X6000 shared clients through the owning X5000 accelerator's handler. This addresses a kernel panic during GPU profiling on the VCN2 bridge. Native X6000 providers keep their original handler.
- Clear stale VCN2 decode descriptors on Sequoia and Tahoe after successful initialization and before reset (verified on 15.8.4, 15.8.5, and 26.7.5), with a stripped byte-pattern fallback verified across macOS 13.6.7, 14.3, and 14.8.9 (safe fallback on unknown builds). Both clears require a verified, drained APU queue and skip recovery. Initialization also requires a zero write index. Added live clear counters and a [regression procedure](docs/VCN2_MEDIA_BRIDGE.md#decode-ring-reuse-on-tahoe).
- Restore VCN2 queues and timestamp interrupts inside the engine reset, before the scheduler replays pending commands. Preserve shared queue reference counts and clear a matching MMHUB fault only after successful recovery.
- Build fence-only VCN2 packets with the native decode or encode commands. Check the generated NOPs, timestamp and unchanged template fields before submission.
- Fixed GPU profile selection. Use `taperf=0`, `taperf=1` or `taperf=2`. The legacy `-taperf=N` spelling is supported through the device tree. Previous versions read the dashed argument as a boolean and selected Balanced.

### Developer tools
- Added [optional 4K playback, texture and desktop benchmarks](docs/UMA_BENCHMARK.md), offline report checks and macOS 26.7.5 dyld and GL validation.

## [0.7.4] - 2026-12-25

### Added
- Experimental `-tauma` unified-memory path for Renoir / Lucienne / Cezanne / Barcelo with pageable system backing, native-small placement, residency tracking, hot backing cache, PTE coalescing, and dynamic Metal/OpenGL budgets. `-tauma` enables the complete path; there are no separate UMA tuning boot arguments.
- Host-side UMA placement, residency, budget, telemetry, and GL signature tests in `Tests/test_memory_policy.cpp`.
- `docs/X5000_UNIFIED_MEMORY.md` documenting the `-tauma` path, telemetry, and validation coverage.

### Fixed
- Preserved active VCN2 ring mask across `stopQueue()` during GPU reset to prevent skipped resets and `WindowServer` watchdog panics, while guarding against empty resets (`combined == 0`), concurrent `gReplayActiveMask` races, and non-APU `vcnEngine` access on dual-GPU systems (`VcnMediaController`).
- Fixed internal panel brightness restoration after clamshell lid-open and controller wake/power-up by listening to `gIOGeneralInterest` clamshell events and triggering `Backlight::onControllerPowerUp()` (`Backlight`, `DisplayX6000`).
- Deferred RLC golden-settings MMIO (`0x2198` / `0x219C`) out of subsequent `AMDGFX9Hardware::initHWInfo()` calls (wake `powerUpHW`) to a kernel `thread_call` (2.5 s initial delay, up to 3 retries after verifying PCI D0) to avoid post-wake spinlock timeout panics on Picasso (`0x15D8`) laptops.

## [0.7.3] - 2026-12-23

### Added
- Opt-in `-taedpdelay` boot argument to re-enable the 250 ms power-on settling delay on embedded eDP panels (`DisplayX6000`).
- Bounded `-tadbg` `turboapu-disp-timing` IORegistry timing log covering display bring-up (`powerUp`, `detectAll`, `detectLink`, `dpPwrCtrl`, `trainAttempt`, `connEn`).
- `DCN 1.0` DCE PWM backlight control and wake recovery (`Backlight`).
- Active APU firmware preloading during `processPatcher` (`FirmwareStore`).
- Host unit tests for `allocateLargeBlocksFallback` in `Tests/test_memory_fallback.cpp`.

### Changed
- Skipped the 250 ms DP receiver power-on settling delay by default on embedded eDP panels while retaining it unconditionally on external DP/HDMI links for reliable hotplug recovery.
- Removed the blocking 5x20 ms early `kConnectionEnable` retry loop in `Backlight` that stalled boot bring-up before link training began.
- Replaced `<mach/i386/vm_param.h>` `PAGE_SIZE` in `X5000MemoryFallback.hpp` with explicit 4 KiB `kGpuPageSize` for host architecture independence (arm64 CI compatibility).
- Updated `Tests/README.md` and `docs/PROVENANCE.md` for DCN 1.0 backlight coverage.

### Fixed
- Fixed a kernel panic (`CR2 = 0x1` in `VTDecoderXPCService` / `AMDGFX9VMM::getVMFaultInfo`) during VCN2 hardware reset by correcting `AMDAccelChannel::m_pHW` (`kAccelHwOffset`) in `VcnMediaController` from `0x18` (`AMDGraphicsAccelerator*`) to `0x5C8` (`AMDGFX9Hardware*`), verified across macOS 13–26.
- Strictly honored `onlyNonVisible` in Pass 3 (`16 KiB` / `4 KiB`) fine-grained fallback so `pool=2` is never used when forbidden.
- Fixed arm64 CI build failure in `Tests/test_memory_fallback.cpp` caused by undeclared `PAGE_SIZE`.

## [0.7.2] - 2026-12-19

### Added
- SHA-256 firmware deduplication with per-file RFC 1951 DEFLATE compression in `FirmwareStore`.
- Included `README.md` in CI/Release artifacts and enabled Release dead-code and symbol stripping.

### Changed
- Gated diagnostic-only `AccelX5000` probe hooks behind `-tadbg`.
- Removed unused `-tanovp9` boot argument and expanded `PagePatchCache` capacity.

### Fixed
- Refined `Raven2` / `Picasso` detection via `NBIO` `devRevision` and matched the exact CAIL capabilities row.

## [0.7.1] - 2026-12-18

### Added
- Split `HWLibs` patching logic into dedicated `HwLibsPatcher`.
- Verified source metadata for GFX9 patch rules in `Specs/user_patches_gfx9.json`.
- Added `CONTRIBUTING.md`, `ROADMAP.md`, and cross-version `HWLibs` provenance documentation.

## [0.7.0] - 2026-12-17

### Added
- Initial release of `TurboAPU` for AMD Vega (GFX9) APUs on macOS 13–26 (`Darwin 22–25+`).
- `AMDRadeonX6000Framebuffer`, `AMDRadeonX5000`, `AMDRadeonX5000HWLibs`, `AMDRadeonX5000HWServices`, and `AMDRadeonX6000` VCN2 media bridge support.
- Data-driven user-space patch engine (`Specs/user_patches_gfx9.json` -> `UserPatchesGfx9.generated.hpp`) for Metal, OpenGL/OpenCL, and VDA/VideoToolbox.
- Internal eDP PWM / OLED AUX backlight control, external DP/HDMI hotplug, clamshell mode, VRR, dual-GPU arbitration, and `AudioDcn` HDMI/DP audio.
- Multi-pool `allocateLargeBlocks` VRAM fallback for fragmented UMA pools.
