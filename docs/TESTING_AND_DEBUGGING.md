# Testing, Offline Forensics & Debugging Guide

## 1. Host Verification & Local Sample Collection
Run unit tests and repository hygiene checks on any macOS host:
```bash
make audit test
```

To run cross-version Apple binary signature checks (`make verify-kc verify-dyld`), first link or copy read-only binaries from your own macOS installation or mounted volume into `./macos-samples/` (ignored by Git):
```bash
python3 Tests/collect_macos_samples.py --root /
make verify-kc verify-dyld
```
If `./macos-samples/` is not populated, `verify-kc` and `verify-dyld` skip missing OS versions cleanly (pass `--require-all` to enforce all listed versions).

## 2. On-Hardware Regression Checklist
- **Kext Load Order**: `Lilu.kext` (>= 1.7.0) -> `TurboAPU.kext` -> `AppleALC.kext` (must load after `TurboAPU.kext`). Remove `WhateverGreen.kext`.
- **Boot Args**: `-tadbg` for verbose logging (`-taoled` for OLED AUX backlight; `-taedpdelay` to opt in to the 250 ms embedded eDP power-on settling delay; `-taoff` to disable).
- **Unified Memory**: `-tauma` enables the complete experimental path on Renoir-family APUs (native-small placement, hot backing cache, PTE map/release coalescing, pooled hand-back, and dynamic Metal/OpenGL budgets); there are no separate UMA tuning boot arguments. Inspect `debug.turboapu_uma` via `sysctl` for residency, pool, cache, budget, and PTE telemetry, and check the GPU's `TurboAPUUnifiedMemory` IORegistry property for activation state. See [X5000_UNIFIED_MEMORY.md](X5000_UNIFIED_MEMORY.md).
  - `TurboAPUUnifiedMemoryMappedCache` reports whether the optional mapped-texture ABI and route checks passed. Compare `debug.turboapu_uma.hot_cache_mapped_hits` with `pool_large_requests` over the same workload.
  - `debug.turboapu_uma.hot_cache_medium_mapped_hits` counts the subset of mapped hits over 4 MiB through 24 MiB. Compare with `native_small_fallback_budget`, `pool_requests` and `pte_map_entries`. Native allocations bypass this cache.
- **IORegistry & Kernel Log Checks**:
  ```bash
  ioreg -l -w0 | grep -E "turboapu-|IOGVACodec|model"
  log show --predicate 'process == "kernel" AND eventMessage CONTAINS "TurboAPU"' --last 15m
  ```
  Key diagnostics:
  - `turboapu-vram-fallback`: `routed`, `contig`, `nonContig`, `fullUma`, `fine`, `fail`
  - Run `sysctl debug.turboapu_vcn` after VCN2 starts. Compare `engine_resets`, `group_resets`, `fence_replays` and `faults_cleared` before and after playback or wake. These counters are live. The matching IORegistry properties are startup snapshots.
  - `turboapu-disp-timing` (with `-tadbg`): bounded display bring-up waterfall (`t=` / `dur=` in ms) for `powerUp`, `detectAll`, `detectLink`, `dpPwrCtrl`, `trainAttempt`, and `connEn`
  - `turboapu-s3-smu-stats` (with `-tadbg`): SMU10/SMU12 S3 power-event counters (`down=… up=… fwWait=… retry=…`) confirming MP1 firmware readiness wait and retry behavior on wake
- **Functional Matrix**:
  - [ ] Boot & detection (`turboapu-family`, `turboapu-dcn`, `turboapu-vcn`)
  - [ ] Internal panel brightness slider (PWM / OLED AUX nits)
  - [ ] External HDMI / Type-C DP hotplug, sleep/wake, and Clamshell Mode
  - [ ] HDMI / DP audio output
  - [ ] VideoToolbox / browser hardware decode & encode, Metal / Chromium without `gpuRestart`

### Stable clock routing

Run `make test` for provider selection, incompatible client sizes, missing handlers and
detach cases. With the 26.7.5 sample, `make verify-kc` also checks the client methods,
metaclasses, hardware virtual dispatch and saved original without invoking a GPU profiler.

On a separately staged test boot, read `ioreg -l -w0 | grep -E '"turboapu-(sub-media|vcn-ready|vcn-clock-guard)"'`.
The value `turboapu-vcn-clock-guard = 1` indicates that the X6000 route has a saved original.
Check `turboapu-vcn-ready` independently. If the route fails, `x6000-clock-route-failed`
keeps the mixed bridge offline. A successful install alone does not validate runtime calls.
Avoid profiling requests that force GPU clocks on unpatched systems, including Balanced.
Validate graphics and media on an isolated test system with a known bootable fallback before
testing the profiling path.

## 3. Offline Forensics from a Mounted Test Disk
When a test volume (e.g. `/Volumes/TestOS`) fails to boot or hangs before login:
1. Check `/Volumes/TestOS/Library/Logs/DiagnosticReports/` for `.panic`, `.ips`, or `.gpuRestart` files.
2. Inspect the newest `.tracev3` under `/Volumes/TestOS/private/var/db/diagnostics/Persist/`:
   ```bash
   sudo log show --archive /Volumes/TestOS/private/var/db/diagnostics \
     --predicate 'senderImagePath CONTAINS "TurboAPU" OR process == "WindowServer" OR process == "kernel"' \
     --info --debug
   ```
   (In restricted environments where `log show` cannot run, `strings` on the newest `.tracev3` with a `±50` line context window recovers fragmented `SYSLOG`/`DBGLOG` messages.)

## 4. Live `dyld_shared_cache` Verification (`lldb`)
To verify that UBC page-in patches landed in a running process (e.g. `WindowServer` or `VTEncoderXPCService`):
```bash
sudo lldb -p $(pgrep -n VTEncoderXPCService) -b \
  -o "image dump sections AMDRadeonVADriver2" \
  -o "memory read -c 16 -fx <text_base + offset>"
```
Remember:
- UBC patches in `DisplayPatches.cpp` must be **process-agnostic** (never gate on `current_proc()`).
- Shared `AddrLib` / `dyld_shared_cache` patches shared by Metal and VA drivers must use non-destructive instructions (e.g. `cmp reg, reg`) rather than overwriting one family constant with another.

## SMU12 clock policy

Use `taperf=0` for Eco, `taperf=1` for Balanced (default) or `taperf=2` for
Extreme. The numeric argument takes precedence. For compatibility the driver
also reads `-taperf=N` from the boot arguments in `IODeviceTree:/chosen`.
If the old value is unavailable or unrecognized the driver keeps Balanced.
When upgrading, check for a previously ineffective `-taperf=2` in your EFI.
The higher minimum may increase power use.

Compare the same driver and workload on AC, changing only the profile.
Keep a bootable backup for testing. Inspect the following after startup and
again after waking the machine.

```sh
ioreg -l -w0 | grep '"turboapu-smu12-policy"'
```

`turboapu-smu12-policy` records the latest SMU12 request in both builds.
`min`, `max`, and `targetMin` are MHz. Check that `getMin`, `getMax`,
`setMin`, and `setMax` all returned zero. A value of 11 can mean the
request was skipped or unsupported. A zero result acknowledges a request.
Actual clock speeds still vary with firmware policy, load and temperature.
At a 1600 MHz maximum with a sufficiently low firmware minimum, Balanced
requests 800 MHz and Extreme requests 1200 MHz. No profile raises the ceiling.
