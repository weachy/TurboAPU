#!/usr/bin/env python3
"""
tv3.py - tracev3 (bv41 / LZ4-block) extractor for /Volumes/<testdisk> logs.

Original script by the project owner (kept as-is in behaviour). Vendored into
TurboAPU/Tools because it is the only reliable way to read kernel text out of a
*mounted* test disk: `log show --archive` refuses to run under the sandbox
("log: Cannot run while sandboxed"), and `strings` on a .tracev3 only returns
the fragments that happen to be stored uncompressed.

Usage
-----
    python3 Tools/tv3.py <path-to-*.tracev3> [key1,key2,...]

Typical investigation sets:

    # GFXOFF suppression actually ran (void-ABI wrappers, see Development_Plan 7.20-7.23)
    python3 Tools/tv3.py P/0000000000000109.tracev3 'hardwareDidStart,gfx9DidStart,GFXOFF'

    # compute user queue: setup snapshot + long-run ring progress
    python3 Tools/tv3.py P/0000000000000109.tracev3 'computeSubmit,computeUQ#,ringProg#'

    # user-space shared-cache patching (Metal 1-SE topology, GLFix)
    python3 Tools/tv3.py P/0000000000000109.tracev3 'UserPatchEngine,DisplayPatches,patched target'

Notes
-----
* Lines come out with binary framing glued to the front; pipe through
  `sed 's/^.*TurboAPU  TurboAPU: @ //'` to keep only the message.
* A missing key does not mean "the code did not run": os_log can coalesce
  repeated SYSLOG text into a sub-message that this extractor does not decode.
  Always cross-check with the same boot's *.gpuRestart / .ips reports.
* os_log also drops very long messages; that is why every TurboAPU probe line is
  kept short and split across several SYSLOG calls.
"""
import sys
import struct


def lz4_block(src, out_size):
    dst = bytearray()
    i = 0
    n = len(src)
    while i < n:
        tok = src[i]
        i += 1
        lit = tok >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        dst += src[i:i + lit]
        i += lit
        if i + 2 > n:
            break
        off = src[i] | (src[i + 1] << 8)
        i += 2
        if off == 0:
            break
        mlen = tok & 0xF
        if mlen == 15:
            while True:
                b = src[i]
                i += 1
                mlen += b
                if b != 255:
                    break
        mlen += 4
        start = len(dst) - off
        if start < 0:
            break
        for k in range(mlen):
            dst.append(dst[start + k])
        if len(dst) > out_size * 2 + 4096:
            break
    return bytes(dst)


def blocks(path):
    d = open(path, 'rb').read()
    i = 0
    while True:
        i = d.find(b'bv41', i)
        if i < 0:
            return
        if i + 12 > len(d):
            return
        usize, csize = struct.unpack_from('<II', d, i + 4)
        body = d[i + 12: i + 12 + csize]
        if 0 < csize <= len(d) - i - 12 and 0 < usize < 1 << 24:
            try:
                yield lz4_block(body, usize)
            except Exception:
                pass
        i += 12


def text(path, keys=None):
    for blk in blocks(path):
        s = blk.decode('utf-8', 'replace')
        for line in s.split('\n'):
            if not keys or any(k in line for k in keys):
                yield line


if __name__ == '__main__':
    if len(sys.argv) < 2:
        print(__doc__, file=sys.stderr)
        raise SystemExit(2)
    path = sys.argv[1]
    keys = sys.argv[2].split(',') if len(sys.argv) > 2 else None
    for line in text(path, keys):
        line = ''.join(ch for ch in line if ch == '\t' or 32 <= ord(ch) < 0x3000)
        if line.strip():
            print(line[:400])
