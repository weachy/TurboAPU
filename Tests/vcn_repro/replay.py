#!/usr/bin/env python3
# Copyright (c) 2026 cwr31.
# SPDX-License-Identifier: BSD-3-Clause
"""Replay a saved VCN failure and the checkout's reset handlers without touching hardware."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parents[1] / "TurboAPU"


def verify_capture(full):
    lines = (HERE / "cause-01.txt").read_text().splitlines()
    trace = (full / "sorted.log").read_text().splitlines() if full else None
    events = {}
    for line in lines:
        if not line or line.startswith("#"):
            continue
        number, rest = line.split(" ", 1)
        n = int(number)
        if rest.startswith("CompletedTS"):
            if full:
                assert rest in (full / "first.log").read_text().splitlines()[n - 1]
            done, sent = (int(x, 16) for x in re.findall(r"0x[0-9a-f]+", rest))
            continue
        ts, kind, *items = rest.split()
        if full:
            original = trace[n - 1].split()
            assert original[:2] == [ts, kind] and set(items) <= set(original[2:]), n
        events[n] = (int(ts), kind, dict(field.split("=", 1) for field in items))

    def field(n, key, base=16):
        return int(events[n][2][key].split(",")[0], base)

    def us(a, b):
        return (events[b][0] - events[a][0]) / 1000

    assert field(186137, "b") == 0 and field(186139, "unmap") == 1
    assert 0 < us(186137, 186139) < us(186137, 186140)
    print(f"UNMAP 0x{field(186139,'va'):x}   leaf clear precedes RANGE by "
          f"{us(186137,186139):.3f} us and DMA by {us(186137,186140):.3f} us")
    assert sent - done == 2
    commands = []
    for dma, barrier, submit, frame in [(194399, 194400, 194401, 194402),
                                       (201789, 201800, 201801, 201802)]:
        assert events[dma][0] < events[barrier][0] < events[submit][0] < events[frame][0]
        assert field(barrier, "event") == (field(dma, "sw") << 32) | 15
        assert field(submit, "dmawb") == field(dma, "hw")
        assert all(field(submit, k) == field(frame, k) for k in ("stamp", "vm", "words"))
        stamp, vm, ib, words = (field(frame, "stamp"), field(frame, "vm", 10),
                               field(frame, "ib"), field(frame, "words", 10))
        assert stamp == done + len(commands) + 1 and field(submit, "flags") == 0
        commands.append((stamp, vm, ib, words))
        print(f"DEC 0x{stamp:x}   VMID {vm}   IB 0x{ib:x}   {words} dwords   "
              f"VMPT 0x{field(dma,'sw'):x}   SDMA already 0x{field(submit,'dmawb'):x}")
    status, va = field(202020, "status"), field(202020, "va")
    vm, wr, client = (status >> 20) & 15, (status >> 18) & 1, (status >> 9) & 511
    assert (vm, wr, client) == tuple(field(202020, k, 10) for k in ("vm", "wr", "client"))
    assert wr == 0 and client == 29 and all(c[1] == vm for c in commands)
    assert commands[0][2] == va and commands[1][2] != va
    raw = field(201808, "wb")
    assert field(201808, "sent") == sent and (raw - done) % (1 << 32) > sent - done
    assert field(202025, "wb") == sent and field(202026, "words") == field(202027, "words") == 0
    print(f"WB 0x{raw:x} outside accepted window (0x{done:x}, 0x{sent:x}]   "
          f"{us(201802,201808):.3f} us after second header")
    print(f"MMHUB READ 0x{va:x} matches first IB   client {client}   "
          f"status 0x{status:x}   queried {us(201808,202020)/1e6:.3f} s after WB")
    if trace:
        raw_lines = (full / "trace.log").read_text().splitlines()
        assert trace == sorted((s for s in raw_lines if s and not s.endswith(" END")),
                               key=lambda s: int(s.split()[0]))
        print(f"Full capture verified against raw input ({len(trace)} lines)")
    return done, sent, va, vm, wr, client, status, commands


def handlers():
    # Compile the unmodified handler bodies. Fail visibly if source boundaries move.
    src = (SOURCE / "Subsystems/Media/VcnMediaController.cpp").read_text()

    def section(start, stop):
        i = src.index(start)
        return src[i:src.index(stop, i)]

    return "\n".join([
        "using ChannelWaitStampFn = bool (*)(void*, uint32_t);\n"
        "using ChannelSubmitFn = uint64_t (*)(void*, void*);\n"
        "using AccelWaitStampFn = uint32_t (*)(void*, int, uint32_t, uint32_t*);\n"
        "using VideoContextStartFn = bool (*)(void*);\n"
        "using VideoContextStopFn = void (*)(void*);\n" +
        section("using ResetAndReplayFn =", "NewVideoContextFn gOrgX5000NewVideoContext"),
        section("ResetAndReplayFn gOrgResetAndReplay", "uint32_t gMmhubMmioApplied"),
        section("uint32_t gGroupResets", "uint32_t gVcnEngineResets") +
        "uint32_t gVcnEngineResets {};\nuint32_t gVcnRingClears {};\nuint32_t gVcnResetRingClears {};",
        section("constexpr uint32_t kVcnChannelDec", "uint32_t gVcnSelfHealEvents"),
        section("constexpr size_t kHwEngineVcn0Offset", "constexpr size_t kSdmaGfxHubPollOff"),
        section("struct SubmitCmdBufInfoHeader", "void patchMmhubMmioBarrier"),
        section("bool isApuVcnChannel(", "bool matchVideoCompletion("),
        section("class VcnReservation {", "// sVideoContextCreateInfo + 4 holds"),
        section("// The X5000HWLibs decode ring is a 256-entry", "// Check the loaded image"),
    ])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--full", type=Path, help="also compare original cause-01 files")
    parser.add_argument("--trace-only", action="store_true", help="no C++ compiler needed")
    args = parser.parse_args()
    if not __debug__:
        parser.error("Use normal Python with assertions enabled")
    done, sent, va, vm, wr, client, status, commands = verify_capture(args.full)
    if args.trace_only:
        return
    with tempfile.TemporaryDirectory(prefix="vcn-replay-") as name:
        tmp = Path(name)
        (tmp / "handlers.inc").write_text(handlers())
        rows = ",\n".join("{%d, %d, %#xULL, %d}" % c for c in commands)
        (tmp / "capture.inc").write_text(
            f"constexpr unsigned done={done}, sent={sent};\n"
            f"constexpr VmFaultInfo captured {{{va}ULL, {vm}, {wr}, {client}, {status}}};\n"
            f"constexpr Command commands[] = {{{rows}}};\n")
        exe = tmp / "recovery"
        subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++17", "-O1", "-Wall",
                        "-Wextra", "-Werror", "-I", str(SOURCE), "-I", str(tmp),
                        str(HERE / "recovery.cpp"), "-o", str(exe)], check=True)
        sys.stdout.flush()
        raise SystemExit(subprocess.call([str(exe)]))


if __name__ == "__main__":
    main()
