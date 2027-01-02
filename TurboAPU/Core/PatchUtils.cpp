//
//  PatchUtils.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Core/PatchUtils.hpp>
#include <Core/PatternMatch.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>

namespace TurboAPU::PatchUtils {

mach_vm_address_t solveSymbolSafe(KernelPatcher& patcher, size_t id, const char* symbol) {
    if (symbol == nullptr) {
        return 0;
    }
    const auto addr = patcher.solveSymbol(id, symbol);
    if (addr == 0) {
        DBGLOG("TurboAPU", "Symbol not found: %s (err=%d)", symbol, static_cast<int>(patcher.getError()));
        patcher.clearError();
    }
    return addr;
}

bool routeSymbolSafe(KernelPatcher& patcher, size_t id, const char* symbol, mach_vm_address_t replacement,
                     mach_vm_address_t& org, mach_vm_address_t slide, size_t size, bool longRoute) {
    if (symbol == nullptr) {
        return false;
    }
    KernelPatcher::RouteRequest req {symbol, replacement, org};
    const bool ok = longRoute ? patcher.routeMultipleLong(id, &req, 1, slide, size)
                              : patcher.routeMultiple(id, &req, 1, slide, size);
    if (!ok) {
        SYSLOG("TurboAPU", "Failed to route %s (err=%d), degrading gracefully", symbol,
               static_cast<int>(patcher.getError()));
        patcher.clearError();
    }
    return ok;
}

const uint8_t* findPattern(const uint8_t* haystack, size_t haystackLen, const uint8_t* pattern, const uint8_t* mask,
                           size_t patternLen) {
    return PatternMatch::findPattern(haystack, haystackLen, pattern, mask, patternLen);
}

const uint8_t* findUniquePattern(const uint8_t* haystack, size_t haystackLen, const uint8_t* pattern,
                                 const uint8_t* mask, size_t patternLen) {
    if (haystack == nullptr || pattern == nullptr || patternLen == 0 || haystackLen < patternLen) {
        return nullptr;
    }
    const auto* hit = findPattern(haystack, haystackLen, pattern, mask, patternLen);
    if (hit == nullptr) {
        return nullptr;
    }
    const size_t nextOffset = static_cast<size_t>(hit - haystack) + 1U;
    if (nextOffset <= haystackLen - patternLen &&
        findPattern(haystack + nextOffset, haystackLen - nextOffset, pattern, mask, patternLen) != nullptr) {
        return nullptr;
    }
    return hit;
}

bool patchBytesSafe(void* target, const uint8_t* replacement, const uint8_t* mask, size_t len) {
    if (target == nullptr || replacement == nullptr || len == 0) {
        return false;
    }
    if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS) {
        return false;
    }
    auto* dst = reinterpret_cast<uint8_t*>(target);
    for (size_t i = 0; i < len; ++i) {
        if (mask != nullptr) {
            dst[i] = static_cast<uint8_t>((dst[i] & ~mask[i]) | (replacement[i] & mask[i]));
        } else {
            dst[i] = replacement[i];
        }
    }
    MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
    return true;
}

size_t findAndPatchPattern(mach_vm_address_t base, size_t regionSize, const uint8_t* pattern, const uint8_t* mask,
                           const uint8_t* replacement, const uint8_t* replMask, size_t len, size_t maxMatches) {
    if (base == 0 || regionSize < len || pattern == nullptr || replacement == nullptr || len == 0) {
        return 0;
    }
    size_t patched = 0;
    size_t offset  = 0;
    while (offset + len <= regionSize && (maxMatches == 0 || patched < maxMatches)) {
        const auto* hit = findPattern(reinterpret_cast<const uint8_t*>(base + offset), regionSize - offset, pattern,
                                      mask, len);
        if (hit == nullptr) {
            break;
        }
        if (!patchBytesSafe(const_cast<uint8_t*>(hit), replacement, replMask, len)) {
            break;
        }
        ++patched;
        offset = static_cast<size_t>(reinterpret_cast<mach_vm_address_t>(hit) - base) + len;
    }
    return patched;
}

mach_vm_address_t solveSymbolOrPattern(KernelPatcher& patcher, size_t id, const char* symbol, mach_vm_address_t slide,
                                       size_t size, const uint8_t* pattern, const uint8_t* mask, size_t len) {
    if (symbol != nullptr) {
        const auto addr = patcher.solveSymbol(id, symbol, slide, size);
        if (addr != 0) {
            return addr;
        }
        patcher.clearError();
    }
    if (slide != 0 && size >= len && pattern != nullptr && len > 0) {
        const auto* hit = findPattern(reinterpret_cast<const uint8_t*>(slide), size, pattern, mask, len);
        if (hit != nullptr) {
            return reinterpret_cast<mach_vm_address_t>(hit);
        }
    }
    return 0;
}

mach_vm_address_t solveCallTarget(mach_vm_address_t base, size_t regionSize, const uint8_t* callPattern,
                                  const uint8_t* mask, size_t patternLen, size_t callInstOffset) {
    if (base == 0 || regionSize < patternLen || callPattern == nullptr || callInstOffset >= patternLen) {
        return 0;
    }
    const auto* region = reinterpret_cast<const uint8_t*>(base);
    const auto* hit    = findPattern(region, regionSize, callPattern, mask, patternLen);
    if (hit == nullptr) {
        return 0;
    }
    const size_t hitOffset = static_cast<size_t>(hit - region);
    if (hitOffset + callInstOffset + 5 > regionSize) {
        return 0;
    }
    if (hit[callInstOffset] != 0xE8 && hit[callInstOffset] != 0xE9) {
        return 0;
    }
    int32_t rel = 0;
    memcpy(&rel, hit + callInstOffset + 1, sizeof(rel));
    return reinterpret_cast<mach_vm_address_t>(hit) + callInstOffset + 5 +
           static_cast<mach_vm_address_t>(static_cast<int64_t>(rel));
}

} // namespace TurboAPU::PatchUtils
