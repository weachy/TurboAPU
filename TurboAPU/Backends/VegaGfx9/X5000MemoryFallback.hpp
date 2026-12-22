//
//  X5000MemoryFallback.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <stdint.h>

namespace TurboAPU::VegaGfx9::X5000Memory {

inline constexpr uint64_t kGpuPageSize          = 0x1000ULL;                   // 4 KiB GPU VM page
inline constexpr uint64_t kLowUmaThresholdBytes = 1024ULL * 1024ULL * 1024ULL; // 1 GiB
inline constexpr uint64_t kGartAlignBytes       = 256ULL * 1024ULL * 1024ULL;  // 256 MiB
inline constexpr uint64_t kLowUmaGartMinBytes   = 1024ULL * 1024ULL * 1024ULL; // 1 GiB floor
inline constexpr uint64_t kLowUmaGartMaxBytes   = 4096ULL * 1024ULL * 1024ULL; // 4 GiB conservative cap

struct VramFallbackState {
    uint64_t (*fnTotalFreeMemory)(void*) {nullptr};
    bool (*fnAllocateMemory)(void*, void*, uint64_t, uint64_t, uint32_t, bool, uint32_t, uint32_t) {nullptr};
    bool (*fnAllocateNonContiguous)(void*, void*, uint64_t, uint64_t, uint32_t, bool, bool, uint64_t, uint32_t,
                                    uint32_t) {nullptr};
    uint64_t vramSizeBytes {0};
    uint64_t visibleVramBytes {0};
    uint64_t gartOrigBytes {0};
    uint64_t gartAppliedBytes {0};
    bool lowUmaMode {false};
    bool deferVisible {true};
    uint32_t contigOk {0};
    uint32_t nonContigOk {0};
    uint32_t fullUmaOk {0};
    uint32_t fineOk {0};
    uint32_t visibleDefer {0};
    uint32_t fail {0};
};

inline VramFallbackState gVramFallback {};

inline uint64_t alignUpGran(uint64_t val, uint64_t gran) {
    return (val + gran - 1U) & ~(gran - 1U);
}

inline uint64_t alignDownGran(uint64_t val, uint64_t gran) {
    return val & ~(gran - 1U);
}

inline bool isLowUmaSize(uint64_t vramSizeBytes) {
    return vramSizeBytes != 0U && vramSizeBytes < kLowUmaThresholdBytes;
}

inline uint64_t computeLowUmaGartSize(uint64_t sysMemBytes, uint64_t origGartBytes) {
    if (sysMemBytes == 0U) {
        return origGartBytes;
    }
    // Target 25% of system memory aligned to 256 MiB, clamped to [1 GiB, 4 GiB].
    uint64_t target = alignDownGran(sysMemBytes / 4U, kGartAlignBytes);
    if (target < kLowUmaGartMinBytes) {
        target = kLowUmaGartMinBytes;
    }
    if (target > kLowUmaGartMaxBytes) {
        target = kLowUmaGartMaxBytes;
    }
    return target > origGartBytes ? target : origGartBytes;
}

inline bool allocateLargeBlocksFallback(void* self, void* elem, uint64_t size, uint64_t align, uint64_t minBlockSize,
                                        uint32_t orig, uint32_t opType, bool onlyNonVisible) {
    auto& st = gVramFallback;
    if (self == nullptr || elem == nullptr || size == 0U || st.fnAllocateMemory == nullptr ||
        st.fnAllocateNonContiguous == nullptr) {
        return false;
    }

    auto hasFree = [&](uint64_t bytes) -> bool {
        return st.fnTotalFreeMemory == nullptr || st.fnTotalFreeMemory(self) >= bytes;
    };

    const uint64_t alignedBytes = alignUpGran(size, kGpuPageSize);
    if (!hasFree(alignedBytes)) {
        __atomic_fetch_add(&st.fail, 1U, __ATOMIC_RELAXED);
        return false;
    }

    const bool lowUma   = __atomic_load_n(&st.lowUmaMode, __ATOMIC_RELAXED);
    const bool deferVis = lowUma && __atomic_load_n(&st.deferVisible, __ATOMIC_RELAXED);

    // Pass 1: contiguous allocation.
    // On Low-UMA (< 1 GiB), defer pool=0 (visible) so scanout/framebuffer stays unfragmented.
    if (st.fnAllocateMemory(self, elem, size, align, 1U, false, orig, opType)) {
        __atomic_fetch_add(&st.contigOk, 1U, __ATOMIC_RELAXED);
        return true;
    }
    if (!onlyNonVisible) {
        if (!deferVis) {
            if (st.fnAllocateMemory(self, elem, size, align, 0U, false, orig, opType)) {
                __atomic_fetch_add(&st.contigOk, 1U, __ATOMIC_RELAXED);
                return true;
            }
        } else {
            __atomic_fetch_add(&st.visibleDefer, 1U, __ATOMIC_RELAXED);
        }
    }

    // Pass 2: chunked non-contiguous allocation across non-visible (1) then full UMA (2).
    // On Low-UMA, fall back to visible (0) only after non-visible chunking fails.
    const uint64_t minGran      = minBlockSize >= kGpuPageSize ? minBlockSize : 0x10000ULL;
    const uint64_t chunkedBytes = size > minGran ? alignUpGran(size, minGran) : alignedBytes;
    if (chunkedBytes > minGran && hasFree(chunkedBytes)) {
        uint64_t maxPow2 = 1ULL;
        uint64_t rem     = chunkedBytes;
        while ((rem & 1ULL) == 0ULL) {
            rem >>= 1U;
            maxPow2 <<= 1U;
        }
        if (rem == 1ULL) {
            maxPow2 >>= 1U;
        }
        const uint64_t candidates[3] = {maxPow2, maxPow2 >> 1U, minGran};
        for (uint64_t chunk : candidates) {
            if (chunk < minGran) {
                continue;
            }
            if (st.fnAllocateNonContiguous(self, elem, chunkedBytes, align, 1U, false, false, chunk, orig, opType)) {
                __atomic_fetch_add(&st.nonContigOk, 1U, __ATOMIC_RELAXED);
                return true;
            }
        }
        if (!onlyNonVisible) {
            if (deferVis && st.fnAllocateMemory(self, elem, size, align, 0U, false, orig, opType)) {
                __atomic_fetch_add(&st.contigOk, 1U, __ATOMIC_RELAXED);
                return true;
            }
            if (st.fnAllocateMemory(self, elem, size, align, 2U, false, orig, opType)) {
                __atomic_fetch_add(&st.fullUmaOk, 1U, __ATOMIC_RELAXED);
                return true;
            }
            for (uint64_t chunk : candidates) {
                if (chunk < minGran) {
                    continue;
                }
                if (st.fnAllocateNonContiguous(self, elem, chunkedBytes, align, 2U, false, false, chunk, orig,
                                               opType)) {
                    __atomic_fetch_add(&st.fullUmaOk, 1U, __ATOMIC_RELAXED);
                    return true;
                }
            }
        }
    } else if (!onlyNonVisible) {
        if (deferVis && st.fnAllocateMemory(self, elem, size, align, 0U, false, orig, opType)) {
            __atomic_fetch_add(&st.contigOk, 1U, __ATOMIC_RELAXED);
            return true;
        }
        if (st.fnAllocateMemory(self, elem, size, align, 2U, false, orig, opType)) {
            __atomic_fetch_add(&st.fullUmaOk, 1U, __ATOMIC_RELAXED);
            return true;
        }
    }

    // Pass 3: fine-grained 16 KB / 4 KB fallback under fragmentation.
    // Strictly honor onlyNonVisible so pool=2 is never used when forbidden.
    const uint64_t fineAlign     = align >= minGran ? align : minGran;
    const uint64_t fineChunks[2] = {0x4000ULL, kGpuPageSize};
    for (uint64_t chunk : fineChunks) {
        if (alignedBytes <= chunk || minBlockSize > chunk) {
            continue;
        }
        const uint64_t reqBytes = alignUpGran(alignedBytes, chunk);
        if (!hasFree(reqBytes)) {
            continue;
        }
        const uint32_t finePools[2] = {1U, 2U};
        for (uint32_t pool : finePools) {
            if (onlyNonVisible && pool != 1U) {
                continue;
            }
            if (st.fnAllocateNonContiguous(self, elem, reqBytes, fineAlign, pool, false, false, chunk, orig, opType)) {
                __atomic_fetch_add(&st.fineOk, 1U, __ATOMIC_RELAXED);
                return true;
            }
        }
    }

    __atomic_fetch_add(&st.fail, 1U, __ATOMIC_RELAXED);
    return false;
}

} // namespace TurboAPU::VegaGfx9::X5000Memory
