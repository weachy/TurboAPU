// Copyright (c) 2026 cwr31.
// SPDX-License-Identifier: BSD-3-Clause
// User-space model of the 25G450 callbacks. No kernel, firmware or register I/O.
#include <Subsystems/Media/VcnMediaController.hpp>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <thread>

using namespace TurboAPU::Subsystems::Media;
using thread_t = void*;
thread_t current_thread() { static thread_local int owner; return &owner; }
struct VcnMediaController { static bool isVcnReady() { return true; } };
bool isVcnBridgeActive() { return true; }
#define SYSLOG(...) ((void)0)
#define DBGLOG(...) ((void)0)

// Use valid kernel geometry for the real ring checks, translating only the
// write into user space. Leave the rest of the extracted functions intact.
constexpr uint64_t ringAddress = 0xffffff8000010000ULL;
uint32_t descriptors[256 * 256 / sizeof(uint32_t)] {};
void clearRingBytes(void* address, int value, size_t length) {
    assert(reinterpret_cast<uintptr_t>(address) == ringAddress);
    assert(value == 0 && length == sizeof(descriptors));
    std::memset(descriptors, value, length);
}
// VCN1-only self-healing symbols referenced by the shared reset wrappers.
// gVcn1Mode stays false here: this test exercises the upstream VCN 2.x reset path.
constexpr uint64_t kVcnCooldownNs = 15000000000ULL;
constexpr int kVcnStampIdxFirst = 12;
constexpr uint32_t kVcnStuckAnyStamp = 0xFFFFFFFFU;
bool gVcn1Mode {};
uint32_t gLastResetCh {}, gLastResetRings {}, gLastResetOk {};
uint32_t gLastGroupResetCh {}, gLastGroupResetMask {};
void markVcnStampStuck(int, uint32_t) {}
void triggerVcnSelfHealingCooldown(const char*) {}
void vcnSetCooldown(uint64_t) {}
void vcnTrace(const char*, uint32_t = 0, uint32_t = 0, uint32_t = 0, uint32_t = 0) {}
void refreshDiagnostics(bool = false) {}
uint32_t gDecCommits {}, gDecCommitFlags2 {}, gDecCommitZeroIb {}, gDecLastFlags {}, gDecLastIbSize {}, gDecLastTs {};
uint32_t gEncCommits {}, gEncCommitFlags2 {}, gEncCommitZeroIb {}, gEncCommitBadFlags {}, gEncLastFlags {},
         gEncLastIbSize {}, gEncLastTs {}, gEncFirstFlags {}, gEncFirstIbSize {}, gEncFirstTs {};
char gEncInfoDump[0xA1] {};
bool gEncInfoDumpDone {}, gEncInfoDumpPending {};
void vcnHexDump(char* out, size_t outLen, const void*, size_t) { if (outLen) out[0] = 0; }
#define memset clearRingBytes
#include "handlers.inc"
#undef memset

struct Command { uint32_t stamp, vmid; uint64_t ib; uint32_t words; };
#include "capture.inc"

alignas(8) unsigned char engine[768]{}, hardware[1112]{}, accel[1536]{}, channel[3][512]{};
alignas(8) unsigned char ttl[0x980]{}, decodeHandle[0x10]{};
uintptr_t table[48]{};
template<typename T> T& at(void* p, size_t offset) {
    return *reinterpret_cast<T*>(static_cast<unsigned char*>(p) + offset);
}

enum class Reread { Unchanged, Failed, Address, Vmid, Status, Client, Access };
VmFaultInfo fault;
Reread reread;
unsigned clears, stops, starts, reads, irqCalls;
bool irqOk, paused;
unsigned released, initialized, failedQueue;
unsigned failedStop, failedRelease, failedReset = 3;
unsigned firstRing, resetCount;
const uint32_t* affectedOverride {};
bool nativeOnly;

bool readFault(void*, unsigned hub, VmFaultInfo* dst) {
    assert(hub == 1 && paused);
    *dst = fault;
    if (reads++ == 0) return true;
    switch (reread) {
        case Reread::Failed: return false;
        case Reread::Address: dst->address += 4096; break;
        case Reread::Vmid: dst->vmid ^= 1; break;
        case Reread::Status: dst->status ^= 1; break;
        case Reread::Client: dst->client ^= 1; break;
        case Reread::Access: dst->access ^= 1; break;
        case Reread::Unchanged: break;
    }
    return true;
}
void clearFault(void*, unsigned hub) {
    assert(hub == 1 && paused && reads == 2 && reread == Reread::Unchanged);
    assert(irqCalls == 1 && irqOk && starts == stops && initialized == released);
    assert(!failedQueue);
    ++clears;
}
bool stop(void*, unsigned q) {
    assert(paused && (q == 8 || q == 9));
    if (q == failedStop) return false;
    ++stops;
    return true;
}
bool start(void*, unsigned q) {
    assert(paused && (q == 8 || q == 9));
    ++starts;
    return q != failedQueue;
}
bool releaseHardware(void*, unsigned q) {
    assert(paused && q >= 8 && q <= 10);
    if (q == failedRelease) return false;
    released |= 1U << (q - 8);
    return true;
}
bool initHardware(void*, unsigned q) {
    assert(paused && q >= 8 && q <= 10);
    initialized |= 1U << (q - 8);
    return q != failedQueue;
}
bool reset(void*, unsigned ring, uint32_t* mask) {
    assert(gReplayOwner == current_thread() && "only the replay owner should reach this callback");
    assert(paused && ring < 3);
    assert(ring == (firstRing + resetCount++) % 3);
    if (ring == failedReset) return false;
    *mask = affectedOverride ? affectedOverride[ring] : 1U << (12 + ring);
    return true;
}
uint32_t replay(void*) {
    paused = true;
    uint32_t mask = ~0U;
    if (nativeOnly) {
        assert(!gReplayOwner);
        paused = false;
        return 0x55;
    }
    const bool ok = wrapEngineReset(engine, firstRing, &mask);
    paused = false;
    assert(ok == (mask != 0));
    return mask;
}

uint32_t run(const char* label, VmFaultInfo info, Reread second = Reread::Unchanged,
             bool irq = true, ResetAndReplayFn entry = wrapResetHardwareAndReplay) {
    resetCount = clears = stops = starts = reads = irqCalls = released = initialized = 0;
    fault = info;
    reread = second;
    irqOk = irq;
    at<unsigned>(channel[0], 0x84) = done;
    for (const auto& c : commands) {
        // X6000 commitIndirectCommandBuffer reads the separate IB pointer at +0x58.
        struct Packet { SubmitCmdBufInfoHeader head; uint64_t reserved, address; } packet{};
        static_assert(offsetof(Packet, address) == 0x58);
        packet.head.timestamp = c.stamp;
        packet.head.pad04 = c.vmid;
        packet.head.ibSize = c.words;
        packet.address = c.ib;
        at<unsigned>(channel[0], 0x80) = c.stamp;
        assert(wrapCommitVcn2Dec(channel[0], &packet) == c.stamp);
    }
    const auto mask = entry(accel);
    std::printf("%-19s clear=%u stop/start=%u/%u mask=0x%x\n",
                label, clears, stops, starts, mask);
    assert(starts == stops && !gReplayOwner && !gEngineResetting && !gVcnHwObj);
    return mask;
}

void checkNativeResetFallback() {
    // Missing hardware callbacks must not leave half of a group stopped.
    // The native handler receives only the requested ring and owns its mask.
    gOrgEngineReset = [](void* e, unsigned ring, uint32_t* mask) {
        assert(paused && e == engine && ring == firstRing);
        assert(++resetCount == 1);
        uint32_t nested = ~0U;
        assert(!wrapEngineReset(e, ring, &nested) && nested == 0U);
        *mask = 1U << (12 + ring);
        return true;
    };
    for (bool missingInit : {true, false}) {
        gVcnInitHardware = missingInit ? nullptr : initHardware;
        gVcnReleaseHardware = missingInit ? releaseHardware : nullptr;
        const auto attempts = gVcnEngineResets;
        const auto mask = run(missingInit ? "missing init" : "missing release", captured);
        assert(mask == (1U << (12 + firstRing)) && resetCount == 1 && attempts == gVcnEngineResets);
        assert(!stops && !starts && !initialized && !released && !irqCalls && !reads && !clears);
    }
    gVcnInitHardware = initHardware;
    gVcnReleaseHardware = releaseHardware;
    gOrgEngineReset = reset;
}

namespace order {
alignas(8) unsigned char queue[0x60] {};
const uint8_t decodeTemplate[0x100] {0xA5};
constexpr size_t stampWord = 0x4C / sizeof(uint32_t);
unsigned initCalls, resetCalls;
bool skipEngine;
ResetAndReplayFn otherEntry;

// Only the successful VCN0 decode path is needed here. fence.cpp covers
// malformed slots, partial patches and submission failures separately.
uint32_t getSlot(void*, uint32_t, uint32_t, uint32_t slot, void* out) {
    assert(slot == 0 || slot == 2);
    auto* fields = static_cast<uint32_t*>(out);
    fields[0] = slot == 0 ? 0x10001U : 0x10003U;
    fields[1] = slot == 0 ? 8 : 32;
    return 0;
}

uint32_t patch(void*, uint32_t, uint32_t, void* desc, void* dst) {
    auto* fields = static_cast<uint32_t*>(desc);
    auto* words = static_cast<uint32_t*>(dst);
    if (fields[0] == 0x10001U) {
        assert(fields[2] == 7);
        for (unsigned i = 0; i < fields[2]; ++i) {
            words[2 * i] = 0x53F;
            words[2 * i + 1] = 0;
        }
    } else {
        assert(fields[0] == 0x10003U);
        words[1] = fields[4];
    }
    return 0;
}

uint32_t submit(void* self, uint32_t type, uint32_t instance, void* frame) {
    assert(self == ttl && type == 0 && instance == 0 && gReplayOwner == current_thread());
    std::memcpy(descriptors, frame, sizeof(decodeTemplate));
    return 0;
}

// The other entry must delegate to its original without replacing the owner.
// A reset here either competes with another thread's replay or re-enters
// wrapEngineReset while the owning thread is already stopping the decoder.
uint32_t fallback(void* self) {
    assert(self == accel && gReplayOwner && gVcnHwObj == hardware);
    assert((gReplayOwner == current_thread()) == gEngineResetting);
    const auto owner = gReplayOwner;
    const auto busy = gEngineResetting;
    const auto groups = gGroupResets;
    const auto attempts = gVcnEngineResets;
    uint32_t mask = ~0U;
    assert(!wrapEngineReset(engine, firstRing, &mask) && mask == 0U);
    assert(gReplayOwner == owner && gVcnHwObj == hardware && gEngineResetting == busy);
    assert(gGroupResets == groups && gVcnEngineResets == attempts);
    return 0x55;
}

uint32_t group(void* self) {
    assert(self == accel && gReplayOwner == current_thread() && gVcnHwObj == hardware);
    assert(!gEngineResetting);
    // Block the owner here to force the contender into the gap between
    // acquiring group ownership and entering the engine reset.
    std::thread contender([] { assert(otherEntry(accel) == 0x55); });
    contender.join();
    assert(gReplayOwner == current_thread() && gVcnHwObj == hardware && !gEngineResetting);
    assert(!stops && !starts && !released && !initialized && !resetCount && !reads && !irqCalls);

    // Even matching stamps are insufficient during recovery.
    at<unsigned>(channel[0], kHwChannelDoneOffset) = sent;
    descriptors[0] = commands[0].stamp;
    uint32_t mask = 0x55;
    if (!skipEngine) {
        mask = replay(self);
        assert(mask == 0x7000 && resetCount == 3 && stops == 2 && starts == 2 && irqCalls == 1 && clears == 1);
        assert(resetCalls == 1 && initCalls == 1 && descriptors[0] == commands[0].stamp);
    }
    // Exercise each reason for fence-only replay independently. A later
    // native queue cycle must preserve the entire submitted frame.
    assert(!gEngineResetting && gReplayOwner == current_thread());
    SubmitCmdBufInfoHeader info {};
    info.timestamp = sent;
    if (!skipEngine) {
        info.flags = 2U;
        info.ibSize = commands[0].words;
    }
    const auto prior = gFenceReplays;
    assert(wrapCommitVcn2Dec(channel[0], &info) == sent && gFenceReplays == prior + 1);
    assert(descriptors[stampWord] == sent && descriptors[0x10 / 4] == 0x53F);
    uint8_t saved[sizeof(decodeTemplate)];
    std::memcpy(saved, descriptors, sizeof(saved));
    assert(wrapHwResetRing(queue) == 0U && !std::memcmp(saved, descriptors, sizeof(saved)));
    assert(wrapHwInitRing(queue) == 0U && !std::memcmp(saved, descriptors, sizeof(saved)));
    return mask;
}

void check() {
    nativeOnly = false;
    at<unsigned>(engine, kVcnEngineEncUsersOff) = 1;
    at<uint32_t>(channel[0], 0x14C) = 2;
    at<const uint8_t*>(channel[0], 0x158) = decodeTemplate;
    table[18] = reinterpret_cast<uintptr_t>(getSlot);
    table[19] = reinterpret_cast<uintptr_t>(patch);
    table[20] = reinterpret_cast<uintptr_t>(submit);
    // The VCN0 decode handle belongs to this engine's TTL and selector 0.
    at<void*>(ttl, 0x978) = decodeHandle;
    at<uint32_t>(decodeHandle, 0) = 9;
    at<uint32_t>(decodeHandle, 4) = 0xA5A5A5A5; // Unused by the ownership check.
    at<void*>(decodeHandle, 8) = queue;
    at<uint32_t>(queue, 0x18) = sizeof(descriptors);
    at<uint64_t>(queue, 0x38) = ringAddress;
    at<uint32_t>(queue, 0x54) = at<uint32_t>(queue, 0x58) = 256;
    gDecodeChannelLayoutVerified = true;
    gOrgHwResetRing = [](void* q) { assert(q == queue); ++resetCalls; return 0U; };
    gOrgHwInitRing = [](void* q) { assert(q == queue); ++initCalls; return 0U; };
    gVcnStopQueue = [](void* e, unsigned q) {
        if (q == kVcnChannelDec) {
            assert(gEngineResetting && gReplayOwner == current_thread());
            assert(otherEntry(accel) == 0x55);
            assert(wrapHwResetRing(queue) == 0U && descriptors[0] == commands[0].stamp);
        }
        return stop(e, q);
    };
    gVcnStartQueue = [](void* e, unsigned q) {
        if (q == kVcnChannelDec) {
            assert(gEngineResetting && gReplayOwner == current_thread() && resetCalls == 1 && resetCount == 3);
            assert(wrapHwInitRing(queue) == 0U && descriptors[0] == commands[0].stamp);
        }
        return start(e, q);
    };
    for (auto entry : {wrapResetHardwareAndReplay, wrapX6000ResetHardwareAndReplay}) {
        const bool x5 = entry == wrapResetHardwareAndReplay;
        gOrgResetAndReplay = x5 ? group : fallback;
        gOrgX6000ResetAndReplay = x5 ? fallback : group;
        otherEntry = x5 ? wrapX6000ResetHardwareAndReplay : wrapResetHardwareAndReplay;
        for (firstRing = 0; firstRing < 3; ++firstRing) {
            at<void*>(accel, kAccelHwChannelOffset) = channel[firstRing];
            for (bool skip : {false, true}) {
                skipEngine = skip;
                resetCalls = initCalls = 0;
                const auto groups = gGroupResets;
                const auto attempts = gVcnEngineResets;
                const auto initBefore = gVcnRingClears;
                const auto resetBefore = gVcnResetRingClears;
                char label[32];
                std::snprintf(label, sizeof(label), "%s ring %u %s", x5 ? "X5000" : "X6000", firstRing,
                              skip ? "skip" : "reset");
                const auto mask = run(label, captured, Reread::Unchanged, true, entry);
                assert(mask == (skip ? 0x55U : 0x7000U) && descriptors[stampWord] == sent);
                assert(gGroupResets == groups + 1 && gVcnEngineResets == attempts + !skip);
                assert(resetCalls == (skip ? 1U : 2U) && initCalls == resetCalls);
                assert(gVcnRingClears == initBefore && gVcnResetRingClears == resetBefore);
                if (skip) assert(!stops && !starts && !resetCount && !reads && !irqCalls);
                // A normal, drained session must still clear both times.
                assert(wrapHwInitRing(queue) == 0U && !descriptors[stampWord] && gVcnRingClears == initBefore + 1);
                descriptors[stampWord] = sent;
                assert(wrapHwResetRing(queue) == 0U && !descriptors[stampWord]);
                assert(gVcnResetRingClears == resetBefore + 1);
            }
        }
    }
}
} // namespace order

void checkStandaloneReset() {
    // Enter directly through the engine, with one decoder and one encoder.
    // A competing group can delegate to its native entry but cannot take
    // ownership of this engine or read/clear an MMHUB snapshot on its behalf.
    at<void*>(accel, kAccelHwChannelOffset) = channel[0];
    at<unsigned>(engine, kVcnEngineDecUsersOff) = at<unsigned>(engine, kVcnEngineEncUsersOff) = 1;
    gOrgResetAndReplay = gOrgX6000ResetAndReplay = [](void* self) {
        assert(self == accel && !gVcnHwObj);
        uint32_t mask = ~0U;
        assert(!wrapEngineReset(engine, 0, &mask) && mask == 0U);
        return 0x55U;
    };
    gOrgEngineReset = [](void* e, unsigned ring, uint32_t* mask) {
        assert(e == engine && ring < 3 && !gVcnHwObj);
        if (resetCount++ == 0) {
            assert(ring == 0);
            std::thread contender([] {
                assert(wrapResetHardwareAndReplay(accel) == 0x55U);
                assert(wrapX6000ResetHardwareAndReplay(accel) == 0x55U);
            });
            contender.join();
        }
        *mask = ring == failedReset ? 0U : 1U << (12 + ring);
        return ring != failedReset;
    };
    gVcnStopQueue = stop;
    gVcnStartQueue = start;
    gVcnEnableTimestampIrq = [](void*) { ++irqCalls; return true; };
    const VcnQueueOpFn init = [](void* e, unsigned q) {
        assert(e == engine && q >= 8 && q <= 10);
        initialized |= 1U << (q - 8);
        return true;
    };

    // The native fallback must preserve success/failure and its single-ring
    // mask. A partial managed reset must still restore the successful ring.
    const struct {
        const char* label;
        VcnQueueOpFn init, release;
        unsigned failure, calls, restored, mask;
    } cases[] = {
        {"standalone success", init, releaseHardware, 3, 3, 7, 0x7000},
        {"standalone partial", init, releaseHardware, 1, 2, 1, 0},
        {"standalone native", nullptr, releaseHardware, 3, 1, 0, 0x1000},
        {"native failure", init, nullptr, 0, 1, 0, 0},
    };
    for (const auto& test : cases) {
        resetCount = clears = stops = starts = reads = irqCalls = released = initialized = 0;
        gVcnInitHardware = test.init;
        gVcnReleaseHardware = test.release;
        failedReset = test.failure;
        const auto groups = gGroupResets;
        uint32_t mask = ~0U;
        const bool ok = wrapEngineReset(engine, 0, &mask);
        assert(ok == (test.mask != 0) && mask == test.mask && resetCount == test.calls);
        assert(initialized == test.restored && irqCalls == (test.restored != 0));
        assert(!reads && !clears && !stops && !starts && !released && gGroupResets == groups);
        assert(!gReplayOwner && !gEngineResetting && !gVcnHwObj);
        std::printf("%-19s resets=%u restored=0x%x mask=0x%x\n", test.label, resetCount, initialized, mask);
    }
}

int main() {
    // Model one decoder and one encoder user. These counts were not saved in the trace.
    gVcn2EngineObj = engine;
    gVcnStopQueue = stop;
    gVcnStartQueue = start;
    gVcnReleaseHardware = releaseHardware;
    gVcnInitHardware = initHardware;
    gVcnEnableTimestampIrq = [](void*) {
        assert(paused && starts == stops && initialized == released && !clears);
        ++irqCalls;
        return irqOk;
    };
    gOrgEngineReset = reset;
    gOrgResetAndReplay = replay;
    gFnGetVmFaultInfo = readFault;
    gFnClearVmFault = clearFault;
    gOrgCommitVcn2Dec = [](void*, void* p) { return static_cast<SubmitCmdBufInfoHeader*>(p)->timestamp; };
    at<void*>(hardware, 0x388) = hardware;
    at<void*>(hardware, 0x3f8) = engine;
    at<void*>(accel, 0x5c8) = hardware;
    at<void*>(accel, 0xe8) = channel[0];
    at<uintptr_t*>(ttl, 0) = table;
    at<void*>(engine, 0x250) = ttl;
    at<unsigned>(engine, 0x2b8) = at<unsigned>(engine, 0x2bc) = 1;
    for (unsigned i = 0; i < 3; ++i) {
        at<void*>(engine, 0xc0 + 8 * i) = channel[i];
        at<unsigned>(channel[i], 0xc) = 12 + i;
        at<unsigned>(channel[i], 0x18) = i;
        at<void*>(channel[i], 0x140) = ttl;
    }

    assert(run("captured READ", captured) == 0x7000 && clears == 1 && stops == 2 && starts == 2);
    auto write = captured;
    write.access = 1;
    write.status = (write.status | (1U << 18) | 8U) & ~16U;
    assert(run("synthetic WRITE", write) == 0x7000 && clears == 1 && stops == 2 && starts == 2);
    // An active JPEG user (0x2C0) is outside the VCN2 ring set and must be
    // left to the native handler while the decoder and encoder recover.
    at<unsigned>(engine, 0x2c0) = 1;
    assert(run("JPEG active", captured) == 0x7000 && clears == 1 && stops == 2 && starts == 2);
    assert(at<unsigned>(engine, 0x2c0) == 1);
    at<unsigned>(engine, 0x2c0) = 0;
    for (unsigned ring : {1U, 2U}) {
        firstRing = ring;
        at<void*>(accel, 0xe8) = channel[ring];
        assert(run(ring == 1 ? "encoder reset" : "LLQ reset", captured) == 0x7000);
        assert(resetCount == 3 && clears == 1 && stops == 2 && starts == 2);
    }
    firstRing = 0;
    at<void*>(accel, 0xe8) = channel[0];
    for (unsigned queue : {8U, 9U}) {
        failedStop = queue;
        assert(run(queue == 8 ? "decoder stop failed" : "encoder stop failed", captured) == 0);
        assert(!clears && !resetCount && stops == 1 && starts == 1 && irqCalls == 1);
    }
    failedStop = 0;
    failedReset = 1;
    assert(run("partial reset", captured) == 0 && !clears && resetCount == 2 && starts == 2);
    failedReset = 3;
    for (unsigned queue : {8U, 9U}) {
        failedQueue = queue;
        assert(run(queue == 8 ? "decoder start failed" : "encoder start failed", captured) == 0);
        assert(!clears && reads == 1 && stops == 2 && starts == 2 && irqCalls == 1);
    }
    failedQueue = 0;
    assert(run("group IRQ failed", captured, Reread::Unchanged, false) == 0 && !clears && reads == 1);
    const struct { const char* name; Reread second; } changes[] = {
        {"reread failed", Reread::Failed}, {"address changed", Reread::Address},
        {"VMID changed", Reread::Vmid}, {"status changed", Reread::Status},
        {"client changed", Reread::Client}, {"access changed", Reread::Access},
    };
    for (const auto& change : changes) {
        assert(run(change.name, captured, change.second) == 0x7000);
        assert(!clears && reads == 2 && irqCalls == 1);
    }
    // Even successful callbacks must identify distinct affected channels.
    // Restore both stopped queues on failure and retain the MMHUB snapshot.
    const struct { const char* label; uint32_t masks[3]; unsigned calls; } invalidMasks[] = {
        {"empty masks", {0, 0, 0}, 3},
        {"duplicate masks", {0x1000, 0x1000, 0x4000}, 2},
        {"overlapping masks", {0x1000, 0x2000, 0x6000}, 3},
    };
    for (const auto& test : invalidMasks) {
        affectedOverride = test.masks;
        assert(run(test.label, captured) == 0 && resetCount == test.calls);
        assert(stops == 2 && starts == 2 && irqCalls == 1 && !released && !initialized);
        assert(reads == 1 && !clears);
    }
    affectedOverride = nullptr;

    // Two decoder users share a single hardware ring with no encoder active.
    at<unsigned>(engine, 0x2b8) = 2;
    at<unsigned>(engine, 0x2bc) = 0;
    for (unsigned failure : {0U, 8U}) {
        failedQueue = failure;
        assert(run(failure ? "decoder init failed" : "shared decoder", captured) == (failure ? 0U : 0x1000U));
        assert(resetCount == 1 && !stops && !starts && released == 1 && initialized == 1);
        assert(irqCalls == 1 && reads == (failure ? 1U : 2U) && clears == !failure);
        assert(at<unsigned>(engine, 0x2b8) == 2);
    }
    failedQueue = 0;
    at<unsigned>(engine, 0x2b8) = 1;

    // Multiple encoder users keep their shared reference; both rings must be restored.
    at<unsigned>(engine, 0x2bc) = 2;
    for (unsigned queue : {9U, 10U}) {
        failedQueue = queue;
        assert(run(queue == 9 ? "encoder init failed" : "LLQ init failed", captured) == 0);
        assert(!clears && reads == 1 && irqCalls == 1);
        assert(stops == 1 && starts == 1 && released == 6 && initialized == 6);
    }
    failedQueue = 0;
    assert(run("shared restored", captured) == 0x7000 && clears == 1);
    assert(stops == 1 && starts == 1 && released == 6 && initialized == 6);
    failedRelease = 10;
    assert(run("LLQ release failed", captured) == 0 && !clears && !resetCount);
    assert(released == 2 && initialized == 2 && stops == 1 && starts == 1 && irqCalls == 1);
    failedRelease = 0;
    failedStop = 8;
    assert(run("first stop failed", captured) == 0 && !clears && !resetCount);
    assert(!released && !initialized && !irqCalls);
    failedStop = 0;
    checkNativeResetFallback();

    // The generic JPEG selector is not an APU VCN2 ring. Leave it to the native handler.
    nativeOnly = true;
    alignas(8) unsigned char other[512]{};
    at<void*>(accel, 0xe8) = other;
    at<unsigned>(other, 0x18) = 3;
    assert(run("fourth ring", captured) == 0x55 && !reads && !stops && !clears);
    at<unsigned>(other, 0x18) = 0;
    assert(run("foreign channel", captured) == 0x55 && !reads && !stops && !clears);
    order::check();
    checkStandaloneReset();
    return 0;
}
