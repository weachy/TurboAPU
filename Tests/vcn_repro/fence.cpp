// Copyright (c) 2026 cwr31.
// SPDX-License-Identifier: BSD-3-Clause
#include <Subsystems/Media/VcnMediaController.hpp>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace TurboAPU::Subsystems::Media;
uint32_t gFenceReplays {};
// VCN1-only diagnostics referenced by the shared commit wrappers (gVcn1Mode stays false here:
// this test exercises the upstream VCN 2.x fence-only replay path).
bool gVcn1Mode {};
uint32_t gDecCommits {}, gDecCommitFlags2 {}, gDecCommitZeroIb {}, gDecLastFlags {}, gDecLastIbSize {}, gDecLastTs {};
uint32_t gEncCommits {}, gEncCommitFlags2 {}, gEncCommitZeroIb {}, gEncCommitBadFlags {}, gEncLastFlags {},
         gEncLastIbSize {}, gEncLastTs {}, gEncFirstFlags {}, gEncFirstIbSize {}, gEncFirstTs {};
char gEncInfoDump[0xA1] {};
bool gEncInfoDumpDone {}, gEncInfoDumpPending {};
void vcnTrace(const char*, uint32_t = 0, uint32_t = 0, uint32_t = 0, uint32_t = 0) {}
void refreshDiagnostics(bool = false) {}
void vcnHexDump(char* out, size_t outLen, const void*, size_t) { if (outLen) out[0] = 0; }
#include "fence.inc"

namespace {
struct Engine {
    uint8_t pad[0xC0];
    const void* channels[3];
};
static_assert(offsetof(Engine, channels) == kVcnEngineChannelsOffset);

struct Channel {
    uint8_t prefix[0x18];
    uint32_t ring;
    uint8_t pad[0x138 - 0x1C];
    uint32_t instance;
    void* ttl;
    uint32_t reserved;
    uint32_t nopWords;
    uint32_t queue;
    const uint8_t* frame;
};
static_assert(offsetof(Channel, ring) == kHwChannelRingOffset);
static_assert(offsetof(Channel, instance) == kVcnChannelInstanceOffset);
static_assert(offsetof(Channel, ttl) == kVcnChannelTtlOffset);
static_assert(offsetof(Channel, nopWords) == kVcnChannelNopWordsOffset);
static_assert(offsetof(Channel, queue) == kVcnChannelQueueOffset);
static_assert(offsetof(Channel, frame) == 0x158);

enum class Failure {
    None, NopSlot, NopId, NopEmpty, NopShort, NopLong, FenceSlot, FenceId, FenceEmpty, FenceShort,
    FenceLong, NopBuild, NopMissing, NopPartial, NopWrong, FenceBuild, FenceMissing, FenceWrong, FenceAddress, Trap, Submit
};
uint8_t original[vcnDecodeFence.frameBytes];
uintptr_t table[21];
uintptr_t* vtable;
Channel channel {};
VcnFenceLayout layout {};
Failure failure;
uint32_t stamp;
unsigned calls, cases;
bool decode;

uint32_t getSlot(void* self, uint32_t queue, uint32_t instance, uint32_t slot, void* out) {
    assert(self == &vtable && queue == channel.queue && instance == channel.instance);
    auto* fields = static_cast<uint32_t*>(out);
    if (++calls == 1) {
        assert(slot == (decode ? 0U : 0x12U));
        fields[0] = decode ? 0x10001U : 0x30001U;
        fields[1] = decode ? 8U : 4U;
        if (failure == Failure::NopId) ++fields[0];
        if (failure == Failure::NopEmpty) fields[1] = 0;
        if (failure == Failure::NopShort) --fields[1];
        if (failure == Failure::NopLong) ++fields[1];
        return failure == Failure::NopSlot;
    }
    assert(calls == 2 && slot == (decode ? 2U : 0x15U));
    fields[0] = decode ? 0x10003U : 0x30004U;
    fields[1] = decode ? 32U : 16U;
    if (failure == Failure::FenceId) ++fields[0];
    if (failure == Failure::FenceEmpty) fields[1] = 0;
    if (failure == Failure::FenceShort) --fields[1];
    if (failure == Failure::FenceLong) ++fields[1];
    return failure == Failure::FenceSlot;
}

uint32_t patch(void* self, uint32_t queue, uint32_t instance, void* desc, void* dst) {
    assert(self == &vtable && queue == channel.queue && instance == channel.instance);
    auto* words = static_cast<uint32_t*>(dst);
    if (++calls == 3) {
        const uint32_t expected[] {decode ? 0x10001U : 0x30001U, 0, decode ? 7U : 5U, 0, 0, 0, 0, 0};
        assert(memcmp(desc, expected, sizeof(expected)) == 0);
        if (failure == Failure::NopMissing) return 0;
        const unsigned count = (decode ? 14U : 5U) - (failure == Failure::NopPartial);
        for (unsigned i = 0; i < count; ++i) words[i] = decode && i % 2 == 0 ? 0x53F : 0;
        if (failure == Failure::NopWrong) words[1] = 0x53F;
        return failure == Failure::NopBuild;
    }
    assert(calls == 4);
    const uint32_t expected[] {decode ? 0x10003U : 0x30004U, 0, 4, 0, stamp, 0, 0, 0};
    assert(memcmp(desc, expected, sizeof(expected)) == 0);
    if (failure != Failure::FenceMissing) words[decode ? 1 : 3] = stamp + (failure == Failure::FenceWrong);
    if (failure == Failure::FenceAddress) words[0] ^= 1;
    if (failure == Failure::Trap) words[decode ? 8 : 4] ^= 1;
    return failure == Failure::FenceBuild;
}

uint32_t submit(void* self, uint32_t queue, uint32_t instance, void* frame) {
    assert(calls == 4 && self == &vtable && queue == channel.queue && instance == channel.instance);
    ++calls;
    uint32_t expected[sizeof(original) / sizeof(uint32_t)];
    memcpy(expected, original, sizeof(original));
    if (decode) {
        for (unsigned i = 4; i < 18; i += 2) {
            expected[i] = 0x53F;
            expected[i + 1] = 0;
        }
        expected[0x4C / 4] = stamp;
    } else {
        for (unsigned i = 0; i < 5; ++i) expected[i] = 0;
        expected[0x20 / 4] = stamp;
    }
    assert(memcmp(frame, expected, decode ? 0x100 : 0x80) == 0);
    return failure == Failure::Submit;
}

void run(Failure mode, unsigned expectedCalls, uint32_t timestamp = 0xFFFFFFFEU) {
    failure = mode;
    stamp = timestamp;
    calls = 0;
    ++cases;
    SubmitCmdBufInfoHeader info {};
    info.timestamp = stamp;
    const auto prior = gFenceReplays;
    // Zeroed templates already contain valid encode NOPs and a zero stamp.
    for (size_t i = 0; i < sizeof(original); ++i) original[i] = stamp ? static_cast<uint8_t>(i) : 0;
    uint8_t saved[sizeof(original)];
    memcpy(saved, original, sizeof(saved));
    assert(submitFenceOnlyReplay(&channel, &info, layout) == stamp);
    assert(calls == expectedCalls);
    assert(gFenceReplays == prior + (mode == Failure::None && expectedCalls == 5));
    assert(memcmp(saved, original, sizeof(saved)) == 0);
}

void checkRouting(unsigned ring) {
    Engine engine {};
    channel.ring = ring;
    engine.channels[ring] = &channel;
    gVcn2EngineObj = &engine;
    Channel foreign = channel; // Same ring number and TTL, different channel.

    static Channel* expected;
    static SubmitCmdBufInfoHeader info;
    static unsigned delegated;
    const CommitIcbFn native = [](void* self, void* packet) {
        assert(self == expected && packet == &info);
        ++delegated;
        return 0xCAFEU;
    };
    gOrgCommitVcn2Dec = decode ? native : nullptr;
    gOrgCommitVcn2Enc = decode ? nullptr : native;
    const auto commit = decode ? wrapCommitVcn2Dec : wrapCommitVcn2Enc;

    const auto check = [&](Channel& target, uint32_t flags, uint32_t words, bool replay,
                           Failure mode = Failure::None) {
        ++cases;
        calls = delegated = 0;
        failure = mode;
        expected = &target;
        info.flags = flags;
        info.ibSize = words;
        info.timestamp = stamp = 0x2844U;
        const auto prior = gFenceReplays;
        assert(commit(&target, &info) == (replay ? stamp : 0xCAFEU));
        assert(delegated == (replay ? 0U : 1U) && calls == (replay ? 5U : 0U));
        assert(gFenceReplays == prior + (replay && mode == Failure::None));
    };

    check(channel, 0, 0, true);
    check(channel, 0x22, 176, true);
    check(channel, 0, 176, false);
    check(foreign, 0, 0, false);
    check(foreign, 2, 176, false);
    // A rejected submission must not fall back to the original IB.
    check(channel, 2, 176, true, Failure::Submit);
    gVcn2EngineObj = nullptr;
}

void test(bool decoder) {
    decode = decoder;
    layout = decode ? vcnDecodeFence : vcnEncodeFence;
    channel.instance = 3;
    channel.queue = decode ? 0 : 1;
    channel.nopWords = decode ? 2 : 1;
    channel.ttl = &vtable;
    channel.frame = original;
    vtable = table;
    table[18] = reinterpret_cast<uintptr_t>(getSlot);
    table[19] = reinterpret_cast<uintptr_t>(patch);
    table[20] = reinterpret_cast<uintptr_t>(submit);

    checkRouting(decode ? 0 : 1);
    if (!decode) checkRouting(2); // Low-latency encoder ring.

    run(Failure::None, 5);
    run(Failure::None, 5, 0);
    run(Failure::NopSlot, 1);
    run(Failure::NopId, 1);
    run(Failure::NopEmpty, 1);
    run(Failure::NopShort, 1);
    run(Failure::NopLong, 1);
    run(Failure::FenceSlot, 2);
    run(Failure::FenceId, 2);
    run(Failure::FenceEmpty, 2);
    run(Failure::FenceShort, 2);
    run(Failure::FenceLong, 2);
    run(Failure::NopBuild, 3);
    run(Failure::NopMissing, 4, 0);
    run(Failure::NopPartial, 4, 0);
    run(Failure::NopWrong, 4);
    run(Failure::FenceBuild, 4);
    run(Failure::FenceMissing, 4, 0);
    run(Failure::FenceWrong, 4);
    run(Failure::FenceAddress, 4);
    run(Failure::Trap, 4);
    run(Failure::Submit, 5);
    channel.nopWords = 0;
    run(Failure::None, 0);
    channel.nopWords = decode ? 1 : 2;
    run(Failure::None, 0);
    channel.nopWords = decode ? 2 : 1;

    for (unsigned i = 18; i <= 20; ++i) {
        const auto saved = table[i];
        table[i] = 0;
        run(Failure::None, 0);
        table[i] = saved;
    }
    vtable = nullptr;
    run(Failure::None, 0);
    vtable = table;
    channel.frame = nullptr;
    run(Failure::None, 0);
    channel.frame = original;
    channel.ttl = nullptr;
    run(Failure::None, 0);
}
} // namespace

int main() {
    test(true);
    test(false);
    assert(gFenceReplays == 10);
    std::printf("VCN2 fence replay: %u cases passed (decode and encode)\n", cases);
}
