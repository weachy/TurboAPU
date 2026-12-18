# Contributing to TurboAPU

Thank you for your interest in contributing to `TurboAPU`. To keep the project legally clean, reproducible, and compatible across macOS 13–26 (`Darwin 22–25+`), all contributions must follow the rules below.

## 1. License & Provenance Requirements

- All source files are licensed under **BSD-3-Clause** and must include the standard header:
  ```cpp
  //  Copyright (c) 2026 <author>.
  //  SPDX-License-Identifier: BSD-3-Clause
  ```
- **Independent Implementation Only**: Every kernel hook, user-space patch, or register sequence must be derived from:
  1. Disassembly/inspection of Apple macOS binaries (`SystemKernelExtensions.kc`, `dyld_shared_cache`, `AMDRadeonX5000GLDriver`, etc.),
  2. Public AMD hardware documentation or official `linux-firmware` specifications, or
  3. Reproducible live-machine diagnostics.
- Do **not** submit code copied from third-party repositories with incompatible licenses, Apple binary blobs, firmware binaries, or local machine paths (`<home>/...`).
- Every new patch rule or module must update [docs/PROVENANCE.md](docs/PROVENANCE.md) (and `Specs/user_patches_*.json` `"source"` metadata where applicable).

## 2. Data-Driven User-Space Patches

- User-space binary patches live in `Specs/user_patches_<arch>.json` (for example `Specs/user_patches_gfx9.json`).
- After editing any `Specs/*.json` file, regenerate the C++ `constexpr` header and verify synchronization:
  ```bash
  make gen-patches
  make audit
  ```

## 3. Verification Checklist Before Opening a PR

Run the host checks locally:
```bash
make firmware-verify
make audit
make test
make debug release
```
If you have local macOS samples extracted via `Tests/collect_macos_samples.py`, also run:
```bash
make verify-kc verify-dyld
```
