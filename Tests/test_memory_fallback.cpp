//
//  test_memory_fallback.cpp
//  TurboAPU Tests
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/X5000MemoryFallback.hpp>

#include <cassert>
#include <cstdio>
#include <vector>

namespace {

struct CallRecord {
    bool isNonContig;
    uint32_t pool;
    uint64_t size;
    uint64_t chunk;
};

std::vector<CallRecord> gCalls;
uint64_t gFakeFree       = 0;
uint32_t gSucceedOnPool  = 99;
bool gSucceedOnNonContig = false;
uint64_t gSucceedOnChunk = 0;

uint64_t fakeTotalFree(void*) { return gFakeFree; }

bool fakeAllocMemory(void*, void*, uint64_t size, uint64_t, uint32_t pool, bool, uint32_t, uint32_t) {
    gCalls.push_back({false, pool, size, 0});
    return !gSucceedOnNonContig && pool == gSucceedOnPool;
}

bool fakeAllocNonContig(void*, void*, uint64_t size, uint64_t, uint32_t pool, bool, bool, uint64_t chunk, uint32_t,
                        uint32_t) {
    gCalls.push_back({true, pool, size, chunk});
    return gSucceedOnNonContig && pool == gSucceedOnPool && (gSucceedOnChunk == 0 || chunk == gSucceedOnChunk);
}

void resetState(uint64_t freeBytes) {
    auto& st                   = TurboAPU::VegaGfx9::X5000Memory::gVramFallback;
    st                         = {};
    st.fnTotalFreeMemory       = fakeTotalFree;
    st.fnAllocateMemory        = fakeAllocMemory;
    st.fnAllocateNonContiguous = fakeAllocNonContig;
    gCalls.clear();
    gFakeFree           = freeBytes;
    gSucceedOnPool      = 99;
    gSucceedOnNonContig = false;
    gSucceedOnChunk     = 0;
}

void testOnlyNonVisibleStrictlyHonored() {
    using namespace TurboAPU::VegaGfx9::X5000Memory;
    resetState(64ULL * 1024ULL * 1024ULL);
    int dummySelf = 1, dummyElem = 2;

    const bool ok = allocateLargeBlocksFallback(&dummySelf, &dummyElem, 1024ULL * 1024ULL, 0x1000, 0x1000, 1, 1, true);
    assert(!ok);
    assert(!gCalls.empty());
    for (const auto& c : gCalls) {
        assert(c.pool == 1U);
    }
    assert(gVramFallback.fail == 1U);
}

void testContiguousPoolOrder() {
    using namespace TurboAPU::VegaGfx9::X5000Memory;
    resetState(64ULL * 1024ULL * 1024ULL);
    gSucceedOnNonContig = false;
    gSucceedOnPool      = 0U;
    int dummySelf = 1, dummyElem = 2;

    const bool ok =
        allocateLargeBlocksFallback(&dummySelf, &dummyElem, 1024ULL * 1024ULL, 0x1000, 0x10000, 1, 1, false);
    assert(ok);
    assert(gVramFallback.contigOk == 1U);
    assert(gCalls.size() == 2);
    assert(gCalls[0].pool == 1U && !gCalls[0].isNonContig);
    assert(gCalls[1].pool == 0U && !gCalls[1].isNonContig);
}

void testNonContigFallback() {
    using namespace TurboAPU::VegaGfx9::X5000Memory;
    resetState(64ULL * 1024ULL * 1024ULL);
    gSucceedOnNonContig = true;
    gSucceedOnPool      = 1U;
    int dummySelf = 1, dummyElem = 2;

    const bool ok =
        allocateLargeBlocksFallback(&dummySelf, &dummyElem, 1024ULL * 1024ULL, 0x1000, 0x10000, 1, 1, false);
    assert(ok);
    assert(gVramFallback.nonContigOk == 1U);
    assert(gCalls.size() >= 3);
    assert(gCalls.back().isNonContig && gCalls.back().pool == 1U);
}

void testInsufficientFreeShortCircuits() {
    using namespace TurboAPU::VegaGfx9::X5000Memory;
    resetState(4096ULL);
    int dummySelf = 1, dummyElem = 2;

    const bool ok =
        allocateLargeBlocksFallback(&dummySelf, &dummyElem, 1024ULL * 1024ULL, 0x1000, 0x10000, 1, 1, false);
    assert(!ok);
    assert(gCalls.empty());
    assert(gVramFallback.fail == 1U);
}

} // namespace

int main() {
    testOnlyNonVisibleStrictlyHonored();
    testContiguousPoolOrder();
    testNonContigFallback();
    testInsufficientFreeShortCircuits();
    std::printf("test_memory_fallback: PASS\n");
    return 0;
}
