---
name: Bug Report
about: Report a boot panic, display issue, or media regression on TurboAPU
title: "[Bug] "
labels: bug
---

## Environment
- **TurboAPU Version / Commit**:
- **macOS Version & Build**:
- **CPU / APU Model**:
- **Boot-Args**:

## Observed Behavior
<!-- Describe the issue concisely. Attach sanitized panic/IOReg excerpts (strip serials/UUIDs/local paths). -->

## Diagnostic Output
```text
# ioreg -l -w0 | grep -E "turboapu-|IOGVA"
```
