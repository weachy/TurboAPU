# Changelog

All notable changes to `TurboAPU` are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added
- Opt-in `-taedpdelay` boot argument to re-enable the 250 ms power-on settling delay on embedded eDP panels (`DisplayX6000`).
- Bounded `-tadbg` `turboapu-disp-timing` IORegistry timing log covering display bring-up (`powerUp`, `detectAll`, `detectLink`, `dpPwrCtrl`, `trainAttempt`, `connEn`).
- Opt-in `-tanovisdefer` boot argument to keep visible-pool (`pool=0`) allocations in Pass 1 on `< 1 GiB` UMA APUs for A/B debugging (`AccelX5000`, `X5000MemoryFallback`).
- Live IORegistry refresh for `turboapu-vram-fallback` and `turboapu-low-uma`, plus registry fallback VRAM size lookup in `fillGartParameters`.

### Changed
- Skipped the 250 ms DP receiver power-on settling delay by default on embedded eDP panels while retaining it unconditionally on external DP/HDMI links for reliable hotplug recovery.
- Removed the blocking 5x20 ms early `kConnectionEnable` retry loop in `Backlight` that stalled boot bring-up before link training began.

## [0.7.3] - 2026-12-20

### Added
- Automatic low-UMA (`< 1 GiB`) detection via `AMDRadeonX5000_AMDHWMemory::initVRAMInfo()` (verified across macOS 13.6.7, 14.8.9, 15.8.1, and 26.7.1).
- Automatic GART aperture expansion in `AMDRadeonX5000_AMDGraphicsAccelerator::fillGartParameters()` on low-UMA APUs (25% of `hw.memsize`, aligned to 256 MiB, clamped to `[1 GiB, 4 GiB]`, honoring `GPUDebugGARTSize`).
- `turboapu-low-uma` IORegistry diagnostic property and `lowUma` / `visDefer` fields in `turboapu-vram-fallback`.
- Host unit tests in `Tests/test_memory_fallback.cpp`.
- `DCN 1.0` DCE PWM backlight control and wake recovery (`Backlight`).
- Active APU firmware preloading during `processPatcher` (`FirmwareStore`).

### Changed
- On low-UMA APUs, `allocateLargeBlocksFallback` defers visible-pool (`pool=0`) contiguous allocations until non-visible chunked fallback fails, protecting display scanout space.
- Replaced `<mach/i386/vm_param.h>` `PAGE_SIZE` in `X5000MemoryFallback.hpp` with explicit 4 KiB `kGpuPageSize` for host architecture independence (arm64 CI compatibility).
- Updated `Tests/README.md` and `docs/PROVENANCE.md` for DCN 1.0 backlight and low-UMA hooks.

### Fixed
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
