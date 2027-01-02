#!/usr/bin/env python3
# Copyright (c) 2026 cwr31.
# SPDX-License-Identifier: BSD-3-Clause
"""Exercise the real VCN2 commit wrappers and fence submission helper with user-space callbacks."""
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    here = Path(__file__).resolve().parent
    source = here.parents[1] / "TurboAPU"
    code = (source / "Subsystems/Media/VcnMediaController.cpp").read_text()

    def section(start, end):
        offset = code.index(start)
        return code[offset:code.index(end, offset)]

    def declaration(start):
        return section(start, ";") + ";\n"

    with tempfile.TemporaryDirectory(prefix="vcn-fence-") as folder:
        root = Path(folder)
        (root / "fence.inc").write_text("".join([
            declaration("using CommitIcbFn ="),
            declaration("CommitIcbFn gOrgCommitVcn2Dec"),
            declaration("CommitIcbFn gOrgCommitVcn2Enc"),
            declaration("void* gVcn2EngineObj"),
            declaration("constexpr size_t kHwChannelRingOffset"),
            "constexpr size_t kHwChannelGetTypeVtableOff = 0x120U;\n",
            declaration("constexpr size_t kVcnEngineChannelsOffset"),
            declaration("constexpr size_t kVcnChannelInstanceOffset"),
            declaration("constexpr size_t kVcnChannelTtlOffset"),
            declaration("constexpr size_t kVcnChannelNopWordsOffset"),
            declaration("constexpr size_t kVcnChannelQueueOffset"),
            section("struct SubmitCmdBufInfoHeader", "void patchMmhubMmioBarrier"),
            section("bool isApuVcnChannel(", "void* vmmFromHw("),
            section("uint32_t submitFenceOnlyReplay(", "uint32_t wrapCommitVcn2Dec("),
            section("uint32_t wrapCommitVcn2Dec(", "// sVideoContextCreateInfo"),
        ]))
        binary = root / "fence"
        subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        "-I", str(source), "-I", folder, str(here / "fence.cpp"), "-o", str(binary)],
                       check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
