# Contributing to TurboAPU

Thank you for your interest in contributing to `TurboAPU`. To keep the project legally clean, reproducible, and compatible across macOS 13–26 (`Darwin 22–25+`), all contributions must follow the rules below. Looking for a place to start? Check the community-friendly items in [ROADMAP.md](ROADMAP.md).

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

## 2. Design & Compatibility Rules

- **Cross-Version (macOS 13–26)**: Avoid hardcoding single-version internal offsets or stack displacements. Prefer symbol resolution with stable instruction signatures or explicit version tables, and always fail gracefully (`patcher.clearError()`) on unmatched builds instead of panicking.
- **Process- & Timing-Independent UBC Patches**: Patches targeting `dyld_shared_cache` must behave identically regardless of which process or read order faults the page in. Use non-destructive wildcard comparisons when multiple drivers (e.g., Metal and VA) share a common library.
- **Multi-Topology Hardware**: Do not assume an internal eDP panel exists, that the primary display is `FB0`, or that the APU is the only GPU (must handle desktop/mini-PC, laptop clamshell mode, and iGPU + dGPU systems). Keep polling/sleeps scoped to the target connector.
- **Code Style**: Follow [.clang-format](.clang-format) and [.editorconfig](.editorconfig). Keep changes minimal and scoped to a single logical purpose.

## 3. Data-Driven User-Space Patches

- User-space binary patches live in `Specs/user_patches_<arch>.json` (for example `Specs/user_patches_gfx9.json`).
- After editing any `Specs/*.json` file, regenerate the C++ `constexpr` header and verify synchronization:
  ```bash
  make gen-patches
  make audit
  ```

## 4. Commit & Documentation Sync

- Use concise **Conventional Commits** describing what the change actually does (e.g., `fix(backlight): ...`, `feat(vega): ...`, `test: ...`, `docs: ...`). Avoid vague messages like `update AccelX5000`.
- Keep documentation in sync within the same PR:
  - New/modified kernel or user-space patch symbols → [docs/PROVENANCE.md](docs/PROVENANCE.md)
  - New boot-args or IORegistry diagnostics → [docs/TESTING_AND_DEBUGGING.md](docs/TESTING_AND_DEBUGGING.md)
  - Added/removed/renamed tests or `Makefile` test targets → [Tests/README.md](Tests/README.md)
  - User-visible behavior changes → `[Unreleased]` in [CHANGELOG.md](CHANGELOG.md)

## 5. Verification Checklist Before Opening a PR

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
When reporting bugs or submitting PRs, please follow the repository templates in `.github/ISSUE_TEMPLATE/bug_report.md` and `.github/PULL_REQUEST_TEMPLATE.md`.
