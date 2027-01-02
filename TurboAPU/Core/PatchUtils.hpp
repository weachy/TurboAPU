//
//  PatchUtils.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Headers/kern_patcher.hpp>
#include <stddef.h>
#include <stdint.h>

namespace TurboAPU::PatchUtils {

mach_vm_address_t solveSymbolSafe(KernelPatcher& patcher, size_t id, const char* symbol);

bool routeSymbolSafe(KernelPatcher& patcher, size_t id, const char* symbol, mach_vm_address_t replacement,
                     mach_vm_address_t& org, mach_vm_address_t slide = 0, size_t size = 0, bool longRoute = true);

const uint8_t* findPattern(const uint8_t* haystack, size_t haystackLen, const uint8_t* pattern, const uint8_t* mask,
                           size_t patternLen);

/**
 * @brief Finds a single unique masked byte-pattern match within a buffer.
 *
 * @param[in] haystack    Base pointer of the memory region to scan.
 * @param[in] haystackLen Length of the region in bytes.
 * @param[in] pattern     Expected byte sequence.
 * @param[in] mask        Optional bitmask of length patternLen, or nullptr for exact match.
 * @param[in] patternLen  Length of pattern (and mask, if non-null) in bytes.
 *
 * @return Pointer to the sole match in haystack, or nullptr if absent or matched more than once.
 */
const uint8_t* findUniquePattern(const uint8_t* haystack, size_t haystackLen, const uint8_t* pattern,
                                 const uint8_t* mask, size_t patternLen);

bool patchBytesSafe(void* target, const uint8_t* replacement, const uint8_t* mask, size_t len);

size_t findAndPatchPattern(mach_vm_address_t base, size_t regionSize, const uint8_t* pattern, const uint8_t* mask,
                           const uint8_t* replacement, const uint8_t* replMask, size_t len, size_t maxMatches = 1);

mach_vm_address_t solveSymbolOrPattern(KernelPatcher& patcher, size_t id, const char* symbol, mach_vm_address_t slide,
                                       size_t size, const uint8_t* pattern, const uint8_t* mask, size_t len);

mach_vm_address_t solveCallTarget(mach_vm_address_t base, size_t regionSize, const uint8_t* callPattern,
                                  const uint8_t* mask, size_t patternLen, size_t callInstOffset);

} // namespace TurboAPU::PatchUtils
