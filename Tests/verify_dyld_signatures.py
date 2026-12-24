#!/usr/bin/env python3
"""
Verify real dyld_shared_cache_x86_64h and AMDRadeonX5000GLDriver machine-code
signatures driven directly by Specs/user_patches_<arch>.json across macOS 13-26.
"""

import json
import os
import pathlib
import re
import struct
import sys

DYLD_SAMPLES = {
    "macOS 13.6.2": ("13.6.2-dyld", 22),
    "macOS 14.6.0": ("14.6.0-dyld", 23),
    "macOS 15.8.3": ("15.8.3-dyld", 24),
    "macOS 26.7.1": ("26.7.1-dyld", 25),
}

GL_KC_SAMPLES = [
    ("macOS 13.6.7", "13.6.7-kc", 22),
    ("macOS 14.3", "14.3-kc", 23),
    ("macOS 14.8.9", "14.8.9-kc", 23),
    ("macOS 15.6", "15.6-kc", 24),
    ("macOS 15.8.1", "15.8.1-kc", 24),
    ("macOS 26.7.1", "26.7.1-kc", 25),
]

IMAGE_MAP = {
    "MTL": "AMDRadeonX5000MTLDriver.bundle/Contents/MacOS/AMDRadeonX5000MTLDriver",
    "METAL": "/System/Library/Frameworks/Metal.framework/Versions/A/Metal",
    "VA1": "AMDRadeonVADriver.bundle/Contents/MacOS/AMDRadeonVADriver",
    "VA2": "AMDRadeonVADriver2.bundle/Contents/MacOS/AMDRadeonVADriver2",
    "GVA": "AppleGVA.framework/Versions/A/AppleGVA",
    "VT": "VideoToolbox.framework/Versions/A/VideoToolbox",
}


def parse_cpp_array(path: pathlib.Path, name: str) -> list[int]:
    text = path.read_text(encoding="utf-8")
    m = re.search(rf"{re.escape(name)}\[\]\s*=\s*\{{(.*?)\}};", text, re.DOTALL)
    if not m:
        raise ValueError(f"Could not find C++ array {name} in {path}")
    body = re.sub(r"//.*", "", m.group(1))
    return [int(tok, 0) for tok in re.findall(r"0x[0-9A-Fa-f]+|\d+", body)]


def load_uma_signatures(repo_root: pathlib.Path):
    x5_mem = repo_root / "TurboAPU" / "Subsystems" / "Memory" / "X5000Memory.cpp"
    gl_hdr = repo_root / "TurboAPU" / "Subsystems" / "Memory" / "GLResourceBudgetPatch.hpp"

    def spec_to_pat_mask(vals: list[int]) -> tuple[bytes, bytes]:
        return bytes(v & 0xFF for v in vals), bytes(0x00 if v > 0xFF else 0xFF for v in vals)

    ws_pat, ws_mask = spec_to_pat_mask(parse_cpp_array(x5_mem, "metalWorkingSetSpec"))
    seg_pat, seg_mask = spec_to_pat_mask(parse_cpp_array(x5_mem, "metalSegmentSpec"))
    seg13_pat, seg13_mask = spec_to_pat_mask(parse_cpp_array(x5_mem, "metalSegmentSpec13"))
    sg_vals = parse_cpp_array(x5_mem, "ShareGroupFind")
    gl_vals = parse_cpp_array(gl_hdr, "Find")
    return {
        "uma-metal-working-set": ("METAL", ws_pat, ws_mask),
        "uma-metal-segment": ("MTL", seg_pat, seg_mask),
        "uma-metal-segment-13": ("MTL", seg13_pat, seg13_mask),
        "uma-gl-share-group": ("GL", bytes(sg_vals), b"\xff" * len(sg_vals)),
        "uma-gl-resource-list": ("GL", bytes(gl_vals), b"\xff" * len(gl_vals)),
    }


def find_masked(buf: bytes, pat: bytes, mask: bytes):
    hits = []
    n = len(pat)
    anchor = next((i for i in range(n) if mask[i] == 0xFF and pat[i] not in (0x00, 0x48, 0x49)), 0)
    anchor_b = pat[anchor]
    pos = anchor
    end = len(buf) - n + anchor + 1
    while pos < end:
        idx = buf.find(bytes([anchor_b]), pos, end)
        if idx == -1:
            break
        start = idx - anchor
        if all((buf[start + i] & mask[i]) == (pat[i] & mask[i]) for i in range(n)):
            hits.append(start)
        pos = idx + 1
    return hits


def load_slice_meta(dyld_dir: pathlib.Path):
    meta_path = dyld_dir / "meta.json"
    if not meta_path.exists():
        return None
    meta = json.loads(meta_path.read_text(encoding="utf-8"))
    if meta.get("format") != "turboapu-dyld-slice":
        return None
    return meta


def slice_entry(dyld_dir: pathlib.Path, image_substr: str):
    meta = load_slice_meta(dyld_dir)
    if meta is None:
        return None
    for entry in meta.get("images", {}).values():
        if image_substr in entry.get("image", ""):
            return entry
    return None


def image_text_span(dyld_dir: pathlib.Path, image_substr: str):
    entry = slice_entry(dyld_dir, image_substr)
    if entry is not None:
        return int(entry["text_va"]), int(entry["text_end"])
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


def cache_file_holding(dyld_dir: pathlib.Path, va: int):
    meta = load_slice_meta(dyld_dir)
    if meta is not None:
        for entry in meta.get("images", {}).values():
            if int(entry["text_va"]) <= va < int(entry["text_end"]):
                return (
                    pathlib.Path(entry["cache_file"]),
                    int(entry["seg_addr"]),
                    int(entry["seg_file_off"]),
                    int(entry["size"]),
                )
        return None
    for cf in [dyld_dir / "dyld_shared_cache_x86_64h"] + sorted(dyld_dir.glob("dyld_shared_cache_x86_64h.[0-9][0-9]")):
        with cf.open("rb") as f:
            hdr = f.read(64)
            mo, mc = struct.unpack_from("<II", hdr, 16)
            f.seek(mo)
            for _ in range(mc):
                addr, size, file_off, _, _ = struct.unpack("<QQQII", f.read(32))
                if addr <= va < addr + size:
                    return cf, addr, file_off, size
    return None


def read_image_text(dyld_dir: pathlib.Path, image_substr: str):
    entry = slice_entry(dyld_dir, image_substr)
    if entry is not None:
        slice_path = dyld_dir / entry["slice_file"]
        return slice_path.read_bytes() if slice_path.exists() else None
    span = image_text_span(dyld_dir, image_substr)
    if span is None:
        return None
    start_va, end_va = span
    for cf in [dyld_dir / "dyld_shared_cache_x86_64h"] + sorted(dyld_dir.glob("dyld_shared_cache_x86_64h.[0-9][0-9]")):
        with cf.open("rb") as f:
            hdr = f.read(64)
            mo, mc = struct.unpack_from("<II", hdr, 16)
            f.seek(mo)
            for _ in range(mc):
                addr, size, file_off, _, _ = struct.unpack("<QQQII", f.read(32))
                if addr <= start_va < addr + size:
                    f.seek(file_off + (start_va - addr))
                    return f.read(end_va - start_va)
    return None


def select_variant(rule: dict, darwin_major: int):
    for var in rule["variants"]:
        if var["darwin_min"] <= darwin_major <= var["darwin_max"]:
            return var
    return None


def check_page_coverage(dyld_dir: pathlib.Path, image_substr: str, hits: list[int], var: dict, os_name: str, rule_id: str) -> bool:
    span = image_text_span(dyld_dir, image_substr)
    pat_len = len(bytes.fromhex(var["pattern"]))
    patch_off = int(var["patch_offset"])
    if span is None or not hits:
        print(f"[FAIL] {os_name} {rule_id}_coverage: image __TEXT not found in map")
        return False
    text_va, text_end = span
    covered = []
    for off in hits:
        loc = cache_file_holding(dyld_dir, text_va + off)
        if loc is None:
            print(f"[FAIL] {os_name} {rule_id}_coverage: hit @0x{off:x} does not map into any cache file")
            return False
        covered.append((loc[0].name, text_va + off, (text_va + off - loc[1] + loc[2]) & ~4095))
    if text_va + hits[-1] + pat_len > text_end:
        print(f"[FAIL] {os_name} {rule_id}_coverage: hit outside __TEXT span")
        return False
    straddle = [va for _, va, _ in covered if ((va - text_va + patch_off) % 4096) == 4095]
    if straddle:
        print(f"[FAIL] {os_name} {rule_id}_coverage: patch byte straddles page at {', '.join(hex(v) for v in straddle)}")
        return False
    pages = sorted({page for _, _, page in covered})
    print(
        f"[PASS] {os_name} {rule_id}_coverage: {len(covered)} site(s) in "
        f"{', '.join(sorted({c[0] for c in covered}))}, page(s) {', '.join(hex(p) for p in pages)}"
    )
    return True


def main() -> int:
    require_all = "--require-all" in sys.argv
    repo_root = pathlib.Path(__file__).resolve().parents[1]
    spec_path = repo_root / "Specs" / "user_patches_gfx9.json"
    rules = json.loads(spec_path.read_text(encoding="utf-8"))["rules"]

    env_root = os.environ.get("TURBOAPU_SAMPLES_DIR")
    data_root = pathlib.Path(env_root) if env_root else (repo_root / "macos-samples")
    if not data_root.exists():
        msg = f"[SKIP] macOS dyld/KC samples directory not found: {data_root} (run Tests/collect_macos_samples.py to populate)"
        print(msg, file=sys.stderr if require_all else sys.stdout)
        return 1 if require_all else 0

    all_ok = True
    uma_sigs = load_uma_signatures(repo_root)
    for os_name, (rel_dir, darwin_major) in DYLD_SAMPLES.items():
        dyld_dir = data_root / rel_dir
        if not dyld_dir.exists():
            if require_all:
                print(f"[MISS] {os_name}: {dyld_dir} not found")
                all_ok = False
            else:
                print(f"[SKIP] {os_name}: {dyld_dir} not present")
            continue

        image_cache = {tag: read_image_text(dyld_dir, img) for tag, img in IMAGE_MAP.items()}
        for rule in rules:
            if rule["target"] != "shared_cache":
                continue
            verify = rule.get("verify", {})
            if verify.get("skip_static"):
                continue
            var = select_variant(rule, darwin_major)
            if var is None:
                continue
            pat = bytes.fromhex(var["pattern"])
            mask = bytes.fromhex(var["mask"]) if "mask" in var else (b"\xff" * len(pat))
            for img_tag in verify.get("images", []):
                buf = image_cache.get(img_tag)
                hits = find_masked(buf, pat, mask) if buf is not None else []
                expected = verify.get("hits_per_image")
                min_hits = verify.get("min_hits_per_image")
                if expected is not None and len(hits) != expected:
                    print(f"[FAIL] {os_name} {img_tag} {rule['id']}: expected {expected} hit(s), got {len(hits)}")
                    all_ok = False
                elif min_hits is not None and len(hits) < min_hits:
                    print(f"[FAIL] {os_name} {img_tag} {rule['id']}: expected >={min_hits} hit(s), got {len(hits)}")
                    all_ok = False
                else:
                    print(f"[PASS] {os_name} {img_tag} {rule['id']}: {len(hits)} hit(s) ({', '.join(hex(x) for x in hits[:4])})")
                if verify.get("check_page_coverage") and not check_page_coverage(dyld_dir, IMAGE_MAP[img_tag], hits, var, os_name, rule["id"]):
                    all_ok = False

        seg_key = "uma-metal-segment-13" if darwin_major == 22 else "uma-metal-segment"
        for uma_id in ("uma-metal-working-set", seg_key):
            img_tag, pat, mask = uma_sigs[uma_id]
            buf = image_cache.get(img_tag)
            hits = find_masked(buf, pat, mask) if buf is not None else []
            if len(hits) != 1:
                print(f"[FAIL] {os_name} {img_tag} {uma_id}: expected 1 hit(s), got {len(hits)}")
                all_ok = False
            else:
                print(f"[PASS] {os_name} {img_tag} {uma_id}: 1 hit(s) ({hex(hits[0])})")

    for os_name, kc_dir, darwin_major in GL_KC_SAMPLES:
        gl_path = data_root / kc_dir / "GLDriver.bin"
        if not gl_path.exists():
            if require_all:
                print(f"[MISS] {os_name} GLDriver.bin not found: {gl_path}")
                all_ok = False
            else:
                print(f"[SKIP] {os_name} GLDriver.bin not present")
            continue
        gl_buf = gl_path.read_bytes()
        for rule in rules:
            if rule["target"] != "gl_driver":
                continue
            verify = rule.get("verify", {})
            if verify.get("skip_static"):
                continue
            var = select_variant(rule, darwin_major)
            if var is None:
                continue
            pat = bytes.fromhex(var["pattern"])
            mask = bytes.fromhex(var["mask"]) if "mask" in var else (b"\xff" * len(pat))
            hits = find_masked(gl_buf, pat, mask)
            expected = verify.get("hits_per_image", 1)
            if len(hits) != expected:
                print(f"[FAIL] {os_name} GL {rule['id']}: expected {expected} hit(s), got {len(hits)}")
                all_ok = False
            else:
                print(f"[PASS] {os_name} GL {rule['id']}: {len(hits)} hit(s) ({', '.join(hex(x) for x in hits)})")

        for uma_id in ("uma-gl-share-group", "uma-gl-resource-list"):
            _, pat, mask = uma_sigs[uma_id]
            hits = find_masked(gl_buf, pat, mask)
            if len(hits) != 1:
                print(f"[FAIL] {os_name} GL {uma_id}: expected 1 hit(s), got {len(hits)}")
                all_ok = False
            else:
                print(f"[PASS] {os_name} GL {uma_id}: 1 hit(s) ({hex(hits[0])})")

    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
