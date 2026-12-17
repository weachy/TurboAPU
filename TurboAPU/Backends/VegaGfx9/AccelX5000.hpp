//
//  AccelX5000.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Backends/VegaGfx9/FirmwareStore.hpp>
#include <Core/HardwareProfile.hpp>
#include <Core/ISubsystem.hpp>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_patcher.hpp>
#include <IOKit/IORegistryEntry.h>
#endif

namespace TurboAPU::VegaGfx9 {

/**
 * Resolves the Vega10/GFX9-compatible chip revision (0x8D) expected by
 * Apple's AMDRadeonX5000_AMDGFX9Hardware initialization path for supported APUs.
 */
inline constexpr uint32_t resolveGfx9ChipRev(const HardwareProfile& profile) {
    if (profile.dcn == DcnVersion::Dcn10 || profile.dcn == DcnVersion::Dcn21) {
        return 0x8Du;
    }
    return 0u;
}

struct FirmwareReadiness {
    uint32_t presentCount {0};
    uint32_t requiredCount {7};

    constexpr bool allPresent() const { return presentCount == requiredCount; }
};

/**
 * Verifies that all 7 core GFX9 microcode/info blobs (CE, PFP, ME, MEC, RLC,
 * SDMA0, and GpuInfo) are present in the build-time FirmwareStore for `profile`.
 */
inline FirmwareReadiness verifyRequiredFirmwareSet(const HardwareProfile& profile) {
    constexpr FirmwareRole kRoles[] = {
        FirmwareRole::Ce,  FirmwareRole::Pfp,  FirmwareRole::Me,     FirmwareRole::Mec,
        FirmwareRole::Rlc, FirmwareRole::Sdma, FirmwareRole::GpuInfo,
    };
    FirmwareReadiness res {};
    res.requiredCount = static_cast<uint32_t>(sizeof(kRoles) / sizeof(kRoles[0]));
    for (size_t i = 0; i < sizeof(kRoles) / sizeof(kRoles[0]); ++i) {
        size_t sz = 0;
        if (FirmwareStore::getFirmwareForRole(profile, kRoles[i], sz) != nullptr && sz > 0) {
            ++res.presentCount;
        }
    }
    return res;
}

struct Gfx9UcodeHeader {
    uint32_t sizeBytes {0};
    uint32_t headerSizeBytes {0};
    uint16_t headerVersionMajor {0};
    uint16_t headerVersionMinor {0};
    uint32_t ucodeVersion {0};
    uint32_t ucodeSizeBytes {0};
    uint32_t ucodeArrayOffsetBytes {0};
};

inline constexpr uint32_t readLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

inline constexpr uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

/**
 * Parses the standard 32-byte AMD common_firmware_header from an embedded
 * linux-firmware blob and validates that the ucode payload fits within `size`.
 */
inline bool parseFirmwareHeader(const uint8_t* data, size_t size, Gfx9UcodeHeader& out) {
    if (data == nullptr || size < 32) {
        return false;
    }
    out.sizeBytes             = readLe32(data + 0);
    out.headerSizeBytes       = readLe32(data + 4);
    out.headerVersionMajor    = readLe16(data + 8);
    out.headerVersionMinor    = readLe16(data + 10);
    out.ucodeVersion          = readLe32(data + 16);
    out.ucodeSizeBytes        = readLe32(data + 20);
    out.ucodeArrayOffsetBytes = readLe32(data + 24);

    if (out.headerSizeBytes < 28 || out.ucodeArrayOffsetBytes < out.headerSizeBytes) {
        return false;
    }
    const uint64_t endOffset =
        static_cast<uint64_t>(out.ucodeArrayOffsetBytes) + static_cast<uint64_t>(out.ucodeSizeBytes);
    return endOffset <= static_cast<uint64_t>(size);
}

/**
 * Returns the parsed ucodeVersion for `role` from the embedded FirmwareStore,
 * or 0 if the blob is missing or has an invalid header.
 */
inline uint32_t queryEmbeddedUcodeVersion(const HardwareProfile& profile, FirmwareRole role) {
    size_t sz          = 0;
    const uint8_t* fw  = FirmwareStore::getFirmwareForRole(profile, role, sz);
    Gfx9UcodeHeader hd {};
    if (!parseFirmwareHeader(fw, sz, hd)) {
        return 0;
    }
    return hd.ucodeVersion;
}

struct Gfx9UcodeSlice {
    Gfx9UcodeHeader header {};
    const uint8_t* payload {nullptr};
    size_t payloadSize {0};
    bool valid {false};
};

/**
 * Extracts the validated microcode payload slice (skipping the common_firmware_header)
 * for `role` from the embedded FirmwareStore.
 */
inline Gfx9UcodeSlice extractEmbeddedUcodeSlice(const HardwareProfile& profile, FirmwareRole role) {
    size_t sz         = 0;
    const uint8_t* fw = FirmwareStore::getFirmwareForRole(profile, role, sz);
    Gfx9UcodeSlice slice {};
    if (!parseFirmwareHeader(fw, sz, slice.header)) {
        return slice;
    }
    slice.payload     = fw + slice.header.ucodeArrayOffsetBytes;
    slice.payloadSize = slice.header.ucodeSizeBytes;
    slice.valid       = (slice.payloadSize > 0);
    return slice;
}

struct RlcV21Slices {
    uint32_t cntlOff {0};
    uint32_t cntlSz {0};
    uint32_t gpmOff {0};
    uint32_t gpmSz {0};
    uint32_t srmOff {0};
    uint32_t srmSz {0};
};

/**
 * Parses RLC firmware v2.1+ save-and-restore slice descriptors after verifying
 * header version and bounds.
 */
inline bool parseRlcV21Slices(const uint8_t* data, size_t size, RlcV21Slices& out) {
    Gfx9UcodeHeader hdr {};
    if (!parseFirmwareHeader(data, size, hdr)) {
        return false;
    }
    // Note: some linux-firmware v2.1 blobs (e.g. raven2_rlc.bin) report headerSizeBytes == 104
    // while still populating the v2.1 slice table at offsets 116..155 inside the 256-byte header.
    if (hdr.headerVersionMajor != 2U || hdr.headerVersionMinor < 1U || hdr.ucodeArrayOffsetBytes < 156U ||
        size < 156U) {
        return false;
    }
    out.cntlSz  = readLe32(data + 116U);
    out.cntlOff = readLe32(data + 120U);
    out.gpmSz   = readLe32(data + 132U);
    out.gpmOff  = readLe32(data + 136U);
    out.srmSz   = readLe32(data + 148U);
    out.srmOff  = readLe32(data + 152U);

    auto fits = [size](uint32_t off, uint32_t sz) -> bool {
        return sz == 0U || (static_cast<uint64_t>(off) + static_cast<uint64_t>(sz) <= static_cast<uint64_t>(size));
    };
    return fits(out.cntlOff, out.cntlSz) && fits(out.gpmOff, out.gpmSz) && fits(out.srmOff, out.srmSz);
}

struct MecV1JumpTable {
    uint32_t ucodeOffsetBytes {0};
    uint32_t jtOffsetBytes {0};
    uint32_t jtSizeBytes {0};
};

/**
 * Parses GFX/MEC firmware v1.x jump-table offset and size after verifying
 * header version and bounds.
 */
inline bool parseMecV1JumpTable(const uint8_t* data, size_t size, MecV1JumpTable& out) {
    Gfx9UcodeHeader hdr {};
    if (!parseFirmwareHeader(data, size, hdr)) {
        return false;
    }
    if (hdr.headerVersionMajor != 1U || hdr.headerSizeBytes < 44U || size < 44U) {
        return false;
    }
    const uint64_t jtOff = static_cast<uint64_t>(readLe32(data + 36U)) * 4ULL;
    const uint64_t jtSz  = static_cast<uint64_t>(readLe32(data + 40U)) * 4ULL;
    const uint64_t total = static_cast<uint64_t>(hdr.ucodeArrayOffsetBytes) + jtOff + jtSz;
    if (jtOff > UINT32_MAX || jtSz > UINT32_MAX || total > static_cast<uint64_t>(size)) {
        return false;
    }
    out.ucodeOffsetBytes = hdr.ucodeArrayOffsetBytes;
    out.jtOffsetBytes    = static_cast<uint32_t>(jtOff);
    out.jtSizeBytes      = static_cast<uint32_t>(jtSz);
    return true;
}

struct TaV1Slice {
    uint32_t offsetBytes {0};
    uint32_t sizeBytes {0};
};

/**
 * Parses TA firmware v1.x HDCP/DTM slice offset and size after verifying
 * header version and bounds.
 */
inline bool parseTaV1Slice(const uint8_t* data, size_t size, bool isHdcp, bool isDtm, TaV1Slice& out) {
    Gfx9UcodeHeader hdr {};
    if (!parseFirmwareHeader(data, size, hdr)) {
        return false;
    }
    if (hdr.headerVersionMajor != 1U || hdr.headerSizeBytes < 92U || size < 92U) {
        return false;
    }
    uint32_t relOff = 0U;
    uint32_t relSz  = 0U;
    if (isHdcp) {
        relOff = readLe32(data + 60U);
        relSz  = readLe32(data + 64U);
    } else if (isDtm) {
        relOff = readLe32(data + 72U);
        relSz  = readLe32(data + 76U);
    }
    const uint64_t absOff = static_cast<uint64_t>(hdr.ucodeArrayOffsetBytes) + static_cast<uint64_t>(relOff);
    if (absOff > UINT32_MAX || absOff + static_cast<uint64_t>(relSz) > static_cast<uint64_t>(size)) {
        return false;
    }
    out.offsetBytes = static_cast<uint32_t>(absOff);
    out.sizeBytes   = relSz;
    return true;
}

inline bool containsInsensitive(const char* hay, const char* needle) {
    if (hay == nullptr || needle == nullptr || *needle == '\0') {
        return false;
    }
    auto lower = [](char c) -> char { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; };
    for (const char* p = hay; *p != '\0'; ++p) {
        size_t i = 0;
        while (needle[i] != '\0' && p[i] != '\0' && lower(p[i]) == lower(needle[i])) {
            ++i;
        }
        if (needle[i] == '\0') {
            return true;
        }
    }
    return false;
}

/**
 * Maps an Apple AMDFirmwareDirectory firmware key name (e.g. "mec2", "sdma0",
 * "rlc", "gpu_info", "dmcub") to a FirmwareRole in FirmwareStore.
 */
inline bool mapFirmwareNameToRole(const char* name, FirmwareRole& outRole) {
    if (name == nullptr) {
        return false;
    }
    if (containsInsensitive(name, "gpu_info")) {
        outRole = FirmwareRole::GpuInfo;
    } else if (containsInsensitive(name, "dmcu")) {
        outRole = FirmwareRole::Dmcu;
    } else if (containsInsensitive(name, "mec2")) {
        outRole = FirmwareRole::Mec2;
    } else if (containsInsensitive(name, "mec")) {
        outRole = FirmwareRole::Mec;
    } else if (containsInsensitive(name, "pfp")) {
        outRole = FirmwareRole::Pfp;
    } else if (containsInsensitive(name, "sdma")) {
        outRole = FirmwareRole::Sdma;
    } else if (containsInsensitive(name, "rlc")) {
        outRole = FirmwareRole::Rlc;
    } else if (containsInsensitive(name, "vcn")) {
        outRole = FirmwareRole::Vcn;
    } else if (containsInsensitive(name, "asd")) {
        outRole = FirmwareRole::Asd;
    } else if (containsInsensitive(name, "ce")) {
        outRole = FirmwareRole::Ce;
    } else if (containsInsensitive(name, "me")) {
        outRole = FirmwareRole::Me;
    } else if (containsInsensitive(name, "ta")) {
        outRole = FirmwareRole::Ta;
    } else {
        return false;
    }
    return true;
}

#ifdef KERNEL
/**
 * How far the Vega10 accelerator got before giving up.
 *
 * `AMDRadeonX5000_AMDGraphicsAccelerator::start()` resolves the device type on
 * its provider before doing anything else, so a zero `setDeviceTypeCalls` means
 * `start()` never ran at all (the personality never matched, or the kext never
 * loaded), while a non-zero count with a zero `deviceType` means it ran but the
 * APU id is absent from Apple's Vega10-only table at 0x4416860.
 */
/// Diagnostic-only counters for the check "did the void-ABI GFXOFF suppression
/// actually run on this boot". Filled in by the hardwareDidStart wrappers.
struct GfxOffProbe {
    bool routed {false};        ///< AMDRTHardware::hardwareDidStart symbol routed
    uint32_t fieldOffset {0};   ///< offset the extraction resolved (per-OS)
    uint32_t ran {0};           ///< RT wrapper actually executed
    uint32_t cleared {0};       ///< the capability byte went 1 -> 0
    uint32_t before {0xFF};
    uint32_t after {0xFF};
    uint32_t gfx9Ran {0};       ///< GFX9 wrapper executed (it owns gfxOffSupported)
    uint32_t gfx9Before {0xFF}; ///< gfxOffSupported just after the original returned
    uint32_t gfx9After {0xFF};  ///< gfxOffSupported after our forced clear
    uint32_t gfx9GfxOff {0xFF}; ///< GFX9 isGfxOff() after the original (GFXOFF enabled?)
};

struct AccelAttachProbe {
    uint32_t x5000Patched {0};
    uint32_t probeCalls {0};
    uint32_t probeOk {0};
    uint32_t startCalls {0};
    uint32_t startOk {0};
    uint32_t hwIfCalls {0};
    uint32_t hwIfOk {0};
    uint32_t gfx9InitCalls {0};
    uint32_t gfx9InitOk {0};
    uint32_t rtInitCalls {0};
    uint32_t rtInitOk {0};
    uint32_t hwInitCalls {0};
    uint32_t hwInitOk {0};
    uint32_t setupCailCalls {0};
    uint32_t setupCailOk {0};
    uint32_t initTtlCalls {0};
    uint32_t initTtlOk {0};
    uint32_t ttlInitRet {0xFFFFFFFFu};
    uint32_t ttlFbCalls {0};
    uint32_t ttlIcmPresent {0xFFu};
    uint32_t ttlVoidRet {0xFFFFFFFFu};
    uint32_t ttlCoreRet {0xFFFFFFFFu};
    uint32_t ttlSwOk {0xFFu};
    uint32_t ttlHwOk {0xFFu};
    uint32_t pspSwRet {0xFFFFFFFFu};
    uint32_t pspHwRet {0xFFFFFFFFu};
    uint32_t pspCmdCnt {0};
    uint32_t pspFailCmd {0xFFu};
    uint32_t pspFailFw {0xFFu};
    uint32_t pspFailSz {0};
    uint32_t pspFailRes {0xFFFFFFFFu};
    uint32_t pspRngRet {0xFFFFFFFFu};
    uint32_t pspTmrRet {0xFFFFFFFFu};
    uint32_t pspDtmRet {0xFFFFFFFFu};
    uint32_t pspNpRet {0xFFFFFFFFu};
    uint32_t smuSwRet {0xFFFFFFFFu};
    uint32_t smuHwRet {0xFFFFFFFFu};
    uint32_t gcSwRet {0xFFFFFFFFu};
    uint32_t gcHwRet {0xFFFFFFFFu};
    uint32_t sdmaSwRet {0xFFFFFFFFu};
    uint32_t sdmaHwRet {0xFFFFFFFFu};
    uint32_t initHwCalls {0};
    uint32_t initHwLastRes {0};
    uint32_t allocEngCalls {0};
    uint32_t allocEngOk {0};
    uint32_t gfxEngCalls {0};
    uint32_t gfxEngLastRes {0};
    uint32_t initCailCalls {0};
    uint32_t initCailOk {0};
    uint32_t initHwEngCalls {0};
    uint32_t initHwEngOk {0};
    uint32_t setupAlignCalls {0};
    uint32_t setupAlignOk {0};
    uint32_t setDeviceTypeCalls {0};
};

class AccelX5000 {
public:
    static void processX5000(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                             const HardwareProfile& profile);
    static void processHWServices(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                  const HardwareProfile& profile);
    static void processHWLibs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                              const HardwareProfile& profile);
    static void publishDiagnostics(IORegistryEntry* target);
    static void publishHwLibsDiagnostics(IORegistryEntry* target);
    static const SubsystemStatus& status();
    static const SubsystemStatus& hwLibsStatus();
    static AccelAttachProbe attachProbe();

    struct GfxOffProbe {
        bool routed {false};
        uint32_t fieldOffset {0};
        uint32_t ran {0};
        uint32_t cleared {0};
        uint32_t before {0xFF};
        uint32_t after {0xFF};
        uint32_t gfx9Ran {0};
        uint32_t gfx9Before {0xFF};
        uint32_t gfx9After {0xFF};
        uint32_t gfx9GfxOff {0xFF};
    };
    static GfxOffProbe gfxOffProbe();
    /// -tadbg: publishes turboapu-gfxoff-* and turboapu-compute-submits on the iGPU node.
    static void publishDiagnosticsStructural(IORegistryEntry* target);
};
#endif

} // namespace TurboAPU::VegaGfx9
