//
//  PatternMatch.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace TurboAPU::PatternMatch {

/**
 * Mask semantics: `mask` is a per-byte bitmask, not a wildcard flag.
 * A byte matches when `(haystack[i + j] & mask[j]) == (pattern[j] & mask[j])`.
 *
 * This is deliberately identical to the merge performed by
 * `PatchUtils::patchBytesSafe` (`(dst & ~mask) | (replacement & mask)`), so any
 * site located by this search can be rewritten in place with the same mask
 * without the two disagreeing. `0x00` therefore means "don't care" and `0xFF`
 * means "exact", but partial masks such as `0xF0` are also expressible — which
 * several instruction signatures rely on to wildcard a register nibble.
 *
 * Treating every non-zero mask byte as an exact match (the previous behaviour)
 * made every partial-mask signature unmatchable, silently disabling the patch.
 */
inline bool byteMatches(uint8_t value, uint8_t expected, uint8_t mask) {
    return (value & mask) == (expected & mask);
}

inline const uint8_t* findPattern(const uint8_t* haystack, size_t haystackLen, const uint8_t* pattern,
                                  const uint8_t* mask, size_t patternLen) {
    if (haystack == nullptr || pattern == nullptr || patternLen == 0 || haystackLen < patternLen) {
        return nullptr;
    }
    const size_t limit = haystackLen - patternLen;
    for (size_t i = 0; i <= limit; ++i) {
        bool matched = true;
        for (size_t j = 0; j < patternLen; ++j) {
            const uint8_t m = mask != nullptr ? mask[j] : 0xFFU;
            if (m == 0x00U) {
                continue;
            }
            if (m == 0xFFU) {
                if (haystack[i + j] != pattern[j]) {
                    matched = false;
                    break;
                }
            } else if (!byteMatches(haystack[i + j], pattern[j], m)) {
                matched = false;
                break;
            }
        }
        if (matched) {
            return haystack + i;
        }
    }
    return nullptr;
}

/**
 * Anchor-prescreened pattern search for 4KB UBC code pages.
 * Checks the single non-wildcard anchor byte at `anchorOffset` first before
 * entering the full mask loop, eliminating ~90-95% of inner-loop iterations.
 *
 * The prescreen honours the same bitmask semantics as `findPattern`; when the
 * anchor byte is itself partially masked the comparison is masked too, so the
 * prescreen can never reject a candidate the full loop would have accepted.
 */
inline const uint8_t* findAnchored(const uint8_t* haystack, size_t haystackLen, const uint8_t* pattern,
                                   const uint8_t* mask, size_t patternLen, size_t anchorOffset) {
    if (haystack == nullptr || pattern == nullptr || patternLen == 0 || haystackLen < patternLen ||
        anchorOffset >= patternLen) {
        return nullptr;
    }
    const uint8_t anchorMask = mask != nullptr ? mask[anchorOffset] : 0xFFU;
    const uint8_t anchor     = static_cast<uint8_t>(pattern[anchorOffset] & anchorMask);
    const size_t limit       = haystackLen - patternLen;
    for (size_t i = 0; i <= limit; ++i) {
        if (!byteMatches(haystack[i + anchorOffset], anchor, anchorMask)) {
            continue;
        }
        bool matched = true;
        for (size_t j = 0; j < patternLen; ++j) {
            const uint8_t m = mask != nullptr ? mask[j] : 0xFFU;
            if (m == 0x00U) {
                continue;
            }
            if (m == 0xFFU) {
                if (haystack[i + j] != pattern[j]) {
                    matched = false;
                    break;
                }
            } else if (!byteMatches(haystack[i + j], pattern[j], m)) {
                matched = false;
                break;
            }
        }
        if (matched) {
            return haystack + i;
        }
    }
    return nullptr;
}

} // namespace TurboAPU::PatternMatch
