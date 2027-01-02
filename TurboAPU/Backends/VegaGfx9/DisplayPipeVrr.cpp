//
//  DisplayPipeVrr.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/DisplayPipeVrr.hpp>
#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <mach/mach_time.h>

namespace TurboAPU::VegaGfx9 {

namespace {

mach_vm_address_t gOrgGetDrrStatus              = 0;
mach_vm_address_t gOrgGetVUpdateVBlankInterval  = 0;
mach_vm_address_t gOrgDisplayModeDidChange      = 0;
mach_vm_address_t gOrgIsTransactionComplete     = 0;
mach_vm_address_t gOrgPresenterHandleTx         = 0;
mach_vm_address_t gOrgPresenterGetOutstanding   = 0;
mach_vm_address_t gOrgPresenterVUpdate          = 0;
mach_vm_address_t gOrgPresenterVBlank           = 0;
mach_vm_address_t gOrgIntMgrInstallPci          = 0;
mach_vm_address_t gOrgIntMgrSetEnabled          = 0;
mach_vm_address_t gOrgIntMgrHandler             = 0;

uint32_t gHandleTxLogCount = 0;
uint32_t gVUpdateLogCount  = 0;
uint32_t gVBlankLogCount   = 0;
uint32_t gIntMgrLogCount   = 0;
uint32_t gIntMgrEnLogCount = 0;
uint32_t gIhProbeCount     = 0;
uint32_t gTxTotalCalls     = 0;
uint32_t gTxPreSpins       = 0;
uint32_t gTxPreSleeps      = 0;
uint32_t gTxNotReadyCalls  = 0;
uint32_t gTxRetrySpins     = 0;
uint32_t gTxRetrySleeps    = 0;
uint32_t gVBlankTotal      = 0;
uint32_t gVUpdateTotal     = 0;
bool     gIsDcn21          = false;
bool     gDebugEnabled     = false;

struct WaitStats {
    uint32_t spins {0};
    uint32_t sleeps {0};
};

template <typename ReadyFn>
inline WaitStats waitSpinThenSleep(ReadyFn&& isReady, uint32_t spinIters = 12U, uint32_t maxSleepMs = 3U) {
    WaitStats stats {};
    for (uint32_t i = 0; i < spinIters; ++i) {
        if (isReady()) {
            return stats;
        }
        ++stats.spins;
        IODelay(5);
    }
    for (uint32_t ms = 0; ms < maxSleepMs; ++ms) {
        if (isReady()) {
            return stats;
        }
        ++stats.sleeps;
        IOSleep(1);
    }
    return stats;
}

template <typename T>
inline T& memberAt(void* base, size_t offset) {
    return *reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(base) + offset);
}

uint32_t wrapGetDrrStatus(void* self, int32_t otgInst, uint32_t* outDrrStatus) {
    (void)self;
    if (otgInst < 0 || otgInst >= 4 || outDrrStatus == nullptr) {
        return kIOReturnError;
    }
    constexpr uint32_t kDcnBase2 = 0x34C0U;
    const uint32_t     vTotalOff = gIsDcn21 ? 0x1B57U : 0x1B5AU;
    const uint32_t     regVal    =
        Controller::singleton().pci().readReg32(kDcnBase2 + vTotalOff + (0x80U * static_cast<uint32_t>(otgInst)));
    *outDrrStatus = (regVal >> 16U) & 0x7FFFU;
    return kIOReturnSuccess;
}

uint32_t wrapGetVUpdateVBlankInterval(void* self, int32_t otgInst, uint32_t* outInterval) {
    (void)self;
    if (otgInst < 0 || otgInst >= 4 || outInterval == nullptr) {
        return kIOReturnError;
    }
    // DCN 1.0/2.1 OTG_V_SYNC_A_CNTL (DCN_BASE_2 + 0x1B47 + 0x80 * otgInst) instead of Navi10 0x5047.
    constexpr uint32_t kDcnBase2        = 0x34C0U;
    constexpr uint32_t kOtgVSyncACntl   = 0x1B47U;
    constexpr uint32_t kOtgStride       = 0x80U;
    const uint32_t     regVal           =
        Controller::singleton().pci().readReg32(kDcnBase2 + kOtgVSyncACntl + kOtgStride * static_cast<uint32_t>(otgInst));
    *outInterval = regVal & 0x3FFU;
    return kIOReturnSuccess;
}

IOReturn wrapPresenterHandleTransactions(void* self, void* transaction) {
    WaitStats preWait {};
    if (self != nullptr) {
        preWait = waitSpinThenSleep([self]() {
            return __atomic_load_n(&memberAt<uint32_t>(self, 0xC8U), __ATOMIC_ACQUIRE) == 0U;
        });
    }
    using HandleTxFn = IOReturn (*)(void*, void*);
    auto* fn         = reinterpret_cast<HandleTxFn>(gOrgPresenterHandleTx);
    IOReturn ret     = fn != nullptr ? fn(self, transaction) : kIOReturnUnsupported;
    WaitStats retryWait {};
    bool wasNotReady = false;
    if (ret == kIOReturnNotReady && fn != nullptr) {
        wasNotReady = true;
        retryWait   = waitSpinThenSleep([&]() {
            ret = fn(self, transaction);
            return ret != kIOReturnNotReady;
        });
    }
    if (ret == kIOReturnSuccess && self != nullptr) {
        const uint64_t now       = mach_absolute_time();
        const uint64_t reqTime   = transaction != nullptr ? memberAt<uint64_t>(transaction, 0x210U) : 0ULL;
        const bool     vrrActive = memberAt<uint8_t>(self, 0xBCU) != 0U;

        auto& lastFrame  = memberAt<uint64_t>(self, 0x20U);
        auto& minNext    = memberAt<uint64_t>(self, 0x28U);
        auto& maxNext    = memberAt<uint64_t>(self, 0x30U);
        auto& nextFrame  = memberAt<uint64_t>(self, 0x48U);
        auto& txComplete = memberAt<uint64_t>(self, 0x58U);

        if (lastFrame == 0ULL) {
            lastFrame = now;
        }
        if (nextFrame == 0ULL) {
            nextFrame = now;
        }
        if (txComplete == 0ULL) {
            constexpr size_t kPresenterHLineTimeOffset  = 0xD0U;
            constexpr size_t kPresenterVBlankTimeOffset = 0xF0U;
            constexpr size_t kPresenterVTotalMinOffset  = 0x16BCU;
            constexpr uint32_t kMaxVTotalLines          = 32768U;
            constexpr uint64_t kMaxFrameDurationNs      = 1000000000ULL; // 1 Hz lower bound
            constexpr uint64_t kDefaultFrameDurationNs  = 16666667ULL;   // 60 Hz fallback

            const uint64_t vBlankTime = memberAt<uint64_t>(self, kPresenterVBlankTimeOffset);
            uint64_t fallback         = (vBlankTime != 0ULL && vBlankTime <= kMaxFrameDurationNs) ? vBlankTime : 0ULL;
            if (fallback == 0ULL) {
                const uint64_t hLineTime = memberAt<uint64_t>(self, kPresenterHLineTimeOffset);
                const uint32_t vTotalMin = memberAt<uint32_t>(self, kPresenterVTotalMinOffset);
                if (hLineTime != 0ULL && vTotalMin != 0U && vTotalMin <= kMaxVTotalLines &&
                    hLineTime <= (kMaxFrameDurationNs / vTotalMin)) {
                    fallback = hLineTime * vTotalMin;
                } else {
                    fallback = kDefaultFrameDurationNs;
                }
            }
            txComplete = (now <= UINT64_MAX - fallback) ? (now + fallback) : UINT64_MAX;
        }
        if (!vrrActive || reqTime == 0ULL) {
            if (minNext == 0ULL) {
                minNext = nextFrame;
            }
            maxNext = minNext;
        }
    }
    if (gDebugEnabled) {
        if (preWait.spins > 0U) {
            __atomic_fetch_add(&gTxPreSpins, preWait.spins, __ATOMIC_RELAXED);
        }
        if (preWait.sleeps > 0U) {
            __atomic_fetch_add(&gTxPreSleeps, preWait.sleeps, __ATOMIC_RELAXED);
        }
        if (wasNotReady) {
            __atomic_fetch_add(&gTxNotReadyCalls, 1U, __ATOMIC_RELAXED);
            if (retryWait.spins > 0U) {
                __atomic_fetch_add(&gTxRetrySpins, retryWait.spins, __ATOMIC_RELAXED);
            }
            if (retryWait.sleeps > 0U) {
                __atomic_fetch_add(&gTxRetrySleeps, retryWait.sleeps, __ATOMIC_RELAXED);
            }
        }
        const uint32_t total = __atomic_add_fetch(&gTxTotalCalls, 1U, __ATOMIC_RELAXED);
        if ((total % 2400U) == 0U) {
            SYSLOG("TurboAPU",
                   "DisplayPipeVrr: stats tx=%u preSpin=%u preSleep=%u notReady=%u retrySpin=%u retrySleep=%u vblank=%u vupdate=%u",
                   total, __atomic_load_n(&gTxPreSpins, __ATOMIC_RELAXED),
                   __atomic_load_n(&gTxPreSleeps, __ATOMIC_RELAXED),
                   __atomic_load_n(&gTxNotReadyCalls, __ATOMIC_RELAXED),
                   __atomic_load_n(&gTxRetrySpins, __ATOMIC_RELAXED),
                   __atomic_load_n(&gTxRetrySleeps, __ATOMIC_RELAXED),
                   __atomic_load_n(&gVBlankTotal, __ATOMIC_RELAXED),
                   __atomic_load_n(&gVUpdateTotal, __ATOMIC_RELAXED));
        }
        if (self != nullptr && __atomic_fetch_add(&gHandleTxLogCount, 1U, __ATOMIC_RELAXED) < 4U) {
            SYSLOG("TurboAPU", "DisplayPipeVrr: handleTx ret=0x%X pipe=%u d8=0x%llX e0=0x%llX e8=0x%llX",
                   ret, memberAt<uint8_t>(self, 0xA0U), memberAt<uint64_t>(self, 0xD8U),
                   memberAt<uint64_t>(self, 0xE0U), memberAt<uint64_t>(self, 0xE8U));
        }
        const uint32_t probeSeq = __atomic_fetch_add(&gIhProbeCount, 1U, __ATOMIC_RELAXED);
        if (probeSeq < 4U) {
            auto& pci       = Controller::singleton().pci();
            auto* pciDev    = OSDynamicCast(IOPCIDevice, pci.igpu());
            const uint16_t cmd = pciDev != nullptr ? pciDev->configRead16(0x04U) : 0xFFFFU;
            SYSLOG("TurboAPU",
                   "DisplayPipeVrr: IH[%u] cmd=0x%04X cntl=0x%08X base=0x%08X rptr=0x%X wptr=0x%X db=0x%08X ihcntl=0x%08X clk=0x%08X chk=0x%08X",
                   probeSeq, cmd, pci.readReg32(0x1120U), pci.readReg32(0x1121U), pci.readReg32(0x1123U),
                   pci.readReg32(0x1124U), pci.readReg32(0x1127U), pci.readReg32(0x1160U), pci.readReg32(0x117BU),
                   pci.readReg32(0x122CU));
        }
    }
    return ret;
}

void wrapPresenterVUpdate(void* target, void* intInfo) {
    __atomic_fetch_add(&gVUpdateTotal, 1U, __ATOMIC_RELAXED);
    if (gOrgPresenterVUpdate != 0) {
        reinterpret_cast<void (*)(void*, void*)>(gOrgPresenterVUpdate)(target, intInfo);
    }
    if (__atomic_fetch_add(&gVUpdateLogCount, 1U, __ATOMIC_RELAXED) < 4U) {
        SYSLOG("TurboAPU", "DisplayPipeVrr: VUpdate IRQ fired target=%p", target);
    }
}

void wrapPresenterVBlank(void* target, void* intInfo) {
    __atomic_fetch_add(&gVBlankTotal, 1U, __ATOMIC_RELAXED);
    if (gOrgPresenterVBlank != 0) {
        reinterpret_cast<void (*)(void*, void*)>(gOrgPresenterVBlank)(target, intInfo);
    }
    if (__atomic_fetch_add(&gVBlankLogCount, 1U, __ATOMIC_RELAXED) < 4U) {
        SYSLOG("TurboAPU", "DisplayPipeVrr: VBlank IRQ fired target=%p", target);
    }
}

uint64_t wrapPresenterGetOutstandingTransactions(void* self) {
    const uint64_t mask = gOrgPresenterGetOutstanding != 0
                              ? reinterpret_cast<uint64_t (*)(void*)>(gOrgPresenterGetOutstanding)(self)
                              : 0ULL;
    if (mask != 0ULL && self != nullptr) {
        return memberAt<uint64_t>(self, 0xD8U);
    }
    return mask;
}

IOReturn wrapIntMgrInstallPci(void* self) {
    const IOReturn ret =
        gOrgIntMgrInstallPci != 0 ? reinterpret_cast<IOReturn (*)(void*)>(gOrgIntMgrInstallPci)(self) : kIOReturnUnsupported;
    int t0 = -1, t1 = -1;
    uint32_t src = 0xFFFFFFFFU;
    uint16_t cmd = 0xFFFFU;
    uint16_t msiCtrl = 0xFFFFU;
    uint32_t msiAddrLo = 0, msiData = 0;
    uint8_t msiCap = 0;
    if (self != nullptr) {
        src = memberAt<uint32_t>(self, 0x58U);
        if (auto* pci = memberAt<IOPCIDevice*>(self, 0x30U)) {
            pci->getInterruptType(0, &t0);
            pci->getInterruptType(1, &t1);
            cmd = pci->configRead16(0x04U);
            uint8_t cap = pci->configRead8(0x34U);
            for (int n = 0; n < 32 && cap >= 0x40U; ++n) {
                const uint8_t id = pci->configRead8(cap);
                if (id == 0x05U) {
                    msiCap    = cap;
                    msiCtrl   = pci->configRead16(cap + 2U);
                    msiAddrLo = pci->configRead32(cap + 4U);
                    const bool is64 = (msiCtrl & 0x0080U) != 0U;
                    msiData   = pci->configRead16(cap + (is64 ? 12U : 8U));
                    break;
                }
                cap = pci->configRead8(cap + 1U);
            }
        }
    }
    SYSLOG("TurboAPU",
           "DisplayPipeVrr: IntMgr::installPci -> 0x%X src=%u t0=0x%X t1=0x%X cmd=0x%04X msi(@0x%02X)=0x%04X addr=0x%08X data=0x%04X hHook=%d",
           ret, src, t0, t1, cmd, msiCap, msiCtrl, msiAddrLo, msiData, gOrgIntMgrHandler != 0 ? 1 : 0);
    return ret;
}

IOReturn wrapIntMgrSetEnabled(void* self, bool enable) {
    const IOReturn ret = gOrgIntMgrSetEnabled != 0
                             ? reinterpret_cast<IOReturn (*)(void*, bool)>(gOrgIntMgrSetEnabled)(self, enable)
                             : kIOReturnUnsupported;
    if (__atomic_fetch_add(&gIntMgrEnLogCount, 1U, __ATOMIC_RELAXED) < 8U) {
        const uint8_t flags = self != nullptr ? memberAt<uint8_t>(self, 0x78U) : 0U;
        SYSLOG("TurboAPU", "DisplayPipeVrr: IntMgr::setEnabled(%d) -> 0x%X flags=0x%02X",
               enable ? 1 : 0, ret, flags);
    }
    return ret;
}

void wrapIntMgrHandler(void* target, void* refCon, void* nub, int source) {
    if (__atomic_fetch_add(&gIntMgrLogCount, 1U, __ATOMIC_RELAXED) < 4U) {
        SYSLOG("TurboAPU", "DisplayPipeVrr: IntMgr::handler fired target=%p source=%d", target, source);
    }
    if (gOrgIntMgrHandler != 0) {
        reinterpret_cast<void (*)(void*, void*, void*, int)>(gOrgIntMgrHandler)(target, refCon, nub, source);
    }
}

void wrapDisplayModeDidChange(void* self) {
    if (gOrgDisplayModeDidChange != 0) {
        reinterpret_cast<void (*)(void*)>(gOrgDisplayModeDidChange)(self);
    }
    DBGLOG("TurboAPU", "DisplayPipeVrr: IOAccelDisplayPipe2::displayModeDidChange");
}

bool wrapIsTransactionComplete(void* self, void* transaction) {
    if (gOrgIsTransactionComplete != 0) {
        return reinterpret_cast<bool (*)(void*, void*)>(gOrgIsTransactionComplete)(self, transaction);
    }
    return true;
}

} // namespace

void DisplayPipeVrr::processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                        const HardwareProfile& profile) {
    gIsDcn21      = (profile.dcn == DcnVersion::Dcn21);
    gDebugEnabled = Config::current().debug;
    PatchUtils::routeSymbolSafe(patcher, id,
                                "__ZN38AMDRadeonX6000_AmdRadeonControllerNavi12getDrrStatusEiP10_DrrStatus",
                                reinterpret_cast<mach_vm_address_t>(wrapGetDrrStatus), gOrgGetDrrStatus, slide, size);
    PatchUtils::routeSymbolSafe(
        patcher, id, "__ZN38AMDRadeonX6000_AmdRadeonControllerNavi24getVUpdateVBlankIntervalEiP22_VUpdateVBlankInterval",
        reinterpret_cast<mach_vm_address_t>(wrapGetVUpdateVBlankInterval), gOrgGetVUpdateVBlankInterval, slide, size);
    PatchUtils::routeSymbolSafe(
        patcher, id, "__ZN29AMDRadeonX6000_AmdFbPresenter18handleTransactionsEP21_AMD_PIPE_TRANSACTION",
        reinterpret_cast<mach_vm_address_t>(wrapPresenterHandleTransactions), gOrgPresenterHandleTx, slide, size);
    PatchUtils::routeSymbolSafe(
        patcher, id, "__ZN29AMDRadeonX6000_AmdFbPresenter26getOutstandingTransactionsEv",
        reinterpret_cast<mach_vm_address_t>(wrapPresenterGetOutstandingTransactions), gOrgPresenterGetOutstanding, slide,
        size);
    if (gDebugEnabled) {
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN29AMDRadeonX6000_AmdFbPresenter25transactionVUpdateHandlerEP8OSObjectPv",
            reinterpret_cast<mach_vm_address_t>(wrapPresenterVUpdate), gOrgPresenterVUpdate, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN29AMDRadeonX6000_AmdFbPresenter24transactionVBlankHandlerEP8OSObjectPv",
            reinterpret_cast<mach_vm_address_t>(wrapPresenterVBlank), gOrgPresenterVBlank, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN34AMDRadeonX6000_AmdInterruptManager28installInterruptsOnPciDeviceEv",
            reinterpret_cast<mach_vm_address_t>(wrapIntMgrInstallPci), gOrgIntMgrInstallPci, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN34AMDRadeonX6000_AmdInterruptManager10setEnabledEb",
            reinterpret_cast<mach_vm_address_t>(wrapIntMgrSetEnabled), gOrgIntMgrSetEnabled, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN34AMDRadeonX6000_AmdInterruptManager7handlerEP8OSObjectPvP9IOServicei",
            reinterpret_cast<mach_vm_address_t>(wrapIntMgrHandler), gOrgIntMgrHandler, slide, size);
    }
}

void DisplayPipeVrr::processIOAccelerator(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
    if (!Config::current().debug) {
        return;
    }
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN18IOAccelDisplayPipe20displayModeDidChangeEv",
                                reinterpret_cast<mach_vm_address_t>(wrapDisplayModeDidChange),
                                gOrgDisplayModeDidChange, slide, size);
    PatchUtils::routeSymbolSafe(
        patcher, id, "__ZN18IOAccelDisplayPipe21isTransactionCompleteEP30IOAccelDisplayPipeTransaction2",
        reinterpret_cast<mach_vm_address_t>(wrapIsTransactionComplete), gOrgIsTransactionComplete, slide, size);
}

} // namespace TurboAPU::VegaGfx9
