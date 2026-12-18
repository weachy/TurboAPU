# User-Space Patch Specifications (`Specs/`)

This directory contains the single source of truth for TurboAPU's data-driven user-space binary patch rules.

## Files

- `user_patches_gfx9.json`: Vega / GFX9 user-space patch rules targeting `dyld_shared_cache` (`AMDRadeonX5000MTLDriver`, `AMDRadeonVADriver`, `AMDRadeonVADriver2`, `AppleGVA`, `VideoToolbox`) and `AMDRadeonX5000GLDriver` across macOS 13–26 (`Darwin 22–25+`).

## Reproducible Extraction, Verification, and Code Generation

1. **Collect local read-only Apple system binaries** (not committed to Git):
   ```bash
   python3 Tests/collect_macos_samples.py --root /
   ```
2. **Verify every rule in `Specs/user_patches_*.json` against real `dyld_shared_cache` & `GLDriver.bin` samples**:
   ```bash
   python3 Tests/verify_dyld_signatures.py
   ```
   Each rule in `user_patches_gfx9.json` includes a `"source"` block documenting the target Apple binary, symbol/function, and exact `__TEXT` offsets verified across macOS `13.6.2`, `14.6.0`, `15.8.3`, and `26.7.1` (`dyld_shared_cache`) as well as `13.6.7`, `14.3`, `14.8.9`, `15.6`, `15.8.1`, and `26.7.1` (`GLDriver.bin`).
3. **Verify kernel-space symbols & route safety across `SystemKernelExtensions.kc` (`13.6.7`–`26.7.1`)**:
   ```bash
   python3 Tests/verify_kc_symbols.py
   ```
4. **Regenerate C++ `constexpr` tables & verify SHA-256 synchronization**:
   ```bash
   make gen-patches
   make audit
   ```
   `Tests/gen_patches.py --check` (run by `make audit`) fails the build if any generated `.generated.hpp` header drifts from its `Specs/*.json` source.
