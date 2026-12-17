//
//  Backlight.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/Backlight.hpp>
#include <Backends/VegaGfx9/BacklightPanelData.hpp>
#include <Core/Config.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_devinfo.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IONotifier.h>
#include <IOKit/IOService.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/graphics/IOGraphicsTypes.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>

namespace TurboAPU::VegaGfx9 {

namespace {

constexpr uint32_t kSignalLvds = 1U << 3U;
constexpr uint32_t kSignalEdp  = 1U << 7U;
constexpr uint32_t kAttrBklt   = 'bklt';
constexpr uint32_t kDefaultMaxMillinits = 400000U;

using SetBacklightPwmFn  = bool (*)(void* link, uint32_t pwmValue, uint32_t unknown);
using SetBacklightNitsFn = bool (*)(void* link, bool smooth, uint32_t millinits, uint32_t transitionMs);
using LinkCreateFn       = void* (*)(void* initData);
using SetAttrFn          = IOReturn (*)(IOService* fb, IOIndex connectIndex, IOSelect attr, uintptr_t value);
using GetAttrFn          = IOReturn (*)(IOService* fb, IOIndex connectIndex, IOSelect attr, uintptr_t* value);
using SetDisplayFn       = bool (*)(IOService* self, void* display);

bool gBacklightActive                = false;
bool gAuxOledMode                    = false;
bool gFormatPatched                  = false;
uint32_t gPanelFamOffset             = 0;

uint32_t resolvePanelFamilyOffset(mach_vm_address_t setDispAddr) {
    if (setDispAddr == 0) {
        return 0U;
    }
    // AppleIntelPanel::setDisplay reads panel family from [this + 0x108] (verified macOS 13-26).
    const auto* code = reinterpret_cast<const uint8_t*>(setDispAddr);
    for (size_t i = 0; i < 0x300U; ++i) {
        if (code[i] == 0x08U && code[i + 1] == 0x01U && code[i + 2] == 0x00U && code[i + 3] == 0x00U) {
            return 0x108U;
        }
    }
    return 0U;
}
void* gEmbeddedLink                  = nullptr;
uint32_t gCurLevel                   = 0;
uint32_t gMaxLevel                   = 0;
uint32_t gMaxLookupAttempts          = 0;
uint32_t gBkltSetCount               = 0;
IONotifier* gDisplayNotifier         = nullptr;
SetBacklightPwmFn gFnSetPwm          = nullptr;
SetBacklightNitsFn gFnSetNits        = nullptr;
mach_vm_address_t gOrgLinkCreate     = 0;
mach_vm_address_t gOrgSetAttr        = 0;
mach_vm_address_t gOrgGetAttr        = 0;
mach_vm_address_t gOrgPanelSetDisp   = 0;

/// Reads the "linear-brightness" maximum out of an IODisplay's parameter dictionary.
///
/// Returns 0 when the dictionary or the entry does not exist yet.
uint32_t readLinearBrightnessMax(IOService* entry) {
    if (entry == nullptr) {
        return 0;
    }
    auto* params = OSDynamicCast(OSDictionary, entry->getProperty("IODisplayParameters"));
    if (params == nullptr) {
        return 0;
    }
    auto* linear = OSDynamicCast(OSDictionary, params->getObject("linear-brightness"));
    if (linear == nullptr) {
        return 0;
    }
    auto* maxNum = OSDynamicCast(OSNumber, linear->getObject("max"));
    return maxNum != nullptr ? maxNum->unsigned32BitValue() : 0U;
}

/// Lazily resolves the brightness ceiling from the framebuffer's IODisplay child.
///
/// The gIOFirstMatchNotification callback above is too early by construction: on macOS 13-26
/// AppleBacklightDisplay::start -> IODisplay::start -> searchParameterHandlers ->
/// AppleIntelPanelA::setDisplay *registers* linear-brightness, and only afterwards does the
/// parameter dictionary carry a "max". Verified on 26.7.1: the callback's success line never
/// appears in any boot (tracev3 0130/0133), so gMaxLevel stayed 0 and every bklt write was
/// rejected with kIOReturnInternalError before PWM was ever programmed.
///
/// Retried on demand, bounded, and only while the value is still unknown.
uint32_t resolveMaxLevelLazy(IOService* fb) {
    if (gMaxLevel != 0U) {
        return gMaxLevel;
    }
    if (gMaxLookupAttempts >= 64U) {
        return 0U;
    }
    ++gMaxLookupAttempts;

    // The IODisplay nub (AppleBacklightDisplay) is a child of the framebuffer in the service
    // plane, so walking children avoids any dependency on Apple-private offsets.
    uint32_t found = 0;
    if (fb != nullptr) {
        found = readLinearBrightnessMax(fb);
        // Depth 2 covers framebuffer -> AppleBacklightDisplay -> AppleIntelPanel on macOS 13-26,
        // without depending on which of them ends up owning IODisplayParameters.
        if (found == 0U) {
            if (auto* level1 = fb->getChildIterator(gIOServicePlane)) {
                uint32_t visited = 0;
                while (found == 0U && visited < 32U) {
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
                        uint32_t sub = 0;
                        while (found == 0U && sub < 16U) {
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
        gMaxLevel = found;
        SYSLOG("TurboAPU", "Backlight: linear-brightness max=%u (lazy, attempt=%u)", gMaxLevel,
               gMaxLookupAttempts);
    } else if (gMaxLookupAttempts == 1U) {
        DBGLOG("TurboAPU", "Backlight: linear-brightness max not published yet, will retry");
    }
    return gMaxLevel;
}

bool onBacklightDisplayMatch(void* target, void* refCon, IOService* newService, IONotifier* notifier) {
    (void)target;
    (void)refCon;
    (void)notifier;
    if (newService == nullptr) {
        return false;
    }
    const uint32_t maxLevel = readLinearBrightnessMax(newService);
    if (maxLevel == 0U) {
        // Expected on 13-26: the parameters are registered later by AppleIntelPanelA::setDisplay.
        DBGLOG("TurboAPU", "Backlight: AppleBacklightDisplay matched without linear-brightness yet");
        return false;
    }
    gMaxLevel = maxLevel;
    DBGLOG("TurboAPU", "Backlight: AppleBacklightDisplay max=%u", gMaxLevel);
    return true;
}

void* wrapLinkCreate(void* initData) {
    void* link = gOrgLinkCreate != 0 ? reinterpret_cast<LinkCreateFn>(gOrgLinkCreate)(initData) : nullptr;
    if (link == nullptr) {
        return nullptr;
    }
    const uint32_t signalType = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(link) + 0x38U);
    if ((signalType == kSignalLvds || signalType == kSignalEdp) && gEmbeddedLink == nullptr) {
        gEmbeddedLink = link;
        if (signalType == kSignalEdp) {
            const uint32_t linkCaps = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(link) + 0x28CU);
            if ((linkCaps & 1U) != 0U) {
                gAuxOledMode = true;
            }
        }
        DBGLOG("TurboAPU", "Backlight: captured embedded panel link=%p sig=0x%X aux=%d",
               link, signalType, gAuxOledMode ? 1 : 0);
    }
    return link;
}

IOReturn wrapSetAttributeForConnection(IOService* fb, IOIndex connectIndex, IOSelect attr, uintptr_t value) {
    const IOReturn ret = gOrgSetAttr != 0 ? reinterpret_cast<SetAttrFn>(gOrgSetAttr)(fb, connectIndex, attr, value)
                                          : kIOReturnUnsupported;
    if (attr != kAttrBklt) {
        return ret;
    }
    gCurLevel = static_cast<uint32_t>(value);
    if (gEmbeddedLink == nullptr) {
        return kIOReturnNoDevice;
    }
    // Resolve on first real use: the parameter dictionary is only complete after
    // AppleIntelPanelA::setDisplay has registered linear-brightness (see resolveMaxLevelLazy).
    if (gMaxLevel == 0U) {
        resolveMaxLevelLazy(fb);
    }
    if (gMaxLevel == 0U) {
        return kIOReturnInternalError;
    }
    const auto mode = selectBacklightMode(true, gAuxOledMode, Config::current().forceOledAux);
    if (mode == BacklightMode::AuxOledNits && gFnSetNits != nullptr) {
        const uint32_t minAux = (kDefaultMaxMillinits * 2U) / 100U;
        uint32_t auxVal = static_cast<uint32_t>((static_cast<uint64_t>(kDefaultMaxMillinits) * gCurLevel) / gMaxLevel);
        if (auxVal < minAux) {
            auxVal = minAux;
        }
        return gFnSetNits(gEmbeddedLink, true, auxVal, 50U) ? kIOReturnSuccess : kIOReturnDeviceError;
    }
    if (gFnSetPwm != nullptr) {
        const uint32_t clamped = clampBrightnessLevel(gCurLevel, 0U, gMaxLevel);
        const uint32_t pct     = (clamped * 100U) / gMaxLevel;
        const uint32_t pwm     = (pct * 0xFFFFU) / 100U;
        const bool ok          = gFnSetPwm(gEmbeddedLink, pwm, 0U);
        const uint32_t n       = __atomic_fetch_add(&gBkltSetCount, 1U, __ATOMIC_RELAXED);
        if (n < 8U || !ok) {
            DBGLOG("TurboAPU", "Backlight: bklt#%u level=%u max=%u pct=%u pwm=0x%X ok=%d", n, gCurLevel,
                   gMaxLevel, pct, pwm, ok ? 1 : 0);
        }
        return ok ? kIOReturnSuccess : kIOReturnDeviceError;
    }
    return kIOReturnDeviceError;
}

IOReturn wrapGetAttributeForConnection(IOService* fb, IOIndex connectIndex, IOSelect attr, uintptr_t* value) {
    IOReturn ret = gOrgGetAttr != 0 ? reinterpret_cast<GetAttrFn>(gOrgGetAttr)(fb, connectIndex, attr, value)
                                    : kIOReturnUnsupported;
    if (attr == kAttrBklt) {
        if (value != nullptr) {
            *value = gCurLevel;
        }
        return kIOReturnSuccess;
    }
    if (attr == kConnectionEnable && connectIndex == 0 &&
        (ret != kIOReturnSuccess || (value != nullptr && *value == 0U))) {
        const char* loc = fb != nullptr ? fb->getLocation() : nullptr;
        const bool isFb0 = (loc == nullptr || (loc[0] == '0' && loc[1] == '\0'));
        if (isFb0 && gEmbeddedLink != nullptr) {
            for (int retry = 0; retry < 5; ++retry) {
                IOSleep(20);
                ret = gOrgGetAttr != 0 ? reinterpret_cast<GetAttrFn>(gOrgGetAttr)(fb, connectIndex, attr, value)
                                       : kIOReturnUnsupported;
                if (ret == kIOReturnSuccess && value != nullptr && *value != 0U) {
                    break;
                }
            }
        }
    }
    return ret;
}

/// One-shot injection of fallback panel curves. Only reachable with -taPanels.
///
/// Deliberately done ONCE and without touching DisplayProductID: the 2026-12-11 panic showed
/// that AppleIntelPanel::setDisplay re-reads ApplePanels immediately after this wrapper returns
/// and feeds it into OSDictionary::setObject, so any per-call replacement of that object is a
/// destructive modification of state Apple is still consuming.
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
                                       : 19U;

    uint32_t prodId = 0x9c7cU;
    if (display != nullptr) {
        auto* dispEntry = static_cast<IORegistryEntry*>(display);
        if (auto* num = OSDynamicCast(OSNumber, dispEntry->getProperty("DisplayProductID"))) {
            prodId = num->unsigned32BitValue();
        } else {
            dispEntry->setProperty("DisplayProductID", static_cast<uint64_t>(prodId), 32U);
            SYSLOG("TurboAPU", "Backlight: injected fallback DisplayProductID on display");
        }
    }

    // Publish the resolved curves directly on "ApplePanel" and remove "ApplePanels".
    // AppleIntelPanel::setDisplay falls back to "ApplePanel" when "ApplePanels" is absent,
    // parses the 17-point curve into the panel table, calls super::setDisplay(), and skips
    // the post-super OSDictionary::setObject() block that panics with CR2=0x48 on macOS 26.
    auto* panels = OSDictionary::withCapacity(32U);
    if (panels == nullptr) {
        return;
    }

    uint32_t added = 0;
    uint8_t curveBuf[36] {};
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
    auto addIfMissing = [&](const char* key) { addCurveForKey(key, 0xFF7BU); };
    for (const auto& spec : kPanelSpecs) {
        addCurveForKey(spec.key, spec.maxPwm);
    }

    const uint32_t prod16 = prodId & 0xFFFFU;
    if (famVal <= 9999U) {
        char key[24] {};
        snprintf(key, sizeof(key), "F%uTxxxx", famVal);
        addIfMissing(key);
        snprintf(key, sizeof(key), "F%uT%04x", famVal, prod16);
        addIfMissing(key);
    }

    const bool hasF19 = (panels->getObject("F19Txxxx") != nullptr);
    self->setProperty("ApplePanel", panels);
    self->removeProperty("ApplePanels");
    SYSLOG("TurboAPU", "Backlight: ApplePanel fam=%u prodId=0x%04x fmtPatched=%d existing=%u added=%u total=%u f19=%d",
           famVal, prod16, gFormatPatched ? 1 : 0, existingCount, added, panels->getCount(), hasF19 ? 1 : 0);
    panels->release();
}

bool wrapApplePanelSetDisplay(IOService* self, void* display) {
    injectPanelTablesOnce(self, display);
    return gOrgPanelSetDisp != 0 ? reinterpret_cast<SetDisplayFn>(gOrgPanelSetDisp)(self, display) : false;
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
    gBacklightActive = true;
    if (Config::current().forceOledAux) {
        gAuxOledMode = true;
    }
    if (auto* matching = IOService::serviceMatching("AppleBacklightDisplay")) {
        gDisplayNotifier =
            IOService::addMatchingNotification(gIOFirstMatchNotification, matching, onBacklightDisplayMatch, nullptr);
        matching->release();
    }
}

void Backlight::processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile) {
    (void)profile;
    if (!gBacklightActive) {
        return;
    }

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
    gFnSetNits = reinterpret_cast<SetBacklightNitsFn>(PatchUtils::solveSymbolOrPattern(
        patcher, id, "_dc_link_set_backlight_level_nits", slide, size, kNitsPat, kNitsMsk, sizeof(kNitsPat)));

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
    SYSLOG("TurboAPU", "Backlight: FB hooks pwm=%d nits=%d link=%d attr=%d/%d", gFnSetPwm != nullptr ? 1 : 0,
           gFnSetNits != nullptr ? 1 : 0, gOrgLinkCreate != 0 ? 1 : 0, gOrgSetAttr != 0 ? 1 : 0,
           gOrgGetAttr != 0 ? 1 : 0);
}

void Backlight::processAppleBacklight(KernelPatcher& patcher, KernelPatcher::KextInfo* kext, size_t id,
                                      mach_vm_address_t slide, size_t size) {
    (void)kext;
    if (!gBacklightActive) {
        return;
    }
    if (PatchUtils::routeSymbolSafe(patcher, id, "__ZN15AppleIntelPanel10setDisplayEP9IODisplay",
                                    reinterpret_cast<mach_vm_address_t>(wrapApplePanelSetDisplay), gOrgPanelSetDisp,
                                    slide, size, /*longRoute=*/false)) {
        mach_vm_address_t setDispAddr =
            patcher.solveSymbol(id, "__ZN15AppleIntelPanel10setDisplayEP9IODisplay", slide, size);
        if (setDispAddr == 0) {
            patcher.clearError();
            setDispAddr = PatchUtils::solveSymbolSafe(patcher, id, "__ZN15AppleIntelPanel10setDisplayEP9IODisplay");
        }
        gPanelFamOffset = resolvePanelFamilyOffset(setDispAddr);
        static const uint8_t kFind[]    = "F%uT%04x";
        static const uint8_t kReplace[] = "F%uTxxxx";
        size_t patched                  = 0;
        if (slide != 0 && size >= sizeof(kFind)) {
            patched = PatchUtils::findAndPatchPattern(slide, size, kFind, nullptr, kReplace, nullptr, sizeof(kFind), 1);
        }
        if (patched == 0 && setDispAddr != 0) {
            const mach_vm_address_t pageBase = setDispAddr & ~0xFFFULL;
            const mach_vm_address_t pageEnd  = pageBase + 0x3000ULL;
            if (pageEnd > setDispAddr + sizeof(kFind)) {
                patched = PatchUtils::findAndPatchPattern(setDispAddr, static_cast<size_t>(pageEnd - setDispAddr), kFind,
                                                          nullptr, kReplace, nullptr, sizeof(kFind), 1);
            }
        }
        gFormatPatched = (patched > 0);
        SYSLOG("TurboAPU", "Backlight: AppleBacklight routed (slide=0x%llx size=0x%zx addr=0x%llx patched=%zu)",
               static_cast<unsigned long long>(slide), size, static_cast<unsigned long long>(setDispAddr), patched);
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

bool Backlight::hasEmbeddedPanel() {
    return gEmbeddedLink != nullptr;
}

} // namespace TurboAPU::VegaGfx9
