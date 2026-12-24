//
//  test_memory_policy.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Subsystems/Memory/GLResourceBudgetPatch.hpp>
#include <Subsystems/Memory/X5000MemoryPolicy.hpp>

#include <cassert>
#include <cstdio>
#include <initializer_list>

using namespace TurboAPU::VegaGfx9::X5000Memory;

namespace {

constexpr uint64_t GiB = 1024 * MiB;
constexpr uint64_t page = 4096;

Requirements usable(ResourceKind kind)
{
    return {kind, false, false, false, false, false, false, false, true};
}

void testPlacement()
{
    auto buffer = usable(ResourceKind::DataBuffer);
    assert(choosePrimaryBacking(buffer) == BackingKind::Buffer);
    auto texture = usable(ResourceKind::Texture);
    assert(choosePrimaryBacking(texture) == BackingKind::Texture);
    texture.importsSurface = true;
    assert(choosePrimaryBacking(texture) == BackingKind::Native);

    auto surface = usable(ResourceKind::Surface);
    assert(choosePrimaryBacking(surface) == BackingKind::Native);
    surface.hasLinearClientBuffer = true;
    assert(choosePrimaryBacking(surface) == BackingKind::Buffer);
    surface.importsSurface = true;
    assert(choosePrimaryBacking(surface) == BackingKind::Native);
    surface.hasSurfaceCache = true;
    assert(choosePrimaryBacking(surface) == BackingKind::Surface);
    assert(choosePrimaryBacking(usable(ResourceKind::SurfaceAlias)) == BackingKind::Native);

    for (const auto kind : {ResourceKind::DataBuffer, ResourceKind::Texture, ResourceKind::Surface}) {
        for (int reason = 0; reason < 5; ++reason) {
            auto usage = usable(kind);
            usage.hasSurfaceCache = true;
            (reason == 0 ? usage.existingAllocation : reason == 1 ? usage.specialAddress
                : reason == 2 ? usage.auxiliaryStorage : reason == 3 ? usage.directDisplay
                : usage.usesTaskVM) = reason != 4;
            assert(choosePrimaryBacking(usage) == BackingKind::Native);
        }
    }
}

void testNativeSmall()
{
    auto texture = usable(ResourceKind::Texture);
    texture.size = 64 * MiB;
    assert(nativeSmallEligible(texture, 96 * MiB, 0));
    assert(nativeSmallEligible(texture, 96 * MiB, 32 * MiB));
    assert(!nativeSmallEligible(texture, 96 * MiB, 64 * MiB));
    assert(!nativeSmallEligible(texture, 0, 0));

    texture.size = 64 * MiB + 1;
    assert(!nativeSmallEligible(texture, 96 * MiB, 0));
    texture.size = 64 * MiB;
    texture.importsSurface = true;
    assert(!nativeSmallEligible(texture, 96 * MiB, 0));
    texture.importsSurface = false;
    texture.directDisplay = true;
    assert(!nativeSmallEligible(texture, 96 * MiB, 0));

    auto buffer = usable(ResourceKind::DataBuffer);
    buffer.size = 16 * MiB;
    assert(!nativeSmallEligible(buffer, 96 * MiB, 0));
}

void testResidency()
{
    auto change = updateResidency(Residency::Cold, true);
    assert(change.state == Residency::Wired && change.wired && !change.evicted && !change.rewired);
    change = updateResidency(Residency::Wired, false);
    assert(change.state == Residency::Evicted && !change.wired && change.evicted && !change.rewired);
    change = updateResidency(Residency::Evicted, true);
    assert(change.state == Residency::Wired && change.wired && !change.evicted && change.rewired);
    for (const auto state : {Residency::Cold, Residency::Wired, Residency::Evicted}) {
        change = updateResidency(state, state == Residency::Wired);
        assert(change.state == state && !change.wired && !change.evicted && !change.rewired);
    }
    assert(updateResidency(Residency::Cold, false).state == Residency::Cold);
    assert(updateResidency(Residency::Evicted, false).state == Residency::Evicted);
}

void testBudgets()
{
    assert(validAlignment(page, page) && validAlignment(2 * page, page));
    assert(validAlignment(UINT32_MAX / 2 + 1, page));
    assert(!validAlignment(page / 2, page) && !validAlignment(3 * page, page) && !validAlignment(0, page));
    assert(!validAlignment(UINT64_C(1) << 32, page));

    assert(wiredBudget(22 * GiB, 0) == 22 * GiB);
    assert(wiredBudget(22 * GiB, 768) == 768 * MiB);
    assert(wiredBudget(22 * GiB, 22 * 1024) == 22 * GiB);
    assert(wiredBudget(22 * GiB, UINT32_MAX) == 22 * GiB);

    assert(singleAllocationBudget(2 * GiB, 22 * GiB, page) == 2 * GiB);
    assert(singleAllocationBudget(UINT64_MAX, 22 * GiB, page) == 16 * GiB + 512 * MiB);
    assert(singleAllocationBudget(UINT64_MAX, 4 * page + 1, page) == 3 * page);
    assert(singleAllocationBudget(UINT64_MAX, 3, page) == 0);

    assert(recommendedWorkingSet(22 * GiB, page) == 16 * GiB + 512 * MiB);
    assert(recommendedWorkingSet(8 * page + 2 * page - 1, page) % (2 * page) == 0);
    assert(glCommandBudgetKiB(22 * GiB, page) == 8650752);
    assert(glCommandBudgetKiB(UINT64_MAX, page) == UINT32_MAX);
}

void testCarveOuts()
{
    for (const uint64_t ram : {8 * GiB, 16 * GiB, 32 * GiB, 64 * GiB}) {
        for (const uint64_t uma : {512 * MiB, 1 * GiB, 2 * GiB, 3 * GiB, 4 * GiB, 8 * GiB}) {
            if (uma >= ram / 2) { continue; }
            const auto wired = (ram - uma) * 3 / 4;
            const auto ws    = recommendedWorkingSetForUMA(wired, uma, page);
            const auto gl    = glCommandBudgetKiBForUMA(wired, uma, page);
            assert(ws == 0 || ws > uma);
            assert(gl == 0 || gl > nativeGLCommandBudgetKiB(uma));
            if (ram >= 16 * GiB && uma <= 2 * GiB) {
                assert(ws > uma && gl != 0);
            }
        }
    }
    assert(recommendedWorkingSetForUMA((8 * GiB - 4 * GiB) * 3 / 4, 4 * GiB, page) == 0);
    assert(glCommandBudgetKiBForUMA((8 * GiB - 4 * GiB) * 3 / 4, 4 * GiB, page) == 0);
    assert(nativeGLCommandBudgetKiB(512 * MiB) == 256 * 1024);
    assert(nativeGLCommandBudgetKiB(2 * GiB) == 1536 * 1024);
    assert(nativeGLCommandBudgetKiB(0) == 0);
}

void testPoolBuckets()
{
    assert(!largePoolBuckets(0, 0));
    assert(!largePoolBuckets(8 * GiB, 0));
    assert(!largePoolBuckets(8 * GiB - 512 * MiB, 0));
    assert(largePoolBuckets(16 * GiB - 512 * MiB, 0));
    assert(largePoolBuckets(64 * GiB, 0));
    assert(largePoolBuckets(64 * GiB, 4096));
    assert(!largePoolBuckets(64 * GiB, 4095));
    assert(!largePoolBuckets(64 * GiB, 768));
}

void testTelemetryBuckets()
{
    assert(latencyBucket(0) == 0 && latencyBucket(100000) == 0);
    assert(latencyBucket(100001) == 1 && latencyBucket(250000) == 1);
    assert(latencyBucket(16000000) == 7 && latencyBucket(16000001) == 8);
    assert(latencyBucket(UINT64_MAX) == latencyBucketCount - 1);

    assert(sizeBucket(1) == 0 && sizeBucket(64 * 1024) == 0);
    assert(sizeBucket(64 * 1024 + 1) == 1 && sizeBucket(64 * MiB) == 5);
    assert(sizeBucket(1024 * MiB) == 7 && sizeBucket(1024 * MiB + 1) == 8);

    assert(lifetimeBucket(1000000) == 0 && lifetimeBucket(1000001) == 1);
    assert(lifetimeBucket(600000000000ULL) == 6 && lifetimeBucket(600000000001ULL) == 7);

    assert(batchBucket(0) == 0 && batchBucket(1) == 0);
    assert(batchBucket(2) == 1 && batchBucket(255) == 7 && batchBucket(256) == 8);
    assert(batchBucket(257) == batchBucketCount - 1);
}

void testGLResourceBudgetPatch()
{
    uint8_t pageData[4096] {};
    constexpr size_t offset = 137;
    for (size_t i = 0; i < sizeof(GLResourceBudgetPatch::Find); ++i) {
        pageData[offset + i] = GLResourceBudgetPatch::Find[i];
    }

    size_t found = 0;
    assert(GLResourceBudgetPatch::find(pageData, sizeof(pageData), found));
    assert(found == offset);
    for (size_t i = 0; i < sizeof(GLResourceBudgetPatch::Find); ++i) {
        pageData[offset + 50 + i] = GLResourceBudgetPatch::Find[i];
    }
    assert(!GLResourceBudgetPatch::find(pageData, sizeof(pageData), found));
}

} // namespace

int main()
{
    testPlacement();
    testNativeSmall();
    testResidency();
    testBudgets();
    testCarveOuts();
    testPoolBuckets();
    testTelemetryBuckets();
    testGLResourceBudgetPatch();
    std::puts("test_memory_policy: PASS");
    return 0;
}
