//
//  DisplayProtocol.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Subsystems/Display/DisplayProtocol.hpp>
#include <Backends/VegaGfx9/DisplayX6000.hpp>
#include <Core/Controller.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTypes.h>
#include <Subsystems/Display/Backlight.hpp>
#include <string.h>

namespace TurboAPU::Subsystems::Display {

namespace {

// AMD Display Core and AGDC structure offsets verified in AMDRadeonX6000Framebuffer (macOS 13-26).
constexpr uint32_t kSignalEdp          = 1U << 7U; ///< SIGNAL_TYPE_EDP in dc_link::connector_signal.
constexpr int32_t kDcStatusOk          = 1;        ///< DC_OK returned by core_link_{read,write}_dpcd.
constexpr size_t kDdcLinkOffset        = 0x20U;    ///< ddc_service::link pointer offset.
constexpr size_t kDdcEdidLengthOffset  = 0x2CU;    ///< ddc_service::edid_buf_len offset (bytes).
constexpr size_t kDdcEdidBufferOffset  = 0x30U;    ///< ddc_service::edid_buf inline EDID buffer offset.
constexpr size_t kDcLinkSignalOffset   = 0x38U;    ///< dc_link::connector_signal offset.
constexpr size_t kAgdcAuxRequestSize   = 0x50U;    ///< Expected sizeof(AGDCStreamAccessAUX_t).
constexpr size_t kAgdcAuxMaxPayload    = 64U;      ///< Maximum payload bytes in AGDCStreamAccessAUX_t.
constexpr size_t kMaxProviderWalkDepth = 4U;       ///< Maximum IORegistry parent hops to reach APU PCI device.
constexpr uint32_t kMaxEdidRepairLogs  = 4U;       ///< Cap on repetitive EDID repair SYSLOG lines.
constexpr uint32_t kMaxRateNormLogs    = 4U;       ///< Cap on repetitive rate normalization DBGLOG lines.

// x86-64 opcode constants for call-site decoding and frame-prologue verification.
constexpr uint8_t kX86CallRel32Opcode = 0xE8U;
constexpr size_t kX86CallRel32Size    = 5U;
constexpr uint8_t kX86FramePrologue[] = {0x55U, 0x48U, 0x89U, 0xE5U}; // push rbp; mov rbp, rsp

/**
 * @brief Binary layout of AGDCStreamAccessAUX_t passed to AmdAgdcServices::auxStreamTransfer.
 */
struct AgdcAuxRequest {
    uint32_t port;                    ///< AGDC connector port index.
    uint32_t reserved;                ///< Reserved/zeroed by caller.
    uint32_t address;                 ///< 20-bit DPCD register address.
    uint8_t size;                     ///< Transfer length in bytes (1..64).
    uint8_t isWrite;                  ///< 0 for DPCD read, non-zero for DPCD write.
    uint16_t status;                  ///< 0 indicates transfer success.
    uint8_t data[kAgdcAuxMaxPayload]; ///< In/out DPCD payload bytes.
};
static_assert(sizeof(AgdcAuxRequest) == kAgdcAuxRequestSize, "AgdcAuxRequest ABI drift");

using EdidQueryFn         = uint32_t (*)(void* ddc);
using CoreLinkReadDpcdFn  = int32_t (*)(void* link, uint32_t address, uint8_t* data, uint32_t size);
using CoreLinkWriteDpcdFn = int32_t (*)(void* link, uint32_t address, const uint8_t* data, uint32_t size);
using AuxStreamTransferFn = IOReturn (*)(void* self, void* request, size_t length);

IOLock* gProtocolLock                = nullptr;
mach_vm_address_t gOrgEdidQuery      = 0;
mach_vm_address_t gOrgCoreLinkRead   = 0;
CoreLinkWriteDpcdFn gFnCoreLinkWrite = nullptr;
mach_vm_address_t gOrgAuxTransfer    = 0;
uint32_t gSourceMaxLinkRateKhz       = 0;
bool gEdpRateTableProbed             = false;
uint8_t gNormalizedEdpRate           = 0U;
bool gAgdcEdpPortKnown               = false;
uint32_t gAgdcEdpPort                = 0U;
uint32_t gProtocolEpoch              = 0U;
uint32_t gPowerUpEpoch               = 0U;
bool gEdpLinkObserved                = false;
uint32_t gEdidMaxLuminanceMillinits  = 0U;
uint32_t gEdidRepairLogCount         = 0U;
uint32_t gRateNormLogCount           = 0U;
uint32_t gCoreRateNormLogCount       = 0U;

bool isEmbeddedEdpLink(const void* link) {
    if (link == nullptr) {
        return false;
    }
    const uint32_t signal =
        *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(link) + kDcLinkSignalOffset);
    if (signal != kSignalEdp) {
        return false;
    }
    const void* embedded = Backlight::embeddedLink();
    return embedded == nullptr || link == embedded;
}

bool isEmbeddedEdpDdc(const void* ddc) {
    if (ddc == nullptr) {
        return false;
    }
    const void* link = *reinterpret_cast<void* const*>(reinterpret_cast<uintptr_t>(ddc) + kDdcLinkOffset);
    return isEmbeddedEdpLink(link);
}

bool isApuOwnedAgdcServices(void* self) {
    auto* const igpu = Controller::singleton().pci().igpu();
    if (igpu == nullptr || self == nullptr) {
        return false;
    }
    auto* svc = OSDynamicCast(IOService, static_cast<OSObject*>(self));
    if (svc == nullptr) {
        return false;
    }
    IOService* cur = svc->getProvider();
    for (size_t depth = 0; depth < kMaxProviderWalkDepth && cur != nullptr; ++depth) {
        if (cur == igpu) {
            return true;
        }
        cur = cur->getProvider();
    }
    return false;
}

// Must be called with gProtocolLock held. Drops cached rate/port state after wake power-up.
uint32_t syncProtocolEpochLocked() {
    const uint32_t liveEpoch = __atomic_load_n(&gPowerUpEpoch, __ATOMIC_ACQUIRE);
    if (gProtocolEpoch != liveEpoch) {
        gProtocolEpoch      = liveEpoch;
        gEdpRateTableProbed = false;
        gNormalizedEdpRate  = 0U;
        gAgdcEdpPortKnown   = false;
        gAgdcEdpPort        = 0U;
    }
    return liveEpoch;
}

bool directAgdcAuxRead(void* services, uint32_t port, uint32_t address, uint8_t* outData, uint8_t length) {
    if (services == nullptr || gOrgAuxTransfer == 0 || outData == nullptr || length == 0U ||
        length > kAgdcAuxMaxPayload) {
        return false;
    }
    AgdcAuxRequest req {};
    req.port    = port;
    req.address = address;
    req.size    = length;
    req.isWrite = 0U;
    const IOReturn res = reinterpret_cast<AuxStreamTransferFn>(gOrgAuxTransfer)(services, &req, sizeof(req));
    if (res != kIOReturnSuccess || req.status != 0U || req.size < length) {
        return false;
    }
    memcpy(outData, req.data, length);
    return true;
}

enum class PatternMatchStatus : uint8_t {
    Absent = 0,
    Unique,
    Ambiguous,
};

bool isWithinRegion(mach_vm_address_t addr, size_t span, mach_vm_address_t slide, size_t size) {
    if (slide == 0 || size > (UINT64_MAX - slide) || addr < slide || size < span) {
        return false;
    }
    return (addr - slide) <= (size - span);
}

bool isValidCodePrologue(mach_vm_address_t target, mach_vm_address_t slide, size_t size) {
    if (!isWithinRegion(target, sizeof(kX86FramePrologue), slide, size)) {
        return false;
    }
    return memcmp(reinterpret_cast<const void*>(target), kX86FramePrologue, sizeof(kX86FramePrologue)) == 0;
}

/**
 * @brief Classifies whether a pattern matches zero, one, or multiple times inside a kext image.
 *
 * @param[in]  slide   Base virtual address of the mapped image region.
 * @param[in]  size    Mapped byte size of the region.
 * @param[in]  pattern Expected byte sequence.
 * @param[in]  mask    Optional bitmask of length len, or nullptr for exact match.
 * @param[in]  len     Length of pattern in bytes.
 * @param[out] outAddr Receives the matching virtual address when Unique is returned, or 0 otherwise.
 *
 * @return PatternMatchStatus::Unique if exactly one hit exists, Absent if none, Ambiguous if > 1.
 */
PatternMatchStatus classifyPatternMatch(mach_vm_address_t slide, size_t size, const uint8_t* pattern,
                                        const uint8_t* mask, size_t len, mach_vm_address_t& outAddr) {
    outAddr = 0;
    if (slide == 0 || size > (UINT64_MAX - slide) || size < len || pattern == nullptr || len == 0) {
        return PatternMatchStatus::Absent;
    }
    const auto* base = reinterpret_cast<const uint8_t*>(slide);
    const auto* hit  = PatchUtils::findPattern(base, size, pattern, mask, len);
    if (hit == nullptr) {
        return PatternMatchStatus::Absent;
    }
    const size_t nextOffset = static_cast<size_t>(hit - base) + 1U;
    if (nextOffset <= size - len &&
        PatchUtils::findPattern(base + nextOffset, size - nextOffset, pattern, mask, len) != nullptr) {
        return PatternMatchStatus::Ambiguous;
    }
    outAddr = reinterpret_cast<mach_vm_address_t>(hit);
    return PatternMatchStatus::Unique;
}

/**
 * @brief Decodes an x86-64 CALL rel32 target inside [slide, slide + size) without wraparound.
 *
 * @param[in] callOpcodeAddr Virtual address of the 0xE8 CALL opcode byte.
 * @param[in] slide          Base virtual address of the kext text segment.
 * @param[in] size           Byte length of the kext text segment.
 *
 * @return Verified target address starting with a standard frame prologue, or 0 on failure.
 */
mach_vm_address_t decodeRel32CallTarget(mach_vm_address_t callOpcodeAddr, mach_vm_address_t slide, size_t size) {
    if (!isWithinRegion(callOpcodeAddr, kX86CallRel32Size, slide, size)) {
        return 0;
    }
    const auto* inst = reinterpret_cast<const uint8_t*>(callOpcodeAddr);
    if (inst[0] != kX86CallRel32Opcode) {
        return 0;
    }
    int32_t rel = 0;
    memcpy(&rel, inst + 1U, sizeof(rel));
    const size_t nextOffset = static_cast<size_t>(callOpcodeAddr - slide) + kX86CallRel32Size;
    size_t targetOffset     = 0U;
    if (rel < 0) {
        const uint64_t backDistance = static_cast<uint64_t>(-static_cast<int64_t>(rel));
        if (backDistance > nextOffset) {
            return 0;
        }
        targetOffset = nextOffset - static_cast<size_t>(backDistance);
    } else {
        const uint64_t fwdDistance = static_cast<uint64_t>(rel);
        if (fwdDistance > size - nextOffset) {
            return 0;
        }
        targetOffset = nextOffset + static_cast<size_t>(fwdDistance);
    }
    const mach_vm_address_t target = slide + targetOffset;
    return isValidCodePrologue(target, slide, size) ? target : 0;
}

template <size_t N>
PatternMatchStatus resolveUniqueCallSiteTarget(const uint8_t (&sitePattern)[N], mach_vm_address_t slide, size_t size,
                                               mach_vm_address_t& outTarget) {
    static_assert(N >= 1U, "Call-site pattern must end with the 0xE8 CALL opcode");
    outTarget              = 0;
    mach_vm_address_t site = 0;
    const auto status      = classifyPatternMatch(slide, size, sitePattern, nullptr, N, site);
    if (status != PatternMatchStatus::Unique) {
        return status;
    }
    outTarget = decodeRel32CallTarget(site + (N - 1U), slide, size);
    return outTarget != 0 ? PatternMatchStatus::Unique : PatternMatchStatus::Absent;
}

uint32_t wrapEdidQuery(void* ddc) {
    const uint32_t bytes = gOrgEdidQuery != 0 ? reinterpret_cast<EdidQueryFn>(gOrgEdidQuery)(ddc) : 0U;
    if (ddc == nullptr || bytes < kEdidBlockSize || bytes > kEdidMaxBytes || (bytes % kEdidBlockSize) != 0U ||
        !isEmbeddedEdpDdc(ddc)) {
        return bytes;
    }
    const auto base       = reinterpret_cast<uintptr_t>(ddc);
    const uint32_t stored = *reinterpret_cast<const uint32_t*>(base + kDdcEdidLengthOffset);
    auto* edid            = reinterpret_cast<uint8_t*>(base + kDdcEdidBufferOffset);
    if (stored != bytes || !isValidEdidHeader(edid, bytes)) {
        return bytes;
    }

    __atomic_store_n(&gEdpLinkObserved, true, __ATOMIC_RELEASE);

    if (repairEdidDisplayId13(edid, bytes) &&
        __atomic_fetch_add(&gEdidRepairLogCount, 1U, __ATOMIC_RELAXED) < kMaxEdidRepairLogs) {
        SYSLOG("TurboAPU", "DisplayProtocol: repaired malformed DisplayID 1.3 extension (%u bytes)", bytes);
    }

    const uint32_t maxMn = parseCta861MaxLuminanceMillinits(edid, bytes);
    if (maxMn != 0U) {
        __atomic_store_n(&gEdidMaxLuminanceMillinits, maxMn, __ATOMIC_RELEASE);
        DBGLOG("TurboAPU", "DisplayProtocol: CTA-861 max luminance=%u millinits", maxMn);
    }
    return bytes;
}

template <typename ReadDpcdFn>
uint8_t probeOrGetNormalizedEdpRate(ReadDpcdFn&& readDpcd, const char* sourceTag) {
    uint32_t epoch     = 0U;
    bool rateProbed    = false;
    uint8_t cachedRate = 0U;

    IOLockLock(gProtocolLock);
    epoch      = syncProtocolEpochLocked();
    rateProbed = gEdpRateTableProbed;
    cachedRate = gNormalizedEdpRate;
    IOLockUnlock(gProtocolLock);

    if (rateProbed) {
        return cachedRate;
    }

    // Run DPCD AUX reads outside gProtocolLock to avoid lock inversion with powerUp callbacks.
    uint8_t edpRev = 0U;
    uint8_t rateTable[kDpcdSupportedRatesSize] {};
    if (!readDpcd(kDpcdAddrEdpRev, &edpRev, sizeof(edpRev)) || edpRev < kEdpDpcdRev14 ||
        !readDpcd(kDpcdAddrSupportedRates, rateTable, sizeof(rateTable))) {
        return 0U;
    }

    const uint8_t selectedRate =
        selectEdpMaxStandardLinkRate(edpRev, rateTable, sizeof(rateTable), gSourceMaxLinkRateKhz);
    bool newlyPublished = false;
    IOLockLock(gProtocolLock);
    if (syncProtocolEpochLocked() == epoch && !gEdpRateTableProbed) {
        gNormalizedEdpRate  = selectedRate;
        gEdpRateTableProbed = true;
        newlyPublished      = true;
    }
    cachedRate = gNormalizedEdpRate;
    IOLockUnlock(gProtocolLock);

    if (newlyPublished && cachedRate != 0U) {
        SYSLOG("TurboAPU", "DisplayProtocol: %s eDP 1.4+ rate table verified (rev=0x%02X -> rate=0x%02X)", sourceTag,
               edpRev, cachedRate);
    }
    return cachedRate;
}

int32_t wrapCoreLinkReadDpcd(void* link, uint32_t address, uint8_t* data, uint32_t size) {
    const int32_t res = gOrgCoreLinkRead != 0
                            ? reinterpret_cast<CoreLinkReadDpcdFn>(gOrgCoreLinkRead)(link, address, data, size)
                            : -1;
    if (res != kDcStatusOk || link == nullptr || data == nullptr || size == 0U || size > kAgdcAuxMaxPayload ||
        !isEmbeddedEdpLink(link)) {
        return res;
    }

    __atomic_store_n(&gEdpLinkObserved, true, __ATOMIC_RELEASE);

    uint32_t winBase = 0U;
    size_t rateIdx   = 0U;
    if (!findDpcdReceiverRateOffset(address, size, winBase, rateIdx) || data[rateIdx] != 0U) {
        return res;
    }

    // Apple's read_edp_cap skips DPCD 0x0010 when DPCD_REV < 0x13, leaving link_rate == 0 on
    // eDP 1.4 sinks reporting DPCD_REV 0x12. Leave DPCD_REV >= 0x13 untouched here so DAL's
    // own 0x0010 rate-table parser runs natively.
    auto* readOrig  = reinterpret_cast<CoreLinkReadDpcdFn>(gOrgCoreLinkRead);
    uint8_t dpcdRev = 0U;
    if (address == winBase) {
        dpcdRev = data[0];
    } else if (readOrig(link, winBase, &dpcdRev, sizeof(dpcdRev)) != kDcStatusOk) {
        return res;
    }
    if (dpcdRev != kDpcdRev12) {
        return res;
    }

    const uint8_t rate = probeOrGetNormalizedEdpRate(
        [readOrig, link](uint32_t dpcdAddr, uint8_t* buf, size_t len) {
            return readOrig(link, dpcdAddr, buf, static_cast<uint32_t>(len)) == kDcStatusOk;
        },
        "DAL");
    if (rate != 0U && normalizeEdpReceiverCaps(address, data, size, rate, /*onlyPreDpcd13=*/true)) {
        if (__atomic_fetch_add(&gCoreRateNormLogCount, 1U, __ATOMIC_RELAXED) < kMaxRateNormLogs) {
            DBGLOG("TurboAPU", "DisplayProtocol: DAL normalized DPCD 0x%04X MAX_LINK_RATE 0x00 -> 0x%02X", address,
                   rate);
        }
    }
    return res;
}

IOReturn wrapAuxStreamTransfer(void* self, void* request, size_t length) {
    const IOReturn res = gOrgAuxTransfer != 0
                             ? reinterpret_cast<AuxStreamTransferFn>(gOrgAuxTransfer)(self, request, length)
                             : kIOReturnUnsupported;
    if (res != kIOReturnSuccess || self == nullptr || request == nullptr || length != sizeof(AgdcAuxRequest)) {
        return res;
    }
    auto* req = static_cast<AgdcAuxRequest*>(request);
    if (req->isWrite != 0U || req->status != 0U || req->size == 0U || req->size > kAgdcAuxMaxPayload) {
        return res;
    }

    // Exit early for reads that do not return MAX_LINK_RATE == 0x00 so external ports see no extra AUX traffic.
    uint32_t winBase = 0U;
    size_t rateIdx   = 0U;
    if (!findDpcdReceiverRateOffset(req->address, req->size, winBase, rateIdx) || req->data[rateIdx] != 0U) {
        return res;
    }
    if ((!Backlight::hasEmbeddedPanel() && !__atomic_load_n(&gEdpLinkObserved, __ATOMIC_ACQUIRE)) ||
        !isApuOwnedAgdcServices(self)) {
        return res;
    }

    const uint32_t port = req->port;

    // Bind normalization to the APU's internal eDP AGDC port so external DP/Type-C sinks stay isolated.
    uint32_t epoch     = 0U;
    bool portKnown     = false;
    uint32_t boundPort = 0U;
    IOLockLock(gProtocolLock);
    epoch     = syncProtocolEpochLocked();
    portKnown = gAgdcEdpPortKnown;
    boundPort = gAgdcEdpPort;
    IOLockUnlock(gProtocolLock);
    if (portKnown && port != boundPort) {
        return res;
    }

    // Confirm DPCD_REV >= 0x12 even on single-byte reads of 0x0001 or 0x2201.
    uint8_t dpcdRev = 0U;
    if (req->address == winBase) {
        dpcdRev = req->data[0];
    } else if (!directAgdcAuxRead(self, port, winBase, &dpcdRev, sizeof(dpcdRev))) {
        return res;
    }
    if (dpcdRev < kDpcdRev12) {
        return res;
    }

    if (!portKnown) {
        uint8_t edpRev = 0U;
        if (!directAgdcAuxRead(self, port, kDpcdAddrEdpRev, &edpRev, sizeof(edpRev)) || edpRev < kEdpDpcdRev14) {
            return res;
        }
        IOLockLock(gProtocolLock);
        if (syncProtocolEpochLocked() == epoch) {
            if (!gAgdcEdpPortKnown) {
                gAgdcEdpPort      = port;
                gAgdcEdpPortKnown = true;
            }
            boundPort = gAgdcEdpPort;
            portKnown = gAgdcEdpPortKnown;
        }
        IOLockUnlock(gProtocolLock);
        if (portKnown && port != boundPort) {
            return res;
        }
    }

    const uint8_t rate = probeOrGetNormalizedEdpRate(
        [self, port](uint32_t dpcdAddr, uint8_t* buf, size_t len) {
            return directAgdcAuxRead(self, port, dpcdAddr, buf, static_cast<uint8_t>(len));
        },
        "AGDC");
    if (rate != 0U && normalizeEdpReceiverCaps(req->address, req->data, req->size, rate, /*onlyPreDpcd13=*/false)) {
        if (__atomic_fetch_add(&gRateNormLogCount, 1U, __ATOMIC_RELAXED) < kMaxRateNormLogs) {
            DBGLOG("TurboAPU", "DisplayProtocol: AGDC normalized DPCD 0x%04X MAX_LINK_RATE 0x00 -> 0x%02X",
                   req->address, rate);
        }
    }
    return res;
}

} // namespace

void DisplayProtocol::processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                         const HardwareProfile& profile) {
    if (gProtocolLock == nullptr) {
        gProtocolLock = IOLockAlloc();
        if (gProtocolLock == nullptr) {
            SYSLOG("TurboAPU", "DisplayProtocol: IOLockAlloc failed, skipping display protocol hooks");
            return;
        }
    }
    gSourceMaxLinkRateKhz = VegaGfx9::getDcnLinkPolicy(profile.dcn).maxLinkRateKhz;

    // 1. Pre-parser EDID query hook (dal_ddc_service_edid_query).
    //    Register-agnostic REX/ModRM masks tolerate compiler register reallocation across macOS 13-26:
    //      push rbp; mov rbp, rsp; push r15..rbx; sub rsp, imm8;
    //      mov <saved>, rdi; mov <ctx>, [rdi+0x18]; mov <link>, [rdi+0x20];
    //      cmp byte [<link>+disp32], 0; jne rel32
    static constexpr uint8_t kEdidQueryPat[] = {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48,
        0x83, 0xEC, 0x00, 0x48, 0x89, 0x00, 0x48, 0x8B, 0x00, 0x18, 0x48, 0x8B, 0x00, 0x20,
        0x80, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00,
    };
    static constexpr uint8_t kEdidQueryMsk[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0x00, 0xFE, 0xFF, 0x00, 0xFB, 0xFF, 0x00, 0xFF, 0xFB, 0xFF, 0x00, 0xFF,
        0xFF, 0xF8, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF,
    };
    static_assert(sizeof(kEdidQueryPat) == sizeof(kEdidQueryMsk), "kEdidQueryPat/kEdidQueryMsk size mismatch");
    mach_vm_address_t edidTarget = patcher.solveSymbol(id, "_dal_ddc_service_edid_query", slide, size);
    if (edidTarget == 0) {
        patcher.clearError();
        if (slide != 0 && size <= (UINT64_MAX - slide)) {
            if (const auto* hit = PatchUtils::findUniquePattern(reinterpret_cast<const uint8_t*>(slide), size,
                                                                kEdidQueryPat, kEdidQueryMsk, sizeof(kEdidQueryPat))) {
                edidTarget = reinterpret_cast<mach_vm_address_t>(hit);
            }
        }
    }
    if (edidTarget != 0) {
        gOrgEdidQuery =
            patcher.routeFunction(edidTarget, reinterpret_cast<mach_vm_address_t>(wrapEdidQuery), true, true);
        patcher.clearError();
    }

    // 2. AMD DAL DPCD transport (core_link_read_dpcd and core_link_write_dpcd).
    //    ABI-fixed argument registers (esi = DPCD addr, ecx = length) inside DC AUX backlight routines:
    //      dc_link_get_backlight_level_nits: mov esi, 0x326; mov ecx, 8; call core_link_read_dpcd
    //      dc_link_set_backlight_level_nits: mov esi, 0x32E; mov ecx, 1; call core_link_write_dpcd
    //      dc_link_backlight_enable_aux:     mov esi, 0x32F; mov ecx, 1; call core_link_write_dpcd
    static constexpr uint8_t kGetNitsReadCallPat[] = {
        0xBE, 0x26, 0x03, 0x00, 0x00, 0xB9, 0x08, 0x00, 0x00, 0x00, 0xE8,
    };
    static_assert(kGetNitsReadCallPat[sizeof(kGetNitsReadCallPat) - 1U] == kX86CallRel32Opcode,
                  "kGetNitsReadCallPat must end with CALL rel32");
    mach_vm_address_t readDpcdTarget = patcher.solveSymbol(id, "_core_link_read_dpcd", slide, size);
    if (readDpcdTarget == 0) {
        patcher.clearError();
        if (resolveUniqueCallSiteTarget(kGetNitsReadCallPat, slide, size, readDpcdTarget) !=
            PatternMatchStatus::Unique) {
            readDpcdTarget = 0;
        }
    }
    if (readDpcdTarget != 0) {
        gOrgCoreLinkRead = patcher.routeFunction(
            readDpcdTarget, reinterpret_cast<mach_vm_address_t>(wrapCoreLinkReadDpcd), true, true);
        patcher.clearError();
    }

    static constexpr uint8_t kSetNitsWriteCallPat[] = {
        0xBE, 0x2E, 0x03, 0x00, 0x00, 0xB9, 0x01, 0x00, 0x00, 0x00, 0xE8,
    };
    static constexpr uint8_t kAuxEnableWriteCallPat[] = {
        0xBE, 0x2F, 0x03, 0x00, 0x00, 0xB9, 0x01, 0x00, 0x00, 0x00, 0xE8,
    };
    static_assert(kSetNitsWriteCallPat[sizeof(kSetNitsWriteCallPat) - 1U] == kX86CallRel32Opcode &&
                      kAuxEnableWriteCallPat[sizeof(kAuxEnableWriteCallPat) - 1U] == kX86CallRel32Opcode,
                  "DPCD write call-site patterns must end with CALL rel32");
    mach_vm_address_t writeDpcdTarget = patcher.solveSymbol(id, "_core_link_write_dpcd", slide, size);
    if (writeDpcdTarget == 0) {
        patcher.clearError();
        mach_vm_address_t setNitsTarget   = 0;
        mach_vm_address_t auxEnableTarget = 0;
        const auto setStatus = resolveUniqueCallSiteTarget(kSetNitsWriteCallPat, slide, size, setNitsTarget);
        const auto auxStatus = resolveUniqueCallSiteTarget(kAuxEnableWriteCallPat, slide, size, auxEnableTarget);
        if (setStatus == PatternMatchStatus::Ambiguous || auxStatus == PatternMatchStatus::Ambiguous) {
            writeDpcdTarget = 0;
        } else if (setStatus == PatternMatchStatus::Unique && auxStatus == PatternMatchStatus::Unique) {
            writeDpcdTarget = (setNitsTarget == auxEnableTarget) ? setNitsTarget : 0;
        } else if (setStatus == PatternMatchStatus::Unique) {
            writeDpcdTarget = setNitsTarget;
        } else if (auxStatus == PatternMatchStatus::Unique) {
            writeDpcdTarget = auxEnableTarget;
        }
    }
    gFnCoreLinkWrite = reinterpret_cast<CoreLinkWriteDpcdFn>(writeDpcdTarget);

    // 3. Exported AGDC AUX transfer hook for WindowServer/AGDC eDP 1.4+ rate normalization.
    PatchUtils::routeSymbolSafe(
        patcher, id, "__ZN30AMDRadeonX6000_AmdAgdcServices17auxStreamTransferEP21AGDCStreamAccessAUX_tm",
        reinterpret_cast<mach_vm_address_t>(wrapAuxStreamTransfer), gOrgAuxTransfer, slide, size);

    SYSLOG("TurboAPU", "DisplayProtocol: hooks edid=%d dpcdR=%d dpcdW=%d aux=%d maxRateKhz=%u",
           gOrgEdidQuery != 0 ? 1 : 0, gOrgCoreLinkRead != 0 ? 1 : 0, gFnCoreLinkWrite != nullptr ? 1 : 0,
           gOrgAuxTransfer != 0 ? 1 : 0, gSourceMaxLinkRateKhz);
}

void DisplayProtocol::onControllerPowerUp() {
    // Lock-free epoch bump avoids lock inversion when called from AmdRadeonController::powerUp.
    __atomic_fetch_add(&gPowerUpEpoch, 1U, __ATOMIC_ACQ_REL);
}

bool DisplayProtocol::hasAuxTransport(const void* link) {
    return link != nullptr && gOrgCoreLinkRead != 0 && gFnCoreLinkWrite != nullptr &&
           link == Backlight::embeddedLink() && isEmbeddedEdpLink(link);
}

bool DisplayProtocol::readEdpDpcd(void* link, uint32_t address, uint8_t* outData, uint8_t length) {
    if (outData == nullptr || length == 0U || length > kAgdcAuxMaxPayload || !hasAuxTransport(link)) {
        return false;
    }
    return reinterpret_cast<CoreLinkReadDpcdFn>(gOrgCoreLinkRead)(link, address, outData, length) == kDcStatusOk;
}

bool DisplayProtocol::writeEdpDpcd(void* link, uint32_t address, const uint8_t* data, uint8_t length) {
    if (data == nullptr || length == 0U || length > kAgdcAuxMaxPayload || !hasAuxTransport(link)) {
        return false;
    }
    return gFnCoreLinkWrite(link, address, data, length) == kDcStatusOk;
}

uint32_t DisplayProtocol::edidMaxLuminanceMillinits() {
    return __atomic_load_n(&gEdidMaxLuminanceMillinits, __ATOMIC_ACQUIRE);
}

} // namespace TurboAPU::Subsystems::Display
