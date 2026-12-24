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
- **IORegistry & Kernel Log Checks**:
  ```bash
  ioreg -l -w0 | grep -E "turboapu-|IOGVACodec|model"
  log show --predicate 'process == "kernel" AND eventMessage CONTAINS "TurboAPU"' --last 15m
  ```
  Key diagnostics:
  - `turboapu-vram-fallback`: `routed`, `contig`, `nonContig`, `fullUma`, `fine`, `fail`
  - `turboapu-disp-timing` (with `-tadbg`): bounded display bring-up waterfall (`t=` / `dur=` in ms) for `powerUp`, `detectAll`, `detectLink`, `dpPwrCtrl`, `trainAttempt`, and `connEn`
- **Functional Matrix**:
  - [ ] Boot & detection (`turboapu-family`, `turboapu-dcn`, `turboapu-vcn`)
  - [ ] Internal panel brightness slider (PWM / OLED AUX nits)
  - [ ] External HDMI / Type-C DP hotplug, sleep/wake, and Clamshell Mode
  - [ ] HDMI / DP audio output
  - [ ] VideoToolbox / browser hardware decode & encode, Metal / Chromium without `gpuRestart`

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
