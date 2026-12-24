//
//  X5000MemoryPolicy.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//
//  X5000 Unified Memory placement, residency and budget rules. Free of kernel
//  headers so host tests can exercise the policy directly.
//

#pragma once

#include <stdint.h>
#include <stddef.h>

namespace TurboAPU::VegaGfx9::X5000Memory
{

    constexpr uint64_t MiB                 = 1ULL << 20;
    constexpr uint64_t nativeSmallMaxBytes = 64 * MiB;

    // Fixed buckets keep the sysctl surface small while preserving the long tail that averages hide.
    constexpr size_t   latencyBucketCount = 9;
    constexpr uint64_t latencyBucketLimits[latencyBucketCount] = {
        100000, 250000, 500000, 1000000, 2000000, 4000000, 8000000, 16000000, UINT64_MAX,
    };
    constexpr size_t   sizeBucketCount = 9;
    constexpr uint64_t sizeBucketLimits[sizeBucketCount] = {
        64ULL << 10, 256ULL << 10, 1 * MiB, 4 * MiB, 16 * MiB, 64 * MiB, 256 * MiB, 1024 * MiB, UINT64_MAX,
    };
    constexpr size_t   lifetimeBucketCount = 8;
    constexpr uint64_t lifetimeBucketLimits[lifetimeBucketCount] = {
        1000000, 10000000, 100000000, 1000000000, 10000000000ULL, 60000000000ULL, 600000000000ULL, UINT64_MAX,
    };
    constexpr size_t   batchBucketCount = 9;
    constexpr uint64_t batchBucketLimits[batchBucketCount] = {1, 3, 7, 15, 31, 63, 127, 255, 256};

    constexpr size_t bucketFor(const uint64_t value, const uint64_t* const limits, const size_t count)
    {
        for (size_t bucket = 0; bucket < count; bucket++) {
            if (value <= limits[bucket]) { return bucket; }
        }
        return count - 1;
    }

    constexpr size_t latencyBucket(const uint64_t ns)
    {
        return bucketFor(ns, latencyBucketLimits, latencyBucketCount);
    }

    constexpr size_t sizeBucket(const uint64_t bytes)
    {
        return bucketFor(bytes, sizeBucketLimits, sizeBucketCount);
    }

    constexpr size_t lifetimeBucket(const uint64_t ns)
    {
        return bucketFor(ns, lifetimeBucketLimits, lifetimeBucketCount);
    }

    constexpr size_t batchBucket(const uint64_t count)
    {
        return bucketFor(count, batchBucketLimits, batchBucketCount);
    }

    enum class ResourceKind : uint8_t
    {
        DataBuffer   = 0x0A,
        Texture      = 0x40,
        SurfaceAlias = 0x82,
        Surface      = 0xC0,
    };

    enum class BackingKind : uint8_t
    {
        Native,
        Buffer,
        Texture,
        Surface,
    };

    enum class Residency : uint8_t
    {
        Cold,
        Wired,
        Evicted,
    };

    struct ResidencyChange
    {
        Residency state;
        bool      wired;
        bool      evicted;
        bool      rewired;
    };

    constexpr ResidencyChange updateResidency(const Residency state, const bool wired)
    {
        if (wired && state != Residency::Wired) { return {Residency::Wired, true, false, state == Residency::Evicted}; }
        if (!wired && state == Residency::Wired) { return {Residency::Evicted, false, true, false}; }
        return {state, false, false, false};
    }

    struct Requirements
    {
        ResourceKind kind;
        bool         existingAllocation;
        bool         specialAddress;
        bool         auxiliaryStorage;
        bool         importsSurface;
        bool         directDisplay;
        bool         hasSurfaceCache;
        bool         hasLinearClientBuffer;
        bool         usesTaskVM;
        uint64_t     size{0};
    };

    constexpr BackingKind choosePrimaryBacking(const Requirements& usage)
    {
        if (!usage.usesTaskVM || usage.existingAllocation || usage.specialAddress || usage.auxiliaryStorage
            || usage.directDisplay)
        {
            return BackingKind::Native;
        }

        switch (usage.kind) {
            case ResourceKind::DataBuffer: return BackingKind::Buffer;
            case ResourceKind::Texture   : return usage.importsSurface ? BackingKind::Native : BackingKind::Texture;
            case ResourceKind::Surface:
                if (usage.hasSurfaceCache) { return BackingKind::Surface; }
                if (usage.hasLinearClientBuffer && !usage.importsSurface) { return BackingKind::Buffer; }
                return BackingKind::Native;
            case ResourceKind::SurfaceAlias: return BackingKind::Native;
        }
        return BackingKind::Native;
    }

    constexpr bool nativeSmallEligible(const Requirements& usage, const uint64_t budgetBytes, const uint64_t usedBytes)
    {
        if (choosePrimaryBacking(usage) == BackingKind::Native || usage.kind != ResourceKind::Texture || usage.size == 0
            || usage.size > nativeSmallMaxBytes || budgetBytes == 0 || usedBytes > budgetBytes)
        {
            return false;
        }
        return usage.size <= budgetBytes - usedBytes;
    }

    constexpr bool validAlignment(const uint64_t alignment, const uint64_t pageSize)
    {
        return alignment >= pageSize && alignment <= UINT32_MAX && (alignment & (alignment - 1)) == 0;
    }

    constexpr uint64_t wiredBudget(const uint64_t native, const uint32_t requestedMiB)
    {
        const auto requested = static_cast<uint64_t>(requestedMiB) * MiB;
        return requestedMiB != 0 && requested < native ? requested : native;
    }

    constexpr uint64_t singleAllocationBudget(const uint64_t native, const uint64_t wired, const uint64_t pageSize)
    {
        const auto limit = (wired - (wired / 4 + (wired % 4 != 0))) & ~(pageSize - 1);
        return native < limit ? native : limit;
    }

    constexpr uint64_t recommendedWorkingSet(const uint64_t wired, const uint64_t pageSize)
    {
        return singleAllocationBudget(UINT64_MAX, wired, pageSize * 2);
    }

    // The large pool buckets keep up to about 200 MiB wired (the pool refills each bucket to 24 descriptors and keeps
    // returned ones up to its capacity). They are used on 16 GB machines and larger, unless the residency budget was
    // lowered below 4 GiB. The threshold sits at 12 GiB because firmware may report RAM minus the carve-out; an
    // unknown RAM size keeps the native buckets.
    constexpr uint64_t largeBucketMinimumRAM       = 12ULL << 30;
    constexpr uint32_t largeBucketMinimumBudgetMiB = 4096;
    constexpr bool     largePoolBuckets(const uint64_t physicalBytes, const uint32_t requestedBudgetMiB)
    {
        return physicalBytes >= largeBucketMinimumRAM
               && (requestedBudgetMiB == 0 || requestedBudgetMiB >= largeBucketMinimumBudgetMiB);
    }

    constexpr uint32_t glCommandBudgetKiB(const uint64_t wired, const uint64_t pageSize)
    {
        const auto kib = recommendedWorkingSet(wired, pageSize) / (2 * 1024);
        return kib <= UINT32_MAX ? static_cast<uint32_t>(kib) : UINT32_MAX;
    }

    // Carve-out aware variants. A machine with a large BIOS UMA carve-out (3 GiB and more) but little RAM can have a
    // native budget that is already larger than what unified memory would publish; then 0 is returned and the driver
    // keeps its native budget (the budget bits stay unset in the device configuration).
    constexpr uint64_t recommendedWorkingSetForUMA(const uint64_t wired, const uint64_t nativeVramBytes,
                                                   const uint64_t pageSize)
    {
        const auto budget = recommendedWorkingSet(wired, pageSize);
        return budget > nativeVramBytes ? budget : 0;
    }

    // The native OpenGL resource list budget: max(totalKiB - 512 MiB, totalKiB / 2).
    constexpr uint64_t nativeGLCommandBudgetKiB(const uint64_t nativeVramBytes)
    {
        const uint64_t vramKiB = nativeVramBytes / 1024;
        const uint64_t half    = vramKiB / 2;
        return vramKiB > 512ULL * 1024 && vramKiB - 512ULL * 1024 > half ? vramKiB - 512ULL * 1024 : half;
    }

    constexpr uint32_t glCommandBudgetKiBForUMA(const uint64_t wired, const uint64_t nativeVramBytes,
                                                const uint64_t pageSize)
    {
        const auto kib = glCommandBudgetKiB(wired, pageSize);
        return kib > nativeGLCommandBudgetKiB(nativeVramBytes) ? kib : 0;
    }

} // namespace TurboAPU::VegaGfx9::X5000Memory
