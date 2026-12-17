//
//  test_pattern_match.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Core/PatternMatch.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>

using TurboAPU::PatternMatch::byteMatches;
using TurboAPU::PatternMatch::findAnchored;
using TurboAPU::PatternMatch::findPattern;

int main() {
    const uint8_t buf[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0xB8, 0x12, 0x34, 0x00, 0x00, 0x5D, 0xC3};

    // Exact match
    const uint8_t pat1[] = {0x48, 0x89, 0xE5};
    assert(findPattern(buf, sizeof(buf), pat1, nullptr, sizeof(pat1)) == buf + 1);

    // Wildcard mask match
    const uint8_t pat2[]  = {0xB8, 0x00, 0x00, 0x00, 0x00, 0x5D};
    const uint8_t mask2[] = {0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF};
    assert(findPattern(buf, sizeof(buf), pat2, mask2, sizeof(pat2)) == buf + 6);

    // Non-match
    const uint8_t pat3[] = {0x90, 0x90, 0x90};
    assert(findPattern(buf, sizeof(buf), pat3, nullptr, sizeof(pat3)) == nullptr);

    // Boundary & null checks
    assert(findPattern(nullptr, sizeof(buf), pat1, nullptr, sizeof(pat1)) == nullptr);
    assert(findPattern(buf, sizeof(buf), nullptr, nullptr, sizeof(pat1)) == nullptr);
    assert(findPattern(buf, sizeof(buf), pat1, nullptr, 0) == nullptr);
    assert(findPattern(buf, 2, pat1, nullptr, sizeof(pat1)) == nullptr);

    // Anchor-prescreened search
    assert(findAnchored(buf, sizeof(buf), pat2, mask2, sizeof(pat2), 5) == buf + 6);
    assert(findAnchored(buf, sizeof(buf), pat3, nullptr, sizeof(pat3), 0) == nullptr);
    assert(findAnchored(buf, sizeof(buf), pat1, nullptr, sizeof(pat1), 99) == nullptr);

    // --- Partial (nibble) masks ---------------------------------------------
    // The mask is a bitmask, not a wildcard flag: a byte matches when
    // (haystack & mask) == (pattern & mask). Treating every non-zero mask byte
    // as an exact match makes every partial-mask signature unmatchable.
    //
    // Modelled on the real SDMA single-engine signature:
    //   kSdmaOrig {40 83 F0 02} / kSdmaMask {F0 FF F0 FF}
    // which is meant to describe `4? 83 F? 02`; the instruction that actually
    // ships in AMDRadeonX5000 is `40 83 F8 02` (cmp eax, 2).
    const uint8_t sdmaOrig[] = {0x40, 0x83, 0xF0, 0x02};
    const uint8_t sdmaMask[] = {0xF0, 0xFF, 0xF0, 0xFF};
    const uint8_t sdmaSite[] = {0x55, 0x48, 0x40, 0x83, 0xF8, 0x02, 0xC3};
    assert(findPattern(sdmaSite, sizeof(sdmaSite), sdmaOrig, sdmaMask, sizeof(sdmaOrig)) == sdmaSite + 2);

    // A byte whose *masked* bits differ must still be rejected: 0x50 has high
    // nibble 5, and the mask pins it to 4.
    const uint8_t wrongRex[] = {0x55, 0x48, 0x50, 0x83, 0xF8, 0x02, 0xC3};
    assert(findPattern(wrongRex, sizeof(wrongRex), sdmaOrig, sdmaMask, sizeof(sdmaOrig)) == nullptr);

    // findAnchored must agree with findPattern even when the anchor byte is
    // itself partially masked (offset 2 is the 0xF0-masked modrm byte).
    assert(findAnchored(sdmaSite, sizeof(sdmaSite), sdmaOrig, sdmaMask, sizeof(sdmaOrig), 2) == sdmaSite + 2);
    assert(findAnchored(wrongRex, sizeof(wrongRex), sdmaOrig, sdmaMask, sizeof(sdmaOrig), 2) == nullptr);

    // Contract with PatchUtils::patchBytesSafe: a site located with `mask` can
    // be rewritten in place with the same `mask`, and the result then compares
    // equal to the replacement under that mask.
    uint8_t dst[4];
    std::memcpy(dst, sdmaSite + 2, sizeof(dst));
    const uint8_t repl[] = {0x40, 0x83, 0xF0, 0x01};
    for (size_t i = 0; i < sizeof(dst); ++i) {
        dst[i] = static_cast<uint8_t>((dst[i] & ~sdmaMask[i]) | (repl[i] & sdmaMask[i]));
    }
    for (size_t i = 0; i < sizeof(dst); ++i) {
        assert(byteMatches(dst[i], repl[i], sdmaMask[i]));
    }
    // Only the masked nibble changed; the untouched low nibble survives.
    assert(dst[2] == 0xF8 && dst[3] == 0x01);

    std::printf("All TurboAPU PatternMatch tests passed.\n");
    return 0;
}
