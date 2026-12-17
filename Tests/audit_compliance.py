#!/usr/bin/env python3
"""
Repository hygiene & provenance audit for TurboAPU.
Verifies:
  1. Every .hpp/.cpp file carries SPDX-License-Identifier: BSD-3-Clause.
  2. Zero binary firmware or Apple system binary artifacts in the tracked tree.
  3. Zero local machine paths (/Users/) in tracked files.
  4. Root LICENSE is BSD-3-Clause, Firmware/manifest.json points to linux-firmware,
     and docs/PROVENANCE.md is present.
"""

import json
import pathlib
import re
import sys

EXCLUDED_DIRS = {
    ".git",
    "build",
    "Lilu",
    "MacKernelSDK",
    "cache",
    "generated",
    "macos-samples",
}

FORBIDDEN_EXTS = {".bin", ".dat", ".inc", ".kc", ".logarchive"}
LOCAL_PATH_RE = re.compile(r"/Users/[A-Za-z0-9._-]+")


def is_excluded(path: pathlib.Path, root: pathlib.Path) -> bool:
    rel_parts = path.relative_to(root).parts
    return any(part in EXCLUDED_DIRS for part in rel_parts)


def main() -> int:
    root = pathlib.Path(__file__).resolve().parent.parent
    errors: list[str] = []

    license_path = root / "LICENSE"
    if not license_path.exists():
        errors.append("Missing root LICENSE file")
    else:
        lic_text = license_path.read_text(encoding="utf-8", errors="ignore")
        if "Redistribution and use in source and binary forms" not in lic_text:
            errors.append("Root LICENSE does not appear to be BSD-3-Clause")

    provenance_path = root / "docs" / "PROVENANCE.md"
    if not provenance_path.exists():
        errors.append("Missing docs/PROVENANCE.md")

    manifest_path = root / "TurboAPU" / "Firmware" / "manifest.json"
    if not manifest_path.exists():
        errors.append("Missing TurboAPU/Firmware/manifest.json")
    else:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        base_url = manifest.get("base_url", "")
        if "git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git" not in base_url:
            errors.append(f"Unexpected firmware base_url: {base_url}")

    self_path = pathlib.Path(__file__).resolve()
    cpp_count = 0
    for path in root.rglob("*"):
        if not path.is_file() or is_excluded(path, root):
            continue

        if path.suffix.lower() in FORBIDDEN_EXTS:
            errors.append(f"Forbidden binary/include file in tree: {path.relative_to(root)}")
            continue

        if path.resolve() == self_path:
            continue

        if path.suffix in {".hpp", ".cpp"}:
            cpp_count += 1
            text = path.read_text(encoding="utf-8", errors="ignore")
            if "SPDX-License-Identifier: BSD-3-Clause" not in text:
                errors.append(f"Missing BSD-3-Clause SPDX header: {path.relative_to(root)}")

        if path.suffix in {".hpp", ".cpp", ".plist", ".pbxproj", ".md", ".py", ".json", ".yml", ".yaml"}:
            text = path.read_text(encoding="utf-8", errors="ignore")
            if LOCAL_PATH_RE.search(text):
                errors.append(f"Local user path found in {path.relative_to(root)}")

    if errors:
        for err in errors:
            print(f"[FAIL] {err}", file=sys.stderr)
        return 1

    print(f"[PASS] Repository hygiene & provenance audit passed ({cpp_count} C++ files verified).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
