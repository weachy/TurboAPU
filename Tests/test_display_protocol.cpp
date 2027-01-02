//
//  test_display_protocol.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/DisplayX6000.hpp>
#include <Subsystems/Display/DisplayProtocol.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace TurboAPU;
using namespace TurboAPU::VegaGfx9;

namespace {

void finalizeEdidChecksum(uint8_t* block) {
    block[127] = static_cast<uint8_t>(0U - Subsystems::Display::edidByteSum(block, 127U));
}

void initBaseEdid(uint8_t* edid, uint8_t extCount) {
    std::memset(edid, 0, 128U);
    edid[0]   = 0x00U;
    edid[1]   = 0xFFU;
    edid[2]   = 0xFFU;
    edid[3]   = 0xFFU;
    edid[4]   = 0xFFU;
    edid[5]   = 0xFFU;
    edid[6]   = 0xFFU;
    edid[7]   = 0x00U;
    edid[126] = extCount;
    finalizeEdidChecksum(edid);
}

void fillSampleType1Timing(uint8_t* dst) {
    // Generic 2560x1600@165Hz DisplayID 1.3 Type I detailed timing payload (20 bytes).
    static constexpr uint8_t kTiming[20] = {
        0xAC, 0x2F, 0x01, 0x85, 0xFF, 0x09, 0x9F, 0x00, 0x2F, 0x00,
        0x1F, 0x00, 0x3F, 0x06, 0x83, 0x00, 0x02, 0x00, 0x05, 0x00,
    };
    std::memcpy(dst, kTiming, sizeof(kTiming));
}

void testDisplayId13Repair() {
    // 1. Malformed single-block DisplayID 1.3 (over-declared length 0x79, stray byte 0x87, bad checksums).
    uint8_t edid[384] {};
    initBaseEdid(edid, 2U);

    // Block 1: CTA-861 extension with Colorimetry (0x05) + HDR Static Metadata (0x06, CV=0x6A -> ~497 nits).
    uint8_t* cta = edid + 128U;
    cta[0]       = 0x02U;
    cta[1]       = 0x03U;
    cta[2]       = 0x0FU; // dtdOffset = 15 (bytes 4..14)
    cta[4]       = 0xE3U; // Extended tag, len 3
    cta[5]       = 0x05U; // Colorimetry
    cta[6]       = 0x80U;
    cta[7]       = 0x00U;
    cta[8]       = 0xE6U; // Extended tag, len 6
    cta[9]       = 0x06U; // HDR Static Metadata
    cta[10]      = 0x05U; // EOTF
    cta[11]      = 0x01U; // Static Metadata Type 1
    cta[12]      = 0x6AU; // Desired Content Max Luminance CV = 106
    cta[13]      = 0x6AU;
    cta[14]      = 0x24U;
    finalizeEdidChecksum(cta);

    // Block 2: Malformed DisplayID 1.3 extension (over-declared length 0x79, two stray 0x87 bytes, bad checksums).
    uint8_t* did = edid + 256U;
    did[0]       = 0x70U;
    did[1]       = 0x13U;
    did[2]       = 0x79U; // Declared 121 bytes instead of 23
    did[3]       = 0x00U;
    did[4]       = 0x00U;
    did[5]       = 0x03U; // Type I Timing
    did[6]       = 0x01U;
    did[7]       = 0x14U; // 20 bytes
    fillSampleType1Timing(did + 8U);
    did[112] = 0x87U; // Stray non-zero padding byte 1
    did[114] = 0x87U; // Stray non-zero padding byte 2
    did[126] = 0x37U; // Obsolete inner checksum
    did[127] = 0x90U; // Outer checksum

    uint8_t ctaBefore[128] {};
    std::memcpy(ctaBefore, cta, sizeof(ctaBefore));

    assert(repairEdidDisplayId13(edid, sizeof(edid)));
    assert(did[2] == 0x17U);
    assert(did[28] == 0x99U);
    assert(did[112] == 0x00U);
    assert(did[114] == 0x00U);
    assert(did[126] == 0x00U);
    assert(did[127] == 0x90U);
    assert(Subsystems::Display::edidByteSum(did + 1U, 28U) == 0U);
    assert(Subsystems::Display::edidByteSum(did, 128U) == 0U);
    // CTA-861 block must remain byte-identical.
    assert(std::memcmp(cta, ctaBefore, sizeof(ctaBefore)) == 0);
    // Idempotence: already-repaired EDID must be a strict no-op.
    assert(!repairEdidDisplayId13(edid, sizeof(edid)));

    // 2. Valid multi-block DisplayID 1.3 must remain completely untouched.
    uint8_t multi[256] {};
    initBaseEdid(multi, 1U);
    uint8_t* m = multi + 128U;
    m[0]       = 0x70U;
    m[1]       = 0x13U;
    m[2]       = 30U; // Block 1 (23B) + Block 2 (7B)
    m[5]       = 0x03U;
    m[6]       = 0x01U;
    m[7]       = 0x14U;
    fillSampleType1Timing(m + 8U);
    m[28]      = 0x0FU; // Display Interface Data Block (len 4)
    m[29]      = 0x00U;
    m[30]      = 0x04U;
    m[31]      = 0x11U;
    m[32]      = 0x22U;
    m[33]      = 0x33U;
    m[34]      = 0x44U;
    m[35]      = static_cast<uint8_t>(0U - Subsystems::Display::edidByteSum(m + 1U, 34U));
    finalizeEdidChecksum(m);

    uint8_t multiCopy[256] {};
    std::memcpy(multiCopy, multi, sizeof(multi));
    assert(!repairEdidDisplayId13(multi, sizeof(multi)));
    assert(std::memcmp(multi, multiCopy, sizeof(multi)) == 0);

    // 3. Multi-block DisplayID 1.3 with ONLY a corrupted inner/outer checksum: preserves BOTH blocks.
    m[35] ^= 0x55U;
    assert(repairEdidDisplayId13(multi, sizeof(multi)));
    assert(m[2] == 30U);
    assert(m[28] == 0x0FU && m[31] == 0x11U && m[34] == 0x44U);
    assert(Subsystems::Display::edidByteSum(m + 1U, 35U) == 0U);
    assert(Subsystems::Display::edidByteSum(m, 128U) == 0U);

    // 4. DisplayID 2.0 (rev 0x20) and multi-section DisplayID 1.3 (extCount != 0) must be left untouched.
    uint8_t v20[256] {};
    initBaseEdid(v20, 1U);
    v20[128] = 0x70U;
    v20[129] = 0x20U;
    v20[130] = 0x10U;
    assert(!repairEdidDisplayId13(v20, sizeof(v20)));

    uint8_t multiSec[256] {};
    initBaseEdid(multiSec, 1U);
    multiSec[128] = 0x70U;
    multiSec[129] = 0x13U;
    multiSec[130] = 0x17U;
    multiSec[132] = 0x01U; // extCount = 1
    assert(!repairEdidDisplayId13(multiSec, sizeof(multiSec)));

    // 5. Valid zero-padded DisplayID 1.2 & 1.3 with good checksums must remain untouched.
    uint8_t zeroPadded[256] {};
    initBaseEdid(zeroPadded, 1U);
    uint8_t* zp = zeroPadded + 128U;
    zp[0] = 0x70U;
    zp[1] = 0x12U;
    zp[2] = 0x79U; // Declared 121B, valid 23B block + clean zero padding + valid checksums
    zp[5] = 0x03U;
    zp[6] = 0x01U;
    zp[7] = 0x14U;
    fillSampleType1Timing(zp + 8U);
    zp[5 + 0x79] = static_cast<uint8_t>(0U - Subsystems::Display::edidByteSum(zp + 1U, 0x7DU));
    finalizeEdidChecksum(zp);
    uint8_t zpCopy[256] {};
    std::memcpy(zpCopy, zeroPadded, sizeof(zeroPadded));
    assert(!repairEdidDisplayId13(zeroPadded, sizeof(zeroPadded)));
    assert(std::memcmp(zeroPadded, zpCopy, sizeof(zeroPadded)) == 0);

    // 6. Trailing non-zero byte after declaredEnd triggers repair.
    zp[1] = 0x13U;
    zp[2] = 0x40U;
    zp[5 + 0x40] = static_cast<uint8_t>(0U - Subsystems::Display::edidByteSum(zp + 1U, 0x44U));
    zp[5 + 0x79] = 0x00U;
    finalizeEdidChecksum(zp);
    assert(!repairEdidDisplayId13(zeroPadded, sizeof(zeroPadded)));
    zp[100] = 0x42U;
    assert(repairEdidDisplayId13(zeroPadded, sizeof(zeroPadded)));
    assert(zp[2] == 0x17U && zp[100] == 0x00U);
    assert(Subsystems::Display::edidByteSum(zp + 1U, 28U) == 0U);
    assert(Subsystems::Display::edidByteSum(zp, 128U) == 0U);

    // 7. Invalid declaredLen (0x00 / 0xFF) with valid zero-terminated block is repaired.
    uint8_t badLen[256] {};
    initBaseEdid(badLen, 1U);
    uint8_t* bl = badLen + 128U;
    bl[0] = 0x70U;
    bl[1] = 0x13U;
    bl[2] = 0xFFU;
    bl[5] = 0x00U; // Product ID data block (tag 0x00, len 12)
    bl[6] = 0x00U;
    bl[7] = 0x0CU;
    for (size_t i = 0; i < 12U; ++i) {
        bl[8U + i] = static_cast<uint8_t>(0x30U + i);
    }
    assert(repairEdidDisplayId13(badLen, sizeof(badLen)));
    assert(bl[2] == 15U);
    assert(Subsystems::Display::edidByteSum(bl + 1U, 20U) == 0U);
    assert(Subsystems::Display::edidByteSum(bl, 128U) == 0U);

    // 8. Invalid Type I timing stride (len 19 instead of multiple of 20) fails closed.
    uint8_t badStride[256] {};
    initBaseEdid(badStride, 1U);
    badStride[128] = 0x70U;
    badStride[129] = 0x13U;
    badStride[130] = 0x16U;
    badStride[133] = 0x03U;
    badStride[134] = 0x01U;
    badStride[135] = 0x13U;
    assert(!repairEdidDisplayId13(badStride, sizeof(badStride)));

    // 9. Invalid/truncated buffers must fail safely.
    assert(!repairEdidDisplayId13(nullptr, 256U));
    assert(!repairEdidDisplayId13(edid, 100U));
    assert(!repairEdidDisplayId13(edid, 640U));
}

void testCta861Luminance() {
    assert(cta861CodeToMillinits(0U) == 0U);
    assert(cta861CodeToMillinits(1U) == 100000U); // Clamped to kMinHdrLuminanceMn
    assert(cta861CodeToMillinits(32U) == 100000U);
    assert(cta861CodeToMillinits(96U) == 400000U);
    assert(cta861CodeToMillinits(106U) == 496741U);
    assert(cta861CodeToMillinits(128U) == 800000U);
    assert(cta861CodeToMillinits(255U) == 10000000U); // Clamped to kMaxHdrLuminanceMn

    uint8_t edid[256] {};
    initBaseEdid(edid, 1U);
    uint8_t* cta = edid + 128U;
    cta[0]       = 0x02U;
    cta[1]       = 0x03U;
    cta[2]       = 0x0BU; // 7 bytes of data blocks (4..10)
    cta[4]       = 0xE6U;
    cta[5]       = 0x06U;
    cta[6]       = 0x05U;
    cta[7]       = 0x01U;
    cta[8]       = 0x6AU;
    cta[9]       = 0x6AU;
    cta[10]      = 0x24U;
    finalizeEdidChecksum(cta);
    assert(parseCta861MaxLuminanceMillinits(edid, sizeof(edid)) == 496741U);

    // Corrupted CTA-861 checksum must be rejected.
    cta[127] ^= 0xFFU;
    assert(parseCta861MaxLuminanceMillinits(edid, sizeof(edid)) == 0U);
    finalizeEdidChecksum(cta);

    // Short HDR Static Metadata block (blkLen == 3, no luminance byte) returns 0.
    cta[2] = 0x08U;
    cta[4] = 0xE3U;
    finalizeEdidChecksum(cta);
    assert(parseCta861MaxLuminanceMillinits(edid, sizeof(edid)) == 0U);

    // Missing HDR block returns 0.
    cta[2] = 0x04U;
    finalizeEdidChecksum(cta);
    assert(parseCta861MaxLuminanceMillinits(edid, sizeof(edid)) == 0U);
}

void testEdpRateTableAndNormalization() {
    // 1.62, 2.16 (non-standard), 2.70, 3.24 (non-standard), 5.40, 8.10 Gbps, terminated by 0x0000.
    const uint8_t tableHbr3[16] = {
        0xA4, 0x1F, // 8100 (RBR)
        0x30, 0x2A, // 10800 (2.16G non-standard)
        0xBC, 0x34, // 13500 (HBR)
        0x48, 0x3F, // 16200 (3.24G non-standard)
        0x78, 0x69, // 27000 (HBR2)
        0x34, 0x9E, // 40500 (HBR3)
        0x00, 0x00,
        0x00, 0x00,
    };
    const auto dcn21Max = getDcnLinkPolicy(DcnVersion::Dcn21).maxLinkRateKhz;
    const auto dcn10Max = getDcnLinkPolicy(DcnVersion::Dcn10).maxLinkRateKhz;
    assert(selectEdpMaxStandardLinkRate(0x03U, tableHbr3, sizeof(tableHbr3), dcn21Max) == kDpcdRateHbr3);
    assert(selectEdpMaxStandardLinkRate(0x03U, tableHbr3, sizeof(tableHbr3), dcn10Max) == kDpcdRateHbr2);
    // eDP < 1.4 rejected.
    assert(selectEdpMaxStandardLinkRate(0x02U, tableHbr3, sizeof(tableHbr3), dcn21Max) == 0U);

    // Non-standard-only table must never round up or down.
    const uint8_t nonStdOnly[16] = {
        0x30, 0x2A, // 10800 (2.16G)
        0x60, 0x54, // 21600 (4.32G)
        0xD6, 0x83, // 33750 (6.75G)
        0x00, 0x00,
    };
    assert(selectEdpMaxStandardLinkRate(0x04U, nonStdOnly, sizeof(nonStdOnly), dcn21Max) == 0U);

    // Entries after 0x0000 terminator must be ignored.
    uint8_t terminated[16] {};
    terminated[0] = 0x78U;
    terminated[1] = 0x69U; // 27000 (HBR2)
    terminated[4] = 0x34U;
    terminated[5] = 0x9EU; // 40500 after zero terminator -> ignored
    assert(selectEdpMaxStandardLinkRate(0x04U, terminated, sizeof(terminated), dcn21Max) == kDpcdRateHbr2);

    // Full base (0x0000) and extended (0x2200) receiver caps normalization.
    uint8_t caps[16] {0x14U, 0x00U, 0xC4U};
    assert(normalizeEdpReceiverCaps(0x0000U, caps, sizeof(caps), kDpcdRateHbr3));
    assert(caps[1] == kDpcdRateHbr3);
    // Non-zero MAX_LINK_RATE must never be overwritten.
    assert(!normalizeEdpReceiverCaps(0x0000U, caps, sizeof(caps), kDpcdRateHbr2));
    assert(caps[1] == kDpcdRateHbr3);

    // Partial single-byte read at 0x2201.
    uint8_t extByte[1] {0x00U};
    assert(normalizeEdpReceiverCaps(0x2201U, extByte, sizeof(extByte), kDpcdRateHbr3));
    assert(extByte[0] == kDpcdRateHbr3);

    // DPCD rev < 0x12 rejected; eDP 1.4 sink reporting DPCD rev 0x12 is allowed.
    uint8_t oldCaps[3] {0x11U, 0x00U, 0x84U};
    assert(!normalizeEdpReceiverCaps(0x0000U, oldCaps, sizeof(oldCaps), kDpcdRateHbr2));
    uint8_t rev12Caps[3] {0x12U, 0x00U, 0x84U};
    assert(normalizeEdpReceiverCaps(0x0000U, rev12Caps, sizeof(rev12Caps), kDpcdRateHbr2, /*onlyPreDpcd13=*/true));
    assert(rev12Caps[1] == kDpcdRateHbr2);
    // DAL path (onlyPreDpcd13=true) preserves DPCD_REV >= 0x13 so Apple's read_edp_cap parses 0x0010 natively.
    uint8_t rev14Caps[3] {0x14U, 0x00U, 0x84U};
    assert(!normalizeEdpReceiverCaps(0x0000U, rev14Caps, sizeof(rev14Caps), kDpcdRateHbr3, /*onlyPreDpcd13=*/true));
    assert(rev14Caps[1] == 0x00U);
    assert(normalizeEdpReceiverCaps(0x0000U, rev14Caps, sizeof(rev14Caps), kDpcdRateHbr3, /*onlyPreDpcd13=*/false));
    assert(rev14Caps[1] == kDpcdRateHbr3);
    uint8_t zeroLanes[3] {0x14U, 0x00U, 0x80U};
    assert(!normalizeEdpReceiverCaps(0x0000U, zeroLanes, sizeof(zeroLanes), kDpcdRateHbr2));
    // 2-lane eDP panel is allowed (no hardcoded 4-lane requirement).
    uint8_t twoLanes[3] {0x14U, 0x00U, 0x82U};
    assert(normalizeEdpReceiverCaps(0x2200U, twoLanes, sizeof(twoLanes), kDpcdRateHbr2));
    assert(twoLanes[1] == kDpcdRateHbr2);
}

void testVesaDpcdBacklight() {
    // 8-bit 2-byte mode with AUX frequency cap (0x701=0x9B, 0x702=0xA7, 0x721=0x0A, 0x724=0x08).
    const uint8_t cap2bFreq[2] {0x9BU, 0xA7U};
    const uint8_t ctrl8b[6] {0x0AU, 0x00U, 0x5DU, 0x08U, 0x08U, 0x10U};
    const auto parsed2b8 = parseEdpDpcdBacklightCaps(cap2bFreq, ctrl8b);
    assert(parsed2b8.supported && parsed2b8.twoBytes && parsed2b8.bitCount == 8U && parsed2b8.maxHardwareLevel == 255U);

    // 16-bit 2-byte mode.
    const uint8_t ctrl16b[6] {0x02U, 0x00U, 0x00U, 0x10U, 0x08U, 0x10U};
    const auto parsed2b16 = parseEdpDpcdBacklightCaps(cap2bFreq, ctrl16b);
    assert(parsed2b16.supported && parsed2b16.twoBytes && parsed2b16.bitCount == 16U &&
           parsed2b16.maxHardwareLevel == 65535U);

    // 8-bit 1-byte mode.
    const uint8_t cap1bNoFreq[2] {0x01U, 0x02U};
    const auto parsed1b8 = parseEdpDpcdBacklightCaps(cap1bNoFreq, ctrl8b);
    assert(parsed1b8.supported && !parsed1b8.twoBytes && parsed1b8.bitCount == 8U &&
           parsed1b8.maxHardwareLevel == 255U);

    // Fixed-frequency TCON (FREQ_AUX_SET_CAP == 0) with 0x724 == 0 defaults to register width (8-bit or 16-bit).
    const uint8_t cap2bNoFreq[2] {0x01U, 0x06U};
    const uint8_t ctrlZero[6] {0x02U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
    const auto fixed1b = parseEdpDpcdBacklightCaps(cap1bNoFreq, ctrlZero);
    assert(fixed1b.supported && !fixed1b.twoBytes && fixed1b.bitCount == 8U && fixed1b.maxHardwareLevel == 255U);
    const auto fixed2b = parseEdpDpcdBacklightCaps(cap2bNoFreq, ctrlZero);
    assert(fixed2b.supported && fixed2b.twoBytes && fixed2b.bitCount == 16U && fixed2b.maxHardwareLevel == 65535U);

    // VESA eDP 1.4b section 3.3.10.2: FREQ_AUX_SET_CAP == 1 with 0x724 == 0 falls back to CAP_MIN (0x725).
    const uint8_t ctrlCapMin[6] {0x02U, 0x00U, 0x00U, 0x00U, 0x0CU, 0x10U};
    const auto fromCapMin = parseEdpDpcdBacklightCaps(cap2bFreq, ctrlCapMin);
    assert(fromCapMin.supported && fromCapMin.twoBytes && fromCapMin.bitCount == 12U &&
           fromCapMin.maxHardwareLevel == 4095U);

    // Invalid bit counts (0 with FREQ_AUX_SET_CAP & CAP_MIN=0, 9 in 1-byte mode, 17 in 2-byte mode) rejected.
    const uint8_t ctrl9[6] {0x02U, 0x00U, 0x00U, 0x09U, 0x00U, 0x00U};
    const uint8_t ctrl17[6] {0x02U, 0x00U, 0x00U, 0x11U, 0x00U, 0x00U};
    assert(!parseEdpDpcdBacklightCaps(cap2bFreq, ctrlZero).supported);
    assert(!parseEdpDpcdBacklightCaps(cap1bNoFreq, ctrl9).supported);
    assert(!parseEdpDpcdBacklightCaps(cap2bFreq, ctrl17).supported);

    // Non-DPCD control mode (PWM pin = 0x00) or missing cap bits rejected.
    const uint8_t ctrlPwm[6] {0x00U, 0x00U, 0x00U, 0x08U, 0x08U, 0x10U};
    const uint8_t noTcon[2] {0x00U, 0x06U};
    const uint8_t noAuxSet[2] {0x01U, 0x05U};
    assert(!parseEdpDpcdBacklightCaps(cap2bFreq, ctrlPwm).supported);
    assert(!parseEdpDpcdBacklightCaps(noTcon, ctrl8b).supported);
    assert(!parseEdpDpcdBacklightCaps(noAuxSet, ctrl8b).supported);

    // LCD scaling (default floorPercent == 0): 0% turns backlight off, bar 1 (>0) maps to >= 1.
    assert(scaleBacklightWithFloor(0U, 1024U, 255U) == 0U);
    assert(scaleBacklightWithFloor(0U, 65403U, 65535U) == 0U);
    assert(scaleBacklightWithFloor(0U, 65403U, 496741U) == 0U);
    assert(scaleBacklightWithFloor(255U, 65403U, 255U) == 1U); // Lowest visible bar never truncates to 0
    assert(scaleBacklightWithFloor(1024U, 1024U, 255U) == 255U);
    assert(scaleBacklightWithFloor(2048U, 1024U, 255U) == 255U);

    // OLED-only 2% floor scaling (kOledBacklightMinPercent == 2).
    assert(scaleBacklightWithFloor(0U, 1024U, 400000U, kOledBacklightMinPercent) == 8000U);
    assert(scaleBacklightWithFloor(0U, 1024U, 496741U, kOledBacklightMinPercent) == 9934U);
    assert(scaleBacklightWithFloor(0U, 1024U, 15U, kOledBacklightMinPercent) == 1U); // Small scale keeps >= 1
    assert(scaleBacklightWithFloor(0U, 1024U, 255U, 150U) == 255U);                  // Clamps floorPercent > 100%
    assert(scaleBacklightWithFloor(0U, 1024U, 0xFFFFFFFFU, 150U) == 0xFFFFFFFFU);    // No uint32 truncation on >100%
    assert(scaleBacklightWithFloor(512U, 0U, 255U, kOledBacklightMinPercent) == 0U);

    // Encode/decode big-endian MSB/LSB DPCD 0x722/0x723.
    uint8_t buf[2] {};
    encodeEdpDpcdBrightness(0x005DU, true, buf);
    assert(buf[0] == 0x00U && buf[1] == 0x5DU);
    assert(decodeEdpDpcdBrightness(buf, true) == 0x005DU);

    encodeEdpDpcdBrightness(0x1234U, true, buf);
    assert(buf[0] == 0x12U && buf[1] == 0x34U);
    assert(decodeEdpDpcdBrightness(buf, true) == 0x1234U);

    encodeEdpDpcdBrightness(0x9AU, false, buf);
    assert(buf[0] == 0x9AU && buf[1] == 0x00U);
    assert(decodeEdpDpcdBrightness(buf, false) == 0x9AU);
}

} // namespace

int main() {
    testDisplayId13Repair();
    testCta861Luminance();
    testEdpRateTableAndNormalization();
    testVesaDpcdBacklight();
    std::printf("All TurboAPU DisplayProtocol (DisplayID 1.3, eDP 1.4+ DPCD, VESA backlight) tests passed.\n");
    return 0;
}
