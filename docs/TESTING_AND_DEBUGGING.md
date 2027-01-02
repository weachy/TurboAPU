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
- **Boot Args**: `-tadbg` for verbose logging (`-taoled` for OLED AUX backlight; `-taedpdelay` to opt in to the 250 ms embedded eDP power-on settling delay; `-tavcn1` for the VCN 1.0 decode/encode path with optional `-tavcn1hevc -tavcn1hevc10 -tavcn1avcenc -tavcn1hevcenc`; `-taoff` to disable).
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
  - `turboapu-vcn1-mode`: `disabled-vcn1-optin` / `vcn1-pending` / `vcn1-ready`; `turboapu-vcn-hevc-dec`, `turboapu-vcn-hevc10-dec`, `turboapu-vcn-encode`, `turboapu-vcn1-avc-enc`, `turboapu-vcn1-hevc-enc`: advertised VCN 1.0 capabilities
  - `turboapu-vcn1-enc-rules-applied` / `turboapu-vcn1-enc-rules-total`: encoder patch-hit gate; `turboapu-vcn1-enc-ctx-ok` / `turboapu-vcn1-enc-ctx-rejected`: encode-context gate counters; `turboapu-vcn1-avc-enc-ctx-ok` / `turboapu-vcn1-hevc-enc-ctx-ok`: per-codec admissions (see [VCN2_MEDIA_BRIDGE.md](VCN2_MEDIA_BRIDGE.md))
- **Functional Matrix**:
  - [ ] Boot & detection (`turboapu-family`, `turboapu-dcn`, `turboapu-vcn`)
  - [ ] Internal panel brightness slider (PWM / OLED AUX nits)
  - [ ] External HDMI / Type-C DP hotplug, sleep/wake, and Clamshell Mode
  - [ ] HDMI / DP audio output
  - [ ] VideoToolbox / browser hardware decode & encode, Metal / Chromium without `gpuRestart`

### Hardware Verification Matrix (Multi-Generation & Multi-Topology)
Track on-hardware regression coverage across APU generations and form factors. Record `ioreg -l -w0 | grep -E "turboapu-|IOGVACodec|TurboAPUUnifiedMemory"` and `sw_vers` when closing a cell:

| Configuration | Key Checks | Status |
| :--- | :--- | :--- |
| Raven / Picasso (`DCN 1.0` / `VCN 1.0`, e.g. `0x15DD` / `0x15D8`) | DCN 1.0 PWM backlight, deferred RLC golden-settings wake, VCN 1.0 | Pending full matrix |
| Raven2 (`0x15D8` / Athlon Silver 3050U) | Recomputed RLC v2.1 slices (`parseRlcV21Slices`), no PSP `0xffff300f` panic | Fix added in `0.7.6`; live retest pending |
| Renoir / Lucienne (`0x1636` / `0x164C`) | VCN2 decode/encode, decode ring reuse (`15.8.x` / `26.7.5`), `-tauma` | Partial (4750U verified on `26.7.5`) |
| Cezanne / Barcelo-R (`0x1638` / `0x15E7`) | Full macOS 13–26 bring-up, VCN2 encode (`13`/`14` open), `-tauma` | Partial (`15.x`/`26.x` primary dev unit) |
| Desktop / Mini-PC (no internal eDP, output on `FB0`/`FB1`/`FB2`) | Headless `FB0`, external DP/HDMI primary display, no eDP delay bleed | Pending live capture |
| Laptop Clamshell Mode | Lid-close external handoff, lid-open eDP backlight restore, no false `notify(7)` | Fix added in `0.7.4`–`0.7.6`; multi-model retest pending |
| Hybrid Dual-GPU (APU + AMD/NVIDIA dGPU) | Non-APU controller isolation, `notify(7)` scope, `vcnEngine` ownership guard | Pending live capture |

### BAR5 mapping at startup

Vega GFX9 uses BAR5 to read the framebuffer offset before enabling acceleration.
Check the APU's properties and confirm Metal support on the same boot.

```sh
ioreg -l -w0 | grep -E '"turboapu-(bar5-retry|bar5-offset|bar5-wait-ms|status|sub-accelx5000)"'
system_profiler SPDisplaysDataType
```

- An initial success normally leaves the `turboapu-bar5-*` properties absent.
- `turboapu-bar5-retry = "1"` means the first mapping request returned no object.
- `turboapu-bar5-offset` appears when the first register read returned `0xffffffff`.
  `recovered` means a later read succeeded. `unreadable` means the driver ran out
  of retries. A zero offset is valid and allows startup to continue.
- `turboapu-bar5-wait-ms` records cumulative requested sleep across both stages.
  Mapping and reading share up to eight retries (1, 3, 7, 15, 31, 63, 127 or
  255 ms cumulative). Actual elapsed time can differ. Check for `vega-gfx9-active`,
  an active X5000 route and Metal support to confirm recovery.
- `vega-gfx9-mmio-unavailable` means the driver skipped the backend. Check
  `turboapu-bar5-offset` for a read failure. Other causes include a missing
  mapping, a missing virtual address or a mapping too short for the full
  register. Collect the properties before rebooting.

Run [the offline regression test](../Tests/README.md#quick-commands) to exercise
resource timing and the failure paths without disrupting the running GPU.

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

### VCN2 decode ring regression

On an isolated macOS 26.7.5 (25G450) test boot, use a known bootable fallback.
The original workload can stall the GPU and cause a restart. Close other video
workloads and use a fresh output directory for each trial. The default command
only compiles the worker.

```sh
python3 Tools/vcn_repro/trial.py
kmutil showloaded -b io.github.weachy.TurboAPU
sysctl debug.turboapu_vcn
python3 Tools/vcn_repro/trial.py --isolated-test --expect-driver "$DRIVER_UUID" --output build/vcn-trial-01
sysctl debug.turboapu_vcn
```

Set `DRIVER_UUID` to the UUID of the intended build and confirm it matches
the loaded version. The untraced trial requires 45 rounds, 180 closed decode
sessions and all 260 hardware H.264 encode outputs. Both `ring_clears` and
`reset_ring_clears` should advance by 180 on an idle machine. The trial checks
for new GPU restart reports and checks the recovery counters when available.
Inspect the worker logs, `result.json` and the kernel log for VCN0Dec or MMHUB
errors. A session taking more than 0.3 seconds stops the trial even if it
closed normally. Record that attempt separately from any completed run.

A run with zero recovery counters exercises normal queue turnover only.
For reset coverage, `make test` runs the reset and commit wrappers with
mocked hardware callbacks and checks selected events from an earlier
25G450 fault in `Tests/vcn_repro/cause-01.txt`. A reset can write the
submitted stamp into the writeback field. To confirm real recovery, look
for subsequent frames completing and check for recurring faults. A matching
writeback or an increase in `fence_replays` alone cannot establish progress.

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
