#!/usr/bin/env python3
"""
Collect read-only macOS SystemKernelExtensions.kc and dyld_shared_cache slices
(or optional symlinks) from the running macOS host, a mounted macOS volume, or
an existing dyld_shared_cache directory into ./macos-samples/ so developers can
run `make verify-kc` and `make verify-dyld` locally without storing multi-GB caches.

Apple system binaries are NEVER committed to the TurboAPU repository.
"""

from __future__ import annotations

import argparse
import json
import os
import pathlib
import plistlib
import shutil
import struct
import sys

# Default image whitelist: active Vega/GFX9 targets + future RDNA 2 / Bronze targets.
DEFAULT_SLICE_IMAGES = {
    "MTL": "AMDRadeonX5000MTLDriver.bundle/Contents/MacOS/AMDRadeonX5000MTLDriver",
    "VA1": "AMDRadeonVADriver.bundle/Contents/MacOS/AMDRadeonVADriver",
    "VA2": "AMDRadeonVADriver2.bundle/Contents/MacOS/AMDRadeonVADriver2",
    "GVA": "AppleGVA.framework/Versions/A/AppleGVA",
    "VT": "VideoToolbox.framework/Versions/A/VideoToolbox",
    "X6000MTL": "AMDRadeonX6000MTLDriver.bundle/Contents/MacOS/AMDRadeonX6000MTLDriver",
    "BRONZEMTL": "AMDMTLBronzeDriver.bundle/Contents/MacOS/AMDMTLBronzeDriver",
    "X6000SHARED": "AMDRadeonX6000Shared.bundle/Contents/MacOS/AMDRadeonX6000Shared",
    "X5000SHARED": "AMDRadeonX5000Shared.bundle/Contents/MacOS/AMDRadeonX5000Shared",
    "METAL": "/System/Library/Frameworks/Metal.framework/Versions/A/Metal",
}

DEFAULT_GL_DRIVERS = [
    ("GLDriver.bin", "System/Library/Extensions/AMDRadeonX5000GLDriver.bundle/Contents/MacOS/AMDRadeonX5000GLDriver"),
    ("X6000GLDriver.bin", "System/Library/Extensions/AMDRadeonX6000GLDriver.bundle/Contents/MacOS/AMDRadeonX6000GLDriver"),
]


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


def image_text_span(dyld_dir: pathlib.Path, image_substr: str) -> tuple[int, int] | None:
    map_path = dyld_dir / "dyld_shared_cache_x86_64h.map"
    if not map_path.exists():
        return None
    lines = map_path.read_text(errors="ignore").splitlines()
    for i, line in enumerate(lines):
        if image_substr in line and not line.startswith("\t"):
            for j in range(i + 1, min(i + 6, len(lines))):
                if "__TEXT" in lines[j]:
                    parts = lines[j].split()
                    return int(parts[1], 16), int(parts[3], 16)
            return None
    return None


def read_subcache_mappings(dyld_dir: pathlib.Path):
    mappings = []
    files = [dyld_dir / "dyld_shared_cache_x86_64h"] + sorted(
        dyld_dir.glob("dyld_shared_cache_x86_64h.[0-9][0-9]")
    )
    for cf in files:
        if not cf.exists():
            continue
        with cf.open("rb") as f:
            hdr = f.read(64)
            if len(hdr) < 24:
                continue
            mo, mc = struct.unpack_from("<II", hdr, 16)
            f.seek(mo)
            for _ in range(mc):
                addr, size, file_off, _, _ = struct.unpack("<QQQII", f.read(32))
                mappings.append((cf, addr, size, file_off))
    return mappings


def slice_dyld_dir(dyld_src: pathlib.Path, dyld_dst: pathlib.Path, version: str | None = None) -> tuple[int, int]:
    """Extract target __TEXT segments and mapping metadata into dyld_dst."""
    slices_dir = dyld_dst / "slices"
    slices_dir.mkdir(parents=True, exist_ok=True)
    mappings = read_subcache_mappings(dyld_src)
    meta = {
        "schema": 1,
        "format": "turboapu-dyld-slice",
        "version": version or dyld_dst.name.removesuffix("-dyld"),
        "images": {},
    }

    total_bytes = 0
    extracted = 0
    for tag, image_substr in DEFAULT_SLICE_IMAGES.items():
        span = image_text_span(dyld_src, image_substr)
        if span is None:
            continue
        start_va, end_va = span
        size = end_va - start_va
        hit = next(((cf, addr, msz, foff) for cf, addr, msz, foff in mappings if addr <= start_va < addr + msz), None)
        if hit is None:
            print(f"[WARN] {tag}: VA 0x{start_va:x} not found in any subcache under {dyld_src}", file=sys.stderr)
            continue
        cf, seg_addr, _, seg_file_off = hit
        rel_slice = f"slices/{tag}.text.bin"
        slice_path = dyld_dst / rel_slice
        with cf.open("rb") as f:
            f.seek(seg_file_off + (start_va - seg_addr))
            data = f.read(size)
        if len(data) != size:
            print(f"[WARN] {tag}: short read ({len(data)}/{size} bytes) from {cf.name}", file=sys.stderr)
            continue
        slice_path.write_bytes(data)
        meta["images"][tag] = {
            "image": image_substr,
            "slice_file": rel_slice,
            "text_va": start_va,
            "text_end": end_va,
            "size": size,
            "cache_file": cf.name,
            "seg_addr": seg_addr,
            "seg_file_off": seg_file_off,
        }
        total_bytes += size
        extracted += 1

    (dyld_dst / "meta.json").write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    return extracted, total_bytes


def main() -> int:
    parser = argparse.ArgumentParser(description="Collect local macOS KC & dyld slices for TurboAPU tests")
    parser.add_argument("--root", default="/", help="macOS root path (e.g. / or /Volumes/Sonoma)")
    parser.add_argument("--out", default=None, help="Output directory (default: ./macos-samples)")
    parser.add_argument("--copy-kc", action="store_true", help="Copy SystemKernelExtensions.kc instead of symlinking")
    parser.add_argument(
        "--copy-gl",
        action="store_true",
        help="Copy AMDRadeonX5000GLDriver / AMDRadeonX6000GLDriver instead of symlinking (also implied by --copy-kc)",
    )
    parser.add_argument(
        "--skip-gl",
        action="store_true",
        help="Skip collecting AMDRadeonX5000GLDriver / AMDRadeonX6000GLDriver binaries",
    )
    parser.add_argument(
        "--link-dyld",
        action="store_true",
        help="Symlink the full dyld_shared_cache directory instead of slicing target __TEXT segments",
    )
    parser.add_argument(
        "--slice-from-dir",
        default=None,
        help="Slice an existing full dyld_shared_cache directory directly (skip KC detection)",
    )
    parser.add_argument(
        "--slice-out",
        default=None,
        help="Destination directory for --slice-from-dir (required with --slice-from-dir)",
    )
    args = parser.parse_args()

    if args.slice_from_dir:
        src = pathlib.Path(args.slice_from_dir).resolve()
        if not args.slice_out:
            print("[ERR] --slice-out is required with --slice-from-dir", file=sys.stderr)
            return 1
        dst = pathlib.Path(args.slice_out).resolve()
        count, nbytes = slice_dyld_dir(src, dst)
        print(f"[OK] Sliced {count} image(s) ({nbytes / 1024 / 1024:.2f} MB) -> {dst}")
        return 0 if count > 0 else 1

    sys_root = pathlib.Path(args.root).resolve()
    version = detect_os_version(sys_root)
    out_root = pathlib.Path(args.out).resolve() if args.out else pathlib.Path(__file__).resolve().parents[1] / "macos-samples"
    out_root.mkdir(parents=True, exist_ok=True)

    kc_src = sys_root / "System/Library/KernelCollections/SystemKernelExtensions.kc"
    kc_dir = out_root / f"{version}-kc"
    if kc_src.exists():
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

    if not args.skip_gl:
        copy_gl = args.copy_gl or args.copy_kc
        for dst_name, rel_src in DEFAULT_GL_DRIVERS:
            gl_src = sys_root / rel_src
            if not gl_src.exists():
                print(f"[WARN] GLDriver not found at {gl_src}", file=sys.stderr)
                continue
            kc_dir.mkdir(parents=True, exist_ok=True)
            gl_dst = kc_dir / dst_name
            if gl_dst.exists() or gl_dst.is_symlink():
                gl_dst.unlink()
            if copy_gl:
                shutil.copy2(gl_src, gl_dst)
                print(f"[OK] Copied GLDriver -> {gl_dst}")
            else:
                os.symlink(gl_src, gl_dst)
                print(f"[OK] Linked GLDriver -> {gl_dst}")

    dyld_src = find_dyld_dir(sys_root)
    if dyld_src is not None:
        dyld_dst = out_root / f"{version}-dyld"
        if args.link_dyld:
            if dyld_dst.exists() or dyld_dst.is_symlink():
                if dyld_dst.is_symlink():
                    dyld_dst.unlink()
                else:
                    print(f"[SKIP] {dyld_dst} already exists as a directory")
                    return 0
            os.symlink(dyld_src, dyld_dst)
            print(f"[OK] Linked dyld dir -> {dyld_dst}")
        else:
            count, nbytes = slice_dyld_dir(dyld_src, dyld_dst, version=version)
            print(f"[OK] Sliced {count} image(s) ({nbytes / 1024 / 1024:.2f} MB) -> {dyld_dst}")
    else:
        print(f"[WARN] dyld_shared_cache_x86_64h not found under {sys_root}", file=sys.stderr)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
