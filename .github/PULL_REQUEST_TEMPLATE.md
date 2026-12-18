## Summary
<!-- Describe what this PR changes and why. -->

## Hardware & OS Verification
- APU / GPU Model:
- macOS Version(s) Tested:
- Form Factor (Laptop / Mini PC / Desktop / Dual-GPU):

## Provenance & Sources
<!-- List Apple KC/dyld symbols/offsets, AMD public specs, or Specs/*.json updates. -->
- [ ] Updated `docs/PROVENANCE.md` / `docs/INTEROP_NOTES.md` (if applicable)
- [ ] Updated `Specs/user_patches_*.json` `"source"` metadata and ran `make gen-patches`

## Checklist
- [ ] `make firmware-verify` passes
- [ ] `make audit` passes (`gen_patches.py --check` & `audit_compliance.py`)
- [ ] `make test` passes
- [ ] `make debug release` succeeds
- [ ] `make verify-kc verify-dyld` passes (if local samples are available)
