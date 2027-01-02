//
//  DisplayProtocol.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <stddef.h>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_patcher.hpp>
#endif

namespace TurboAPU::Subsystems::Display {

// VESA E-EDID 1.4 block geometry and extension tags.
inline constexpr size_t kEdidBlockSize               = 128U;  ///< Bytes per EDID base or extension block.
inline constexpr size_t kEdidMaxBlocks               = 4U;    ///< Maximum EDID blocks handled by AMD DAL (512 bytes).
inline constexpr size_t kEdidMaxBytes                = kEdidBlockSize * kEdidMaxBlocks;
inline constexpr size_t kEdidExtensionCountOffset    = 126U;  ///< Byte offset of extension count in EDID block 0.
inline constexpr size_t kEdidChecksumOffset          = kEdidBlockSize - 1U; ///< Byte 127 modular block checksum.
inline constexpr uint8_t kEdidHeaderMagic[8]         = {0x00U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x00U};
inline constexpr uint8_t kEdidTagCta861              = 0x02U; ///< CTA-861 extension block tag.
inline constexpr uint8_t kEdidTagDisplayId           = 0x70U; ///< VESA DisplayID extension block tag.

// VESA DisplayID 1.x section layout inside a 128-byte EDID extension block.
// Byte 0 is EDID tag 0x70; bytes 1..4 form the section header; bytes 5..(5 + len - 1) hold data blocks;
// byte (5 + len) is the inner DisplayID checksum; byte 127 is the outer EDID block checksum.
inline constexpr size_t kDisplayIdRevOffset          = 1U;    ///< Section version/revision byte (upper nibble = major).
inline constexpr size_t kDisplayIdLengthOffset       = 2U;    ///< Declared data-block payload length in bytes.
inline constexpr size_t kDisplayIdExtCountOffset     = 4U;    ///< Additional section count (0 = single section).
inline constexpr size_t kDisplayIdHeaderSize         = 5U;    ///< EDID tag (1 byte) + DisplayID section header (4 bytes).
inline constexpr size_t kDisplayIdBlockHeaderSize    = 3U;    ///< Per-block header size: tag, rev, length.
inline constexpr size_t kDisplayIdMaxPayload         = 121U;  ///< 128 - 5 (header) - 2 (inner + outer checksums).
inline constexpr size_t kDisplayIdInnerChecksumLimit = kEdidChecksumOffset - 1U; ///< Max inner checksum offset (126).
inline constexpr uint8_t kDisplayIdMajorMask         = 0xF0U; ///< Major version nibble mask in revision byte.
inline constexpr uint8_t kDisplayIdVersion1x         = 0x10U; ///< Major version 1 (DisplayID 1.2 / 1.3).
inline constexpr uint8_t kDisplayIdTagType1Timing    = 0x03U; ///< Type I detailed timing data block tag.
inline constexpr uint8_t kDisplayIdTagType2Timing    = 0x04U; ///< Type II detailed timing data block tag.
inline constexpr uint8_t kDisplayIdTagType3Timing    = 0x05U; ///< Type III short timing data block tag.
inline constexpr uint8_t kDisplayIdTagMaxStandard    = 0x13U; ///< Highest standard DisplayID 1.3 data block tag.
inline constexpr uint8_t kDisplayIdTagVendorSpecific = 0x7FU; ///< Vendor-specific data block tag.
inline constexpr uint8_t kDisplayIdTagCtaExtension   = 0x81U; ///< CTA-861 DisplayID data block tag.
inline constexpr uint8_t kDisplayIdType1TimingStride = 20U;   ///< Bytes per Type I timing descriptor.
inline constexpr uint8_t kDisplayIdType2TimingStride = 11U;   ///< Bytes per Type II timing descriptor.
inline constexpr uint8_t kDisplayIdType3TimingStride = 3U;    ///< Bytes per Type III timing descriptor.

// CTA-861-G section 7.5.13 HDR Static Metadata data block constants.
// Desired Content Max Luminance encodes 50 * 2^(CV / 32) cd/m^2, converted here to millinits.
inline constexpr uint8_t kCta861MinRevision            = 3U;        ///< Revision 3+ carries the data block collection.
inline constexpr size_t kCta861RevOffset               = 1U;        ///< Revision byte offset in a CTA-861 block.
inline constexpr size_t kCta861DtdOffsetField          = 2U;        ///< Byte offset where the DTD section starts.
inline constexpr size_t kCta861DataBlockStart          = 4U;        ///< First byte of the data block collection.
inline constexpr uint8_t kCta861TagShift               = 5U;        ///< Tag code bit position in block header byte.
inline constexpr uint8_t kCta861TagMask                = 0x07U;     ///< 3-bit data block tag mask.
inline constexpr uint8_t kCta861LengthMask             = 0x1FU;     ///< 5-bit payload length mask.
inline constexpr uint8_t kCta861TagExtended            = 7U;        ///< Extended tag code indicator.
inline constexpr uint8_t kCta861ExtTagHdrMetadata      = 0x06U;     ///< HDR Static Metadata extended tag.
inline constexpr size_t kCta861HdrMinPayloadWithMaxLum = 4U;        ///< Minimum payload bytes containing max luminance.
inline constexpr size_t kCta861HdrMaxLumByteOffset     = 4U;        ///< Byte offset of Desired Content Max Luminance.
inline constexpr uint64_t kCta861BaseLuminanceMn       = 50000ULL;  ///< 50 cd/m^2 expressed in millinits.
inline constexpr uint32_t kCta861ExponentShift         = 5U;        ///< Integer power-of-two shift (CV >> 5).
inline constexpr uint32_t kCta861FractionMask          = 0x1FU;     ///< Fractional LUT index mask (CV & 31).
inline constexpr uint32_t kCta861Q16Shift              = 16U;       ///< Fixed-point fractional precision bits.
inline constexpr uint64_t kCta861Q16RoundHalf          = 1ULL << (kCta861Q16Shift - 1U);
inline constexpr uint32_t kMinHdrLuminanceMn           = 100000U;   ///< Lower clamp: 100 nits (100,000 millinits).
inline constexpr uint32_t kMaxHdrLuminanceMn           = 10000000U; ///< Upper clamp: 10,000 nits (10,000,000 millinits).

// VESA DPCD receiver capability windows (0x0000 base, 0x2200 extended) and eDP 1.4+ rate table.
inline constexpr uint32_t kDpcdAddrReceiverCaps        = 0x0000U; ///< DPCD_REV (0x0000), MAX_LINK_RATE (0x0001), MAX_LANE_COUNT (0x0002).
inline constexpr uint32_t kDpcdAddrExtReceiverCaps     = 0x2200U; ///< Extended receiver capability mirror (DP 1.3+).
inline constexpr uint32_t kDpcdMaxLinkRateFieldOffset  = 1U;      ///< Byte offset of MAX_LINK_RATE inside capability window.
inline constexpr uint32_t kDpcdMaxLaneCountFieldOffset = 2U;      ///< Byte offset of MAX_LANE_COUNT inside capability window.
inline constexpr uint8_t kDpcdLaneCountMask            = 0x1FU;   ///< MAX_LANE_COUNT bits [4:0].
inline constexpr uint8_t kDpcdMaxLanes                 = 4U;      ///< Maximum DisplayPort lane count.
inline constexpr size_t kDpcdMaxCapsWindowBytes        = 64U;     ///< Maximum DPCD capability read window handled.

inline constexpr uint32_t kDpcdAddrSupportedRates      = 0x0010U; ///< eDP 1.4+ SUPPORTED_LINK_RATES (8 x 16-bit LE entries).
inline constexpr size_t kDpcdSupportedRatesSize        = 16U;     ///< Byte size of DPCD 0x0010..0x001F rate table.
inline constexpr size_t kDpcdRateEntryBytes            = 2U;      ///< Bytes per rate entry (200 kHz bit-rate units).
inline constexpr uint32_t kDpcdMinSourceRateKhz        = 162000U; ///< Minimum valid DP symbol rate (1.62 Gbps RBR).

inline constexpr uint8_t kDpcdRev12                    = 0x12U;   ///< DPCD revision 1.2.
inline constexpr uint8_t kDpcdRev13                    = 0x13U;   ///< DPCD revision 1.3.
inline constexpr uint8_t kEdpDpcdRev14                 = 0x03U;   ///< EDP_DPCD_REV value for eDP 1.4 (DPCD 0x0700).

// Standard DisplayPort MAX_LINK_RATE codes (multiples of 0.27 Gbps symbol rate).
inline constexpr uint8_t kDpcdRateRbr                  = 0x06U;   ///< 1.62 Gbps (RBR).
inline constexpr uint8_t kDpcdRateHbr                  = 0x0AU;   ///< 2.70 Gbps (HBR).
inline constexpr uint8_t kDpcdRateHbr2                 = 0x14U;   ///< 5.40 Gbps (HBR2).
inline constexpr uint8_t kDpcdRateHbr3                 = 0x1EU;   ///< 8.10 Gbps (HBR3).

// VESA eDP DPCD backlight capability and control registers (VESA eDP 1.4b section 3.3.10).
inline constexpr uint32_t kDpcdAddrEdpRev              = 0x0700U; ///< EDP_DPCD_REV.
inline constexpr uint32_t kDpcdAddrEdpGeneralCap1      = 0x0701U; ///< EDP_GENERAL_CAPABILITY_1.
inline constexpr uint32_t kDpcdAddrEdpBacklightCap     = 0x0702U; ///< EDP_BACKLIGHT_ADJUSTMENT_CAP.
inline constexpr uint32_t kDpcdAddrEdpBacklightMod     = 0x0721U; ///< EDP_BACKLIGHT_MODE_SET.
inline constexpr uint32_t kDpcdAddrEdpBrightness       = 0x0722U; ///< EDP_BACKLIGHT_BRIGHTNESS_MSB (0x0722) / LSB (0x0723).
inline constexpr uint32_t kDpcdAddrEdpPwmBitCount      = 0x0724U; ///< EDP_PWMGEN_BIT_COUNT.
inline constexpr uint32_t kDpcdAddrEdpPwmCapMin        = 0x0725U; ///< EDP_PWMGEN_BIT_COUNT_CAP_MIN.
inline constexpr uint32_t kDpcdAddrEdpPwmCapMax        = 0x0726U; ///< EDP_PWMGEN_BIT_COUNT_CAP_MAX.

inline constexpr size_t kEdpBacklightCapRegCount       = 2U;      ///< Contiguous capability read: 0x0701..0x0702.
inline constexpr size_t kEdpBacklightCtrlRegCount      = 6U;      ///< Contiguous control read: 0x0721..0x0726.
inline constexpr size_t kEdpCtrlModeIndex              = 0U;      ///< Index of 0x0721 in ctrlRegs.
inline constexpr size_t kEdpCtrlBitCountIndex          = 3U;      ///< Index of 0x0724 in ctrlRegs.
inline constexpr size_t kEdpCtrlCapMinIndex            = 4U;      ///< Index of 0x0725 in ctrlRegs.

inline constexpr uint8_t kEdpCapTconBacklightAdj       = 1U << 0U; ///< 0x0701 bit 0: TCON backlight adjustment capable.
inline constexpr uint8_t kEdpCapAuxBrightnessSet       = 1U << 1U; ///< 0x0702 bit 1: brightness set via AUX DPCD.
inline constexpr uint8_t kEdpCapBrightnessTwoByte      = 1U << 2U; ///< 0x0702 bit 2: 0x0722..0x0723 is 16-bit (2 bytes).
inline constexpr uint8_t kEdpCapFreqAuxSet             = 1U << 5U; ///< 0x0702 bit 5: PWM frequency set via AUX.
inline constexpr uint8_t kEdpModeControlMask           = 0x03U;    ///< 0x0721 bits [1:0]: backlight control mode mask.
inline constexpr uint8_t kEdpModeControlDpcd           = 0x02U;    ///< 0x0721 bits [1:0] == 2: DPCD register control active.
inline constexpr uint8_t kEdpPwmBitCountMask           = 0x1FU;    ///< 0x0724..0x0726 bits [4:0]: bit count field.
inline constexpr uint8_t kEdpMinBrightnessBits         = 8U;       ///< Register width when 0x0702 bit 2 is clear (1 byte).
inline constexpr uint8_t kEdpMaxBrightnessBits         = 16U;      ///< Register width when 0x0702 bit 2 is set (2 bytes).

// AMD Display Core DPCD sink extended capability bits (DPCD 0x0317, cached in dc_link).
inline constexpr uint8_t kDpcdSinkExtCapSdrAux         = 1U << 0U; ///< Bit 0: AMD SDR AUX backlight control.
inline constexpr uint8_t kDpcdSinkExtCapHdrAux         = 1U << 1U; ///< Bit 1: AMD HDR AUX backlight control (DPCD 0x0320).
inline constexpr uint8_t kDpcdSinkExtCapOled           = 1U << 4U; ///< Bit 4: OLED AUX luminance control.

// Minimum non-zero luminance floor scoped strictly to OLED AUX nits panels.
inline constexpr uint32_t kOledBacklightMinPercent     = 2U;       ///< 2% OLED floor to avoid 0-nit sleep/resume blanking.
inline constexpr uint32_t kBacklightMaxPercent         = 100U;     ///< Percentage scale denominator.

/**
 * @brief Decodes AMD Display Core's 1-byte union dpcd_sink_ext_caps field.
 *
 * Stored in dc_link at gDcLinkExtCapsOffset (default 0x28C) from DPCD 0x0317.
 */
struct DpcdSinkExtCaps {
    /// Raw 8-bit capability byte read from dc_link.
    uint8_t raw {0};

    /// @return True if bit 0 (AMD SDR AUX backlight) is set.
    constexpr bool sdrAuxBacklight() const { return (raw & kDpcdSinkExtCapSdrAux) != 0U; }
    /// @return True if bit 1 (AMD HDR AUX backlight) is set.
    constexpr bool hdrAuxBacklight() const { return (raw & kDpcdSinkExtCapHdrAux) != 0U; }
    /// @return True if bit 4 (OLED AUX luminance control) is set.
    constexpr bool oled() const { return (raw & kDpcdSinkExtCapOled) != 0U; }
};

/**
 * @brief Validated VESA eDP DPCD backlight parameters parsed from DPCD 0x0701..0x0726.
 */
struct EdpDpcdBacklightCaps {
    /// True when the TCON advertises AUX brightness and 0x0721 selects DPCD mode.
    bool supported {false};
    /// True for 2-byte big-endian writes to 0x0722..0x0723; false for 1-byte 0x0722.
    bool twoBytes {false};
    /// Active PWM generator bit precision (valid range 1..16).
    uint8_t bitCount {0};
    /// Maximum register value ((1 << bitCount) - 1).
    uint32_t maxHardwareLevel {0};
};

/**
 * @brief Maps an eDP 1.4+ SUPPORTED_LINK_RATES entry to a standard DPCD rate code.
 */
struct StandardDpcdRateEntry {
    /// Exact 16-bit little-endian value in DPCD 0x0010..0x001F (200 kHz bit-rate units).
    uint16_t raw200Khz;
    /// Matching standard MAX_LINK_RATE byte (0x06, 0x0A, 0x14, or 0x1E).
    uint8_t dpcdCode;
    /// Link symbol rate in kHz used to cap against the DCN source link policy.
    uint32_t symbolRateKhz;
};

/// Exact standard DisplayPort link rates allowed during eDP 1.4+ rate-table normalization.
inline constexpr StandardDpcdRateEntry kStandardDpcdRates[] = {
    {8100U, kDpcdRateRbr, 162000U},   // 1.62 Gbps RBR  (8100 * 200 kHz)
    {13500U, kDpcdRateHbr, 270000U},  // 2.70 Gbps HBR  (13500 * 200 kHz)
    {27000U, kDpcdRateHbr2, 540000U}, // 5.40 Gbps HBR2 (27000 * 200 kHz)
    {40500U, kDpcdRateHbr3, 810000U}, // 8.10 Gbps HBR3 (40500 * 200 kHz)
};

/**
 * @brief Validates an EDID 1.4 header signature and buffer alignment.
 *
 * @param[in] edid   Pointer to raw EDID bytes.
 * @param[in] length Buffer length in bytes.
 *
 * @return True if edid starts with the 8-byte EDID header and length is a multiple of 128 bytes in [128, 512].
 */
inline constexpr bool isValidEdidHeader(const uint8_t* edid, size_t length) {
    if (edid == nullptr || length < kEdidBlockSize || length > kEdidMaxBytes || (length % kEdidBlockSize) != 0U) {
        return false;
    }
    for (size_t i = 0; i < sizeof(kEdidHeaderMagic); ++i) {
        if (edid[i] != kEdidHeaderMagic[i]) {
            return false;
        }
    }
    return true;
}

/**
 * @brief Computes the 8-bit modular byte sum over a buffer.
 *
 * @param[in] data  Input byte array (must be non-null when count > 0).
 * @param[in] count Number of bytes to accumulate.
 *
 * @return Sum modulo 256 (0 for a valid EDID or DisplayID checksummed block).
 */
inline constexpr uint8_t edidByteSum(const uint8_t* data, size_t count) {
    uint8_t sum = 0U;
    for (size_t i = 0; i < count; ++i) {
        sum = static_cast<uint8_t>(sum + data[i]);
    }
    return sum;
}

/**
 * @brief Checks whether a byte is a recognized VESA DisplayID 1.3 data block tag.
 *
 * @param[in] tag Data block tag byte.
 *
 * @return True if tag is standard (0x00..0x13), vendor-specific (0x7F), or CTA extension (0x81).
 */
inline constexpr bool isKnownDisplayId13Tag(uint8_t tag) {
    return tag <= kDisplayIdTagMaxStandard || tag == kDisplayIdTagVendorSpecific || tag == kDisplayIdTagCtaExtension;
}

/**
 * @brief Validates a DisplayID 1.3 data block tag and timing-descriptor stride alignment.
 *
 * @param[in] tag    Data block tag byte.
 * @param[in] blkLen Declared data block payload length in bytes.
 *
 * @return True if tag is recognized, blkLen is non-zero, and Type I/II/III timing blocks match their stride.
 */
inline constexpr bool isValidDisplayId13DataBlock(uint8_t tag, uint8_t blkLen) {
    if (blkLen == 0U || !isKnownDisplayId13Tag(tag)) {
        return false;
    }
    if (tag == kDisplayIdTagType1Timing && (blkLen % kDisplayIdType1TimingStride) != 0U) {
        return false;
    }
    if (tag == kDisplayIdTagType2Timing && (blkLen % kDisplayIdType2TimingStride) != 0U) {
        return false;
    }
    if (tag == kDisplayIdTagType3Timing && (blkLen % kDisplayIdType3TimingStride) != 0U) {
        return false;
    }
    return true;
}

/**
 * @brief Repairs a malformed single-section VESA DisplayID 1.x extension block in place.
 *
 * Fixes over-declared payload length, non-zero trailing padding, or invalid inner/outer
 * checksums while preserving all valid data blocks.
 *
 * @param[in,out] block 128-byte EDID extension block starting with tag 0x70.
 *
 * @return True if block was modified and re-checksummed.
 * @retval false Returned without modifying block if already valid, DisplayID 2.0, multi-section,
 *               or containing unrecognized or truncated descriptors.
 */
inline bool repairDisplayId13Block(uint8_t* block) {
    if (block == nullptr || block[0] != kEdidTagDisplayId) {
        return false;
    }
    // Restrict strictly to single-section DisplayID 1.x (v1.2 / v1.3); never alter DisplayID 2.0.
    if ((block[kDisplayIdRevOffset] & kDisplayIdMajorMask) != kDisplayIdVersion1x ||
        block[kDisplayIdExtCountOffset] != 0U) {
        return false;
    }

    const uint8_t declaredLen   = block[kDisplayIdLengthOffset];
    const bool declaredLenValid = (declaredLen >= kDisplayIdBlockHeaderSize && declaredLen <= kDisplayIdMaxPayload);
    const size_t declaredEnd =
        declaredLenValid ? (kDisplayIdHeaderSize + declaredLen) : kDisplayIdInnerChecksumLimit;
    const uint8_t outerSum = edidByteSum(block, kEdidBlockSize);
    const uint8_t innerSum =
        declaredLenValid ? edidByteSum(block + kDisplayIdRevOffset, declaredLen + kDisplayIdHeaderSize) : 1U;

    bool trailingNonZero = false;
    if (declaredLenValid) {
        for (size_t i = declaredEnd + 1U; i < kEdidChecksumOffset; ++i) {
            if (block[i] != 0U) {
                trailingNonZero = true;
                break;
            }
        }
    }

    size_t pos          = kDisplayIdHeaderSize;
    size_t blockCount   = 0U;
    bool zeroTerminated = false;
    while (pos + kDisplayIdBlockHeaderSize <= declaredEnd) {
        const uint8_t tag    = block[pos];
        const uint8_t blkRev = block[pos + 1U];
        const uint8_t blkLen = block[pos + 2U];
        if (tag == 0U && blkRev == 0U && blkLen == 0U) {
            zeroTerminated = true;
            break;
        }
        if (!isValidDisplayId13DataBlock(tag, blkLen) || pos + kDisplayIdBlockHeaderSize + blkLen > declaredEnd) {
            return false;
        }
        pos += kDisplayIdBlockHeaderSize + blkLen;
        ++blockCount;
    }

    if (blockCount == 0U || pos <= kDisplayIdHeaderSize || pos > kDisplayIdInnerChecksumLimit) {
        return false;
    }

    // Refuse to shrink declaredLen unless the parsed blocks end at a 3-byte zero terminator.
    if (pos < declaredEnd && !zeroTerminated) {
        return false;
    }

    bool garbageAfterTerminator = false;
    if (zeroTerminated) {
        for (size_t i = pos; i < declaredEnd; ++i) {
            if (block[i] != 0U) {
                garbageAfterTerminator = true;
                break;
            }
        }
    }

    const bool alreadyHealthy = (outerSum == 0U) && declaredLenValid && (innerSum == 0U) && !trailingNonZero &&
                                (pos == declaredEnd || !garbageAfterTerminator);
    if (alreadyHealthy) {
        return false;
    }

    const uint8_t newPayloadLen   = static_cast<uint8_t>(pos - kDisplayIdHeaderSize);
    block[kDisplayIdLengthOffset] = newPayloadLen;
    for (size_t i = pos; i < kEdidChecksumOffset; ++i) {
        block[i] = 0U;
    }
    const uint8_t newInnerSum  = edidByteSum(block + kDisplayIdRevOffset, pos - kDisplayIdRevOffset);
    block[pos]                 = static_cast<uint8_t>(0U - newInnerSum);

    const uint8_t newOuterSum  = edidByteSum(block, kEdidChecksumOffset);
    block[kEdidChecksumOffset] = static_cast<uint8_t>(0U - newOuterSum);
    return true;
}

/**
 * @brief Scans declared extension blocks in an EDID buffer and repairs malformed DisplayID 1.x blocks.
 *
 * @param[in,out] edid   EDID byte buffer starting at block 0.
 * @param[in]     length Total length of edid in bytes.
 *
 * @return True if at least one DisplayID 1.x extension block was repaired.
 */
inline bool repairEdidDisplayId13(uint8_t* edid, size_t length) {
    if (!isValidEdidHeader(edid, length)) {
        return false;
    }
    const size_t totalBlocks    = length / kEdidBlockSize;
    const size_t declaredBlocks = static_cast<size_t>(edid[kEdidExtensionCountOffset]) + 1U;
    const size_t blockLimit     = declaredBlocks < totalBlocks ? declaredBlocks : totalBlocks;

    bool repaired = false;
    for (size_t idx = 1U; idx < blockLimit; ++idx) {
        if (repairDisplayId13Block(edid + idx * kEdidBlockSize)) {
            repaired = true;
        }
    }
    return repaired;
}

/**
 * @brief Converts a CTA-861-G section 7.5.13 luminance code to millinits.
 *
 * Evaluates 50000 * 2^(cv / 32) using integer Q16 fixed-point arithmetic and clamps the
 * result to [kMinHdrLuminanceMn, kMaxHdrLuminanceMn].
 *
 * @param[in] cv Raw 8-bit CTA-861 Desired Content Max Luminance code.
 *
 * @return Luminance in millinits, or 0 when cv is 0 (unspecified by panel).
 */
inline constexpr uint32_t cta861CodeToMillinits(uint8_t cv) {
    if (cv == 0U) {
        return 0U;
    }
    // Rounded Q16 table of 2^(r / 32) for r = 0..31.
    constexpr uint32_t kPow2Frac32Q16[32] = {
        65536U,  66971U,  68438U,  69936U,  71468U,  73032U,  74632U,  76266U,  77936U,  79642U,  81386U,
        83169U,  84990U,  86851U,  88752U,  90696U,  92682U,  94711U,  96785U,  98905U,  101070U, 103283U,
        105545U, 107856U, 110218U, 112631U, 115098U, 117618U, 120194U, 122825U, 125515U, 128263U,
    };
    const uint32_t q         = cv >> kCta861ExponentShift;
    const uint32_t r         = cv & kCta861FractionMask;
    const uint64_t scaled    = (kCta861BaseLuminanceMn << q) * kPow2Frac32Q16[r];
    const uint64_t millinits = (scaled + kCta861Q16RoundHalf) >> kCta861Q16Shift;
    if (millinits < kMinHdrLuminanceMn) {
        return kMinHdrLuminanceMn;
    }
    if (millinits > kMaxHdrLuminanceMn) {
        return kMaxHdrLuminanceMn;
    }
    return static_cast<uint32_t>(millinits);
}

/**
 * @brief Extracts Desired Content Max Luminance from a CTA-861 Rev 3+ HDR Static Metadata block.
 *
 * @param[in] edid   EDID byte buffer starting at block 0.
 * @param[in] length Total length of edid in bytes.
 *
 * @return Peak panel luminance in millinits, or 0 if no valid HDR metadata luminance byte is present.
 */
inline constexpr uint32_t parseCta861MaxLuminanceMillinits(const uint8_t* edid, size_t length) {
    if (!isValidEdidHeader(edid, length)) {
        return 0U;
    }
    const size_t totalBlocks    = length / kEdidBlockSize;
    const size_t declaredBlocks = static_cast<size_t>(edid[kEdidExtensionCountOffset]) + 1U;
    const size_t blockLimit     = declaredBlocks < totalBlocks ? declaredBlocks : totalBlocks;

    for (size_t idx = 1U; idx < blockLimit; ++idx) {
        const uint8_t* ext = edid + idx * kEdidBlockSize;
        if (ext[0] != kEdidTagCta861 || ext[kCta861RevOffset] < kCta861MinRevision ||
            edidByteSum(ext, kEdidBlockSize) != 0U) {
            continue;
        }
        const size_t dtdOffset = ext[kCta861DtdOffsetField];
        if (dtdOffset < kCta861DataBlockStart || dtdOffset > kEdidChecksumOffset) {
            continue;
        }
        size_t pos = kCta861DataBlockStart;
        while (pos < dtdOffset) {
            const uint8_t header = ext[pos];
            const uint8_t tag    = static_cast<uint8_t>((header >> kCta861TagShift) & kCta861TagMask);
            const size_t blkLen  = header & kCta861LengthMask;
            if (pos + 1U + blkLen > dtdOffset) {
                break;
            }
            if (tag == kCta861TagExtended && blkLen >= kCta861HdrMinPayloadWithMaxLum &&
                ext[pos + 1U] == kCta861ExtTagHdrMetadata) {
                const uint32_t mn = cta861CodeToMillinits(ext[pos + kCta861HdrMaxLumByteOffset]);
                if (mn != 0U) {
                    return mn;
                }
            }
            pos += 1U + blkLen;
        }
    }
    return 0U;
}

/**
 * @brief Selects the highest exact standard DPCD link rate from an eDP 1.4+ rate table.
 *
 * Scans DPCD 0x0010..0x001F up to the first 0x0000 terminator. Intermediate eDP-only rates
 * are ignored without rounding up or down.
 *
 * @param[in] edpRev               EDP_DPCD_REV value read from DPCD 0x0700 (must be >= 0x03).
 * @param[in] table                16-byte SUPPORTED_LINK_RATES buffer (8 little-endian 200 kHz entries).
 * @param[in] length               Length of table in bytes (must equal kDpcdSupportedRatesSize).
 * @param[in] sourceMaxLinkRateKhz Maximum DCN source symbol rate in kHz (540000 DCN 1.0, 810000 DCN 2.1).
 *
 * @return Standard DPCD rate byte (0x06, 0x0A, 0x14, or 0x1E), or 0 if unsupported or unmatched.
 */
inline constexpr uint8_t selectEdpMaxStandardLinkRate(uint8_t edpRev, const uint8_t* table, size_t length,
                                                      uint32_t sourceMaxLinkRateKhz) {
    if (edpRev < kEdpDpcdRev14 || table == nullptr || length != kDpcdSupportedRatesSize ||
        sourceMaxLinkRateKhz < kDpcdMinSourceRateKhz) {
        return 0U;
    }
    uint8_t bestCode = 0U;
    for (size_t i = 0; i < kDpcdSupportedRatesSize; i += kDpcdRateEntryBytes) {
        const uint16_t raw =
            static_cast<uint16_t>(static_cast<uint32_t>(table[i]) | (static_cast<uint32_t>(table[i + 1U]) << 8U));
        if (raw == 0U) {
            break;
        }
        for (const auto& entry : kStandardDpcdRates) {
            if (entry.raw200Khz == raw && entry.symbolRateKhz <= sourceMaxLinkRateKhz && entry.dpcdCode > bestCode) {
                bestCode = entry.dpcdCode;
            }
        }
    }
    return bestCode;
}

/**
 * @brief Checks whether a DPCD link rate byte is one of the four standard DisplayPort codes.
 *
 * @param[in] rate DPCD MAX_LINK_RATE byte to validate.
 *
 * @return True if rate equals RBR (0x06), HBR (0x0A), HBR2 (0x14), or HBR3 (0x1E).
 */
inline constexpr bool isStandardDpcdLinkRate(uint8_t rate) {
    for (const auto& entry : kStandardDpcdRates) {
        if (entry.dpcdCode == rate) {
            return true;
        }
    }
    return false;
}

/**
 * @brief Locates MAX_LINK_RATE inside a DPCD base (0x0000) or extended (0x2200) capability read.
 *
 * @param[in]  address       Starting DPCD address of the read transfer.
 * @param[in]  length        Transfer length in bytes (1..64).
 * @param[out] outWindowBase Receives 0x0000 or 0x2200 when the read overlaps MAX_LINK_RATE.
 * @param[out] outRateIdx    Receives the byte index of MAX_LINK_RATE within the caller's buffer.
 *
 * @return True if [address, address + length) overlaps 0x0001 or 0x2201.
 */
inline constexpr bool findDpcdReceiverRateOffset(uint32_t address, size_t length, uint32_t& outWindowBase,
                                                 size_t& outRateIdx) {
    if (length == 0U || length > kDpcdMaxCapsWindowBytes) {
        return false;
    }
    constexpr uint32_t kReceiverRateAddr    = kDpcdAddrReceiverCaps + kDpcdMaxLinkRateFieldOffset;
    constexpr uint32_t kExtReceiverRateAddr = kDpcdAddrExtReceiverCaps + kDpcdMaxLinkRateFieldOffset;
    if (address <= kReceiverRateAddr && address + length > kReceiverRateAddr) {
        outWindowBase = kDpcdAddrReceiverCaps;
        outRateIdx    = static_cast<size_t>(kReceiverRateAddr - address);
        return true;
    }
    if (address >= kDpcdAddrExtReceiverCaps && address <= kExtReceiverRateAddr &&
        address + length > kExtReceiverRateAddr) {
        outWindowBase = kDpcdAddrExtReceiverCaps;
        outRateIdx    = static_cast<size_t>(kExtReceiverRateAddr - address);
        return true;
    }
    return false;
}

/**
 * @brief Normalizes a zero legacy MAX_LINK_RATE byte inside a DPCD receiver capability reply.
 *
 * @param[in]     address        Starting DPCD address of the reply buffer.
 * @param[in,out] data           DPCD reply buffer of length bytes.
 * @param[in]     length         Number of valid bytes in data.
 * @param[in]     normalizedRate Verified standard DPCD rate code to substitute when MAX_LINK_RATE is 0.
 * @param[in]     onlyPreDpcd13  When true (DAL path), limits normalization to DPCD_REV == 0x12 so
 *                               read_edp_cap runs its native 0x0010 parser on DPCD_REV >= 0x13.
 *
 * @return True only when a zero MAX_LINK_RATE byte in data was replaced with normalizedRate.
 */
inline bool normalizeEdpReceiverCaps(uint32_t address, uint8_t* data, size_t length, uint8_t normalizedRate,
                                     bool onlyPreDpcd13 = false) {
    uint32_t windowBase = 0U;
    size_t rateIdx      = 0U;
    if (data == nullptr || !isStandardDpcdLinkRate(normalizedRate) ||
        !findDpcdReceiverRateOffset(address, length, windowBase, rateIdx)) {
        return false;
    }

    // eDP 1.4 sinks may report DPCD_REV 0x12 alongside eDP rev >= 0x03 and a 0x0010 rate table.
    if (address == windowBase) {
        if (data[0] < kDpcdRev12) {
            return false;
        }
        if (onlyPreDpcd13 && data[0] >= kDpcdRev13) {
            return false;
        }
    }
    if (data[rateIdx] != 0U) {
        return false;
    }
    const uint32_t laneFieldAddr = windowBase + kDpcdMaxLaneCountFieldOffset;
    if (address + length > laneFieldAddr) {
        const uint8_t lanes = data[laneFieldAddr - address] & kDpcdLaneCountMask;
        if (lanes == 0U || lanes > kDpcdMaxLanes) {
            return false;
        }
    }
    data[rateIdx] = normalizedRate;
    return true;
}

/**
 * @brief Parses VESA eDP DPCD backlight capability and control registers.
 *
 * Resolves PWM bit width from DPCD 0x0724, with fixed-frequency and VESA eDP 1.4b section
 * 3.3.10.2 CAP_MIN (0x0725) fallbacks when 0x0724 is 0.
 *
 * @param[in] capRegs  2-byte buffer read from DPCD 0x0701..0x0702.
 * @param[in] ctrlRegs 6-byte buffer read from DPCD 0x0721..0x0726.
 *
 * @return Populated EdpDpcdBacklightCaps with supported set to true only when AUX DPCD
 *         brightness control is supported and active in 0x0721 bits [1:0].
 */
inline constexpr EdpDpcdBacklightCaps parseEdpDpcdBacklightCaps(const uint8_t capRegs[kEdpBacklightCapRegCount],
                                                                const uint8_t ctrlRegs[kEdpBacklightCtrlRegCount]) {
    EdpDpcdBacklightCaps out {};
    if (capRegs == nullptr || ctrlRegs == nullptr) {
        return out;
    }
    if ((capRegs[0] & kEdpCapTconBacklightAdj) == 0U || (capRegs[1] & kEdpCapAuxBrightnessSet) == 0U ||
        (ctrlRegs[kEdpCtrlModeIndex] & kEdpModeControlMask) != kEdpModeControlDpcd) {
        return out;
    }
    const bool twoBytes   = (capRegs[1] & kEdpCapBrightnessTwoByte) != 0U;
    const uint8_t maxBits = twoBytes ? kEdpMaxBrightnessBits : kEdpMinBrightnessBits;
    uint8_t bitCount      = static_cast<uint8_t>(ctrlRegs[kEdpCtrlBitCountIndex] & kEdpPwmBitCountMask);
    if (bitCount == 0U) {
        if ((capRegs[1] & kEdpCapFreqAuxSet) == 0U) {
            // Fixed-frequency TCONs without AUX PWM frequency control leave 0x0724 at 0.
            bitCount = maxBits;
        } else {
            // VESA eDP 1.4b section 3.3.10.2 fallback to DP_EDP_PWMGEN_BIT_COUNT_CAP_MIN (0x0725).
            const uint8_t capMin = static_cast<uint8_t>(ctrlRegs[kEdpCtrlCapMinIndex] & kEdpPwmBitCountMask);
            if (capMin == 0U || capMin > maxBits) {
                return out;
            }
            bitCount = capMin;
        }
    }
    if (bitCount > maxBits) {
        return out;
    }
    out.supported        = true;
    out.twoBytes         = twoBytes;
    out.bitCount         = bitCount;
    out.maxHardwareLevel = (1U << bitCount) - 1U;
    return out;
}

/**
 * @brief Linearly scales a requested brightness level onto a hardware range with an optional floor.
 *
 * When floorPercent is 0 (all LCD paths), level == 0 maps to 0 (backlight off) and any
 * non-zero level maps to at least 1 so the lowest visible brightness bar never truncates to 0.
 * When floorPercent > 0 (OLED AuxOledNits only), output is clamped to at least floorPercent
 * percent of hardwareMax.
 *
 * @param[in] level        Requested logical brightness in [0, maxLevel].
 * @param[in] maxLevel     Logical full-scale ceiling.
 * @param[in] hardwareMax  Target hardware register or millinit ceiling.
 * @param[in] floorPercent Optional minimum percentage of hardwareMax (default 0 for LCD off at 0%).
 *
 * @return Scaled hardware value in [floorLevel, hardwareMax], or 0 when maxLevel or hardwareMax is 0.
 */
inline constexpr uint32_t scaleBacklightWithFloor(uint32_t level, uint32_t maxLevel, uint32_t hardwareMax,
                                                  uint32_t floorPercent = 0U) {
    if (maxLevel == 0U || hardwareMax == 0U) {
        return 0U;
    }
    const uint32_t clampedFloorPct = floorPercent > kBacklightMaxPercent ? kBacklightMaxPercent : floorPercent;
    const uint64_t bounded         = level > maxLevel ? maxLevel : level;
    uint32_t scaled                = static_cast<uint32_t>((static_cast<uint64_t>(hardwareMax) * bounded) / maxLevel);
    if (bounded > 0ULL && scaled == 0U) {
        scaled = 1U;
    }
    uint32_t floorLevel =
        static_cast<uint32_t>((static_cast<uint64_t>(hardwareMax) * clampedFloorPct) / kBacklightMaxPercent);
    if (clampedFloorPct > 0U && floorLevel == 0U) {
        floorLevel = 1U;
    }
    if (scaled < floorLevel) {
        scaled = floorLevel;
    }
    return scaled;
}

/**
 * @brief Encodes a hardware brightness level for DPCD 0x0722 (1-byte) or 0x0722..0x0723 (2-byte BE).
 *
 * @param[in]  level    Hardware brightness value.
 * @param[in]  twoBytes True for 16-bit big-endian (MSB at out[0], LSB at out[1]); false for 8-bit.
 * @param[out] out      2-byte output buffer (out[1] is zeroed when twoBytes is false).
 */
inline constexpr void encodeEdpDpcdBrightness(uint32_t level, bool twoBytes, uint8_t out[2]) {
    if (twoBytes) {
        out[0] = static_cast<uint8_t>((level >> 8U) & 0xFFU);
        out[1] = static_cast<uint8_t>(level & 0xFFU);
    } else {
        out[0] = static_cast<uint8_t>(level & 0xFFU);
        out[1] = 0U;
    }
}

/**
 * @brief Decodes a DPCD 0x0722 (1-byte) or 0x0722..0x0723 (2-byte BE) brightness payload.
 *
 * @param[in] in       2-byte input buffer read from DPCD 0x0722.
 * @param[in] twoBytes True for 16-bit big-endian; false for 8-bit.
 *
 * @return Decoded hardware brightness level.
 */
inline constexpr uint32_t decodeEdpDpcdBrightness(const uint8_t in[2], bool twoBytes) {
    if (twoBytes) {
        return (static_cast<uint32_t>(in[0]) << 8U) | static_cast<uint32_t>(in[1]);
    }
    return static_cast<uint32_t>(in[0]);
}

#ifdef KERNEL
/**
 * @brief Internal eDP display protocol hooks on AMDRadeonX6000Framebuffer.
 *
 * Provides DisplayID 1.3 EDID repair, CTA-861 HDR peak luminance extraction, eDP 1.4+
 * DPCD link-rate normalization, and raw AUX DPCD transport for Backlight.
 */
class DisplayProtocol {
public:
    /**
     * @brief Resolves and routes EDID query, DAL DPCD, and AGDC AUX hooks on the framebuffer kext.
     *
     * @param[in,out] patcher Active Lilu KernelPatcher instance.
     * @param[in]     id      Kext load index for AMDRadeonX6000Framebuffer.
     * @param[in]     slide   Base virtual address of the kext text segment.
     * @param[in]     size    Mapped byte size of the kext text segment.
     * @param[in]     profile Matched APU hardware profile (determines DCN max link rate cap).
     */
    static void processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile);

    /**
     * @brief Invalidates cached eDP rate-table and AGDC port state after controller power-up.
     * @note Lock-free epoch bump; safe to call from AmdRadeonController::powerUp.
     */
    static void onControllerPowerUp();

    /**
     * @brief Checks whether raw DPCD read/write transport is ready for the internal eDP link.
     *
     * @param[in] link Candidate AMD Display Core dc_link pointer.
     *
     * @return True if link matches the captured internal eDP link and both DPCD hooks are live.
     */
    static bool hasAuxTransport(const void* link);

    /**
     * @brief Reads DPCD bytes from the internal eDP panel via core_link_read_dpcd.
     *
     * @param[in]  link    Captured internal eDP dc_link pointer.
     * @param[in]  address 20-bit DPCD register address.
     * @param[out] outData Caller buffer receiving length bytes.
     * @param[in]  length  Transfer length in bytes (1..64).
     *
     * @return True if the DPCD read returned DC_OK.
     */
    static bool readEdpDpcd(void* link, uint32_t address, uint8_t* outData, uint8_t length);

    /**
     * @brief Writes DPCD bytes to the internal eDP panel via core_link_write_dpcd.
     *
     * @param[in] link    Captured internal eDP dc_link pointer.
     * @param[in] address 20-bit DPCD register address.
     * @param[in] data    Payload buffer containing length bytes.
     * @param[in] length  Transfer length in bytes (1..64).
     *
     * @return True if the DPCD write returned DC_OK.
     */
    static bool writeEdpDpcd(void* link, uint32_t address, const uint8_t* data, uint8_t length);

    /**
     * @brief Returns peak HDR luminance parsed from the internal panel's CTA-861 EDID.
     *
     * @return Peak luminance in millinits, or 0 if not advertised in the panel EDID.
     */
    static uint32_t edidMaxLuminanceMillinits();
};
#endif

} // namespace TurboAPU::Subsystems::Display

namespace TurboAPU::VegaGfx9 {
using Subsystems::Display::cta861CodeToMillinits;
using Subsystems::Display::decodeEdpDpcdBrightness;
using Subsystems::Display::DpcdSinkExtCaps;
using Subsystems::Display::EdpDpcdBacklightCaps;
using Subsystems::Display::encodeEdpDpcdBrightness;
using Subsystems::Display::isValidEdidHeader;
using Subsystems::Display::kOledBacklightMinPercent;
using Subsystems::Display::kDpcdRateHbr;
using Subsystems::Display::kDpcdRateHbr2;
using Subsystems::Display::kDpcdRateHbr3;
using Subsystems::Display::kDpcdRateRbr;
using Subsystems::Display::normalizeEdpReceiverCaps;
using Subsystems::Display::parseCta861MaxLuminanceMillinits;
using Subsystems::Display::parseEdpDpcdBacklightCaps;
using Subsystems::Display::repairDisplayId13Block;
using Subsystems::Display::repairEdidDisplayId13;
using Subsystems::Display::scaleBacklightWithFloor;
using Subsystems::Display::selectEdpMaxStandardLinkRate;

#ifdef KERNEL
using Subsystems::Display::DisplayProtocol;
#endif
} // namespace TurboAPU::VegaGfx9
