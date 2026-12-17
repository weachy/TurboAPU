#!/usr/bin/env python3
"""
Collect read-only macOS SystemKernelExtensions.kc and dyld_shared_cache references
from the running macOS host or a mounted macOS volume into ./macos-samples/
so developers can run `make verify-kc` and `make verify-dyld` locally.

Apple system binaries are NEVER committed to the TurboAPU repository.
"""

import argparse
import os
import pathlib
import plistlib
import shutil
import sys


def detect_os_version(root: pathlib.Path) -> str:
    plist_path = root / "System/Library/CoreServices/SystemVersion.plist"
    if not plist_path.exists():
        raise FileNotFoundError(f"SystemVersion.plist not found under {root}")
    with plist_path.open("rb") as f:
        info = plistlib.load(f)
    return str(info.get("ProductVersion", "unknown"))


def find_dyld_dir(root: pathlib.Path) -> pathlib.Path | None:
    candidates = [
        root / "System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld",
        root / "System/Cryptexes/OS/System/Library/dyld",
        root / "System/Library/dyld",
    ]
    for cand in candidates:
        if (cand / "dyld_shared_cache_x86_64h").exists():
            return cand
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="Collect local macOS KC & dyld references for TurboAPU tests")
    parser.add_argument("--root", default="/", help="macOS root path (e.g. / or /Volumes/Sonoma)")
    parser.add_argument("--out", default=None, help="Output directory (default: ./macos-samples)")
    parser.add_argument("--copy-kc", action="store_true", help="Copy SystemKernelExtensions.kc instead of symlinking")
    args = parser.parse_args()

    sys_root = pathlib.Path(args.root).resolve()
    version = detect_os_version(sys_root)
    out_root = pathlib.Path(args.out).resolve() if args.out else pathlib.Path(__file__).resolve().parents[1] / "macos-samples"
    out_root.mkdir(parents=True, exist_ok=True)

    kc_src = sys_root / "System/Library/KernelCollections/SystemKernelExtensions.kc"
    if kc_src.exists():
        kc_dir = out_root / f"{version}-kc"
        kc_dir.mkdir(parents=True, exist_ok=True)
        kc_dst = kc_dir / "SystemKernelExtensions.kc"
        if kc_dst.exists() or kc_dst.is_symlink():
            kc_dst.unlink()
        if args.copy_kc:
            shutil.copy2(kc_src, kc_dst)
            print(f"[OK] Copied KC -> {kc_dst}")
        else:
            os.symlink(kc_src, kc_dst)
            print(f"[OK] Linked KC -> {kc_dst}")
    else:
        print(f"[WARN] KC not found at {kc_src}", file=sys.stderr)

    dyld_src = find_dyld_dir(sys_root)
    if dyld_src is not None:
        dyld_dst = out_root / f"{version}-dyld"
        if dyld_dst.exists() or dyld_dst.is_symlink():
            if dyld_dst.is_symlink():
                dyld_dst.unlink()
            else:
                print(f"[SKIP] {dyld_dst} already exists as a directory")
                return 0
        os.symlink(dyld_src, dyld_dst)
        print(f"[OK] Linked dyld dir -> {dyld_dst}")
    else:
        print(f"[WARN] dyld_shared_cache_x86_64h not found under {sys_root}", file=sys.stderr)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
