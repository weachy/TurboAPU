//
//  Backlight.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Subsystems/Display/Backlight.hpp>
#include <Subsystems/Display/BacklightPanelData.hpp>
#include <Subsystems/Display/DisplayProtocol.hpp>
#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_devinfo.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IONotifier.h>
#include <IOKit/IOService.h>
#include <IOKit/graphics/IOGraphicsTypes.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>

namespace TurboAPU::Subsystems::Display {

namespace {

Backlight::TimingRecorderFn gTimingRecorder = nullptr;

inline void emitTiming(const char* line) {
    if (gTimingRecorder != nullptr) {
        gTimingRecorder(line);
    }
}

// AMD Display Core signal types, IOKit attributes, and backlight hardware ceilings.
constexpr uint32_t kSignalLvds                 = 1U << 3U;  ///< SIGNAL_TYPE_LVDS in dc_link::connector_signal.
constexpr uint32_t kSignalEdp                  = 1U << 7U;  ///< SIGNAL_TYPE_EDP in dc_link::connector_signal.
constexpr uint32_t kAttrBklt                   = 'bklt';    ///< IOFramebuffer connection attribute for backlight level.
constexpr uint32_t kDefaultMaxMillinits        = 400000U;   ///< Fallback 400 nits when EDID omits CTA-861 max luminance.
constexpr uint32_t kNitsTransitionMs           = 50U;       ///< Transition duration passed to dc_link_set_backlight_level_nits.
constexpr uint32_t kPwmHardwareMax             = 0xFFFFU;   ///< 16-bit full-scale duty passed to dc_link_set_backlight_level.
constexpr uint32_t kDcePwmFullScale            = 0x1FF00U;  ///< DCE 1.0 panel_cntl full-scale PWM register value.
constexpr uint32_t kDcePwmByteMax              = 0xFFU;     ///< DCE 1.0 8-bit duty component before left-shift by 8.
constexpr uint32_t kDcePwmShift                = 8U;        ///< Bit shift for DCE 1.0 panel_cntl PWM duty register.
constexpr uint16_t kDefaultPanelMaxPwm         = 0xFF7BU;   ///< Default F19Txxxx ceiling for generated panel curves.
constexpr uint32_t kDefaultDisplayProductId    = 0x9C7CU;   ///< Fallback DisplayProductID when EDID omits one.
constexpr uint32_t kDefaultPanelFamily         = 19U;       ///< Fallback AppleIntelPanel family when m_family offset is unresolved.
constexpr uint32_t kMaxPanelFamily             = 9999U;     ///< Upper sanity bound for F%uTxxxx dictionary key formatting.
constexpr uint32_t kDefaultPanelDictCapacity   = 32U;       ///< Initial capacity of synthesized ApplePanel dictionary.
constexpr uint64_t kNanosecondsPerMs           = 1000000ULL;
constexpr size_t kDcLinkSignalOffset           = 0x38U;     ///< dc_link::connector_signal offset (macOS 13-26).
constexpr size_t kDefaultDcLinkExtCapsOffset   = 0x28CU;    ///< Fallback dc_link::dpcd_sink_ext_caps offset.
constexpr size_t kDefaultDcLinkSkipAuxOffset   = 0x33CU;    ///< Fallback dc_link::aux_access_disabled offset.
constexpr size_t kDcLinkFieldMinOffset         = 0x100U;    ///< Lower sanity bound for decoded dc_link field offsets.
constexpr size_t kDcLinkFieldMaxOffset         = 0x800U;    ///< Upper sanity bound for decoded dc_link field offsets.
constexpr size_t kNitsPrologueScanBytes        = 0x58U;     ///< Prologue window scanned inside dc_link_set_backlight_level_nits.
constexpr size_t kRegDisp32OperandOffset       = 2U;        ///< Byte offset of disp32 inside 7-byte [rbx+disp32] opcodes.
constexpr size_t kPanelFamPrologueScanBytes    = 0x300U;    ///< Scan limit inside AppleIntelPanel::setDisplay.
constexpr uint32_t kApplePanelFamilyOffset     = 0x108U;    ///< AppleIntelPanel::m_family offset (macOS 13-26).
constexpr size_t kMaxChildScanLimit            = 32U;       ///< Bounded child walk when scanning framebuffer children.
constexpr size_t kMaxGrandChildScanLimit       = 16U;       ///< Bounded grandchild walk across IODisplayConnect to AppleBacklightDisplay.
constexpr size_t kMaxProviderWalkDepth         = 4U;        ///< Maximum IORegistry parent hops to verify APU ownership.
constexpr uint32_t kMaxBacklightLogs           = 4U;        ///< Cap on startup and failure SYSLOG lines.
constexpr uint32_t kMaxConnEnableLogs          = 8U;        ///< Cap on -tadbg kConnectionEnable timing entries.
constexpr uint32_t kWakeRestoreInitialDelayMs  = 1500U;     ///< First delayed retry after wake or early-boot failure.
constexpr uint32_t kWakeRestoreFollowUpDelayMs = 3500U;     ///< Second follow-up retry after link bring-up settles.
constexpr uintptr_t kWakeTokenStageMask        = 0xFFU;     ///< Low 8 bits of thread_call param carry stage index.
constexpr uint32_t kWakeTokenGenShift          = 8U;        ///< Upper bits of thread_call param carry generation.

// IOGraphicsTypes REV 72 Traditional Gamma SDR flag (absent from older MacKernelSDK headers).
constexpr uint16_t kTraditionalGammaSdr = 0x0020U;
constexpr uint16_t kHdrDynamicRangeMask = kIODynamicRangeHDR10 | kIODynamicRangeDolbyNormalMode |
                                          kIODynamicRangeDolbyTunnelMode | kIODynamicRangeTraditionalGammaHDR;
constexpr uint16_t kSdrDynamicRangeMask = kIODynamicRangeSDR | kTraditionalGammaSdr;

// x86-64 instruction signatures inside dc_link_set_backlight_level_nits(dc_link* rdi, ...):
//   cmp  byte ptr [rbx + disp32], 0x00  -> 80 BB <disp32> 00  (link->aux_access_disabled)
//   test byte ptr [rbx + disp32], 0x10  -> F6 83 <disp32> 10  (link->dpcd_sink_ext_caps.bits.oled)
static constexpr uint8_t kCmpRbxDisp32ZeroPat[]  = {0x80, 0xBB, 0x00, 0x00, 0x00, 0x00, 0x00};
static constexpr uint8_t kCmpRbxDisp32ZeroMsk[]  = {0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF};
static constexpr uint8_t kTestRbxDisp32OledPat[] = {0xF6, 0x83, 0x00, 0x00, 0x00, 0x00, 0x10};
static constexpr uint8_t kTestRbxDisp32OledMsk[] = {0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF};
static_assert(kTestRbxDisp32OledPat[6] == kDpcdSinkExtCapOled, "OLED bit mismatch in nits test signature");

// Little-endian encoding of AppleIntelPanel::m_family (+0x108) displacement (macOS 13-26).
static constexpr uint8_t kPanelFamilyDispPat[] = {0x08, 0x01, 0x00, 0x00};

enum class VesaBacklightResult : uint8_t {
    Unsupported = 0,
    Success,
    Failed,
};

using SetBacklightPwmFn  = bool (*)(void* link, uint32_t pwmValue, uint32_t unknown);
using SetBacklightNitsFn = bool (*)(void* link, bool isHdr, uint32_t millinits, uint32_t transitionMs);
using DceSetBacklightFn  = void (*)(void* panelCntl, uint32_t pwm);
using PanelCntlHwInitFn  = uint32_t (*)(void* panelCntl);
using LinkCreateFn       = void* (*)(void* initData);
using SetAttrFn          = IOReturn (*)(IOService* fb, IOIndex connectIndex, IOSelect attr, uintptr_t value);
using GetAttrFn          = IOReturn (*)(IOService* fb, IOIndex connectIndex, IOSelect attr, uintptr_t* value);
using GetCurrentModeFn   = IOReturn (*)(void* fb, IODisplayModeID* mode, IOIndex* depth);
using GetTimingInfoFn    = IOReturn (*)(void* fb, IODisplayModeID mode, IOTimingInformation* info);
using SetDisplayFn       = bool (*)(IOService* self, void* display);
using DoIntegerSetFn     = bool (*)(IOService* self, OSDictionary* params, const OSSymbol* paramName, uint32_t value);

bool gBacklightActive                = false;
bool gIsDcn10                        = false;
bool gFormatPatched                  = false;
bool gWasAsleep                      = false;
bool gWasLidClosed                   = false;
bool gDisplayPoweredOff              = false;
bool gPendingApply                   = false;
uint32_t gPanelFamOffset             = 0;
size_t gDcLinkExtCapsOffset          = kDefaultDcLinkExtCapsOffset;
size_t gDcLinkSkipAuxOffset          = kDefaultDcLinkSkipAuxOffset;
void* gEmbeddedLink                  = nullptr;
void* gPanelCntl                     = nullptr;
IOService* gEmbeddedFb               = nullptr;
IOService* gEmbeddedPanelObj         = nullptr;
IOLock* gBacklightLock               = nullptr;
uint32_t gCurLevel                   = 0;
uint32_t gMaxLevel                   = 0;
uint32_t gMaxLookupAttempts          = 0;
uint32_t gBkltSetCount               = 0;
uint32_t gFailLogCount               = 0;
uint32_t gConnEnableLogCount         = 0;
bool gLastRangeKnown                 = false;
bool gLastIsHdr                      = false;
bool gVesaCapsCached                 = false;
bool gVesaWriteVerified              = false;
bool gVesaRejected                   = false;
uint32_t gVesaCacheEpoch             = 0U;
uint32_t gVesaLiveEpoch              = 0U;
uint32_t gVesaWritersInFlight        = 0U;
uint32_t gVesaWriteGen               = 0U;
uint8_t gVesaCapRegs[kEdpBacklightCapRegCount] {};
uint32_t gWakeRestoreGen             = 0;
uint32_t gPowerUpCount               = 0;
IONotifier* gDisplayNotifier         = nullptr;
IONotifier* gPmInterest              = nullptr;
thread_call_t gWakeRestoreCall       = nullptr;
SetBacklightPwmFn gFnSetPwm          = nullptr;
SetBacklightNitsFn gFnSetNits        = nullptr;
DceSetBacklightFn gFnDceSetPwm       = nullptr;
GetCurrentModeFn gFnGetCurrentMode   = nullptr;
GetTimingInfoFn gFnGetTimingInfo     = nullptr;
mach_vm_address_t gOrgLinkCreate     = 0;
mach_vm_address_t gOrgPanelHwInit    = 0;
mach_vm_address_t gOrgSetAttr        = 0;
mach_vm_address_t gOrgGetAttr        = 0;
mach_vm_address_t gOrgPanelSetDisp   = 0;
mach_vm_address_t gOrgPanelDoIntSet  = 0;

uint64_t bootMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / kNanosecondsPerMs;
}

bool hasEmbeddedTarget() {
    return __atomic_load_n(&gEmbeddedLink, __ATOMIC_ACQUIRE) != nullptr ||
           (gIsDcn10 && __atomic_load_n(&gPanelCntl, __ATOMIC_ACQUIRE) != nullptr);
}

bool shouldLogFailure(bool logThis) {
    return logThis || (__atomic_fetch_add(&gFailLogCount, 1U, __ATOMIC_RELAXED) < kMaxBacklightLogs);
}

bool extractUniqueDisp32Offset(const uint8_t* fnBytes, size_t scanLen, const uint8_t* pattern, const uint8_t* mask,
                               size_t patternLen, size_t dispOffset, size_t& outOffset) {
    if (dispOffset + sizeof(uint32_t) > patternLen) {
        return false;
    }
    const auto* hit = PatchUtils::findUniquePattern(fnBytes, scanLen, pattern, mask, patternLen);
    if (hit == nullptr) {
        return false;
    }
    uint32_t disp = 0U;
    memcpy(&disp, hit + dispOffset, sizeof(disp));
    if (disp < kDcLinkFieldMinOffset || disp > kDcLinkFieldMaxOffset) {
        return false;
    }
    outOffset = disp;
    return true;
}

void resolveDcLinkOffsetsFromNits(mach_vm_address_t nitsAddr, mach_vm_address_t slide, size_t size) {
    if (nitsAddr == 0 || slide == 0 || size > (UINT64_MAX - slide) || nitsAddr < slide ||
        size < kNitsPrologueScanBytes || (nitsAddr - slide) > (size - kNitsPrologueScanBytes)) {
        return;
    }
    const auto* fnBytes = reinterpret_cast<const uint8_t*>(nitsAddr);
    extractUniqueDisp32Offset(fnBytes, kNitsPrologueScanBytes, kCmpRbxDisp32ZeroPat, kCmpRbxDisp32ZeroMsk,
                              sizeof(kCmpRbxDisp32ZeroPat), kRegDisp32OperandOffset, gDcLinkSkipAuxOffset);
    extractUniqueDisp32Offset(fnBytes, kNitsPrologueScanBytes, kTestRbxDisp32OledPat, kTestRbxDisp32OledMsk,
                              sizeof(kTestRbxDisp32OledPat), kRegDisp32OperandOffset, gDcLinkExtCapsOffset);
}

uint32_t resolvePanelFamilyOffset(mach_vm_address_t setDispAddr, mach_vm_address_t slide, size_t size) {
    if (setDispAddr == 0 || slide == 0 || size > (UINT64_MAX - slide) || setDispAddr < slide ||
        size < sizeof(kPanelFamilyDispPat) || (setDispAddr - slide) > (size - sizeof(kPanelFamilyDispPat))) {
        return 0U;
    }
    const size_t avail   = size - static_cast<size_t>(setDispAddr - slide);
    const size_t scanLen = avail < kPanelFamPrologueScanBytes ? avail : kPanelFamPrologueScanBytes;
    const auto* code     = reinterpret_cast<const uint8_t*>(setDispAddr);
    return PatchUtils::findPattern(code, scanLen, kPanelFamilyDispPat, nullptr, sizeof(kPanelFamilyDispPat)) != nullptr
               ? kApplePanelFamilyOffset
               : 0U;
}

/**
 * @brief Reads an unsigned integer field (min, max, or value) from an IODisplayParameters sub-dictionary.
 *
 * @param[in] params   Top-level IODisplayParameters dictionary.
 * @param[in] paramKey Parameter entry key (for example "linear-brightness").
 * @param[in] fieldKey Sub-field key inside the parameter dictionary (for example "max").
 *
 * @return Field value as uint32_t, or 0 if any key is missing or non-numeric.
 */
uint32_t readDisplayParamField(OSDictionary* params, const char* paramKey, const char* fieldKey) {
    if (params == nullptr || paramKey == nullptr || fieldKey == nullptr) {
        return 0U;
    }
    auto* sub = OSDynamicCast(OSDictionary, params->getObject(paramKey));
    if (sub == nullptr) {
        return 0U;
    }
    auto* num = OSDynamicCast(OSNumber, sub->getObject(fieldKey));
    return num != nullptr ? num->unsigned32BitValue() : 0U;
}

/// Reads linear-brightness.max from an IODisplay's IODisplayParameters property, or 0 if absent.
uint32_t readLinearBrightnessMax(IOService* entry) {
    if (entry == nullptr) {
        return 0U;
    }
    auto* params = OSDynamicCast(OSDictionary, entry->getProperty("IODisplayParameters"));
    return readDisplayParamField(params, "linear-brightness", "max");
}

/**
 * @brief Lazily resolves the brightness ceiling from the framebuffer's IODisplay child.
 *
 * gIOFirstMatchNotification fires before AppleIntelPanelA::setDisplay publishes
 * linear-brightness on macOS 13-26, so gMaxLevel can still be 0 on early bklt calls.
 * Walking the framebuffer's service-plane children avoids private Apple offsets.
 *
 * @param[in] fb Embedded AMDRadeonX6000_AmdRadeonFramebuffer instance.
 *
 * @return Cached or newly discovered linear-brightness.max, or 0 if not yet published.
 */
uint32_t resolveMaxLevelLazy(IOService* fb) {
    if (const uint32_t cached = __atomic_load_n(&gMaxLevel, __ATOMIC_ACQUIRE); cached != 0U) {
        return cached;
    }
    const uint32_t attempt = __atomic_add_fetch(&gMaxLookupAttempts, 1U, __ATOMIC_RELAXED);

    uint32_t found = 0;
    if (fb != nullptr) {
        found = readLinearBrightnessMax(fb);
        if (found == 0U) {
            if (auto* level1 = fb->getChildIterator(gIOServicePlane)) {
                size_t visited = 0;
                while (found == 0U && visited < kMaxChildScanLimit) {
                    auto* child = OSDynamicCast(IOService, level1->getNextObject());
                    if (child == nullptr) {
                        break;
                    }
                    ++visited;
                    found = readLinearBrightnessMax(child);
                    if (found != 0U) {
                        break;
                    }
                    if (auto* level2 = child->getChildIterator(gIOServicePlane)) {
                        size_t sub = 0;
                        while (found == 0U && sub < kMaxGrandChildScanLimit) {
                            auto* grandChild = OSDynamicCast(IOService, level2->getNextObject());
                            if (grandChild == nullptr) {
                                break;
                            }
                            ++sub;
                            found = readLinearBrightnessMax(grandChild);
                        }
                        level2->release();
                    }
                }
                level1->release();
            }
        }
    }
    if (found != 0U) {
        __atomic_store_n(&gMaxLevel, found, __ATOMIC_RELEASE);
        SYSLOG("TurboAPU", "Backlight: linear-brightness max=%u (lazy, attempt=%u)", found, attempt);
    } else if (attempt == 1U) {
        DBGLOG("TurboAPU", "Backlight: linear-brightness max not published yet, will retry");
    }
    return __atomic_load_n(&gMaxLevel, __ATOMIC_ACQUIRE);
}

bool isApuOwnedFramebuffer(IOService* fb) {
    if (fb == nullptr || fb->metaCast("AMDRadeonX6000_AmdRadeonFramebuffer") == nullptr) {
        return false;
    }
    auto* const igpu = Controller::singleton().pci().igpu();
    if (igpu == nullptr) {
        return false;
    }
    IOService* cur = fb->getProvider();
    for (size_t depth = 0; depth < kMaxProviderWalkDepth && cur != nullptr; ++depth) {
        if (cur == igpu) {
            return true;
        }
        cur = cur->getProvider();
    }
    return false;
}

/// Walks up to kMaxProviderWalkDepth providers from display (AppleBacklightDisplay -> display0 -> FB).
IOService* findApuOwnedFramebuffer(void* display) {
    if (display == nullptr) {
        return nullptr;
    }
    auto* svc = OSDynamicCast(IOService, static_cast<OSObject*>(display));
    for (size_t depth = 0; depth < kMaxProviderWalkDepth && svc != nullptr; ++depth) {
        if (isApuOwnedFramebuffer(svc)) {
            return svc;
        }
        svc = svc->getProvider();
    }
    return nullptr;
}

bool onBacklightDisplayMatch(void* target, void* refCon, IOService* newService, IONotifier* notifier) {
    (void)target;
    (void)refCon;
    (void)notifier;
    auto* parentFb = findApuOwnedFramebuffer(newService);
    if (parentFb == nullptr) {
        return false;
    }
    __atomic_store_n(&gEmbeddedFb, parentFb, __ATOMIC_RELEASE);
    const uint32_t maxLevel = readLinearBrightnessMax(newService);
    if (maxLevel == 0U) {
        DBGLOG("TurboAPU", "Backlight: AppleBacklightDisplay matched without linear-brightness yet");
        return false;
    }
    __atomic_store_n(&gMaxLevel, maxLevel, __ATOMIC_RELEASE);
    DBGLOG("TurboAPU", "Backlight: AppleBacklightDisplay max=%u", maxLevel);
    return true;
}

bool isPrimaryFramebufferIndexZero(IOService* fb) {
    if (auto* idx = OSDynamicCast(OSNumber, fb->getProperty("IOFBDependentIndex"))) {
        return idx->unsigned32BitValue() == 0U;
    }
    const char* loc = fb->getLocation();
    return loc != nullptr && loc[0] == '0' && loc[1] == '\0';
}

bool isEmbeddedFramebuffer(IOService* fb, IOIndex connectIndex) {
    if (!isApuOwnedFramebuffer(fb)) {
        return false;
    }
    if (auto* cached = __atomic_load_n(&gEmbeddedFb, __ATOMIC_ACQUIRE); cached != nullptr) {
        return fb == cached;
    }
    if (readLinearBrightnessMax(fb) != 0U) {
        __atomic_store_n(&gEmbeddedFb, fb, __ATOMIC_RELEASE);
        return true;
    }
    // Walk depth 2 to cover AMDRadeonX6000_AmdRadeonFramebuffer -> IODisplayConnect -> AppleBacklightDisplay.
    bool foundChild = false;
    if (auto* level1 = fb->getChildIterator(gIOServicePlane)) {
        size_t visited = 0;
        while (!foundChild && visited < kMaxChildScanLimit) {
            auto* child = OSDynamicCast(IOService, level1->getNextObject());
            if (child == nullptr) {
                break;
            }
            ++visited;
            if (child->metaCast("AppleBacklightDisplay") != nullptr || readLinearBrightnessMax(child) != 0U) {
                foundChild = true;
                break;
            }
            if (auto* level2 = child->getChildIterator(gIOServicePlane)) {
                size_t sub = 0;
                while (!foundChild && sub < kMaxGrandChildScanLimit) {
                    auto* grandChild = OSDynamicCast(IOService, level2->getNextObject());
                    if (grandChild == nullptr) {
                        break;
                    }
                    ++sub;
                    if (grandChild->metaCast("AppleBacklightDisplay") != nullptr ||
                        readLinearBrightnessMax(grandChild) != 0U) {
                        foundChild = true;
                    }
                }
                level2->release();
            }
        }
        level1->release();
    }
    if (foundChild) {
        __atomic_store_n(&gEmbeddedFb, fb, __ATOMIC_RELEASE);
        return true;
    }
    return connectIndex == 0 && hasEmbeddedTarget() && isPrimaryFramebufferIndexZero(fb);
}

bool queryDisplayDynamicRange(IOService* fb, bool& outIsHdr) {
    if (fb == nullptr || gFnGetCurrentMode == nullptr || gFnGetTimingInfo == nullptr ||
        fb->metaCast("AMDRadeonX6000_AmdRadeonFramebuffer") == nullptr) {
        return false;
    }
    IODisplayModeID mode = 0;
    IOIndex depth        = 0;
    IOTimingInformation timing {};
    timing.flags = kIODetailedTimingValid;

    const bool ok = (gFnGetCurrentMode(fb, &mode, &depth) == kIOReturnSuccess) &&
                    (gFnGetTimingInfo(fb, mode, &timing) == kIOReturnSuccess) &&
                    ((timing.flags & kIODetailedTimingValid) != 0U);
    if (!ok) {
        return false;
    }
    const uint16_t range = timing.detailedInfo.v2.dynamicRange;
    if ((range & kHdrDynamicRangeMask) != 0U) {
        outIsHdr = true;
        return true;
    }
    if ((range & kSdrDynamicRangeMask) != 0U) {
        outIsHdr = false;
        return true;
    }
    return false;
}

DpcdSinkExtCaps readLiveExtCaps(const void* link) {
    if (link == nullptr) {
        return {};
    }
    const auto raw = *reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(link) + gDcLinkExtCapsOffset);
    return DpcdSinkExtCaps {raw};
}

bool isLinkAuxDisabled(const void* link) {
    if (link == nullptr || gDcLinkSkipAuxOffset == 0U) {
        return false;
    }
    return *reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(link) + gDcLinkSkipAuxOffset) != 0U;
}

// Must be called with gBacklightLock held. Resets cached VESA probe state after wake/power-up.
uint32_t syncVesaEpochLocked() {
    const uint32_t liveEpoch = __atomic_load_n(&gVesaLiveEpoch, __ATOMIC_ACQUIRE);
    if (gVesaCacheEpoch != liveEpoch) {
        gVesaCacheEpoch    = liveEpoch;
        gVesaCapsCached    = false;
        gVesaWriteVerified = false;
        gVesaRejected      = false;
    }
    return liveEpoch;
}

VesaBacklightResult tryApplyVesaDpcdBacklight(void* link, uint32_t clamped, uint32_t maxLevel, bool logThis) {
    if (link == nullptr || isLinkAuxDisabled(link) || !DisplayProtocol::hasAuxTransport(link)) {
        return VesaBacklightResult::Unsupported;
    }

    uint32_t epoch     = 0U;
    bool capsCached    = false;
    bool writeVerified = false;
    bool rejected      = false;
    uint8_t capRegs[kEdpBacklightCapRegCount] {};

    IOLockLock(gBacklightLock);
    epoch         = syncVesaEpochLocked();
    capsCached    = gVesaCapsCached;
    writeVerified = gVesaWriteVerified;
    rejected      = gVesaRejected;
    capRegs[0]    = gVesaCapRegs[0];
    capRegs[1]    = gVesaCapRegs[1];
    IOLockUnlock(gBacklightLock);

    if (rejected || (clamped == 0U && !writeVerified)) {
        return VesaBacklightResult::Unsupported;
    }

    // Run all DPCD AUX reads/writes outside gBacklightLock to avoid AB-BA lock inversion
    // against AmdRadeonController::powerUp and IOPMrootDomain callbacks.
    if (!capsCached) {
        if (!DisplayProtocol::readEdpDpcd(link, kDpcdAddrEdpGeneralCap1, capRegs, sizeof(capRegs))) {
            return VesaBacklightResult::Unsupported;
        }
        IOLockLock(gBacklightLock);
        if (syncVesaEpochLocked() == epoch) {
            gVesaCapRegs[0] = capRegs[0];
            gVesaCapRegs[1] = capRegs[1];
            gVesaCapsCached = true;
        }
        IOLockUnlock(gBacklightLock);
    }

    // Classic PWM eDP panels exit here from cache with no further AUX traffic.
    if ((capRegs[0] & kEdpCapTconBacklightAdj) == 0U || (capRegs[1] & kEdpCapAuxBrightnessSet) == 0U) {
        return VesaBacklightResult::Unsupported;
    }

    uint8_t ctrlRegs[kEdpBacklightCtrlRegCount] {};
    if (!DisplayProtocol::readEdpDpcd(link, kDpcdAddrEdpBacklightMod, ctrlRegs, sizeof(ctrlRegs))) {
        return VesaBacklightResult::Unsupported;
    }
    const auto caps = parseEdpDpcdBacklightCaps(capRegs, ctrlRegs);
    if (!caps.supported) {
        return VesaBacklightResult::Unsupported;
    }

    const uint32_t hwLevel = scaleBacklightWithFloor(clamped, maxLevel, caps.maxHardwareLevel);
    uint8_t payload[2] {};
    encodeEdpDpcdBrightness(hwLevel, caps.twoBytes, payload);
    const uint8_t payloadLen = caps.twoBytes ? 2U : 1U;

    IOLockLock(gBacklightLock);
    const bool soleAtStart  = (++gVesaWritersInFlight == 1U);
    const uint32_t genStart = ++gVesaWriteGen;
    IOLockUnlock(gBacklightLock);

    if (!DisplayProtocol::writeEdpDpcd(link, kDpcdAddrEdpBrightness, payload, payloadLen)) {
        IOLockLock(gBacklightLock);
        --gVesaWritersInFlight;
        IOLockUnlock(gBacklightLock);
        if (shouldLogFailure(logThis)) {
            SYSLOG("TurboAPU", "Backlight: VESA DPCD write failed (level=%u/%u)", hwLevel, caps.maxHardwareLevel);
        } else {
            DBGLOG("TurboAPU", "Backlight: VESA DPCD write failed (level=%u/%u)", hwLevel, caps.maxHardwareLevel);
        }
        // Before first verified write, allow fallback to AUX nits or PWM instead of failing hard.
        return writeVerified ? VesaBacklightResult::Failed : VesaBacklightResult::Unsupported;
    }

    if (!writeVerified) {
        uint8_t readback[2] {};
        const bool readbackOk = DisplayProtocol::readEdpDpcd(link, kDpcdAddrEdpBrightness, readback, payloadLen) &&
                                (decodeEdpDpcdBrightness(readback, caps.twoBytes) == hwLevel);
        IOLockLock(gBacklightLock);
        const bool uncontended = soleAtStart && (gVesaWritersInFlight == 1U) && (gVesaWriteGen == genStart);
        --gVesaWritersInFlight;
        const bool sameEpoch = (syncVesaEpochLocked() == epoch);
        if (readbackOk) {
            if (sameEpoch) {
                gVesaWriteVerified = true;
            }
        } else if (uncontended && sameEpoch) {
            gVesaRejected = true;
        }
        IOLockUnlock(gBacklightLock);

        if (!readbackOk) {
            if (uncontended && sameEpoch) {
                SYSLOG("TurboAPU", "Backlight: VESA DPCD readback mismatch (wrote=%u), disabling DPCD path", hwLevel);
                return VesaBacklightResult::Unsupported;
            }
            // Superseded by a concurrent brightness update; verify on the next uncontended write.
            return VesaBacklightResult::Success;
        }
        SYSLOG("TurboAPU", "Backlight: VESA DPCD verified (bits=%u bytes=%u level=%u/%u)", caps.bitCount, payloadLen,
               hwLevel, caps.maxHardwareLevel);
    } else {
        IOLockLock(gBacklightLock);
        --gVesaWritersInFlight;
        IOLockUnlock(gBacklightLock);
        if (logThis) {
            SYSLOG("TurboAPU", "Backlight: VESA DPCD level=%u/%u (req=%u/%u)", hwLevel, caps.maxHardwareLevel, clamped,
                   maxLevel);
        }
    }
    return VesaBacklightResult::Success;
}

void* wrapLinkCreate(void* initData) {
    void* link = gOrgLinkCreate != 0 ? reinterpret_cast<LinkCreateFn>(gOrgLinkCreate)(initData) : nullptr;
    if (link == nullptr) {
        return nullptr;
    }
    const uint32_t signalType =
        *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(link) + kDcLinkSignalOffset);
    if (signalType == kSignalLvds || signalType == kSignalEdp) {
        __atomic_store_n(&gEmbeddedLink, link, __ATOMIC_RELEASE);
        bool auxOled = Config::current().forceOledAux;
        if (signalType == kSignalEdp && readLiveExtCaps(link).oled()) {
            auxOled = true;
        }
        if (Config::current().debug) {
            char line[128] {};
            snprintf(line, sizeof(line), "embeddedLink t=%llu link=%p sig=0x%X aux=%d",
                     static_cast<unsigned long long>(bootMs()), link, signalType, auxOled ? 1 : 0);
            SYSLOG("TurboAPU", "dispT: %s", line);
            emitTiming(line);
        }
        DBGLOG("TurboAPU", "Backlight: captured embedded panel link=%p sig=0x%X aux=%d", link, signalType,
               auxOled ? 1 : 0);
    }
    return link;
}

uint32_t wrapPanelCntlHwInit(void* panelCntl) {
    __atomic_store_n(&gPanelCntl, panelCntl, __ATOMIC_RELEASE);
    return gOrgPanelHwInit != 0 ? reinterpret_cast<PanelCntlHwInitFn>(gOrgPanelHwInit)(panelCntl) : 0U;
}

IOReturn applyBacklightLevel(IOService* fb, uint32_t level, uint32_t maxLevel, bool logThis) {
    if (maxLevel == 0U || gBacklightLock == nullptr) {
        return kIOReturnInternalError;
    }
    const uint32_t clamped = clampBrightnessLevel(level, 0U, maxLevel);
    const uint32_t pct =
        static_cast<uint32_t>((static_cast<uint64_t>(clamped) * kBacklightMaxPercent) / maxLevel);

    void* panelCntl = __atomic_load_n(&gPanelCntl, __ATOMIC_ACQUIRE);
    if (gIsDcn10 && panelCntl != nullptr && gFnDceSetPwm != nullptr) {
        const uint32_t dceByte = scaleBacklightWithFloor(clamped, maxLevel, kDcePwmByteMax);
        const uint32_t dcePwm  = (clamped >= maxLevel) ? kDcePwmFullScale : (dceByte << kDcePwmShift);
        gFnDceSetPwm(panelCntl, dcePwm);
        __atomic_store_n(&gPendingApply, false, __ATOMIC_RELEASE);
        if (logThis) {
            SYSLOG("TurboAPU", "Backlight: dce level=%u max=%u pct=%u dcePwm=0x%X panel=%p", level, maxLevel, pct,
                   dcePwm, panelCntl);
        }
        return kIOReturnSuccess;
    }

    void* link = __atomic_load_n(&gEmbeddedLink, __ATOMIC_ACQUIRE);
    if (link == nullptr) {
        if (shouldLogFailure(logThis)) {
            SYSLOG("TurboAPU", "Backlight: FAIL no embedded link (level=%u)", level);
        }
        return kIOReturnNoDevice;
    }

    bool queriedIsHdr       = false;
    const bool queriedRange = queryDisplayDynamicRange(fb, queriedIsHdr);

    IOLockLock(gBacklightLock);
    if (queriedRange) {
        gLastRangeKnown = true;
        gLastIsHdr      = queriedIsHdr;
    }
    const bool rangeKnown = queriedRange || gLastRangeKnown;
    const bool isHdr      = queriedRange ? queriedIsHdr : gLastIsHdr;
    IOLockUnlock(gBacklightLock);

    const auto extCaps      = readLiveExtCaps(link);
    const bool forceOled    = Config::current().forceOledAux;
    const bool isOled       = extCaps.oled() || forceOled;
    const bool preferHdrAux = !isOled && rangeKnown && isHdr && extCaps.hdrAuxBacklight() && (gFnSetNits != nullptr);

    if (!isOled && !preferHdrAux) {
        const auto vesaRes = tryApplyVesaDpcdBacklight(link, clamped, maxLevel, logThis);
        if (vesaRes == VesaBacklightResult::Success) {
            __atomic_store_n(&gPendingApply, false, __ATOMIC_RELEASE);
            return kIOReturnSuccess;
        }
        if (vesaRes == VesaBacklightResult::Failed) {
            return kIOReturnDeviceError;
        }
    }

    const auto mode =
        selectPanelBacklightMode(true, extCaps, forceOled, rangeKnown, isHdr, /*vesaDpcdActive=*/false);
    if ((mode == BacklightMode::AuxOledNits || mode == BacklightMode::AuxHdrNits) && gFnSetNits != nullptr) {
        const uint32_t edidMaxMn    = DisplayProtocol::edidMaxLuminanceMillinits();
        const uint32_t maxMillinits = edidMaxMn != 0U ? edidMaxMn : kDefaultMaxMillinits;
        const uint32_t floorPct     = (mode == BacklightMode::AuxOledNits) ? kOledBacklightMinPercent : 0U;
        const uint32_t auxVal       = scaleBacklightWithFloor(clamped, maxLevel, maxMillinits, floorPct);
        const bool nitsIsHdr        = (mode == BacklightMode::AuxOledNits)
                                          ? true
                                          : (rangeKnown ? isHdr
                                                        : (extCaps.hdrAuxBacklight() && !extCaps.sdrAuxBacklight()));
        const bool ok               = gFnSetNits(link, nitsIsHdr, auxVal, kNitsTransitionMs);
        if (ok) {
            __atomic_store_n(&gPendingApply, false, __ATOMIC_RELEASE);
            if (logThis) {
                SYSLOG("TurboAPU", "Backlight: nits=%u/%u isHdr=%d caps=0x%X level=%u max=%u ok=1", auxVal,
                       maxMillinits, nitsIsHdr ? 1 : 0, static_cast<unsigned>(extCaps.raw), level, maxLevel);
            }
        } else if (shouldLogFailure(logThis)) {
            SYSLOG("TurboAPU", "Backlight: nits=%u/%u isHdr=%d caps=0x%X level=%u max=%u ok=0", auxVal, maxMillinits,
                   nitsIsHdr ? 1 : 0, static_cast<unsigned>(extCaps.raw), level, maxLevel);
        } else {
            DBGLOG("TurboAPU", "Backlight: nits=%u/%u isHdr=%d caps=0x%X level=%u max=%u ok=0", auxVal, maxMillinits,
                   nitsIsHdr ? 1 : 0, static_cast<unsigned>(extCaps.raw), level, maxLevel);
        }
        return ok ? kIOReturnSuccess : kIOReturnDeviceError;
    }
    if (gFnSetPwm != nullptr) {
        const uint32_t pwm = scaleBacklightWithFloor(clamped, maxLevel, kPwmHardwareMax);
        const bool ok      = gFnSetPwm(link, pwm, 0U);
        if (ok) {
            __atomic_store_n(&gPendingApply, false, __ATOMIC_RELEASE);
            if (logThis) {
                SYSLOG("TurboAPU", "Backlight: level=%u max=%u pct=%u pwm=0x%X ok=1 link=%p", level, maxLevel, pct,
                       pwm, link);
            }
        } else if (shouldLogFailure(logThis)) {
            SYSLOG("TurboAPU", "Backlight: level=%u max=%u pct=%u pwm=0x%X ok=0 link=%p", level, maxLevel, pct, pwm,
                   link);
        } else {
            DBGLOG("TurboAPU", "Backlight: level=%u max=%u pct=%u pwm=0x%X ok=0 link=%p", level, maxLevel, pct, pwm,
                   link);
        }
        return ok ? kIOReturnSuccess : kIOReturnDeviceError;
    }
    if (shouldLogFailure(logThis)) {
        SYSLOG("TurboAPU", "Backlight: FAIL gFnSetPwm=null (caps=0x%X)", static_cast<unsigned>(extCaps.raw));
    }
    return kIOReturnDeviceError;
}

void scheduleWakeRestore(uint32_t delayMs, uint32_t gen, uint32_t stage);

void cancelWakeRestore() {
    __atomic_store_n(&gPendingApply, false, __ATOMIC_RELEASE);
    __atomic_fetch_add(&gWakeRestoreGen, 1U, __ATOMIC_ACQ_REL);
    if (gWakeRestoreCall != nullptr) {
        thread_call_cancel(gWakeRestoreCall);
    }
}

void wakeRestoreCallback(thread_call_param_t, thread_call_param_t paramToken) {
    static constexpr uint32_t kDelaysMs[] = {kWakeRestoreInitialDelayMs, kWakeRestoreFollowUpDelayMs};
    const uintptr_t token                 = reinterpret_cast<uintptr_t>(paramToken);
    const uint32_t expectedGen            = static_cast<uint32_t>(token >> kWakeTokenGenShift);
    const uint32_t stage                  = static_cast<uint32_t>(token & kWakeTokenStageMask);
    if (__atomic_load_n(&gWakeRestoreGen, __ATOMIC_ACQUIRE) != expectedGen) {
        return;
    }
    const bool asleep     = __atomic_load_n(&gWasAsleep, __ATOMIC_ACQUIRE);
    const bool displayOff = __atomic_load_n(&gDisplayPoweredOff, __ATOMIC_ACQUIRE);
    // Load gBkltSetCount with acquire before gCurLevel to pair with the release increment in setAttribute.
    const bool hasLevel     = (__atomic_load_n(&gBkltSetCount, __ATOMIC_ACQUIRE) > 0U);
    const uint32_t curLevel = __atomic_load_n(&gCurLevel, __ATOMIC_RELAXED);
    const uint32_t maxLevel = __atomic_load_n(&gMaxLevel, __ATOMIC_ACQUIRE);
    if (!asleep && !displayOff && hasLevel && curLevel > 0U && maxLevel > 0U) {
        // Pass nullptr so the async thread_call never dereferences an unretained IOFramebuffer pointer.
        applyBacklightLevel(nullptr, curLevel, maxLevel, stage == 0U);
    }
    const bool stillActive = !__atomic_load_n(&gWasAsleep, __ATOMIC_ACQUIRE) &&
                             !__atomic_load_n(&gDisplayPoweredOff, __ATOMIC_ACQUIRE) &&
                             __atomic_load_n(&gWakeRestoreGen, __ATOMIC_ACQUIRE) == expectedGen;
    if (stillActive && stage + 1U < (sizeof(kDelaysMs) / sizeof(kDelaysMs[0]))) {
        scheduleWakeRestore(kDelaysMs[stage + 1U], expectedGen, stage + 1U);
    } else if (__atomic_load_n(&gWakeRestoreGen, __ATOMIC_ACQUIRE) == expectedGen) {
        // Clear pending flag once this generation finishes so later failed writes can reschedule.
        __atomic_store_n(&gPendingApply, false, __ATOMIC_RELEASE);
    }
}

void scheduleWakeRestore(uint32_t delayMs, uint32_t gen, uint32_t stage) {
    if (gWakeRestoreCall != nullptr) {
        uint64_t deadline     = 0;
        const uintptr_t token = (static_cast<uintptr_t>(gen) << kWakeTokenGenShift) | (stage & kWakeTokenStageMask);
        clock_interval_to_deadline(delayMs, kMillisecondScale, &deadline);
        thread_call_enter1_delayed(gWakeRestoreCall, reinterpret_cast<thread_call_param_t>(token), deadline);
    }
}

IOReturn wrapSetAttributeForConnection(IOService* fb, IOIndex connectIndex, IOSelect attr, uintptr_t value) {
    const IOReturn ret = gOrgSetAttr != 0 ? reinterpret_cast<SetAttrFn>(gOrgSetAttr)(fb, connectIndex, attr, value)
                                          : kIOReturnUnsupported;
    if (attr != kAttrBklt || !isEmbeddedFramebuffer(fb, connectIndex)) {
        return ret;
    }
    const uint32_t level = value > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(value);
    if (level > 0U) {
        __atomic_store_n(&gDisplayPoweredOff, false, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&gCurLevel, level, __ATOMIC_RELAXED);
    const uint32_t n = __atomic_fetch_add(&gBkltSetCount, 1U, __ATOMIC_RELEASE);

    uint32_t maxLevel = __atomic_load_n(&gMaxLevel, __ATOMIC_ACQUIRE);
    if (maxLevel == 0U) {
        maxLevel = resolveMaxLevelLazy(fb);
    }
    if (maxLevel == 0U) {
        if (n < kMaxBacklightLogs) {
            SYSLOG("TurboAPU", "Backlight: bklt#%u FAIL max=0 (link=%p level=%u)", n,
                   __atomic_load_n(&gEmbeddedLink, __ATOMIC_ACQUIRE), level);
        }
        return kIOReturnInternalError;
    }

    const IOReturn applyRet = applyBacklightLevel(fb, level, maxLevel, n < kMaxBacklightLogs);
    if (level > 0U && applyRet == kIOReturnDeviceError && !__atomic_load_n(&gWasAsleep, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&gDisplayPoweredOff, __ATOMIC_ACQUIRE)) {
        // Early-boot writes before LightUpDp return DC_ERROR; schedule one bounded retry cycle.
        if (!__atomic_exchange_n(&gPendingApply, true, __ATOMIC_ACQ_REL)) {
            const uint32_t gen = __atomic_add_fetch(&gWakeRestoreGen, 1U, __ATOMIC_ACQ_REL);
            scheduleWakeRestore(kWakeRestoreInitialDelayMs, gen, 0U);
        }
    }
    return applyRet;
}

IOReturn wrapGetAttributeForConnection(IOService* fb, IOIndex connectIndex, IOSelect attr, uintptr_t* value) {
    const bool logConn = Config::current().debug && attr == kConnectionEnable && connectIndex == 0;
    const uint64_t t0  = logConn ? bootMs() : 0ULL;
    IOReturn ret       = gOrgGetAttr != 0 ? reinterpret_cast<GetAttrFn>(gOrgGetAttr)(fb, connectIndex, attr, value)
                                          : kIOReturnUnsupported;
    if (attr == kAttrBklt && isEmbeddedFramebuffer(fb, connectIndex)) {
        if (value != nullptr) {
            *value = __atomic_load_n(&gCurLevel, __ATOMIC_RELAXED);
        }
        return kIOReturnSuccess;
    }
    if (logConn && __atomic_fetch_add(&gConnEnableLogCount, 1U, __ATOMIC_RELAXED) < kMaxConnEnableLogs) {
        const char* loc = fb != nullptr ? fb->getLocation() : nullptr;
        char line[128] {};
        snprintf(line, sizeof(line), "connEn t=%llu dur=%llu loc=%s emb=%d ret=0x%X val=%lu",
                 static_cast<unsigned long long>(t0), static_cast<unsigned long long>(bootMs() - t0),
                 loc != nullptr ? loc : "-", __atomic_load_n(&gEmbeddedLink, __ATOMIC_ACQUIRE) != nullptr ? 1 : 0,
                 static_cast<unsigned>(ret), static_cast<unsigned long>(value != nullptr ? *value : 0U));
        SYSLOG("TurboAPU", "dispT: %s", line);
        emitTiming(line);
    }
    return ret;
}

/**
 * @brief Performs one-shot injection of generic 17-point brightness curves onto ApplePanel.
 *
 * Replaces ApplePanels with ApplePanel once so AppleIntelPanel::setDisplay loads the
 * 17-point curve directly and skips the post-super OSDictionary::setObject() path that
 * panics with CR2=0x48 on macOS 26 when ApplePanels is mutated per call.
 *
 * @param[in,out] self    Matched AppleIntelPanel service instance.
 * @param[in]     display Attached IODisplay object used to query DisplayProductID.
 */
void injectPanelTablesOnce(IOService* self, void* display) {
    if (self == nullptr) {
        return;
    }

    auto* existingPanels = OSDynamicCast(OSDictionary, self->getProperty("ApplePanels"));
    auto* existingPanel  = OSDynamicCast(OSDictionary, self->getProperty("ApplePanel"));
    if (existingPanels == nullptr && existingPanel != nullptr && existingPanel->getObject("F19Txxxx") != nullptr) {
        return;
    }

    const uint32_t existingCount = existingPanels != nullptr ? existingPanels->getCount() : 0U;
    const uint32_t famVal        = (gPanelFamOffset != 0U)
                                       ? *reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(self) +
                                                                            gPanelFamOffset)
                                       : kDefaultPanelFamily;

    uint32_t prodId = kDefaultDisplayProductId;
    if (display != nullptr) {
        auto* dispEntry = static_cast<IORegistryEntry*>(display);
        if (auto* num = OSDynamicCast(OSNumber, dispEntry->getProperty("DisplayProductID"))) {
            prodId = num->unsigned32BitValue();
        } else {
            dispEntry->setProperty("DisplayProductID", static_cast<uint64_t>(prodId), 32U);
            SYSLOG("TurboAPU", "Backlight: injected fallback DisplayProductID on display");
        }
    }

    auto* panels = OSDictionary::withCapacity(kDefaultPanelDictCapacity);
    if (panels == nullptr) {
        return;
    }

    uint32_t added = 0;
    uint8_t curveBuf[kBrightnessCurveBytes] {};
    auto addCurveForKey = [&](const char* key, uint16_t maxPwm) {
        if (key == nullptr || panels->getObject(key) != nullptr) {
            return;
        }
        buildBrightnessCurve(maxPwm, curveBuf);
        if (auto* pd = OSData::withBytes(curveBuf, sizeof(curveBuf))) {
            if (panels->setObject(key, pd)) {
                ++added;
            }
            pd->release();
        }
    };
    auto addIfMissing = [&](const char* key) { addCurveForKey(key, kDefaultPanelMaxPwm); };
    for (const auto& spec : kPanelSpecs) {
        addCurveForKey(spec.key, spec.maxPwm);
    }

    const uint32_t prod16 = prodId & 0xFFFFU;
    if (famVal <= kMaxPanelFamily) {
        char key[24] {};
        snprintf(key, sizeof(key), "F%uTxxxx", famVal);
        addIfMissing(key);
        snprintf(key, sizeof(key), "F%uT%04x", famVal, prod16);
        addIfMissing(key);
    }

    const bool hasF19 = (panels->getObject("F19Txxxx") != nullptr);
    if (self->setProperty("ApplePanel", panels)) {
        self->removeProperty("ApplePanels");
    }
    SYSLOG("TurboAPU", "Backlight: ApplePanel fam=%u prodId=0x%04x fmtPatched=%d existing=%u added=%u total=%u f19=%d",
           famVal, prod16, gFormatPatched ? 1 : 0, existingCount, added, panels->getCount(), hasF19 ? 1 : 0);
    panels->release();
}

bool wrapApplePanelSetDisplay(IOService* self, void* display) {
    auto* apuFb = findApuOwnedFramebuffer(display);
    if (apuFb == nullptr) {
        // Non-APU panel or null detach: forward untouched.
        return gOrgPanelSetDisp != 0 ? reinterpret_cast<SetDisplayFn>(gOrgPanelSetDisp)(self, display) : false;
    }
    if (self != nullptr) {
        __atomic_store_n(&gEmbeddedPanelObj, self, __ATOMIC_RELEASE);
        __atomic_store_n(&gEmbeddedFb, apuFb, __ATOMIC_RELEASE);
    }
    injectPanelTablesOnce(self, display);
    return gOrgPanelSetDisp != 0 ? reinterpret_cast<SetDisplayFn>(gOrgPanelSetDisp)(self, display) : false;
}

/**
 * @brief Tracks display sleep power state (dsyp) in AppleIntelPanelA::doIntegerSet.
 *
 * Cancels pending delayed wake-restore timers when display power transitions off (dsyp == 0)
 * without altering any brightness or linear-brightness values.
 *
 * @param[in] self      Target AppleIntelPanelA instance (scoped to gEmbeddedPanelObj).
 * @param[in] params    Parameter dictionary passed by IOGraphics.
 * @param[in] paramName Parameter key symbol.
 * @param[in] value     Requested unsigned integer parameter value.
 *
 * @return Result forwarded from the original AppleIntelPanelA::doIntegerSet implementation.
 */
bool wrapApplePanelDoIntegerSet(IOService* self, OSDictionary* params, const OSSymbol* paramName, uint32_t value) {
    auto* orig = reinterpret_cast<DoIntegerSetFn>(gOrgPanelDoIntSet);
    if (orig == nullptr) {
        return false;
    }
    if (!gBacklightActive || self == nullptr || paramName == nullptr || !hasEmbeddedTarget()) {
        return orig(self, params, paramName, value);
    }
    auto* embPanel = __atomic_load_n(&gEmbeddedPanelObj, __ATOMIC_ACQUIRE);
    if (gOrgPanelSetDisp != 0 && self != embPanel) {
        return orig(self, params, paramName, value);
    }
    if (paramName->isEqualTo("dsyp")) {
        if (value == 0U) {
            __atomic_store_n(&gDisplayPoweredOff, true, __ATOMIC_RELEASE);
            cancelWakeRestore();
        } else {
            __atomic_store_n(&gDisplayPoweredOff, false, __ATOMIC_RELEASE);
        }
    }
    return orig(self, params, paramName, value);
}

size_t returnZeroProbe(IOService* service, int* score) {
    (void)service;
    (void)score;
    return 0;
}

} // namespace

void Backlight::init() {
    bool enable = (BaseDeviceInfo::get().modelType == WIOKit::ComputerModel::ComputerLaptop);
    int argVal  = enable ? 1 : 0;
    if (PE_parse_boot_argn("AMDBacklight", &argVal, sizeof(argVal))) {
        enable = (argVal != 0);
    }
    if (!enable) {
        return;
    }
    if (gBacklightLock == nullptr) {
        gBacklightLock = IOLockAlloc();
        if (gBacklightLock == nullptr) {
            SYSLOG("TurboAPU", "Backlight: IOLockAlloc failed, disabling backlight control");
            return;
        }
    }
    gBacklightActive = true;
    if (gWakeRestoreCall == nullptr) {
        gWakeRestoreCall = thread_call_allocate(wakeRestoreCallback, nullptr);
    }
    if (auto* matching = IOService::serviceMatching("AppleBacklightDisplay")) {
        gDisplayNotifier =
            IOService::addMatchingNotification(gIOFirstMatchNotification, matching, onBacklightDisplayMatch, nullptr);
        matching->release();
    }
}

namespace {

IOPMPowerState kPmPowerStates[2] = {
    {kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {kIOPMPowerStateVersion1, kIOPMDeviceUsable | kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
};

class TurboAPUBacklightPM : public IOService {
    OSDeclareDefaultStructors(TurboAPUBacklightPM)
public:
    IOReturn setPowerState(unsigned long powerStateOrdinal, IOService* whatDevice) override;
};

OSDefineMetaClassAndStructors(TurboAPUBacklightPM, IOService)

void invalidateVesaDpcdCache() {
    // Lock-free epoch bump avoids AB-BA deadlock from powerUp and IOPMrootDomain callbacks.
    __atomic_fetch_add(&gVesaLiveEpoch, 1U, __ATOMIC_ACQ_REL);
}

void triggerWakeBacklightRestore() {
    invalidateVesaDpcdCache();
    // Load gBkltSetCount with acquire before gCurLevel to pair with the release increment in setAttribute.
    const bool hasLevel     = (__atomic_load_n(&gBkltSetCount, __ATOMIC_ACQUIRE) > 0U);
    const uint32_t curLevel = __atomic_load_n(&gCurLevel, __ATOMIC_RELAXED);
    if (!gBacklightActive || !hasEmbeddedTarget() || __atomic_load_n(&gDisplayPoweredOff, __ATOMIC_ACQUIRE) ||
        !hasLevel || curLevel == 0U || __atomic_load_n(&gMaxLevel, __ATOMIC_ACQUIRE) == 0U) {
        return;
    }
    const uint32_t gen = __atomic_add_fetch(&gWakeRestoreGen, 1U, __ATOMIC_ACQ_REL);
    scheduleWakeRestore(kWakeRestoreInitialDelayMs, gen, 0U);
}

IOReturn pmInterestHandler(void* target, void* refCon, UInt32 messageType, IOService* provider, void* messageArgument,
                           vm_size_t argSize) {
    (void)target;
    (void)refCon;
    (void)provider;
    (void)argSize;
    if (messageType == kIOPMMessageClamshellStateChange) {
        const uintptr_t bits = reinterpret_cast<uintptr_t>(messageArgument);
        const bool lidClosed = (bits & kClamshellStateBit) != 0U;
        if (lidClosed) {
            __atomic_store_n(&gWasLidClosed, true, __ATOMIC_RELEASE);
        } else if (__atomic_exchange_n(&gWasLidClosed, false, __ATOMIC_ACQ_REL)) {
            __atomic_store_n(&gDisplayPoweredOff, false, __ATOMIC_RELEASE);
            triggerWakeBacklightRestore();
        }
    }
    return kIOReturnSuccess;
}

IOReturn TurboAPUBacklightPM::setPowerState(unsigned long powerStateOrdinal, IOService* whatDevice) {
    (void)whatDevice;
    if (powerStateOrdinal == 0) {
        __atomic_store_n(&gWasAsleep, true, __ATOMIC_RELEASE);
        cancelWakeRestore();
        return kIOPMAckImplied;
    }
    if (__atomic_exchange_n(&gWasAsleep, false, __ATOMIC_ACQ_REL)) {
        __atomic_store_n(&gDisplayPoweredOff, false, __ATOMIC_RELEASE);
        int noFullWake = 0;
        if (hasEmbeddedTarget() && !PE_parse_boot_argn("-tanofullwake", &noFullWake, sizeof(noFullWake))) {
            if (auto* rootDomain = IOService::getPMRootDomain()) {
                auto* clamshell      = OSDynamicCast(OSBoolean, rootDomain->getProperty("AppleClamshellState"));
                auto* wakeReason     = OSDynamicCast(OSString, rootDomain->getProperty("Wake Reason"));
                const bool lidClosed = (clamshell == kOSBooleanTrue);
                const bool hasReason = (wakeReason != nullptr && wakeReason->getLength() > 0U);
                if (!lidClosed && !hasReason) {
                    rootDomain->requestUserActive(this, "TurboAPU open-lid wake");
                    SYSLOG("TurboAPU", "Backlight: promoted open-lid wake to FullWake");
                }
            }
        }
        triggerWakeBacklightRestore();
    }
    return kIOPMAckImplied;
}

TurboAPUBacklightPM* gPmObserver = nullptr;

void registerPmObserver() {
    if (gPmObserver != nullptr) {
        return;
    }
    auto* rootDomain = IOService::getPMRootDomain();
    if (rootDomain == nullptr) {
        return;
    }
    auto* pm = OSTypeAlloc(TurboAPUBacklightPM);
    if (pm == nullptr || !pm->init()) {
        OSSafeReleaseNULL(pm);
        return;
    }
    pm->PMinit();
    rootDomain->joinPMtree(pm);
    if (pm->registerPowerDriver(pm, kPmPowerStates, 2) != kIOReturnSuccess) {
        pm->PMstop();
        pm->release();
        return;
    }
    if (gPmInterest == nullptr) {
        gPmInterest = rootDomain->registerInterest(gIOGeneralInterest, pmInterestHandler, nullptr, nullptr);
    }
    gPmObserver = pm;
}

} // namespace

void Backlight::processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile) {
    if (!gBacklightActive) {
        return;
    }
    gIsDcn10 = (profile.dcn == DcnVersion::Dcn10);
    registerPmObserver();

    static constexpr uint8_t kPwmPatPre144[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
                                                0x41, 0x54, 0x53, 0x50, 0x41, 0x89, 0xD6, 0x41, 0x89, 0xF4};
    static constexpr uint8_t kPwmPat144[]    = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41,
                                                0x54, 0x53, 0x50, 0x89, 0xD3, 0x41, 0x89, 0xF6, 0x49, 0x89, 0xFC};
    mach_vm_address_t pwmAddr = PatchUtils::solveSymbolOrPattern(patcher, id, "_dc_link_set_backlight_level", slide, size,
                                                                 kPwmPat144, nullptr, sizeof(kPwmPat144));
    if (pwmAddr == 0) {
        pwmAddr = PatchUtils::solveSymbolOrPattern(patcher, id, "_dc_link_set_backlight_level", slide, size,
                                                   kPwmPatPre144, nullptr, sizeof(kPwmPatPre144));
    }
    gFnSetPwm = reinterpret_cast<SetBacklightPwmFn>(pwmAddr);

    static constexpr uint8_t kNitsPat[] = {0x55, 0x48, 0x89, 0xE5, 0x53, 0x50, 0x40, 0x88,
                                           0x75, 0x00, 0x48, 0x85, 0xFF, 0x74, 0x00};
    static constexpr uint8_t kNitsMsk[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                           0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    const auto nitsAddr = PatchUtils::solveSymbolOrPattern(
        patcher, id, "_dc_link_set_backlight_level_nits", slide, size, kNitsPat, kNitsMsk, sizeof(kNitsPat));
    gFnSetNits = reinterpret_cast<SetBacklightNitsFn>(nitsAddr);
    resolveDcLinkOffsetsFromNits(nitsAddr, slide, size);

    static constexpr uint8_t kLinkPat[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                                           0x53, 0x48, 0x81, 0xEC, 0x00, 0x03, 0x00, 0x00, 0x49, 0x89, 0xFD, 0x48,
                                           0x8B, 0x05, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x00, 0x48, 0x00, 0x00,
                                           0x00, 0xBF, 0x00, 0x00, 0x00, 0x00, 0xE8, 0x00, 0x00, 0x00, 0x00};
    static constexpr uint8_t kLinkMsk[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                           0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
                                           0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00,
                                           0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00};
    const auto linkTarget = PatchUtils::solveSymbolOrPattern(patcher, id, "_link_create", slide, size, kLinkPat,
                                                             kLinkMsk, sizeof(kLinkPat));
    if (linkTarget != 0) {
        gOrgLinkCreate = patcher.routeFunction(linkTarget, reinterpret_cast<mach_vm_address_t>(wrapLinkCreate), true, true);
        patcher.clearError();
    }

    PatchUtils::routeSymbolSafe(patcher, id,
                                "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer25setAttributeForConnectionEijm",
                                reinterpret_cast<mach_vm_address_t>(wrapSetAttributeForConnection), gOrgSetAttr, slide,
                                size);
    PatchUtils::routeSymbolSafe(patcher, id,
                                "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer25getAttributeForConnectionEijPm",
                                reinterpret_cast<mach_vm_address_t>(wrapGetAttributeForConnection), gOrgGetAttr, slide,
                                size);
    gFnGetCurrentMode = reinterpret_cast<GetCurrentModeFn>(
        patcher.solveSymbol(id, "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer21getCurrentDisplayModeEPiS0_", slide, size));
    patcher.clearError();
    gFnGetTimingInfo = reinterpret_cast<GetTimingInfoFn>(patcher.solveSymbol(
        id, "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer27getTimingInfoForDisplayModeEiP19IOTimingInformation", slide,
        size));
    patcher.clearError();

    if (gIsDcn10) {
        static constexpr uint8_t kPanelHwInitPre144[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
                                                         0x41, 0x54, 0x53, 0x50, 0x49, 0x89, 0xFD, 0x4C, 0x8D, 0x45,
                                                         0xD4, 0x41, 0xC7, 0x00, 0x00, 0x00, 0x00, 0x00};
        static constexpr uint8_t kPanelHwInit1404[]   = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54,
                                                         0x53, 0x48, 0x83, 0xEC, 0x10, 0x48, 0x89, 0xFB, 0x4C, 0x8D,
                                                         0x45, 0xDC, 0x41, 0xC7, 0x00, 0x00, 0x00, 0x00, 0x00};
        auto hwInitAddr = PatchUtils::solveSymbolOrPattern(patcher, id, "_dce_panel_cntl_hw_init", slide, size,
                                                           kPanelHwInit1404, nullptr, sizeof(kPanelHwInit1404));
        if (hwInitAddr == 0) {
            hwInitAddr = PatchUtils::solveSymbolOrPattern(patcher, id, "_dce_panel_cntl_hw_init", slide, size,
                                                          kPanelHwInitPre144, nullptr, sizeof(kPanelHwInitPre144));
        }
        if (hwInitAddr != 0) {
            gOrgPanelHwInit = patcher.routeFunction(
                hwInitAddr, reinterpret_cast<mach_vm_address_t>(wrapPanelCntlHwInit), true, true);
            patcher.clearError();
        }

        static constexpr uint8_t kDceBlPat[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
                                                0x41, 0x54, 0x53, 0x50, 0x41, 0x89, 0xF0, 0x40, 0x89, 0xF0,
                                                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B,
                                                0x7F, 0x08, 0x40, 0x8B, 0x40, 0x28, 0x8B, 0x70, 0x10};
        static constexpr uint8_t kDceBlMsk[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                                0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xF0, 0xFF, 0xF0,
                                                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF,
                                                0xFF, 0xFF, 0xF0, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF, 0xFF};
        gFnDceSetPwm = reinterpret_cast<DceSetBacklightFn>(PatchUtils::solveSymbolOrPattern(
            patcher, id, "_dce_driver_set_backlight", slide, size, kDceBlPat, kDceBlMsk, sizeof(kDceBlPat)));
    }

    SYSLOG("TurboAPU", "Backlight: FB hooks pwm=%d nits=%d link=%d dce=%d/%d attr=%d/%d timing=%d/%d",
           gFnSetPwm != nullptr ? 1 : 0, gFnSetNits != nullptr ? 1 : 0, gOrgLinkCreate != 0 ? 1 : 0,
           gOrgPanelHwInit != 0 ? 1 : 0, gFnDceSetPwm != nullptr ? 1 : 0, gOrgSetAttr != 0 ? 1 : 0,
           gOrgGetAttr != 0 ? 1 : 0, gFnGetCurrentMode != nullptr ? 1 : 0, gFnGetTimingInfo != nullptr ? 1 : 0);
}

void Backlight::processAppleBacklight(KernelPatcher& patcher, KernelPatcher::KextInfo* kext, size_t id,
                                      mach_vm_address_t slide, size_t size) {
    (void)kext;
    if (!gBacklightActive) {
        return;
    }
    // Resolve family offset and patch the lookup format before routing setDisplay so the first
    // invocation sees initialized globals without a startup race.
    mach_vm_address_t setDispAddr =
        patcher.solveSymbol(id, "__ZN15AppleIntelPanel10setDisplayEP9IODisplay", slide, size);
    if (setDispAddr == 0) {
        patcher.clearError();
        setDispAddr = PatchUtils::solveSymbolSafe(patcher, id, "__ZN15AppleIntelPanel10setDisplayEP9IODisplay");
    }
    gPanelFamOffset                 = resolvePanelFamilyOffset(setDispAddr, slide, size);
    static const uint8_t kFind[]    = "F%uT%04x";
    static const uint8_t kReplace[] = "F%uTxxxx";
    size_t patched                  = 0;
    if (slide != 0 && size >= sizeof(kFind) && size <= (UINT64_MAX - slide)) {
        patched = PatchUtils::findAndPatchPattern(slide, size, kFind, nullptr, kReplace, nullptr, sizeof(kFind), 1);
    }
    gFormatPatched = (patched > 0);

    const bool routedSetDisp = PatchUtils::routeSymbolSafe(
        patcher, id, "__ZN15AppleIntelPanel10setDisplayEP9IODisplay",
        reinterpret_cast<mach_vm_address_t>(wrapApplePanelSetDisplay), gOrgPanelSetDisp, slide, size);
    const bool routedDoInt = PatchUtils::routeSymbolSafe(
        patcher, id, "__ZN16AppleIntelPanelA12doIntegerSetEP12OSDictionaryPK8OSSymbolj",
        reinterpret_cast<mach_vm_address_t>(wrapApplePanelDoIntegerSet), gOrgPanelDoIntSet, slide, size);
    if (routedSetDisp || routedDoInt) {
        SYSLOG("TurboAPU", "Backlight: AppleBacklight routed (setDisp=%d doInt=%d patched=%zu famOff=0x%X)",
               routedSetDisp ? 1 : 0, routedDoInt ? 1 : 0, patched, gPanelFamOffset);
        DBGLOG("TurboAPU", "Backlight: AppleBacklight detail slide=0x%llx size=0x%zx addr=0x%llx",
               static_cast<unsigned long long>(slide), size, static_cast<unsigned long long>(setDispAddr));
    }
}

void Backlight::processAppleMccsControl(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
    if (!gBacklightActive) {
        return;
    }
    mach_vm_address_t unused1 = 0;
    mach_vm_address_t unused2 = 0;
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN25AppleMCCSControlGibraltar5probeEP9IOServicePi",
                                reinterpret_cast<mach_vm_address_t>(returnZeroProbe), unused1, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN21AppleMCCSControlCello5probeEP9IOServicePi",
                                reinterpret_cast<mach_vm_address_t>(returnZeroProbe), unused2, slide, size);
}

void Backlight::onControllerPowerUp() {
    if (__atomic_fetch_add(&gPowerUpCount, 1U, __ATOMIC_RELAXED) == 0U) {
        return;
    }
    triggerWakeBacklightRestore();
}

bool Backlight::hasEmbeddedPanel() {
    return hasEmbeddedTarget();
}

void Backlight::setTimingRecorder(TimingRecorderFn fn) {
    gTimingRecorder = fn;
}

void* Backlight::embeddedLink() {
    return __atomic_load_n(&gEmbeddedLink, __ATOMIC_ACQUIRE);
}

} // namespace TurboAPU::Subsystems::Display
