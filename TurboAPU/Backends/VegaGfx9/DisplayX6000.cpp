//
//  DisplayX6000.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AccelX5000.hpp>
#include <Backends/VegaGfx9/AtomVramPsp.hpp>
#include <Backends/VegaGfx9/AudioDcn.hpp>
#include <Subsystems/Display/Backlight.hpp>
#include <Backends/VegaGfx9/DisplayPipeVrr.hpp>
#include <Subsystems/Display/DisplayProtocol.hpp>
#include <Subsystems/Display/DisplayTopology.hpp>
#include <Backends/VegaGfx9/DisplayX6000.hpp>
#include <Backends/VegaGfx9/HwLibsTables.hpp>
#include <Backends/VegaGfx9/VegaRegs.hpp>
#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/i386/vm_param.h>

namespace TurboAPU::VegaGfx9 {

namespace {

using MessageAccelFn = IOReturn (*)(const void* self, uint32_t reqType, void* arg0, void* arg1, void* arg2);
using FindServiceFn  = uintptr_t (*)(const void* self);

mach_vm_address_t gOrgIsPoweredUp         = 0;
mach_vm_address_t gOrgIsSMURunning        = 0;
mach_vm_address_t gOrgLongTrainingGDDR6   = 0;
mach_vm_address_t gOrgSetupBootWatermarks = 0;
mach_vm_address_t gOrgPowerUp             = 0;
mach_vm_address_t gOrgGetVendorInfo       = 0;
mach_vm_address_t gOrgInitializeLink      = 0;
mach_vm_address_t gOrgTrainAttempt        = 0;
mach_vm_address_t gOrgDetectLink          = 0;
mach_vm_address_t gOrgEstablishBootDisplay = 0;
mach_vm_address_t gOrgDetectAllDisplays   = 0;
mach_vm_address_t gOrgIh40InitHardware    = 0;
mach_vm_address_t gOrgIrqMgrWriteReg      = 0;
mach_vm_address_t gOrgMessageAccelerator  = 0;
mach_vm_address_t gOrgNotify              = 0;
mach_vm_address_t gOrgDoGpuPanic          = 0;
mach_vm_address_t gOrgDpReceiverPowerCtrl = 0;
mach_vm_address_t gOrgReportLinkCaps      = 0;
uint32_t (*gIrqMgrReadReg)(void* ctx, uint64_t off) = nullptr;
MessageAccelFn gMessageAccelerator        = nullptr;
FindServiceFn gFnFindAccelerator          = nullptr;
FindServiceFn gFnFindHwServices           = nullptr;
const HardwareProfile& activeProfile() { return Controller::singleton().profile(); }

DcnLinkPolicy gLinkPolicy {};
ApuIpDiscoveryProfile gIpDiscovery {};
SubsystemStatus gDisplayStatus {"DisplayX6000", SubsystemHealth::Uninitialized, "none", 0, 0};

uint64_t bootMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ULL;
}

uint32_t gPowerUpLogCount        = 0;
uint32_t gInitLinkLogCount       = 0;
uint32_t gTrainAttemptLogCount   = 0;
uint32_t gDetectLinkLogCount     = 0;
uint32_t gEstBootDispLogCount    = 0;
uint32_t gDetectAllDispLogCount  = 0;
uint32_t gDpPwrCtrlLogCount      = 0;
uint32_t gReportLinkCapsLogCount    = 0;
uint32_t gSurpriseRemovalSuppressed = 0;

IOLock* gTimingLock              = nullptr;
char gTimingBuf[2048] {};
size_t gTimingLen                = 0;

void logTiming(const char* line) {
    SYSLOG("TurboAPU", "dispT: %s", line);
    DisplayX6000::recordTiming(line);
}

uint16_t wrapGetEnumeratedRevisionNumber(const void* self) {
    (void)self;
    return static_cast<uint16_t>(activeProfile().enumeratedRevision + Controller::singleton().pci().readDevRevision());
}

bool wrapIsPoweredUp(void* self) {
    if (self == nullptr) {
        return false;
    }
    const uint8_t flags = *reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(self) + 0x5F18);
    if ((flags & 0x08U) == 0) {
        return false;
    }
    return Controller::singleton().pci().readReg32(0) != 0xFFFFFFFFU;
}

bool reportSmuRunning(bool value, bool fromOriginal) {
    static bool logged {false};
    static uint32_t probeCount {0};

    if (!__atomic_exchange_n(&logged, true, __ATOMIC_RELAXED)) {
        SYSLOG("TurboAPU", "DisplayX6000: isSMURunning policy=%s org=%d",
               fromOriginal ? "original" : "forced-true", gOrgIsSMURunning != 0 ? 1 : 0);
    }
    if (fromOriginal) {
        const uint32_t n = __atomic_fetch_add(&probeCount, 1, __ATOMIC_RELAXED);
        if (n < 8U) {
            DBGLOG("TurboAPU", "DisplayX6000: isSMURunning[%u]=%d", n + 1U, value ? 1 : 0);
        }
    }
    return value;
}

bool wrapIsSMURunning(void* self) {
    if (Config::current().useRealSmuRunning && gOrgIsSMURunning != 0) {
        return reportSmuRunning(reinterpret_cast<bool (*)(void*)>(gOrgIsSMURunning)(self), true);
    }
    return reportSmuRunning(true, false);
}

uint32_t wrapLongTrainingGDDR6(void* self) {
    (void)self;
    return 0;
}

uint32_t wrapSetupBootWatermarks(void* self) {
    (void)self;
    auto& pci = Controller::singleton().pci();
    for (uint32_t reg = 0x39C9U; reg <= 0x39CDU; ++reg) {
        const uint32_t setA = pci.readReg32(reg);
        if (setA != 0 && setA != 0xFFFFFFFFU) {
            pci.writeReg32(reg + 5U, setA);
            pci.writeReg32(reg + 10U, setA);
            pci.writeReg32(reg + 15U, setA);
        }
    }
    return kIOReturnSuccess;
}

// Diagnostic-only fatal suppressor (`-tasuppressgpu`).
// Only routed when Config::current().suppressGpuFatal is true so Apple's native
// variadic doGPUPanic() runs untouched on normal boots.
void wrapDoGpuPanic(const void* self, const char* fmt, ...) {
    static uint32_t fatalCount {0};
    const uint32_t n    = __atomic_fetch_add(&fatalCount, 1U, __ATOMIC_RELAXED);
    const char*    text = fmt != nullptr ? fmt : "(null)";
    SYSLOG("TurboAPU", "GPU fatal #%u (suppressed): %s", n + 1U, text);
    (void)self;

    if (auto* igpu = Controller::singleton().pci().igpu()) {
        char report[160] {};
        snprintf(report, sizeof(report), "#%u %s", n + 1U, text);
        igpu->setProperty("turboapu-gpu-fatal", report);
        igpu->setProperty("turboapu-gpu-fatal-count", n + 1U, 32);
    }
}

uint32_t wrapPowerUp(void* self) {
    DBGLOG("TurboAPU", "FB: powerUp enter");
    if (self != nullptr && Config::current().dumpPowerUpState) {
        const auto base       = reinterpret_cast<uintptr_t>(self);
        const uintptr_t accel = *reinterpret_cast<const uintptr_t*>(base + 0x7960U);
        if (accel != 0U) {
            SYSLOG("TurboAPU", "powerUp probe: ACCEL ATTACHED (0x%llX), continuing normal boot",
                   static_cast<unsigned long long>(accel));
        } else {
            const uint8_t flags   = *reinterpret_cast<const uint8_t*>(base + 0x5F18U);
            const uintptr_t found   = gFnFindAccelerator != nullptr ? gFnFindAccelerator(self) : 0U;
            const uintptr_t foundHw = gFnFindHwServices != nullptr ? gFnFindHwServices(self) : 0U;

            unsigned gate = 0;
            if (auto* igpu = Controller::singleton().pci().igpu()) {
                gate |= igpu->getProperty("LoadController") != nullptr ? 1U : 0U;
                gate |= igpu->getProperty("LoadHWServices") != nullptr ? 2U : 0U;
                gate |= igpu->getProperty("LoadAccelerator") != nullptr ? 4U : 0U;
            }

            auto classLoaded = [](const char* name) -> unsigned {
                auto* sym = OSSymbol::withCString(name);
                if (sym == nullptr) {
                    return 0U;
                }
                const unsigned ok = OSMetaClass::getMetaClassWithName(sym) != nullptr ? 1U : 0U;
                sym->release();
                return ok;
            };
            unsigned cls = 0;
            cls |= classLoaded("AMDRadeonX5000_AMDVega10GraphicsAccelerator") << 0U;
            cls |= classLoaded("AMDRadeonX5000_AMDGraphicsAccelerator") << 1U;
            cls |= classLoaded("AMDRadeonX5000_AMDRadeonHWServicesVega") << 2U;
            cls |= classLoaded("AMDRadeonX5000_AMDVega10Hardware") << 3U;
            cls |= classLoaded("IOAccelerator") << 4U;
            cls |= classLoaded("AMDRadeonX6000_AmdRadeonControllerNavi10") << 5U;

            unsigned anyAccel = 0;
            if (auto* match = IOService::serviceMatching("IOAccelerator")) {
                if (auto* svc = IOService::copyMatchingService(match)) {
                    anyAccel = 1U;
                    svc->release();
                }
                match->release();
            }

            const auto attach = AccelX5000::attachProbe();
            PANIC("TurboAPU",
                  "powerUp probe accel=0x%llX found=0x%llX foundHw=0x%llX gate=0x%X "
                  "cls=0x%X anyAccel=%u x5p=%u prb=%u/%u st=%u/%u hwi=%u/%u g9i=%u/%u "
                  "rti=%u/%u hwi0=%u/%u cail=%u/%u ttl=%u/%u ttlR=0x%X ttlFb=%u icm=%u ttlV=0x%X ttlC=0x%X ttlSw=%u ttlHw=%u psp=0x%X/0x%X "
                  "pCmd=%u(%u/%u/%u:0x%X) pRng=0x%X pTmr=0x%X pDtm=0x%X pNp=0x%X "
                  "smu=0x%X/0x%X gc=0x%X/0x%X sdma=0x%X/0x%X ihw=%u(0x%X) eng=%u/%u "
                  "gfx=%u(0x%X) icail=%u/%u inhw=%u/%u aln=%u/%u devCalls=%u flags=0x%X dev=0x%04X rev=0x%02X",
                  static_cast<unsigned long long>(accel), static_cast<unsigned long long>(found),
                  static_cast<unsigned long long>(foundHw), gate, cls, anyAccel, attach.x5000Patched,
                  attach.probeCalls, attach.probeOk, attach.startCalls, attach.startOk, attach.hwIfCalls,
                  attach.hwIfOk, attach.gfx9InitCalls, attach.gfx9InitOk, attach.rtInitCalls, attach.rtInitOk,
                  attach.hwInitCalls, attach.hwInitOk, attach.setupCailCalls, attach.setupCailOk,
                  attach.initTtlCalls, attach.initTtlOk, attach.ttlInitRet, attach.ttlFbCalls, attach.ttlIcmPresent,
                  attach.ttlVoidRet, attach.ttlCoreRet, attach.ttlSwOk, attach.ttlHwOk, attach.pspSwRet,
                  attach.pspHwRet, attach.pspCmdCnt, attach.pspFailCmd, attach.pspFailFw, attach.pspFailSz,
                  attach.pspFailRes,
                  attach.pspRngRet, attach.pspTmrRet, attach.pspDtmRet, attach.pspNpRet,
                  attach.smuSwRet, attach.smuHwRet, attach.gcSwRet, attach.gcHwRet, attach.sdmaSwRet,
                  attach.sdmaHwRet, attach.initHwCalls, attach.initHwLastRes, attach.allocEngCalls, attach.allocEngOk,
                  attach.gfxEngCalls, attach.gfxEngLastRes, attach.initCailCalls, attach.initCailOk,
                  attach.initHwEngCalls, attach.initHwEngOk, attach.setupAlignCalls, attach.setupAlignOk,
                  attach.setDeviceTypeCalls, static_cast<unsigned>(flags),
                  static_cast<unsigned>(Controller::singleton().pci().deviceId()),
                  static_cast<unsigned>(Controller::singleton().pci().readDevRevision()));
        }
    }
    uint8_t* flagsPtr = self != nullptr
                            ? reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(self) + 0x5F18)
                            : nullptr;
    const bool notifyAccel = flagsPtr != nullptr && (*flagsPtr & 0x02U) == 0;
    if (flagsPtr != nullptr) {
        *flagsPtr |= 0x04U;
    }
    const uint64_t t0 = Config::current().debug ? bootMs() : 0ULL;
    uint32_t ret = 0;
    if (gOrgPowerUp != 0) {
        ret = reinterpret_cast<uint32_t (*)(void*)>(gOrgPowerUp)(self);
    }
    if (Config::current().debug && __atomic_fetch_add(&gPowerUpLogCount, 1U, __ATOMIC_RELAXED) < 8U) {
        char line[128] {};
        snprintf(line, sizeof(line), "powerUp t=%llu dur=%llu ret=%u",
                 static_cast<unsigned long long>(t0), static_cast<unsigned long long>(bootMs() - t0), ret);
        logTiming(line);
    }
    DBGLOG("TurboAPU", "FB: powerUp exit ret=%u", ret);
    if (notifyAccel && gMessageAccelerator != nullptr) {
        gMessageAccelerator(self, 0x1BU, nullptr, nullptr, nullptr);
    }
    AudioDcn::onControllerPowerUp();
    DisplayProtocol::onControllerPowerUp();
    Backlight::onControllerPowerUp();
    return ret;
}

IOReturn wrapNotify(void* self, uint32_t event, void* arg) {
    // _AmdControllerEvent value 7 is raised exclusively by
    // AmdRegisterAccess::validateHwState() on persistent 0xFFFFFFFF MMIO reads
    // (e.g., DarkWake -> lid-open before TTL::powerUp()). It clears m_flags bit
    // 0x08 (isHwAttached) and calls DAL::surpriseRemoval(), latching the
    // controller offline. Suppress it only for the matched integrated APU so
    // Thunderbolt eGPUs and AMD dGPUs retain hot-unplug handling.
    constexpr uint32_t kControllerEventSurpriseRemoval = 7U;
    if (event == kControllerEventSurpriseRemoval && self != nullptr) {
        auto* const ctrl = static_cast<const IOService*>(self);
        auto* const igpu = Controller::singleton().pci().igpu();
        if (igpu != nullptr && ctrl->getProvider() == igpu) {
            const uint32_t n = __atomic_fetch_add(&gSurpriseRemovalSuppressed, 1U, __ATOMIC_RELAXED);
            if (n < 4U) {
                SYSLOG("TurboAPU", "DisplayX6000: suppressed surpriseRemoval notify(7) #%u on integrated APU",
                       n + 1U);
            }
            return kIOReturnSuccess;
        }
    }
    if (gOrgNotify != 0) {
        return reinterpret_cast<IOReturn (*)(void*, uint32_t, void*)>(gOrgNotify)(self, event, arg);
    }
    return kIOReturnSuccess;
}

IOReturn wrapMessageAccelerator(void* self, uint32_t reqType, void* arg0, void* arg1, void* arg2) {
    IOReturn ret = kIOReturnUnsupported;
    if (gOrgMessageAccelerator != 0) {
        ret = reinterpret_cast<MessageAccelFn>(gOrgMessageAccelerator)(self, reqType, arg0, arg1, arg2);
    }

    // _eAMDAccelIOFBRequestType value 3 is the PPLIB IRI hand-off.
    constexpr uint32_t kIriRequestType = 3U;
    if (reqType != kIriRequestType || ret == kIOReturnSuccess || self == nullptr) {
        return ret;
    }

    const auto base       = reinterpret_cast<uintptr_t>(self);
    const uintptr_t accel = *reinterpret_cast<const uintptr_t*>(base + 0x7960U);
    const uint8_t flags   = *reinterpret_cast<const uint8_t*>(base + 0x5F18U);
    const uintptr_t found = gFnFindAccelerator != nullptr ? gFnFindAccelerator(self) : 0U;

    unsigned gate = 0;
    if (auto* igpu = Controller::singleton().pci().igpu()) {
        gate |= igpu->getProperty("LoadController") != nullptr ? 1U : 0U;
        gate |= igpu->getProperty("LoadHWServices") != nullptr ? 2U : 0U;
        gate |= igpu->getProperty("LoadAccelerator") != nullptr ? 4U : 0U;
    }

    SYSLOG("TurboAPU", "IRI3 fail res=0x%X accel=0x%llX found=0x%llX gate=0x%X flags=0x%X",
           static_cast<unsigned>(ret), static_cast<unsigned long long>(accel),
           static_cast<unsigned long long>(found), gate, static_cast<unsigned>(flags));

    if (auto* igpu = Controller::singleton().pci().igpu()) {
        char report[160] {};
        snprintf(report, sizeof(report), "res=0x%X accel=0x%llX found=0x%llX gate=0x%X flags=0x%X",
                 static_cast<unsigned>(ret), static_cast<unsigned long long>(accel),
                 static_cast<unsigned long long>(found), gate, static_cast<unsigned>(flags));
        igpu->setProperty("turboapu-iri-fail", report);
        igpu->setProperty("turboapu-iri-gate", gate, 32);
    }

    if (Config::current().suppressGpuFatal && accel == 0U) {
        return kIOReturnSuccess;
    }
    return ret;
}

IOReturn wrapGetVendorInfo(const void* self, void* vendorInfo, size_t vendorInfoSize) {
    IOReturn ret = kIOReturnError;
    if (gOrgGetVendorInfo != 0) {
        ret = reinterpret_cast<IOReturn (*)(const void*, void*, size_t)>(gOrgGetVendorInfo)(self, vendorInfo,
                                                                                              vendorInfoSize);
    }
    // AGDCVendorInfo_t (0x2c bytes): +0x00 version, +0x04 vendor, +0x24 vendorId, +0x28 gpuType (1=iGPU, 2=dGPU).
    constexpr size_t kVendorInfoTypeOffset = 0x28U;
    constexpr size_t kVendorInfoMinSize    = 0x2CU;
    if (ret == kIOReturnSuccess && vendorInfo != nullptr && vendorInfoSize >= kVendorInfoMinSize) {
        *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(vendorInfo) + kVendorInfoTypeOffset) = 1U; // Integrated GPU
    }
    return ret;
}

const ApuBrandingEntry* wrapGetGpuBrandingNameList(const void* self) {
    (void)self;
    return lookupApuBrandingTable(activeProfile().family);
}

uint32_t wrapInitializeLink(void* self) {
    const uint64_t t0 = Config::current().debug ? bootMs() : 0ULL;
    uint32_t res = 0;
    if (gOrgInitializeLink != 0) {
        res = reinterpret_cast<uint32_t (*)(void*)>(gOrgInitializeLink)(self);
    }
    if (Config::current().debug) {
        const uint32_t n = __atomic_fetch_add(&gInitLinkLogCount, 1U, __ATOMIC_RELAXED);
        if (n < 8U) {
            char line[128] {};
            snprintf(line, sizeof(line), "initLink#%u t=%llu dur=%llu link=%p res=%u", n,
                     static_cast<unsigned long long>(t0), static_cast<unsigned long long>(bootMs() - t0), self, res);
            logTiming(line);
        }
    }
    DBGLOG("TurboAPU", "DisplayX6000: AmdLink::initializeLink (lanes=%u, rate=%u kHz, dsc=%d, res=%u)",
           gLinkPolicy.maxLanes, gLinkPolicy.maxLinkRateKhz, gLinkPolicy.supportsDsc ? 1 : 0, res);
    return res;
}

uint32_t wrapTrainAttempt(void* self, const void* linkConfig, void* trainingResults) {
    const uint64_t t0 = Config::current().debug ? bootMs() : 0ULL;
    uint32_t res = 0;
    if (gOrgTrainAttempt != 0) {
        res = reinterpret_cast<uint32_t (*)(void*, const void*, void*)>(gOrgTrainAttempt)(self, linkConfig,
                                                                                          trainingResults);
    }
    if (Config::current().debug) {
        const uint32_t n = __atomic_fetch_add(&gTrainAttemptLogCount, 1U, __ATOMIC_RELAXED);
        if (n < 8U) {
            char line[128] {};
            snprintf(line, sizeof(line), "trainAttempt#%u t=%llu dur=%llu link=%p res=%u", n,
                     static_cast<unsigned long long>(t0), static_cast<unsigned long long>(bootMs() - t0), self, res);
            logTiming(line);
        }
    }
    return res;
}

uint32_t wrapDetectLink(void* self, uint32_t reason, void* linkStatus) {
    const uint64_t t0 = Config::current().debug ? bootMs() : 0ULL;
    uint32_t res = 0;
    if (gOrgDetectLink != 0) {
        res = reinterpret_cast<uint32_t (*)(void*, uint32_t, void*)>(gOrgDetectLink)(self, reason, linkStatus);
    }
    if (Config::current().debug) {
        const uint32_t n = __atomic_fetch_add(&gDetectLinkLogCount, 1U, __ATOMIC_RELAXED);
        if (n < 8U) {
            char line[128] {};
            snprintf(line, sizeof(line), "detectLink#%u t=%llu dur=%llu link=%p reason=%u res=%u", n,
                     static_cast<unsigned long long>(t0), static_cast<unsigned long long>(bootMs() - t0), self,
                     reason, res);
            logTiming(line);
        }
    }
    return res;
}

uint32_t wrapEstablishBootDisplay(void* self) {
    const uint64_t t0 = Config::current().debug ? bootMs() : 0ULL;
    const bool mmioReady = Controller::singleton().pci().isMmioReady();
    DBGLOG("TurboAPU", "DisplayX6000: establishBootDisplay (mmio=%d, gc=%u.%u, dcn=%u.%u)",
           mmioReady ? 1 : 0, gIpDiscovery.gcMajor, gIpDiscovery.gcMinor, gIpDiscovery.dcnMajor,
           gIpDiscovery.dcnMinor);
    uint32_t res = 0;
    if (gOrgEstablishBootDisplay != 0) {
        res = reinterpret_cast<uint32_t (*)(void*)>(gOrgEstablishBootDisplay)(self);
    }
    if (Config::current().debug) {
        const uint32_t n = __atomic_fetch_add(&gEstBootDispLogCount, 1U, __ATOMIC_RELAXED);
        if (n < 8U) {
            char line[128] {};
            snprintf(line, sizeof(line), "establishBoot#%u t=%llu dur=%llu mmio=%d res=%u", n,
                     static_cast<unsigned long long>(t0), static_cast<unsigned long long>(bootMs() - t0),
                     mmioReady ? 1 : 0, res);
            logTiming(line);
        }
    }
    return res;
}

uint32_t wrapDetectAllDisplays(void* self) {
    const uint64_t t0 = Config::current().debug ? bootMs() : 0ULL;
    uint32_t res = 0;
    if (gOrgDetectAllDisplays != 0) {
        res = reinterpret_cast<uint32_t (*)(void*)>(gOrgDetectAllDisplays)(self);
    }
    if (Config::current().debug) {
        const uint32_t n = __atomic_fetch_add(&gDetectAllDispLogCount, 1U, __ATOMIC_RELAXED);
        if (n < 8U) {
            char line[128] {};
            snprintf(line, sizeof(line), "detectAll#%u t=%llu dur=%llu res=%u", n,
                     static_cast<unsigned long long>(t0), static_cast<unsigned long long>(bootMs() - t0), res);
            logTiming(line);
        }
    }
    return res;
}

void wrapDpReceiverPowerCtrl(void* link, bool powerOn) {
    const uint64_t t0 = Config::current().debug ? bootMs() : 0ULL;
    const void* embedded = Backlight::embeddedLink();
    const bool isEmbeddedEdp = (embedded != nullptr && link == embedded);
    if (gOrgDpReceiverPowerCtrl != 0) {
        reinterpret_cast<void (*)(void*, bool)>(gOrgDpReceiverPowerCtrl)(link, powerOn);
    }
    if (powerOn && (!isEmbeddedEdp || Config::current().edpPowerDelay)) {
        IOSleep(250);
    }
    if (Config::current().debug) {
        const uint32_t n = __atomic_fetch_add(&gDpPwrCtrlLogCount, 1U, __ATOMIC_RELAXED);
        if (n < 8U) {
            char line[128] {};
            snprintf(line, sizeof(line), "dpPwrCtrl#%u t=%llu dur=%llu link=%p edp=%d on=%d", n,
                     static_cast<unsigned long long>(t0), static_cast<unsigned long long>(bootMs() - t0), link,
                     isEmbeddedEdp ? 1 : 0, powerOn ? 1 : 0);
            logTiming(line);
        }
    }
}

IOReturn wrapReportCapabilitiesLinkInfo(void* self) {
    const uint64_t t0 = Config::current().debug ? bootMs() : 0ULL;
    const IOReturn ret = gOrgReportLinkCaps != 0 ? reinterpret_cast<IOReturn (*)(void*)>(gOrgReportLinkCaps)(self)
                                                 : kIOReturnSuccess;
    if (Config::current().debug) {
        const uint32_t n = __atomic_fetch_add(&gReportLinkCapsLogCount, 1U, __ATOMIC_RELAXED);
        if (n < 8U) {
            char line[128] {};
            snprintf(line, sizeof(line), "reportLinkCaps#%u t=%llu dur=%llu ret=0x%X", n,
                     static_cast<unsigned long long>(t0), static_cast<unsigned long long>(bootMs() - t0),
                     static_cast<unsigned>(ret));
            logTiming(line);
        }
    }
    AudioDcn::onLinkCapabilitiesReported();
    return ret;
}

void applyApuFramebufferPatches(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                const HardwareProfile& profile) {
    const auto& pci = Controller::singleton().pci();

    // 1. CAIL_ASIC_CAPS_TABLE
    static constexpr uint8_t kCailPat[] = {
        0x6E, 0x00, 0x00, 0x00, 0x98, 0x67, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    };
    if (const auto cailAddr = PatchUtils::solveSymbolOrPattern(patcher, id, "__ZL20CAIL_ASIC_CAPS_TABLE", slide, size,
                                                               kCailPat, nullptr, sizeof(kCailPat));
        cailAddr != 0) {
        if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
            auto* entry       = reinterpret_cast<CailAsicCapsEntry*>(cailAddr);
            const uint8_t devRev = pci.readDevRevision();
            entry->familyId    = 0x8EU; // AMD_FAMILY_RAVEN
            entry->deviceId    = pci.deviceId();
            entry->revision    = devRev;
            entry->extRevision = profile.enumeratedRevision + devRev;
            entry->pciRevision = 0xFFFFFFFFU;
            entry->ddiCaps     = (profile.dcn == DcnVersion::Dcn21)
                                     ? ((pci.deviceId() == 0x1636U && pci.pciRevision() >= 0x80U &&
                                         pci.pciRevision() <= 0x84U)
                                            ? kDdiCapsRenoirE
                                            : kDdiCapsRenoir)
                                     : kDdiCapsRaven;
            MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
        }
    }

    // 2. populateDeviceInfo: 0xD31 -> 0xD2F, 0x8F -> 0x8E
    static constexpr uint8_t kPopDevOrig[] = {0xBE, 0x31, 0x0D, 0x00, 0x00, 0xFF, 0x90, 0x40, 0x01,
                                              0x00, 0x00, 0xC7, 0x43, 0x00, 0x8F, 0x00, 0x00, 0x00};
    static constexpr uint8_t kPopDevMask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                              0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
    static constexpr uint8_t kPopDevRepl[] = {0xBE, 0x2F, 0x0D, 0x00, 0x00, 0xFF, 0x90, 0x40, 0x01,
                                              0x00, 0x00, 0xC7, 0x43, 0x00, 0x8E, 0x00, 0x00, 0x00};
    PatchUtils::findAndPatchPattern(slide, size, kPopDevOrig, kPopDevMask, kPopDevRepl, kPopDevMask,
                                    sizeof(kPopDevOrig), 1);

    // 3. DCN 2.1 DMCUB family/ASIC constants
    if (profile.dcn == DcnVersion::Dcn21) {
        static constexpr uint8_t kDmcubFamOrig[] = {0x81, 0x79, 0x2C, 0x8F, 0x00, 0x00, 0x00};
        static constexpr uint8_t kDmcubFamRepl[] = {0x39, 0xC0, 0x66, 0x90, 0x66, 0x90, 0x90};
        PatchUtils::findAndPatchPattern(slide, size, kDmcubFamOrig, nullptr, kDmcubFamRepl, nullptr,
                                        sizeof(kDmcubFamOrig), 1);

        static constexpr uint8_t kDmcubAsic144Orig[] = {0x83, 0xC0, 0xC4, 0x31, 0xC9, 0x83,
                                                      0xF8, 0x0A, 0x83, 0xD1, 0x03};
        static constexpr uint8_t kDmcubAsic144Repl[] = {0xB9, 0x02, 0x00, 0x00, 0x00, 0x66,
                                                      0x90, 0x66, 0x90, 0x66, 0x90};
        if (PatchUtils::findAndPatchPattern(slide, size, kDmcubAsic144Orig, nullptr, kDmcubAsic144Repl, nullptr,
                                            sizeof(kDmcubAsic144Orig), 1) == 0) {
            static constexpr uint8_t kDmcubAsicOldOrig[] = {0x83, 0xC0, 0xC4, 0x83, 0xF8, 0x0A, 0xB8,
                                                          0x03, 0x00, 0x00, 0x00, 0x83, 0xD0, 0x00};
            static constexpr uint8_t kDmcubAsicOldRepl[] = {0xB8, 0x02, 0x00, 0x00, 0x00, 0x66, 0x90,
                                                          0x66, 0x90, 0x66, 0x90, 0x66, 0x90, 0x90};
            PatchUtils::findAndPatchPattern(slide, size, kDmcubAsicOldOrig, nullptr, kDmcubAsicOldRepl, nullptr,
                                            sizeof(kDmcubAsicOldOrig), 1);
        }
    }

    // 4. Limit display pipes/cursors/links from 6 to 4
    if (const auto addr = patcher.solveSymbol(
            id, "__ZN40AMDRadeonX6000_AmdRadeonControllerNavi1024createControllerServicesEv", slide, size);
        addr != 0) {
        static constexpr uint8_t kPipeOrig[] = {0x40, 0x00, 0x00, 0x40, 0x83, 0x00, 0x06};
        static constexpr uint8_t kPipeMask[] = {0xF0, 0x00, 0x00, 0xF0, 0xFF, 0x00, 0xFF};
        static constexpr uint8_t kPipeRepl[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04};
        static constexpr uint8_t kPipeRmsk[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F};
        PatchUtils::findAndPatchPattern(addr, PAGE_SIZE, kPipeOrig, kPipeMask, kPipeRepl, kPipeRmsk, sizeof(kPipeOrig), 2);
    } else {
        patcher.clearError();
    }

    if (const auto addr =
            patcher.solveSymbol(id, "__ZN34AMDRadeonX6000_AmdRadeonController12setupCursorsEv", slide, size);
        addr != 0) {
        static constexpr uint8_t kCurOrig[] = {0x40, 0x83, 0x00, 0x06};
        static constexpr uint8_t kCurMask[] = {0xF0, 0xFF, 0x00, 0xFF};
        static constexpr uint8_t kCurRepl[] = {0x00, 0x00, 0x00, 0x04};
        static constexpr uint8_t kCurRmsk[] = {0x00, 0x00, 0x00, 0x0F};
        PatchUtils::findAndPatchPattern(addr, PAGE_SIZE, kCurOrig, kCurMask, kCurRepl, kCurRmsk, sizeof(kCurOrig), 1);
    } else {
        patcher.clearError();
    }

    if (const auto addr =
            patcher.solveSymbol(id, "__ZN34AMDRadeonX6000_AmdRadeonController11createLinksEv", slide, size);
        addr != 0) {
        static constexpr uint8_t kLnkOrig[] = {0x06, 0x00, 0x00, 0x00, 0x40};
        static constexpr uint8_t kLnkMask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xF0};
        static constexpr uint8_t kLnkRepl[] = {0x04, 0x00, 0x00, 0x00, 0x00};
        static constexpr uint8_t kLnkRmsk[] = {0x0F, 0x00, 0x00, 0x00, 0x00};
        PatchUtils::findAndPatchPattern(addr, PAGE_SIZE, kLnkOrig, kLnkMask, kLnkRepl, kLnkRmsk, sizeof(kLnkOrig), 1);
    } else {
        patcher.clearError();
    }

    // 5. validateDetailedTiming & powerUp FB count condition
    static constexpr uint8_t kTimingOrig[] = {0x66, 0x0F, 0x2E, 0xC1, 0x76, 0x06, 0xF2, 0x0F, 0x5E, 0xC1};
    static constexpr uint8_t kTimingRepl[] = {0x66, 0x0F, 0x2E, 0xC1, 0x66, 0x90, 0xF2, 0x0F, 0x5E, 0xC1};
    PatchUtils::findAndPatchPattern(slide, size, kTimingOrig, nullptr, kTimingRepl, nullptr, sizeof(kTimingOrig), 1);

    static constexpr uint8_t kPwrOrig[] = {0x38, 0xC8, 0x0F, 0x42, 0xC8, 0x88, 0x8F, 0xBC, 0x00, 0x00, 0x00, 0x72, 0x00};
    static constexpr uint8_t kPwrMask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    static constexpr uint8_t kPwrRepl[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xEB, 0x00};
    static constexpr uint8_t kPwrRmsk[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00};
    PatchUtils::findAndPatchPattern(slide, size, kPwrOrig, kPwrMask, kPwrRepl, kPwrRmsk, sizeof(kPwrOrig), 1);

    // 6. DCN 2.1 IH 4.0 SysPhysical GPA enable & IRQMGR clock override
    if (profile.dcn == DcnVersion::Dcn21) {
        static uint32_t sIrqWLogCount = 0;
        static uint32_t sIh40LogCount = 0;
        static constexpr uint8_t kIrqRPat[] = {0xBE, 0x4F, 0x0E, 0x00, 0x00, 0x4C, 0x89, 0xF7, 0xE8};
        gIrqMgrReadReg = reinterpret_cast<uint32_t (*)(void*, uint64_t)>(
            PatchUtils::solveCallTarget(slide, size, kIrqRPat, nullptr, sizeof(kIrqRPat), 8));

        static constexpr uint8_t kIrqWPat[] = {0xBE, 0x4F, 0x0E, 0x00, 0x00, 0x4C, 0x89, 0xF7, 0x89, 0xC2, 0xE8};
        const auto irqWTarget = PatchUtils::solveCallTarget(slide, size, kIrqWPat, nullptr, sizeof(kIrqWPat), 10);
        if (irqWTarget != 0) {
            auto wrapIrqW = +[](void* ctx, uint64_t off, uint32_t value) {
                const uint32_t origVal = value;
                if (off == 0x117BU && (value & (1U << 0x1BU)) != 0) {
                    value |= (1U << 0x1AU);
                }
                if ((off == 0x117BU || off == 0x122CU) &&
                    __atomic_fetch_add(&sIrqWLogCount, 1U, __ATOMIC_RELAXED) < 4U) {
                    SYSLOG("TurboAPU", "DisplayX6000: irqW off=0x%llX val=0x%X->0x%X",
                           static_cast<unsigned long long>(off), origVal, value);
                }
                if (gOrgIrqMgrWriteReg != 0) {
                    reinterpret_cast<void (*)(void*, uint64_t, uint32_t)>(gOrgIrqMgrWriteReg)(ctx, off, value);
                }
            };
            gOrgIrqMgrWriteReg = patcher.routeFunction(irqWTarget, reinterpret_cast<mach_vm_address_t>(wrapIrqW),
                                                       true, true);
            patcher.clearError();
        }

        static constexpr uint8_t kIhPat[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41,
                                             0x55, 0x41, 0x54, 0x53, 0x50, 0x40, 0x89, 0xF0, 0x49,
                                             0x89, 0xF0, 0x40, 0x8B, 0x00, 0x00, 0x44, 0x00, 0x00};
        static constexpr uint8_t kIhMsk[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                             0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xFF, 0xF0, 0xFF,
                                             0xFF, 0xF0, 0xF0, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF};
        const auto ihTarget = PatchUtils::solveSymbolOrPattern(patcher, id, "_IH_4_0_IVRing_InitHardware", slide,
                                                                 size, kIhPat, kIhMsk, sizeof(kIhPat));
        if (ihTarget != 0) {
            auto wrapIh40 = +[](void* ctx, void* ring) -> bool {
                uint32_t memType = 0xFFFFFFFFU;
                uint32_t chicken = 0xFFFFFFFFU;
                if (ring != nullptr && gOrgIrqMgrWriteReg != 0 && gIrqMgrReadReg != nullptr) {
                    memType = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(ring) + 0x24);
                    if (memType == 1U) {
                        chicken = gIrqMgrReadReg(ctx, 0x122CU);
                        reinterpret_cast<void (*)(void*, uint64_t, uint32_t)>(gOrgIrqMgrWriteReg)(
                            ctx, 0x122CU, chicken | (1U << 4U));
                    }
                }
                if (__atomic_fetch_add(&sIh40LogCount, 1U, __ATOMIC_RELAXED) < 4U) {
                    SYSLOG("TurboAPU", "DisplayX6000: ih40Init ctx=%p ring=%p memType=%u chicken=0x%X",
                           ctx, ring, memType, chicken);
                }
                if (gOrgIh40InitHardware != 0) {
                    return reinterpret_cast<bool (*)(void*, void*)>(gOrgIh40InitHardware)(ctx, ring);
                }
                return true;
            };
            gOrgIh40InitHardware = patcher.routeFunction(ihTarget, reinterpret_cast<mach_vm_address_t>(wrapIh40),
                                                         true, true);
            patcher.clearError();
        }
        SYSLOG("TurboAPU", "DisplayX6000: IH hooks irqR=%d irqW=%d(0x%llX) ih40=%d(0x%llX)",
               gIrqMgrReadReg != 0 ? 1 : 0, gOrgIrqMgrWriteReg != 0 ? 1 : 0,
               static_cast<unsigned long long>(irqWTarget), gOrgIh40InitHardware != 0 ? 1 : 0,
               static_cast<unsigned long long>(ihTarget));
    }

    // Keep the 250 ms power-on DP receiver settling delay on external DP/HDMI links
    // so hotplug and monitor recovery stay reliable. Skip it on embedded eDP by default
    // to reduce early boot bring-up latency; pass -taedpdelay to opt back in for eDP.
    static constexpr uint8_t kDpReceiverPowerCtrl1404Pat[] = {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48,
        0x83, 0xEC, 0x10, 0x41, 0x89, 0xF7, 0xB0, 0x02, 0x44, 0x28, 0xF8,
    };
    static constexpr uint8_t kDpReceiverPowerCtrl13Pat[] = {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53,
        0x48, 0x83, 0xEC, 0x10, 0x89, 0xF3, 0xB0, 0x02, 0x28, 0xD8,
    };
    mach_vm_address_t dpPwrTarget = PatchUtils::solveSymbolOrPattern(
        patcher, id, "_dp_receiver_power_ctrl", slide, size, kDpReceiverPowerCtrl1404Pat, nullptr,
        sizeof(kDpReceiverPowerCtrl1404Pat));
    if (dpPwrTarget == 0) {
        dpPwrTarget = PatchUtils::solveSymbolOrPattern(
            patcher, id, "_dp_receiver_power_ctrl", slide, size, kDpReceiverPowerCtrl13Pat, nullptr,
            sizeof(kDpReceiverPowerCtrl13Pat));
    }
    if (dpPwrTarget != 0) {
        gOrgDpReceiverPowerCtrl = patcher.routeFunction(
            dpPwrTarget, reinterpret_cast<mach_vm_address_t>(wrapDpReceiverPowerCtrl), true, true);
        patcher.clearError();
    }
    DBGLOG("TurboAPU", "DisplayX6000: dpReceiverPowerCtrl=%d (0x%llX)", gOrgDpReceiverPowerCtrl != 0 ? 1 : 0,
           static_cast<unsigned long long>(dpPwrTarget));
}

} // namespace

void DisplayX6000::processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                      const HardwareProfile& profile) {
    if (Config::current().debug && gTimingLock == nullptr) {
        gTimingLock = IOLockAlloc();
    }
    gLinkPolicy        = getDcnLinkPolicy(profile.dcn);
    gIpDiscovery       = buildApuIpDiscoveryProfile(profile);
    const auto offsets = getDcnDisplayOffsets(profile.dcn);
    if (offsets.dcn == DcnVersion::Dcn10) {
        DBGLOG("TurboAPU", "DisplayX6000: configuring DCN 1.0 (dmcu=%d) for %s", offsets.supportsDmcu ? 1 : 0,
               profile.name);
    } else if (offsets.dcn == DcnVersion::Dcn21) {
        DBGLOG("TurboAPU", "DisplayX6000: configuring DCN 2.1 (dmcub=%d) for %s", offsets.supportsDmcub ? 1 : 0,
               profile.name);
    } else {
        SYSLOG("TurboAPU", "DisplayX6000: unexpected DCN version for %s", profile.name);
        return;
    }

    PatchTransaction tx(patcher, gDisplayStatus);
    gMessageAccelerator = reinterpret_cast<MessageAccelFn>(
        patcher.solveSymbol(id, "__ZNK34AMDRadeonX6000_AmdRadeonController18messageAcceleratorE25_eAMDAccelIOFBRequestTypePvS1_S1_",
                            slide, size));
    gFnFindAccelerator = reinterpret_cast<FindServiceFn>(
        patcher.solveSymbol(id, "__ZNK34AMDRadeonX6000_AmdRadeonController15findAcceleratorEv", slide, size));
    patcher.clearError();
    gFnFindHwServices = reinterpret_cast<FindServiceFn>(
        patcher.solveSymbol(id, "__ZNK34AMDRadeonX6000_AmdRadeonController14findHwServicesEv", slide, size));
    patcher.clearError();
    mach_vm_address_t unusedEnumOrig = 0;
    tx.routeRequired(id, "__ZNK32AMDRadeonX6000_AmdAsicInfoNavi1027getEnumeratedRevisionNumberEv",
                     reinterpret_cast<mach_vm_address_t>(wrapGetEnumeratedRevisionNumber), unusedEnumOrig, slide, size,
                     false);
    tx.routeRequired(id, "__ZN38AMDRadeonX6000_AmdRadeonControllerNavi11isPoweredUpEv",
                     reinterpret_cast<mach_vm_address_t>(wrapIsPoweredUp), gOrgIsPoweredUp, slide, size);
    tx.routeRequired(id, "__ZN38AMDRadeonX6000_AmdRadeonControllerNavi12isSMURunningEv",
                     reinterpret_cast<mach_vm_address_t>(wrapIsSMURunning), gOrgIsSMURunning, slide, size);
    tx.routeRequired(id, "__ZN38AMDRadeonX6000_AmdRadeonControllerNavi17longTrainingGDDR6Ev",
                     reinterpret_cast<mach_vm_address_t>(wrapLongTrainingGDDR6), gOrgLongTrainingGDDR6, slide, size);
    tx.routeRequired(id, "__ZN38AMDRadeonX6000_AmdRadeonControllerNavi19setupBootWatermarksEv",
                     reinterpret_cast<mach_vm_address_t>(wrapSetupBootWatermarks), gOrgSetupBootWatermarks, slide,
                     size);
    tx.routeRequired(id, "__ZNK34AMDRadeonX6000_AmdRadeonController18messageAcceleratorE25_eAMDAccelIOFBRequestTypePvS1_S1_",
                     reinterpret_cast<mach_vm_address_t>(wrapMessageAccelerator), gOrgMessageAccelerator, slide,
                     size);
    tx.routeRequired(id, "__ZN34AMDRadeonX6000_AmdRadeonController7powerUpEv",
                     reinterpret_cast<mach_vm_address_t>(wrapPowerUp), gOrgPowerUp, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id,
                                "__ZN34AMDRadeonX6000_AmdRadeonController6notifyE19_AmdControllerEventPv",
                                reinterpret_cast<mach_vm_address_t>(wrapNotify), gOrgNotify, slide, size);
    if (Config::current().suppressGpuFatal) {
        PatchUtils::routeSymbolSafe(patcher, id, "__ZN34AMDRadeonX6000_AmdRadeonController10doGPUPanicEPKcz",
                                    reinterpret_cast<mach_vm_address_t>(wrapDoGpuPanic), gOrgDoGpuPanic, slide, size);
    }
    tx.routeRequired(id, "__ZNK30AMDRadeonX6000_AmdAgdcServices13getVendorInfoEP16AGDCVendorInfo_tm",
                     reinterpret_cast<mach_vm_address_t>(wrapGetVendorInfo), gOrgGetVendorInfo, slide, size);
    mach_vm_address_t unusedGpuBrandingOrig = 0;
    PatchUtils::routeSymbolSafe(patcher, id,
                                "__ZNK32AMDRadeonX6000_AmdAsicInfoNavi1022getGpuBrandingNameListEv",
                                reinterpret_cast<mach_vm_address_t>(wrapGetGpuBrandingNameList),
                                unusedGpuBrandingOrig, slide, size);
    tx.routeRequired(id, "__ZN22AMDRadeonX6000_AmdLink14initializeLinkEv",
                     reinterpret_cast<mach_vm_address_t>(wrapInitializeLink), gOrgInitializeLink, slide, size);
    tx.routeRequired(id, "__ZN22AMDRadeonX6000_AmdLink12trainAttemptEPK15AmdDpLinkConfigR20AmdDpTrainingResults",
                     reinterpret_cast<mach_vm_address_t>(wrapTrainAttempt), gOrgTrainAttempt, slide, size);
    tx.routeRequired(id, "__ZN22AMDRadeonX6000_AmdLink10detectLinkE17AmdFbDetectReasonP18DetectedLinkStatus",
                     reinterpret_cast<mach_vm_address_t>(wrapDetectLink), gOrgDetectLink, slide, size);
    tx.routeRequired(id, "__ZN34AMDRadeonX6000_AmdRadeonController20establishBootDisplayEv",
                     reinterpret_cast<mach_vm_address_t>(wrapEstablishBootDisplay), gOrgEstablishBootDisplay, slide,
                     size);
    tx.routeRequired(id, "__ZN34AMDRadeonX6000_AmdRadeonController17detectAllDisplaysEv",
                     reinterpret_cast<mach_vm_address_t>(wrapDetectAllDisplays), gOrgDetectAllDisplays, slide, size);
    tx.commit();

    PatchUtils::routeSymbolSafe(
        patcher, id, "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer27reportCapabilities_LinkInfoEv",
        reinterpret_cast<mach_vm_address_t>(wrapReportCapabilitiesLinkInfo), gOrgReportLinkCaps, slide, size);

    applyApuFramebufferPatches(patcher, id, slide, size, profile);
    AtomVramPsp::processFramebuffer(patcher, id, slide, size, profile);
    Backlight::processFramebuffer(patcher, id, slide, size, profile);
    DisplayProtocol::processFramebuffer(patcher, id, slide, size, profile);
    DisplayTopology::processFramebuffer(patcher, id, slide, size, profile);
    DisplayPipeVrr::processFramebuffer(patcher, id, slide, size, profile);
}

void DisplayX6000::publishDiagnostics(IORegistryEntry* target) {
    publishSubsystemDiagnostic(target, "turboapu-sub-displayx6000", gDisplayStatus);
}

void DisplayX6000::recordTiming(const char* line) {
    if (!Config::current().debug || line == nullptr || gTimingLock == nullptr) {
        return;
    }
    const size_t len = strlen(line);
    if (len == 0) {
        return;
    }
    char snap[sizeof(gTimingBuf)] {};
    bool updated = false;
    IOLockLock(gTimingLock);
    if (gTimingLen + len + 3U <= sizeof(gTimingBuf)) {
        memcpy(gTimingBuf + gTimingLen, line, len);
        gTimingLen += len;
        gTimingBuf[gTimingLen++] = ';';
        gTimingBuf[gTimingLen++] = ' ';
        gTimingBuf[gTimingLen]   = '\0';
        memcpy(snap, gTimingBuf, gTimingLen + 1U);
        updated = true;
    }
    IOLockUnlock(gTimingLock);
    if (updated) {
        if (auto* igpu = Controller::singleton().pci().igpu()) {
            igpu->setProperty("turboapu-disp-timing", snap);
        }
    }
}

const SubsystemStatus& DisplayX6000::status() {
    return gDisplayStatus;
}

} // namespace TurboAPU::VegaGfx9
