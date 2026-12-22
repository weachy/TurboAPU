//
//  AccelX5000.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AccelX5000.hpp>
#include <Backends/VegaGfx9/DcnDisplayX5000.hpp>
#include <Backends/VegaGfx9/FirmwareStore.hpp>
#include <Backends/VegaGfx9/HwLibsPatcher.hpp>
#include <Backends/VegaGfx9/HwLibsTables.hpp>
#include <Backends/VegaGfx9/X5000MemoryFallback.hpp>
#include <Backends/VegaGfx9/VegaRegs.hpp>
#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <Subsystems/Media/VcnMediaController.hpp>
#include <libkern/c++/OSMetaClass.h>
#include <mach/i386/vm_param.h>
#include <sys/sysctl.h>

namespace TurboAPU::VegaGfx9 {

namespace {

uint32_t gInitHwInfoCalls       = 0;
uint32_t gInitHwInfoLastRes     = 0;
uint32_t gAllocHwEnginesCalls   = 0;
uint32_t gAllocHwEnginesOk      = 0;
uint32_t gInitGfxEngineCalls    = 0;
uint32_t gInitGfxEngineLastRes  = 0;

mach_vm_address_t gOrgSetDriverBundleNames        = 0;
mach_vm_address_t gOrgInitDisplayRegistersOffsets = 0;
mach_vm_address_t gOrgInitHWInfo                  = 0;
mach_vm_address_t gOrgSetVMRegisters              = 0;
mach_vm_address_t gOrgReadHWChipRevValue          = 0;
mach_vm_address_t gOrgSetupUBMChipInfo            = 0;
mach_vm_address_t gOrgQueryBootLoaderReady        = 0;
mach_vm_address_t gOrgQueryMicrocodeVersion       = 0;
mach_vm_address_t gOrgInitializeFamilyType        = 0;
mach_vm_address_t gOrgInitializeGFXEngine         = 0;
mach_vm_address_t gOrgInitializeVmHardware        = 0;
mach_vm_address_t gOrgInitializeMicroEngine       = 0;
mach_vm_address_t gOrgStartME                     = 0;
mach_vm_address_t gOrgVega10Workarounds           = 0;
mach_vm_address_t gOrgGetHWChannel                = 0;
mach_vm_address_t gOrgGfx9SetupCaps               = 0;
mach_vm_address_t gOrgAdjustVRAMAddress           = 0;
mach_vm_address_t gOrgAllocateLargeBlocks         = 0;
mach_vm_address_t gOrgInitVRAMInfo                = 0;
mach_vm_address_t gOrgFillGartParameters          = 0;
IORegistryEntry* gDiagTarget                      = nullptr;
uint32_t gVramDiagSeenMask                        = 0;
uint32_t gAllocFallbackCalls                      = 0;

void refreshVramFallbackProperty(IORegistryEntry* target) {
    if (target == nullptr) {
        return;
    }
    char vramBuf[160] {};
    const auto& vram = X5000Memory::gVramFallback;
    snprintf(vramBuf, sizeof(vramBuf),
             "routed=%d,lowUma=%d,deferVis=%d,contig=%u,nonContig=%u,fullUma=%u,fine=%u,visDefer=%u,fail=%u",
             gOrgAllocateLargeBlocks != 0 ? 1 : 0, __atomic_load_n(&vram.lowUmaMode, __ATOMIC_RELAXED) ? 1 : 0,
             __atomic_load_n(&vram.deferVisible, __ATOMIC_RELAXED) ? 1 : 0,
             __atomic_load_n(&vram.contigOk, __ATOMIC_RELAXED),
             __atomic_load_n(&vram.nonContigOk, __ATOMIC_RELAXED),
             __atomic_load_n(&vram.fullUmaOk, __ATOMIC_RELAXED),
             __atomic_load_n(&vram.fineOk, __ATOMIC_RELAXED),
             __atomic_load_n(&vram.visibleDefer, __ATOMIC_RELAXED),
             __atomic_load_n(&vram.fail, __ATOMIC_RELAXED));
    publishDiagnosticProperty(target, "turboapu-vram-fallback", vramBuf);
}

void refreshLowUmaProperty(IORegistryEntry* target) {
    if (target == nullptr) {
        return;
    }
    char lowUmaBuf[160] {};
    const auto& vram = X5000Memory::gVramFallback;
    snprintf(lowUmaBuf, sizeof(lowUmaBuf), "active=%d,vramMB=%llu,visMB=%llu,gartOrigMB=%llu,gartAppliedMB=%llu",
             __atomic_load_n(&vram.lowUmaMode, __ATOMIC_RELAXED) ? 1 : 0,
             static_cast<unsigned long long>(__atomic_load_n(&vram.vramSizeBytes, __ATOMIC_RELAXED) >> 20U),
             static_cast<unsigned long long>(__atomic_load_n(&vram.visibleVramBytes, __ATOMIC_RELAXED) >> 20U),
             static_cast<unsigned long long>(__atomic_load_n(&vram.gartOrigBytes, __ATOMIC_RELAXED) >> 20U),
             static_cast<unsigned long long>(__atomic_load_n(&vram.gartAppliedBytes, __ATOMIC_RELAXED) >> 20U));
    publishDiagnosticProperty(target, "turboapu-low-uma", lowUmaBuf);
}

uint64_t readVramBytesFromRegistry(IORegistryEntry* target) {
    if (target == nullptr) {
        return 0U;
    }
    if (auto* num = OSDynamicCast(OSNumber, target->getProperty("ATY,memsize"))) {
        return num->unsigned64BitValue();
    }
    if (auto* num = OSDynamicCast(OSNumber, target->getProperty("VRAM,totalMB"))) {
        return num->unsigned64BitValue() << 20U;
    }
    return 0U;
}
mach_vm_address_t gOrgHwlConvertChipFamily        = 0;
mach_vm_address_t gOrgObtainAccelChannelGroup     = 0;
mach_vm_address_t gOrgRTHardwareDidStart          = 0;
mach_vm_address_t gOrgSwsAdvance                  = 0;
mach_vm_address_t gOrgProcessTransactionInterrupt = 0;
uint32_t gGfxOffSupportedOffset                   = 0x206B8U;
uint32_t gVega10WorkaroundFlagOffset              = 0U;
uint8_t gVega10FlagBefore                         = 0xFFU;
uint8_t gVega10FlagAfter                          = 0xFFU;
bool gRTHardwareDidStartRan                       = false;
bool gGfxOffRouted                                = false;
uint8_t gRTHardwareDidStartBefore                  = 0xFFU;
uint8_t gRTHardwareDidStartAfter                   = 0xFFU;
uint32_t gGfx9HwInitObjId                  = 0;
mach_vm_address_t gOrgGfx9DidStart         = 0;
mach_vm_address_t gOrgRtIsGfxOffEnabled    = 0;
uint32_t gGfx9DidStartRan                  = 0;
uint32_t gGfx9DidStartBefore               = 0xFFU;
uint32_t gGfx9DidStartAfter                = 0xFFU;
uint32_t gGfx9GfxOffEnabled                = 0xFFU;
const OSMetaClass* gPm4EngineMC            = nullptr;
const OSMetaClass* gSdmaEngineMC           = nullptr;

const HardwareProfile& activeProfile() { return Controller::singleton().profile(); }

SubsystemStatus gAccelStatus {"AccelX5000", SubsystemHealth::Uninitialized, "none", 0, 0};

void applyGoldenSettings() {
    const auto& pci = Controller::singleton().pci();
    if (!pci.isMmioReady()) {
        return;
    }
    for (size_t i = 0; i < kGfx9GoldenSettingsCount; ++i) {
        const auto& entry = kGfx9GoldenSettings[i];
        const uint32_t cur = pci.readReg32(entry.regIndex);
        if (cur != 0xFFFFFFFFu) {
            pci.writeReg32(entry.regIndex, (cur & ~entry.mask) | (entry.value & entry.mask));
        }
    }
}

void wrapSetDriverBundleNames(void* self) {
    if (gOrgSetDriverBundleNames != 0) {
        reinterpret_cast<void (*)(void*)>(gOrgSetDriverBundleNames)(self);
    }
    DBGLOG("TurboAPU", "AccelX5000: setDriverBundleNames completed");
}

void wrapInitDisplayRegistersOffsets(void* self) {
    if (gOrgInitDisplayRegistersOffsets != 0) {
        reinterpret_cast<void (*)(void*)>(gOrgInitDisplayRegistersOffsets)(self);
    }
    const auto offsets = getDcnDisplayOffsets(activeProfile().dcn);
    DBGLOG("TurboAPU", "AccelX5000: initDisplayRegistersOffsets (%s, pipes=%u)", dcnVersionName(offsets.dcn),
           offsets.maxPipes);
}

uint32_t wrapInitHWInfo(void* self) {
    uint32_t res = 0;
    if (gOrgInitHWInfo != 0) {
        res = reinterpret_cast<uint32_t (*)(void*)>(gOrgInitHWInfo)(self);
    }
    applyGoldenSettings();
    const auto fwReady = verifyRequiredFirmwareSet(activeProfile());
    __atomic_fetch_add(&gInitHwInfoCalls, 1U, __ATOMIC_RELAXED);
    __atomic_store_n(&gInitHwInfoLastRes, res, __ATOMIC_RELAXED);
    DBGLOG("TurboAPU", "AccelX5000: initHWInfo (res=%u, fw=%u/%u)", res, fwReady.presentCount,
           fwReady.requiredCount);
    return res;
}

void wrapSetVMRegisters(void* self) {
    if (gOrgSetVMRegisters != 0) {
        reinterpret_cast<void (*)(void*)>(gOrgSetVMRegisters)(self);
    }
    DBGLOG("TurboAPU", "AccelX5000: setVMRegisters completed");
}

uint32_t wrapReadHWChipRevValue(void* self) {
    uint32_t hwRev = 0;
    if (gOrgReadHWChipRevValue != 0) {
        hwRev = reinterpret_cast<uint32_t (*)(void*)>(gOrgReadHWChipRevValue)(self);
    }
    const uint32_t targetRev = resolveGfx9ChipRev(activeProfile());
    DBGLOG("TurboAPU", "AccelX5000: readHWChipRevValue (hw=0x%X, target=0x%X)", hwRev, targetRev);
    return (hwRev == 0 && targetRev != 0) ? targetRev : hwRev;
}

uint32_t wrapSetupUBMChipInfo(void* self, void* ubmChipInfo) {
    uint32_t res = 0;
    if (gOrgSetupUBMChipInfo != 0) {
        res = reinterpret_cast<uint32_t (*)(void*, void*)>(gOrgSetupUBMChipInfo)(self, ubmChipInfo);
    }
    DBGLOG("TurboAPU", "AccelX5000: setupUBMChipInfo completed (res=%u)", res);
    return res;
}

// Apple's original is a thin tail call: it reads MP0 register 0x16063 through the
// CAIL register-read slot (vtable+0x118) and returns the raw value, i.e. the PSP
// bootloader handshake. Returning an unconditional true fabricates that state, so
// the original is always consulted; only its *result* is still overridden this
// round to keep the boot path byte-identical to the previously tested build.
bool wrapQueryBootLoaderReady(void* self) {
    if (gOrgQueryBootLoaderReady != 0) {
        const bool ready = reinterpret_cast<bool (*)(void*)>(gOrgQueryBootLoaderReady)(self);
        SYSLOG("TurboAPU", "AccelX5000: queryBootLoaderReady=%d", ready ? 1 : 0);
        if (ready) {
            SYSLOG("TurboAPU", "BOOTLOADER ready 1");
        } else {
            SYSLOG("TurboAPU", "BOOTLOADER ready 0");
        }
        return true;
    }
    SYSLOG("TurboAPU", "BOOTLOADER forced (route MISS)");
    return true;
}

uint32_t wrapQueryMicrocodeVersion(void* self, uint32_t ringType) {
    uint32_t ver = 0;
    if (gOrgQueryMicrocodeVersion != 0) {
        ver = reinterpret_cast<uint32_t (*)(void*, uint32_t)>(gOrgQueryMicrocodeVersion)(self, ringType);
    }
    if (ver == 0) {
        ver = queryEmbeddedUcodeVersion(activeProfile(), FirmwareRole::Me);
    }
    return ver;
}

uint32_t wrapInitializeFamilyType(void* self) {
    if (self != nullptr) {
        *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(self) + 0x308) = 0x8EU; // AMD_FAMILY_RAVEN
    }
    return 0;
}

bool wrapAllocateHWEngines(void* self) {
    __atomic_fetch_add(&gAllocHwEnginesCalls, 1U, __ATOMIC_RELAXED);
    if (self == nullptr || gPm4EngineMC == nullptr || gSdmaEngineMC == nullptr) {
        return false;
    }
    const auto base = reinterpret_cast<uintptr_t>(self);
    *reinterpret_cast<OSObject**>(base + 0x3B8) = gPm4EngineMC->alloc();
    *reinterpret_cast<OSObject**>(base + 0x3C0) = gSdmaEngineMC->alloc();
    Subsystems::Media::VcnMediaController::requestX6000Load();
    if (Subsystems::Media::VcnMediaController::isVcnReady()) {
        OSObject* vcnEngine = Subsystems::Media::VcnMediaController::allocVcn2Engine();
        if (vcnEngine != nullptr) {
            *reinterpret_cast<OSObject**>(base + 0x3F8) = vcnEngine;
            DBGLOG("TurboAPU", "AccelX5000: attached native VCN2 engine at slot 8 (0x3F8)");
        }
    }
    __atomic_fetch_add(&gAllocHwEnginesOk, 1U, __ATOMIC_RELAXED);
    return true;
}

void wrapSetupAndInitHWCaps(void* self) {
    if (self != nullptr) {
        const auto base = reinterpret_cast<uintptr_t>(self);
        *reinterpret_cast<uint32_t*>(base + 0x64U) = 1U; // seCount
        *reinterpret_cast<uint32_t*>(base + 0x6CU) = 1U; // shCount
        const uint32_t maxCus = (activeProfile().dcn == DcnVersion::Dcn21) ? 8U
                                : (activeProfile().family == ApuFamily::Raven2 ? 3U : 11U);
        *reinterpret_cast<uint32_t*>(base + 0xA0U) = maxCus; // hwMaxCUs
    }
    if (gOrgGfx9SetupCaps != 0) {
        reinterpret_cast<void (*)(void*)>(gOrgGfx9SetupCaps)(self);
    }
    if (self != nullptr) {
        const auto base = reinterpret_cast<uintptr_t>(self);
        *reinterpret_cast<uint32_t*>(base + 0x34U) = 4U; // supportedDisplayCount
        *reinterpret_cast<uint8_t*>(base + 0xB4U)  = 0U; // hasUVD0
        *reinterpret_cast<uint8_t*>(base + 0xB6U)  = 0U; // hasVCE
        *reinterpret_cast<uint8_t*>(base + 0xB7U)  = Subsystems::Media::VcnMediaController::isVcnReady() ? 1U : 0U; // hasVCN0
        *reinterpret_cast<uint8_t*>(base + 0xBEU)  = 0U; // hasGetAllClockLimits (must be false on APU)
        *reinterpret_cast<uint8_t*>(base + 0xBFU)  = 0U; // hasSDMAPagingQueue
        *reinterpret_cast<uint8_t*>(base + 0xC0U)  = 1U; // dccDisplayableSupport
    }
}

uint32_t wrapHwlConvertChipFamily(void* self, uint32_t chipFamily, uint32_t chipRevision) {
    if (chipFamily == 0x8EU) {
        if (self != nullptr) {
            auto* cs = reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(self) + 0x5B10U);
            cs[0]    = 0x05U; // isArcticIsland | isRaven
            cs[1]    = 0x02U; // isDcn1
            const auto& prof = activeProfile();
            if (prof.dcn == DcnVersion::Dcn21) {
                cs[2] = 0x0DU; // metaBaseAlignFix | htileAlignFix | applyAliasFix
            } else if (prof.family == ApuFamily::Raven2) {
                cs[2] = 0x01U; // metaBaseAlignFix
            } else {
                cs[2] = 0x03U; // metaBaseAlignFix | depthPipeXorDisable
            }
        }
        return 8U; // ADDR_CHIP_FAMILY_AI
    }
    if (gOrgHwlConvertChipFamily != 0) {
        return reinterpret_cast<uint32_t (*)(void*, uint32_t, uint32_t)>(gOrgHwlConvertChipFamily)(
            self, chipFamily, chipRevision);
    }
    return 8U;
}

void* wrapObtainAccelChannelGroup(void* self, uint32_t priority, void* task) {
    void* group = gOrgObtainAccelChannelGroup != 0
                      ? reinterpret_cast<void* (*)(void*, uint32_t, void*)>(gOrgObtainAccelChannelGroup)(
                            self, priority, task)
                      : nullptr;
    if (group == nullptr) {
        DBGLOG("TurboAPU", "obtainAccelChannelGroup: original returned null, leaving topology untouched");
        return nullptr;
    }
    auto* slots = static_cast<void**>(group);
    if (slots[2] == nullptr) {
        // No SDMA0 channel in this group: there is nothing to mirror, and
        // touching slot 3 would be an unverified write past the live layout.
        DBGLOG("TurboAPU", "obtainAccelChannelGroup: SDMA0 slot empty, skipping SDMA1 mirror");
        return group;
    }
    if (slots[3] != nullptr) {
        // A non-null SDMA1 slot means the native driver already supplied a
        // channel. Overwriting it would destroy a live object reference.
        static uint32_t sSdma1LogCount = 0;
        if (__atomic_fetch_add(&sSdma1LogCount, 1U, __ATOMIC_RELAXED) < 4U) {
            DBGLOG("TurboAPU", "obtainAccelChannelGroup: SDMA1 slot already set, not overwriting");
        }
        return group;
    }
    slots[3] = slots[2]; // Mirror SDMA0 (+0x10) into SDMA1 (+0x18)
    return group;
}

void wrapRTHardwareDidStart(void* self) {
    // Real ABI is void (see gRTHardwareDidStartRan). Never manufacture a return
    // value the callee does not define; the caller reads none of it.
    if (gOrgRTHardwareDidStart != 0) {
        reinterpret_cast<void (*)(void*)>(gOrgRTHardwareDidStart)(self);
    }
    const auto selfId = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self));
    const uint32_t expectedId = __atomic_load_n(&gGfx9HwInitObjId, __ATOMIC_RELAXED);
    // The RT base object does not necessarily share the GFX9 hardware object's layout.
    // Only clear when this really is the object whose lifecycle we observed, otherwise
    // the offset would land somewhere unrelated inside the RT-only storage.
    if (self != nullptr && gGfxOffSupportedOffset != 0 && expectedId != 0U && selfId == expectedId) {
        auto* field = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(self) + gGfxOffSupportedOffset);
        const uint8_t before = *field;
        *field               = 0U;
        __atomic_store_n(&gRTHardwareDidStartRan, true, __ATOMIC_RELAXED);
        __atomic_store_n(&gRTHardwareDidStartBefore, before, __ATOMIC_RELAXED);
        __atomic_store_n(&gRTHardwareDidStartAfter, *field, __ATOMIC_RELAXED);
        SYSLOG("TurboAPU", "AccelX5000: hardwareDidStart GFXOFF %u->%u @+0x%X", before, *field, gGfxOffSupportedOffset);
    } else {
        SYSLOG("TurboAPU", "AccelX5000: hardwareDidStart object mismatch self=0x%X expected=0x%X off=0x%X", selfId,
               expectedId, gGfxOffSupportedOffset);
    }
}

/// AMDGFX9Hardware::hardwareDidStart is void as well (Tahoe 26.7.1 @0x4383394: the body ends
/// in a tail call). It is the only place where objects of this class are guaranteed to be
/// the ones we care about, so it is used to (re)validate the GFXOFF field on the GFX9 view.
void wrapGfx9DidStart(void* self) {
    if (gOrgGfx9DidStart != 0) {
        reinterpret_cast<void (*)(void*)>(gOrgGfx9DidStart)(self);
    }
    if (self == nullptr || gGfxOffSupportedOffset == 0) {
        return;
    }
    const auto base = reinterpret_cast<uintptr_t>(self);
    // gfxOffSupported is a byte; read it before touching anything so the log shows the
    // state Apple's handler left behind. The observed values before/after are the real
    // gate: if the byte was already 0 the suppressing read path is closed, and if it was
    // 1 this is the first place it gets closed on this boot.
    const uint8_t gfx9Before = *reinterpret_cast<uint8_t*>(base + gGfxOffSupportedOffset);
    *reinterpret_cast<uint8_t*>(base + gGfxOffSupportedOffset) = 0U;
    const uint8_t gfx9After = *reinterpret_cast<uint8_t*>(base + gGfxOffSupportedOffset);
    // Observe only: AMDRTHardware::isGfxOffEnabled() only reports a capability, it does not
    // act. (GFX9Hardware::isGfxOff() is not what that read is; do not guess an offset for it.)
    uint8_t gfxOffEn = 0xFFU;
    if (gOrgRtIsGfxOffEnabled != 0) {
        gfxOffEn = reinterpret_cast<bool (*)(void*)>(gOrgRtIsGfxOffEnabled)(self) ? 1U : 0U;
    }
    __atomic_store_n(&gGfx9DidStartRan, true, __ATOMIC_RELAXED);
    __atomic_store_n(&gGfx9DidStartBefore, gfx9Before, __ATOMIC_RELAXED);
    __atomic_store_n(&gGfx9DidStartAfter, gfx9After, __ATOMIC_RELAXED);
    __atomic_store_n(&gGfx9GfxOffEnabled, gfxOffEn, __ATOMIC_RELAXED);
    SYSLOG("TurboAPU", "AccelX5000: gfx9DidStart supported %u->%u gfxOffEnabled=%u", gfx9Before, gfx9After, gfxOffEn);
}

void wrapProcessTransactionInterrupt(void* self, OSObject* eventSource, void* intInfo) {
    if (gOrgProcessTransactionInterrupt != 0) {
        reinterpret_cast<void (*)(void*, OSObject*, void*)>(gOrgProcessTransactionInterrupt)(self, eventSource,
                                                                                             intInfo);
    }
    if (self != nullptr) {
        const auto base = reinterpret_cast<uintptr_t>(self);
        if (*reinterpret_cast<void**>(base + 0x248U) != nullptr) {
            *reinterpret_cast<uint8_t*>(base + 0x3A8U) = 1U;
        }
    }
}

void* wrapGetHWChannel(void* self, uint32_t engineType, uint32_t ringType) {
    if (engineType == 2U) {
        engineType = 1U; // Route SDMA1 -> SDMA0
    }
    if (gOrgGetHWChannel != 0) {
        return reinterpret_cast<void* (*)(void*, uint32_t, uint32_t)>(gOrgGetHWChannel)(self, engineType, ringType);
    }
    return nullptr;
}

uint64_t wrapAdjustVRAMAddress(void* self, uint64_t addr) {
    if (gOrgAdjustVRAMAddress == 0) {
        return addr;
    }
    const uint64_t ret = reinterpret_cast<uint64_t (*)(void*, uint64_t)>(gOrgAdjustVRAMAddress)(self, addr);
    if (ret != addr) {
        return ret + Controller::singleton().pci().readFramebufferOffset();
    }
    return ret;
}

bool wrapAllocateLargeBlocks(void* self, void* elem, uint64_t size, uint64_t align, uint64_t minBlockSize,
                             uint32_t orig, uint32_t opType, bool onlyNonVisible) {
    const bool ok =
        X5000Memory::allocateLargeBlocksFallback(self, elem, size, align, minBlockSize, orig, opType, onlyNonVisible);
    IORegistryEntry* target = __atomic_load_n(&gDiagTarget, __ATOMIC_ACQUIRE);
    if (target != nullptr) {
        const auto& st = X5000Memory::gVramFallback;
        uint32_t mask  = 0U;
        if (__atomic_load_n(&st.contigOk, __ATOMIC_RELAXED) != 0U) mask |= 1U << 0U;
        if (__atomic_load_n(&st.nonContigOk, __ATOMIC_RELAXED) != 0U) mask |= 1U << 1U;
        if (__atomic_load_n(&st.fullUmaOk, __ATOMIC_RELAXED) != 0U) mask |= 1U << 2U;
        if (__atomic_load_n(&st.fineOk, __ATOMIC_RELAXED) != 0U) mask |= 1U << 3U;
        if (__atomic_load_n(&st.visibleDefer, __ATOMIC_RELAXED) != 0U) mask |= 1U << 4U;
        if (__atomic_load_n(&st.fail, __ATOMIC_RELAXED) != 0U) mask |= 1U << 5U;
        const uint32_t prev  = __atomic_fetch_or(&gVramDiagSeenMask, mask, __ATOMIC_RELAXED);
        const uint32_t calls = __atomic_fetch_add(&gAllocFallbackCalls, 1U, __ATOMIC_RELAXED) + 1U;
        if ((mask & ~prev) != 0U || (calls & 63U) == 0U) {
            refreshVramFallbackProperty(target);
        }
    }
    return ok;
}

bool wrapInitVRAMInfo(void* self) {
    const bool ok = gOrgInitVRAMInfo != 0 ? reinterpret_cast<bool (*)(void*)>(gOrgInitVRAMInfo)(self) : false;
    if (!ok || self == nullptr) {
        return ok;
    }
    // Verified across macOS 13.6.7 / 14.8.9 / 15.8.1 / 26.7.1 AMDHWMemory::initVRAMInfo():
    //   +0x50 = total dedicated VRAM bytes, +0x58 = CPU-visible VRAM bytes.
    const auto base          = reinterpret_cast<uintptr_t>(self);
    const uint64_t vramBytes = *reinterpret_cast<const uint64_t*>(base + 0x50U);
    const uint64_t visBytes  = *reinterpret_cast<const uint64_t*>(base + 0x58U);
    const bool lowUma        = X5000Memory::isLowUmaSize(vramBytes);
    auto& st                 = X5000Memory::gVramFallback;
    __atomic_store_n(&st.deferVisible, !Config::current().disableLowUmaVisDefer, __ATOMIC_RELAXED);
    __atomic_store_n(&st.vramSizeBytes, vramBytes, __ATOMIC_RELAXED);
    __atomic_store_n(&st.visibleVramBytes, visBytes, __ATOMIC_RELAXED);
    __atomic_store_n(&st.lowUmaMode, lowUma, __ATOMIC_RELAXED);
    IORegistryEntry* target = __atomic_load_n(&gDiagTarget, __ATOMIC_ACQUIRE);
    refreshLowUmaProperty(target);
    refreshVramFallbackProperty(target);
    SYSLOG("TurboAPU", "AccelX5000: initVRAMInfo vram=%lluMB visible=%lluMB lowUma=%d deferVis=%d",
           static_cast<unsigned long long>(vramBytes >> 20U), static_cast<unsigned long long>(visBytes >> 20U),
           lowUma ? 1 : 0, __atomic_load_n(&st.deferVisible, __ATOMIC_RELAXED) ? 1 : 0);
    return ok;
}

void wrapFillGartParameters(void* self, void* gartParams) {
    if (gOrgFillGartParameters != 0) {
        reinterpret_cast<void (*)(void*, void*)>(gOrgFillGartParameters)(self, gartParams);
    }
    if (gartParams == nullptr) {
        return;
    }
    auto* gartSizePtr       = reinterpret_cast<uint64_t*>(gartParams);
    const uint64_t origGart = *gartSizePtr;
    auto& st                = X5000Memory::gVramFallback;
    __atomic_store_n(&st.deferVisible, !Config::current().disableLowUmaVisDefer, __ATOMIC_RELAXED);
    __atomic_store_n(&st.gartOrigBytes, origGart, __ATOMIC_RELAXED);
    __atomic_store_n(&st.gartAppliedBytes, origGart, __ATOMIC_RELAXED);

    IORegistryEntry* target = __atomic_load_n(&gDiagTarget, __ATOMIC_ACQUIRE);
    uint32_t debugGartMB    = 0U;
    if (PE_parse_boot_argn("GPUDebugGARTSize", &debugGartMB, sizeof(debugGartMB)) && debugGartMB != 0U) {
        refreshLowUmaProperty(target);
        SYSLOG("TurboAPU", "AccelX5000: fillGartParameters honoring GPUDebugGARTSize=%uMB", debugGartMB);
        return;
    }

    uint64_t vramBytes = __atomic_load_n(&st.vramSizeBytes, __ATOMIC_RELAXED);
    bool lowUma        = __atomic_load_n(&st.lowUmaMode, __ATOMIC_RELAXED);
    // Note: createHWInterface() calls fillGartParameters() before HW::init() -> initVRAMInfo().
    // Fall back to already-published registry VRAM size when available; otherwise defer cleanly.
    if (vramBytes == 0U) {
        const uint64_t regVram = readVramBytesFromRegistry(target);
        if (regVram != 0U) {
            vramBytes = regVram;
            lowUma    = X5000Memory::isLowUmaSize(regVram);
            __atomic_store_n(&st.vramSizeBytes, regVram, __ATOMIC_RELAXED);
            __atomic_store_n(&st.lowUmaMode, lowUma, __ATOMIC_RELAXED);
        }
    }
    if (!lowUma) {
        refreshLowUmaProperty(target);
        SYSLOG("TurboAPU", "AccelX5000: fillGartParameters orig=%lluMB (vramKnown=%d lowUma=0 deferred=%d)",
               static_cast<unsigned long long>(origGart >> 20U), vramBytes != 0U ? 1 : 0, vramBytes == 0U ? 1 : 0);
        return;
    }

    uint64_t sysMem = 0U;
    size_t len      = sizeof(sysMem);
    if (sysctlbyname("hw.memsize", &sysMem, &len, nullptr, 0) != 0 || sysMem == 0U) {
        refreshLowUmaProperty(target);
        SYSLOG("TurboAPU", "AccelX5000: fillGartParameters sysctl hw.memsize failed, keeping %lluMB",
               static_cast<unsigned long long>(origGart >> 20U));
        return;
    }

    const uint64_t newGart = X5000Memory::computeLowUmaGartSize(sysMem, origGart);
    if (newGart > origGart) {
        *gartSizePtr = newGart;
        __atomic_store_n(&st.gartAppliedBytes, newGart, __ATOMIC_RELAXED);
    }
    refreshLowUmaProperty(target);
    SYSLOG("TurboAPU", "AccelX5000: fillGartParameters lowUma=1 sysMem=%lluMB gart=%lluMB->%lluMB",
           static_cast<unsigned long long>(sysMem >> 20U), static_cast<unsigned long long>(origGart >> 20U),
           static_cast<unsigned long long>(*gartSizePtr >> 20U));
}

uint32_t wrapReturnZero(void* self) {
    (void)self;
    return 0;
}

// AMDSWScheduler::advance(HwChannelCtx&) observation.
//
// Tahoe 26.7.1 @0x4378B24 starts with `push rbp; mov rbp,rsp; push r15..rbx; sub rsp,0x48;
// mov r15,rsi; mov rbx,rdi; test byte [rbx+0x72], 1; je ...`: the body reads channel-context
// flags before it schedules anything. On a single-GPU APU "there is no peer channel" is the
// weakest input this function takes, so these counters record how often it runs and what those
// flags look like, without changing the scheduling decision itself.
//
// The +0x70/+0x74 read is a HYPOTHESIS: the prologue reads CTX flags at [rbx+0x70], but nothing
// proves the CTX pointer passed to us is [ctx+0x70]. It is therefore only read here, never used to
// decide anything.
//
// The counter alone already answers the question that costs a reboot per guess: "is the scheduler
// still driven at all after a reset?" A boot that stalls early stops around the small milestones;
// a boot that stays healthy walks all the way to 2^20. Logged milestones: 1, 2, 64, 256, 1024,
// 4096 ... i.e. powers of two >= 64, capped at 24 lines.
uint32_t gSwsAdvanceCalls  = 0;
uint32_t gSwsAdvanceLogged = 0;
void wrapSwsAdvance(void* self, void* ctx) {
    const uint32_t total = __atomic_add_fetch(&gSwsAdvanceCalls, 1U, __ATOMIC_RELAXED);
    const bool milestone = (total <= 2U) || (total >= 64U && (total & (total - 1U)) == 0U);
    const uint32_t slot = milestone ? __atomic_add_fetch(&gSwsAdvanceLogged, 1U, __ATOMIC_RELAXED) : 0U;
    if (slot != 0U && slot <= 24U) {
        // self/ctx only. The +0x70/+0x74 read that used to live here was discarded after the
        // 12:25 panic: this wrapper is reached from AMDSWScheduler::advance() (no-arg), which
        // tail-calls the HwChannelCtx overload, so the pointer we see is the SCHEDULER, not the
        // channel context - those two words never described channel flags. No dereference is
        // safe in this context, so none is done.
        SYSLOG("TurboAPU", "AccelX5000: sws#%u self=%p ctx=%p", total - 1U, self, ctx);
    }
    if (gOrgSwsAdvance != 0) {
        reinterpret_cast<void (*)(void*, void*)>(gOrgSwsAdvance)(self, ctx);
    }
}

uint32_t wrapInitializeGFXEngine(void* self) {
    const auto ce  = extractEmbeddedUcodeSlice(activeProfile(), FirmwareRole::Ce);
    const auto pfp = extractEmbeddedUcodeSlice(activeProfile(), FirmwareRole::Pfp);
    const auto me  = extractEmbeddedUcodeSlice(activeProfile(), FirmwareRole::Me);
    const auto mec = extractEmbeddedUcodeSlice(activeProfile(), FirmwareRole::Mec);
    const auto rlc = extractEmbeddedUcodeSlice(activeProfile(), FirmwareRole::Rlc);
    const auto sdma = extractEmbeddedUcodeSlice(activeProfile(), FirmwareRole::Sdma);
    DBGLOG("TurboAPU", "AccelX5000: initializeGFXEngine ucode slices valid=%d%d%d%d%d%d",
           ce.valid ? 1 : 0, pfp.valid ? 1 : 0, me.valid ? 1 : 0, mec.valid ? 1 : 0, rlc.valid ? 1 : 0,
           sdma.valid ? 1 : 0);
    uint32_t res = 0;
    if (gOrgInitializeGFXEngine != 0) {
        res = reinterpret_cast<uint32_t (*)(void*)>(gOrgInitializeGFXEngine)(self);
    }
    __atomic_fetch_add(&gInitGfxEngineCalls, 1U, __ATOMIC_RELAXED);
    __atomic_store_n(&gInitGfxEngineLastRes, res, __ATOMIC_RELAXED);
    return res;
}

uint32_t wrapInitializeVmHardware(void* self) {
    if (gOrgInitializeVmHardware != 0) {
        return reinterpret_cast<uint32_t (*)(void*)>(gOrgInitializeVmHardware)(self);
    }
    return 0;
}

uint32_t wrapInitializeMicroEngine(void* self) {
    if (gOrgInitializeMicroEngine != 0) {
        return reinterpret_cast<uint32_t (*)(void*)>(gOrgInitializeMicroEngine)(self);
    }
    return 0;
}

uint32_t wrapStartME(void* self) {
    if (gOrgStartME != 0) {
        return reinterpret_cast<uint32_t (*)(void*)>(gOrgStartME)(self);
    }
    return 0;
}

void wrapVega10Workarounds(void* self) {
    if (gOrgVega10Workarounds != 0) {
        reinterpret_cast<void (*)(void*)>(gOrgVega10Workarounds)(self);
    }
    if (self != nullptr && gVega10WorkaroundFlagOffset != 0U) {
        const auto* flag = reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(self) + gVega10WorkaroundFlagOffset);
        __atomic_store_n(&gVega10FlagBefore, *flag, __ATOMIC_RELAXED);
        __atomic_store_n(&gVega10FlagAfter, *flag, __ATOMIC_RELAXED);
    }
}

mach_vm_address_t gOrgVega10SetDeviceType = 0;
mach_vm_address_t gOrgInitCAIL            = 0;
mach_vm_address_t gOrgInitHWEngines       = 0;
mach_vm_address_t gOrgSetupAlignManager   = 0;
mach_vm_address_t gOrgAccelProbe          = 0;
mach_vm_address_t gOrgAccelStart          = 0;
mach_vm_address_t gOrgCreateHWInterface   = 0;
mach_vm_address_t gOrgGfx9HwInit          = 0;
// The object that owns "gfxOffSupported" is the GFX9 hardware object that
// AMDRTHardware::hardwareDidStart operates on (see Tahoe 26.7.1: RT::hardwareDidStart
// reloads [this+0x350] and calls its vtable+0x50/0x60 methods; the wrapper clear of the
// RT-view byte is only correct if both views alias). These counters prove that at runtime
// instead of assuming it: AMDRTHardware::hardwareDidStart only runs for Vega10-class HW,
// so capturing the ObjectID inside it never tags a discrete GPU object.
mach_vm_address_t gOrgRtHwInit            = 0;
mach_vm_address_t gOrgHwInit              = 0;
mach_vm_address_t gOrgSetupCail           = 0;
mach_vm_address_t gOrgInitializeTtl       = 0;
uint32_t gX5000Patched          = 0;
uint32_t gAccelProbeCalls       = 0;
uint32_t gAccelProbeOk          = 0;
uint32_t gAccelStartCalls       = 0;
uint32_t gAccelStartOk          = 0;
uint32_t gCreateHWIfCalls       = 0;
uint32_t gCreateHWIfOk          = 0;
uint32_t gGfx9InitCalls         = 0;
uint32_t gGfx9InitOk            = 0;
uint32_t gRtInitCalls           = 0;
uint32_t gRtInitOk              = 0;
uint32_t gHwInitCalls           = 0;
uint32_t gHwInitOk              = 0;
uint32_t gSetupCailCalls        = 0;
uint32_t gSetupCailOk           = 0;
uint32_t gInitCailCalls         = 0;
uint32_t gInitCailOk            = 0;
uint32_t gInitHwEngCalls        = 0;
uint32_t gInitHwEngOk           = 0;
uint32_t gSetupAlignCalls       = 0;
uint32_t gSetupAlignOk          = 0;
uint32_t gVega10SetDeviceTypeCalls = 0;

template <mach_vm_address_t* OrgFn, uint32_t* CallsStore, uint32_t* OkStore>
bool wrapBoolProbe1(void* self) {
    const bool ok = *OrgFn != 0 ? reinterpret_cast<bool (*)(void*)>(*OrgFn)(self) : false;
    __atomic_fetch_add(CallsStore, 1U, __ATOMIC_RELAXED);
    if (ok) {
        __atomic_fetch_add(OkStore, 1U, __ATOMIC_RELAXED);
    }
    return ok;
}

using HwInitFn = bool (*)(void*, void*, void*, void*, void*, void*);

bool wrapGfx9HwInit(void* self, void* pci, void* handler, void* a3, void* gart, void* fb) {
    const bool ok = gOrgGfx9HwInit != 0 ? reinterpret_cast<HwInitFn>(gOrgGfx9HwInit)(self, pci, handler, a3, gart, fb)
                                         : false;
    __atomic_fetch_add(&gGfx9InitCalls, 1U, __ATOMIC_RELAXED);
    if (ok) {
        __atomic_fetch_add(&gGfx9InitOk, 1U, __ATOMIC_RELAXED);
        // Identity is only meaningful once init succeeded: an object that failed init
        // is torn down and its address can be recycled by the next allocation.
        __atomic_store_n(&gGfx9HwInitObjId, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(self)),
                         __ATOMIC_RELAXED);
        SYSLOG("TurboAPU", "AccelX5000: gfx9HwInit ok objId=0x%X", gGfx9HwInitObjId);
    }
    return ok;
}

bool wrapRtHwInit(void* self, void* pci, void* handler, void* a3, void* gart, void* fb) {
    const bool ok = gOrgRtHwInit != 0 ? reinterpret_cast<HwInitFn>(gOrgRtHwInit)(self, pci, handler, a3, gart, fb)
                                      : false;
    __atomic_fetch_add(&gRtInitCalls, 1U, __ATOMIC_RELAXED);
    if (ok) {
        __atomic_fetch_add(&gRtInitOk, 1U, __ATOMIC_RELAXED);
    }
    return ok;
}

bool wrapHwInit(void* self, void* pci, void* handler, void* a3, void* gart, void* fb) {
    const bool ok = gOrgHwInit != 0 ? reinterpret_cast<HwInitFn>(gOrgHwInit)(self, pci, handler, a3, gart, fb) : false;
    __atomic_fetch_add(&gHwInitCalls, 1U, __ATOMIC_RELAXED);
    if (ok) {
        __atomic_fetch_add(&gHwInitOk, 1U, __ATOMIC_RELAXED);
    }
    return ok;
}

bool wrapSetupCail(void* self) {
    const bool ok = gOrgSetupCail != 0 ? reinterpret_cast<bool (*)(void*)>(gOrgSetupCail)(self) : false;
    __atomic_fetch_add(&gSetupCailCalls, 1U, __ATOMIC_RELAXED);
    if (ok) {
        __atomic_fetch_add(&gSetupCailOk, 1U, __ATOMIC_RELAXED);
    }
    return ok;
}

bool wrapInitializeTtl(void* self, void* gart) {
    const bool ok = gOrgInitializeTtl != 0 ? reinterpret_cast<bool (*)(void*, void*)>(gOrgInitializeTtl)(self, gart)
                                           : false;
    HwLibsPatcher::notifyX5000InitializeTtlResult(ok);
    return ok;
}

void* wrapAccelProbe(void* self, void* provider, int32_t* score) {
    void* res = gOrgAccelProbe != 0
                    ? reinterpret_cast<void* (*)(void*, void*, int32_t*)>(gOrgAccelProbe)(self, provider, score)
                    : nullptr;
    __atomic_fetch_add(&gAccelProbeCalls, 1U, __ATOMIC_RELAXED);
    if (res != nullptr) {
        __atomic_fetch_add(&gAccelProbeOk, 1U, __ATOMIC_RELAXED);
    }
    return res;
}

bool wrapAccelStart(void* self, void* provider) {
    Subsystems::Media::VcnMediaController::requestX6000Load();
    const bool ok = gOrgAccelStart != 0
                        ? reinterpret_cast<bool (*)(void*, void*)>(gOrgAccelStart)(self, provider)
                        : false;
    __atomic_fetch_add(&gAccelStartCalls, 1U, __ATOMIC_RELAXED);
    if (ok) {
        __atomic_fetch_add(&gAccelStartOk, 1U, __ATOMIC_RELAXED);
        Subsystems::Media::VcnMediaController::publishAcceleratorProperties(static_cast<IORegistryEntry*>(self));
        Subsystems::Media::VcnMediaController::publishDiagnostics(static_cast<IORegistryEntry*>(provider));
    } else {
        SYSLOG("TurboAPU", "AccelX5000: start() returned false");
    }
    return ok;
}

void* wrapCreateHWInterface(void* self, void* pci) {
    void* iface = gOrgCreateHWInterface != 0
                      ? reinterpret_cast<void* (*)(void*, void*)>(gOrgCreateHWInterface)(self, pci)
                      : nullptr;
    __atomic_fetch_add(&gCreateHWIfCalls, 1U, __ATOMIC_RELAXED);
    if (iface != nullptr) {
        __atomic_fetch_add(&gCreateHWIfOk, 1U, __ATOMIC_RELAXED);
        DcnDisplayX5000::registerApuHwInterface(iface);
    }
    return iface;
}

/**
 * Observes whether the Vega10 accelerator's setDeviceType() ever ran without reading
 * version-specific member offsets.
 */
bool wrapVega10SetDeviceType(void* self, void* pci) {
    bool ok = false;
    if (gOrgVega10SetDeviceType != 0) {
        ok = reinterpret_cast<bool (*)(void*, void*)>(gOrgVega10SetDeviceType)(self, pci);
    }
    const uint32_t n = __atomic_fetch_add(&gVega10SetDeviceTypeCalls, 1U, __ATOMIC_RELAXED);
    if (n < 4U) {
        DBGLOG("TurboAPU", "X5000: Vega10 setDeviceType #%u ok=%d", n + 1U, ok ? 1 : 0);
    }
    return ok;
}

} // namespace

AccelAttachProbe AccelX5000::attachProbe() {
    AccelAttachProbe probe {};
    probe.x5000Patched       = __atomic_load_n(&gX5000Patched, __ATOMIC_RELAXED);
    probe.probeCalls         = __atomic_load_n(&gAccelProbeCalls, __ATOMIC_RELAXED);
    probe.probeOk            = __atomic_load_n(&gAccelProbeOk, __ATOMIC_RELAXED);
    probe.startCalls         = __atomic_load_n(&gAccelStartCalls, __ATOMIC_RELAXED);
    probe.startOk            = __atomic_load_n(&gAccelStartOk, __ATOMIC_RELAXED);
    probe.hwIfCalls          = __atomic_load_n(&gCreateHWIfCalls, __ATOMIC_RELAXED);
    probe.hwIfOk             = __atomic_load_n(&gCreateHWIfOk, __ATOMIC_RELAXED);
    probe.gfx9InitCalls      = __atomic_load_n(&gGfx9InitCalls, __ATOMIC_RELAXED);
    probe.gfx9InitOk         = __atomic_load_n(&gGfx9InitOk, __ATOMIC_RELAXED);
    probe.rtInitCalls        = __atomic_load_n(&gRtInitCalls, __ATOMIC_RELAXED);
    probe.rtInitOk           = __atomic_load_n(&gRtInitOk, __ATOMIC_RELAXED);
    probe.hwInitCalls        = __atomic_load_n(&gHwInitCalls, __ATOMIC_RELAXED);
    probe.hwInitOk           = __atomic_load_n(&gHwInitOk, __ATOMIC_RELAXED);
    probe.setupCailCalls     = __atomic_load_n(&gSetupCailCalls, __ATOMIC_RELAXED);
    probe.setupCailOk        = __atomic_load_n(&gSetupCailOk, __ATOMIC_RELAXED);
    HwLibsPatcher::fillAttachProbe(probe);
    probe.initHwCalls        = __atomic_load_n(&gInitHwInfoCalls, __ATOMIC_RELAXED);
    probe.initHwLastRes      = __atomic_load_n(&gInitHwInfoLastRes, __ATOMIC_RELAXED);
    probe.allocEngCalls      = __atomic_load_n(&gAllocHwEnginesCalls, __ATOMIC_RELAXED);
    probe.allocEngOk         = __atomic_load_n(&gAllocHwEnginesOk, __ATOMIC_RELAXED);
    probe.gfxEngCalls        = __atomic_load_n(&gInitGfxEngineCalls, __ATOMIC_RELAXED);
    probe.gfxEngLastRes      = __atomic_load_n(&gInitGfxEngineLastRes, __ATOMIC_RELAXED);
    probe.initCailCalls      = __atomic_load_n(&gInitCailCalls, __ATOMIC_RELAXED);
    probe.initCailOk         = __atomic_load_n(&gInitCailOk, __ATOMIC_RELAXED);
    probe.initHwEngCalls     = __atomic_load_n(&gInitHwEngCalls, __ATOMIC_RELAXED);
    probe.initHwEngOk        = __atomic_load_n(&gInitHwEngOk, __ATOMIC_RELAXED);
    probe.setupAlignCalls    = __atomic_load_n(&gSetupAlignCalls, __ATOMIC_RELAXED);
    probe.setupAlignOk       = __atomic_load_n(&gSetupAlignOk, __ATOMIC_RELAXED);
    probe.setDeviceTypeCalls = __atomic_load_n(&gVega10SetDeviceTypeCalls, __ATOMIC_RELAXED);
    return probe;
}

void AccelX5000::processX5000(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                              const HardwareProfile& profile) {
    (void)profile;
    __atomic_fetch_add(&gX5000Patched, 1U, __ATOMIC_RELAXED);
    DBGLOG("TurboAPU", "VegaGfx9: X5000 enter");

    PatchTransaction tx(patcher, gAccelStatus);
    tx.routeRequired(id, "__ZN41AMDRadeonX5000_AMDGFX9GraphicsAccelerator20setDriverBundleNamesEv",
                     reinterpret_cast<mach_vm_address_t>(wrapSetDriverBundleNames), gOrgSetDriverBundleNames, slide,
                     size);
    tx.routeRequired(id, "__ZN29AMDRadeonX5000_AMDGFX9Display27initDisplayRegistersOffsetsEv",
                     reinterpret_cast<mach_vm_address_t>(wrapInitDisplayRegistersOffsets),
                     gOrgInitDisplayRegistersOffsets, slide, size);
    tx.routeRequired(id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware10initHWInfoEv",
                     reinterpret_cast<mach_vm_address_t>(wrapInitHWInfo), gOrgInitHWInfo, slide, size);
    tx.routeRequired(id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware14setVMRegistersEv",
                     reinterpret_cast<mach_vm_address_t>(wrapSetVMRegisters), gOrgSetVMRegisters, slide, size);
    tx.routeRequired(id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware18readHWChipRevValueEv",
                     reinterpret_cast<mach_vm_address_t>(wrapReadHWChipRevValue), gOrgReadHWChipRevValue, slide, size);
    tx.routeRequired(id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware16setupUBMChipInfoEP13_UBM_CHIPINFO",
                     reinterpret_cast<mach_vm_address_t>(wrapSetupUBMChipInfo), gOrgSetupUBMChipInfo, slide, size,
                     false);
    tx.routeRequired(id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware20queryBootLoaderReadyEv",
                     reinterpret_cast<mach_vm_address_t>(wrapQueryBootLoaderReady), gOrgQueryBootLoaderReady, slide,
                     size);
    tx.routeRequired(
        id, "__ZN31AMDRadeonX5000_AMDGFX9PM4Engine32MicroEngineQueryMicrocodeVersionE18_eAMD_HW_RING_TYPE",
        reinterpret_cast<mach_vm_address_t>(wrapQueryMicrocodeVersion), gOrgQueryMicrocodeVersion, slide, size);
    tx.routeRequired(id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware20initializeFamilyTypeEv",
                     reinterpret_cast<mach_vm_address_t>(wrapInitializeFamilyType), gOrgInitializeFamilyType, slide,
                     size);
    tx.routeRequired(id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware19initializeGFXEngineEv",
                     reinterpret_cast<mach_vm_address_t>(wrapInitializeGFXEngine), gOrgInitializeGFXEngine, slide,
                     size);
    tx.routeRequired(id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware20initializeVmHardwareEv",
                     reinterpret_cast<mach_vm_address_t>(wrapInitializeVmHardware), gOrgInitializeVmHardware, slide,
                     size);
    tx.routeRequired(id, "__ZN31AMDRadeonX5000_AMDGFX9PM4Engine21initializeMicroEngineEv",
                     reinterpret_cast<mach_vm_address_t>(wrapInitializeMicroEngine), gOrgInitializeMicroEngine, slide,
                     size);
    tx.routeRequired(id, "__ZN31AMDRadeonX5000_AMDGFX9PM4Engine7startMEEv",
                     reinterpret_cast<mach_vm_address_t>(wrapStartME), gOrgStartME, slide, size);
    if (const auto v10WaAddr =
            patcher.solveSymbol(id, "__ZN32AMDRadeonX5000_AMDVega10Hardware23initializeHWWorkaroundsEv", slide, size);
        v10WaAddr != 0) {
        const auto* code = reinterpret_cast<const uint8_t*>(v10WaAddr);
        for (uint32_t i = 0U; i + 7U <= 64U; ++i) {
            if (code[i] == 0xC6U && code[i + 1U] == 0x83U && code[i + 6U] == 0x01U) {
                memcpy(&gVega10WorkaroundFlagOffset, code + i + 2U, sizeof(gVega10WorkaroundFlagOffset));
                break;
            }
            if (code[i] == 0xC3U) {
                break;
            }
        }
    } else {
        patcher.clearError();
    }
    if (Config::current().debug) {
        PatchUtils::routeSymbolSafe(patcher, id,
                                    "__ZN32AMDRadeonX5000_AMDVega10Hardware23initializeHWWorkaroundsEv",
                                    reinterpret_cast<mach_vm_address_t>(wrapVega10Workarounds), gOrgVega10Workarounds,
                                    slide, size, false);
    }

    gPm4EngineMC = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN31AMDRadeonX5000_AMDGFX9PM4Engine10gMetaClassE", slide, size));
    patcher.clearError();
    gSdmaEngineMC = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN32AMDRadeonX5000_AMDGFX9SDMAEngine10gMetaClassE", slide, size));
    patcher.clearError();
    gOrgGfx9SetupCaps = patcher.solveSymbol(
        id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware32setupAndInitializeHWCapabilitiesEv", slide, size);
    patcher.clearError();

    mach_vm_address_t unusedX5Orig = 0;
    tx.routeRequired(id, "__ZN32AMDRadeonX5000_AMDVega10Hardware17allocateHWEnginesEv",
                     reinterpret_cast<mach_vm_address_t>(wrapAllocateHWEngines), unusedX5Orig, slide, size);
    tx.routeRequired(id, "__ZN32AMDRadeonX5000_AMDVega10Hardware32setupAndInitializeHWCapabilitiesEv",
                     reinterpret_cast<mach_vm_address_t>(wrapSetupAndInitHWCaps), unusedX5Orig, slide, size);
    tx.routeRequired(id, "__ZN26AMDRadeonX5000_AMDHardware12getHWChannelE20_eAMD_HW_ENGINE_TYPE18_eAMD_HW_RING_TYPE",
                     reinterpret_cast<mach_vm_address_t>(wrapGetHWChannel), gOrgGetHWChannel, slide, size);
    tx.routeRequired(id, "__ZN26AMDRadeonX5000_AMDHWMemory17adjustVRAMAddressEy",
                     reinterpret_cast<mach_vm_address_t>(wrapAdjustVRAMAddress), gOrgAdjustVRAMAddress, slide, size);
    tx.commit();
    if (Config::current().debug) {
        PatchUtils::routeSymbolSafe(patcher, id,
                                    "__ZN43AMDRadeonX5000_AMDVega10GraphicsAccelerator13setDeviceTypeEP11IOPCIDevice",
                                    reinterpret_cast<mach_vm_address_t>(wrapVega10SetDeviceType),
                                    gOrgVega10SetDeviceType, slide, size);
    }

    auto& vram = X5000Memory::gVramFallback;
    vram.fnTotalFreeMemory = reinterpret_cast<decltype(vram.fnTotalFreeMemory)>(
        patcher.solveSymbol(id, "__ZN26AMDRadeonX5000_AMDHWMemory15totalFreeMemoryEv", slide, size));
    if (vram.fnTotalFreeMemory == nullptr) {
        patcher.clearError();
    }
    vram.fnAllocateMemory = reinterpret_cast<decltype(vram.fnAllocateMemory)>(patcher.solveSymbol(
        id, "__ZN26AMDRadeonX5000_AMDHWMemory8allocateEP16AMDMemoryElementyy28_eAMD_MEMORY_ALLOCATION_TYPEb15_eOP_ORIGINATOR9_eOP_TYPE",
        slide, size));
    if (vram.fnAllocateMemory == nullptr) {
        patcher.clearError();
    }
    vram.fnAllocateNonContiguous = reinterpret_cast<decltype(vram.fnAllocateNonContiguous)>(patcher.solveSymbol(
        id, "__ZN26AMDRadeonX5000_AMDHWMemory21allocateNonContiguousEP16AMDMemoryElementyyyybby15_eOP_ORIGINATOR9_eOP_TYPE",
        slide, size));
    if (vram.fnAllocateNonContiguous == nullptr) {
        patcher.clearError();
    }
    if (vram.fnAllocateMemory != nullptr && vram.fnAllocateNonContiguous != nullptr) {
        const bool routedLarge = PatchUtils::routeSymbolSafe(
            patcher, id,
            "__ZN26AMDRadeonX5000_AMDHWMemory19allocateLargeBlocksEP16AMDMemoryElementyyy15_eOP_ORIGINATOR9_eOP_TYPEb",
            reinterpret_cast<mach_vm_address_t>(wrapAllocateLargeBlocks), gOrgAllocateLargeBlocks, slide, size, false);
        SYSLOG("TurboAPU", "AccelX5000: allocateLargeBlocks route=%d", routedLarge ? 1 : 0);
    } else {
        SYSLOG("TurboAPU", "AccelX5000: allocateLargeBlocks degraded (alloc=%d nonContig=%d)",
               vram.fnAllocateMemory != nullptr ? 1 : 0, vram.fnAllocateNonContiguous != nullptr ? 1 : 0);
    }
    const bool routedInitVram = PatchUtils::routeSymbolSafe(
        patcher, id, "__ZN26AMDRadeonX5000_AMDHWMemory12initVRAMInfoEv",
        reinterpret_cast<mach_vm_address_t>(wrapInitVRAMInfo), gOrgInitVRAMInfo, slide, size, false);
    const bool routedFillGart = PatchUtils::routeSymbolSafe(
        patcher, id, "__ZN37AMDRadeonX5000_AMDGraphicsAccelerator18fillGartParametersER16_GART_PARAMETERS",
        reinterpret_cast<mach_vm_address_t>(wrapFillGartParameters), gOrgFillGartParameters, slide, size, false);
    SYSLOG("TurboAPU", "AccelX5000: low-uma hooks initVRAMInfo=%d fillGartParameters=%d", routedInitVram ? 1 : 0,
           routedFillGart ? 1 : 0);

    DcnDisplayX5000::install(patcher, id, slide, size, profile);

    PatchUtils::routeSymbolSafe(patcher, id, "__ZN37AMDRadeonX5000_AMDGraphicsAccelerator5startEP9IOService",
                                reinterpret_cast<mach_vm_address_t>(wrapAccelStart), gOrgAccelStart, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id,
                                "__ZN37AMDRadeonX5000_AMDGraphicsAccelerator17createHWInterfaceEP11IOPCIDevice",
                                reinterpret_cast<mach_vm_address_t>(wrapCreateHWInterface), gOrgCreateHWInterface,
                                slide, size);
    PatchUtils::routeSymbolSafe(
        patcher, id,
        "__ZN30AMDRadeonX5000_AMDGFX9Hardware4initEP11IOPCIDeviceP28AMDRadeonX5000_IAMDHWHandlerRjP16_GART_PARAMETERSP14_FB_PARAMETERS",
        reinterpret_cast<mach_vm_address_t>(wrapGfx9HwInit), gOrgGfx9HwInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN28AMDRadeonX5000_AMDRTHardware13initializeTtlEP16_GART_PARAMETERS",
                                reinterpret_cast<mach_vm_address_t>(wrapInitializeTtl), gOrgInitializeTtl, slide, size);
    if (Config::current().debug) {
        PatchUtils::routeSymbolSafe(patcher, id, "__ZN37AMDRadeonX5000_AMDGraphicsAccelerator5probeEP9IOServicePi",
                                    reinterpret_cast<mach_vm_address_t>(wrapAccelProbe), gOrgAccelProbe, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id,
            "__ZN28AMDRadeonX5000_AMDRTHardware4initEP11IOPCIDeviceP28AMDRadeonX5000_IAMDHWHandlerRjP16_GART_PARAMETERSP14_FB_PARAMETERS",
            reinterpret_cast<mach_vm_address_t>(wrapRtHwInit), gOrgRtHwInit, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id,
            "__ZN26AMDRadeonX5000_AMDHardware4initEP11IOPCIDeviceP28AMDRadeonX5000_IAMDHWHandlerRjP16_GART_PARAMETERSP14_FB_PARAMETERS",
            reinterpret_cast<mach_vm_address_t>(wrapHwInit), gOrgHwInit, slide, size);
        PatchUtils::routeSymbolSafe(patcher, id, "__ZN26AMDRadeonX5000_AMDHardware9setupCAILEv",
                                    reinterpret_cast<mach_vm_address_t>(wrapSetupCail), gOrgSetupCail, slide, size);
    }

    // Read GFXOFF flag offset BEFORE routing isGfxOffSupportedEv.
    //
    // Body on macOS 13-26 (KC samples): push rbp; mov rbp,rsp; mov al,[rdi+disp32];
    // [and al,1 on 26]; pop rbp; ret. The displacement differs per OS - 13.x carries 0x206A0,
    // 14.3 and later carry 0x206B8 - so it must be read out of the prologue, never assumed.
    // The previous matcher hard-coded the 8-byte shape "8A 87 disp32 5D C3 ...", which the
    // 26.x "and al,1" body cannot match; that silently kept the default displacement. Any
    // mismatch now falls back to a bounded search that backs up to the mov al,[rdi+disp32].
    bool gfxOffOffsetResolved = false;
    if (const auto isGfxOffAddr =
            patcher.solveSymbol(id, "__ZN28AMDRadeonX5000_AMDRTHardware17isGfxOffSupportedEv", slide, size);
        isGfxOffAddr != 0) {
        const auto* code = reinterpret_cast<const uint8_t*>(isGfxOffAddr);
        if (code[0] == 0x8A && code[1] == 0x87) {
            memcpy(&gGfxOffSupportedOffset, code + 2, sizeof(gGfxOffSupportedOffset));
            gfxOffOffsetResolved = true;
        } else if (code[0] == 0x55 && code[1] == 0x48 && code[2] == 0x89 && code[3] == 0xE5) {
            for (uint32_t i = 4U; i < 64U; ++i) {
                if (code[i] == 0x8A && code[i + 1U] == 0x87) {
                    memcpy(&gGfxOffSupportedOffset, code + i + 2U, sizeof(gGfxOffSupportedOffset));
                    gfxOffOffsetResolved = true;
                    break;
                }
                if (code[i] == 0xC3U) {
                    break;
                }
            }
        }
    } else {
        patcher.clearError();
    }
    SYSLOG("TurboAPU", "AccelX5000: GFXOFF field offset %s 0x%X", gfxOffOffsetResolved ? "resolved" : "DEFAULTED",
           gGfxOffSupportedOffset);

    // Reverted 2026-12-10 (panic error-202612100950): letting the original run turned a
    // compute stall into a TLB-shootdown panic, because this body is reached from
    // AMDAccelDisplayPipe::writeFbTriageDiagnosisReport inside IOAccelEventMachine2's
    // hardware-error recovery, and the vega10-shaped hang-log path wedges the recovering CPU
    // on an APU. It has no direct x86 caller (0/0/0 E8 hits across 13.6.7/15.8.1/26.7.1),
    // so it is only reachable through that recovery path - exactly the path that must never
    // block. Keep it returning zero until the APU layout of the buffer is independently
    // established; a missing diagnostic line is cheaper than an unresponsive CPU.
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware20writeASICHangLogInfoEPPv",
                                reinterpret_cast<mach_vm_address_t>(wrapReturnZero), unusedX5Orig, slide, size);
    // Resolve before routing so the observation call in wrapGfx9DidStart stays valid.
    if (const auto enabledAddr =
            patcher.solveSymbol(id, "__ZN28AMDRadeonX5000_AMDRTHardware15isGfxOffEnabledEv", slide, size);
        enabledAddr != 0) {
        gOrgRtIsGfxOffEnabled = enabledAddr;
    } else {
        patcher.clearError();
    }
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware16hardwareDidStartEv",
                                reinterpret_cast<mach_vm_address_t>(wrapGfx9DidStart), gOrgGfx9DidStart, slide, size,
                                false);
    DcnDisplayDetail::gOrgGfx9HardwareDidStart = gOrgGfx9DidStart;
    // Use 5-byte short route: isGfxOffSupportedEv is only 12 bytes on macOS 13-15,
    // so a 14-byte longRoute overflows 2 bytes into adjacent isGfxOffEnabledEv().
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN28AMDRadeonX5000_AMDRTHardware17isGfxOffSupportedEv",
                                reinterpret_cast<mach_vm_address_t>(wrapReturnZero), unusedX5Orig, slide, size, false);
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN28AMDRadeonX5000_AMDRTHardware12enableGfxOffEv",
                                reinterpret_cast<mach_vm_address_t>(wrapReturnZero), unusedX5Orig, slide, size, false);
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware19gfxOffTimerCallbackEv",
                                reinterpret_cast<mach_vm_address_t>(wrapReturnZero), unusedX5Orig, slide, size, false);
    PatchUtils::routeSymbolSafe(
        patcher, id, "__ZN34AMDRadeonX5000_AMDAccelDisplayPipe27processTransactionInterruptEP8OSObjectPv",
        reinterpret_cast<mach_vm_address_t>(wrapProcessTransactionInterrupt), gOrgProcessTransactionInterrupt, slide,
        size);
    if (Config::current().debug) {
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN26AMDRadeonX5000_AMDHardware8initCAILEv",
            reinterpret_cast<mach_vm_address_t>(wrapBoolProbe1<&gOrgInitCAIL, &gInitCailCalls, &gInitCailOk>),
            gOrgInitCAIL, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN26AMDRadeonX5000_AMDHardware19initializeHWEnginesEv",
            reinterpret_cast<mach_vm_address_t>(wrapBoolProbe1<&gOrgInitHWEngines, &gInitHwEngCalls, &gInitHwEngOk>),
            gOrgInitHWEngines, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN26AMDRadeonX5000_AMDHardware17setupAlignManagerEv",
            reinterpret_cast<mach_vm_address_t>(wrapBoolProbe1<&gOrgSetupAlignManager, &gSetupAlignCalls, &gSetupAlignOk>),
            gOrgSetupAlignManager, slide, size);
    }

    // Single-SDMA enforcement in startHWEngines & channelTypes
    if (const auto startHw = patcher.solveSymbol(id, "__ZN26AMDRadeonX5000_AMDHardware14startHWEnginesEv", slide, size);
        startHw != 0) {
        static constexpr uint8_t kSdmaOrig[] = {0x40, 0x83, 0xF0, 0x02};
        static constexpr uint8_t kSdmaMask[] = {0xF0, 0xFF, 0xF0, 0xFF};
        static constexpr uint8_t kSdmaRepl[] = {0x40, 0x83, 0xF0, 0x01};
        PatchUtils::findAndPatchPattern(startHw, PAGE_SIZE, kSdmaOrig, kSdmaMask, kSdmaRepl, kSdmaMask,
                                        sizeof(kSdmaOrig), 2);
    } else {
        patcher.clearError();
    }

    static constexpr uint8_t kChanPat[] = {0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0,
                                           1, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0};
    if (const auto chanAddr = PatchUtils::solveSymbolOrPattern(
            patcher, id, "__ZZN37AMDRadeonX5000_AMDGraphicsAccelerator19createAccelChannelsEbE12channelTypes", slide,
            size, kChanPat, nullptr, sizeof(kChanPat));
        chanAddr != 0) {
        // The table is only 3 entries long on macOS 26 ({0,1,2} followed immediately by the
        // channel-count table {1,1,2}); the historical index 12 write landed in an unrelated
        // global. Never write an index whose neighbours do not look like channel types.
        const auto* chRo = reinterpret_cast<const uint32_t*>(chanAddr);
        const bool shapeOk = chRo[0] <= 2U && chRo[1] <= 2U && chRo[2] <= 2U && chRo[3] <= 3U && chRo[4] <= 3U &&
                             chRo[5] <= 3U;
        SYSLOG("TurboAPU", "AccelX5000: channelTypes %s [%u %u %u | %u %u %u | %u %u %u | %u %u %u]", shapeOk ? "ok" : "unexpected",
               chRo[0], chRo[1], chRo[2], chRo[3], chRo[4], chRo[5], chRo[6], chRo[7], chRo[8], chRo[9], chRo[10],
               chRo[11]);
        if (shapeOk && MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
            auto* ch = reinterpret_cast<uint32_t*>(chanAddr);
            if (ch[5] == 2U) {
                ch[5] = 1U; // second SDMA group -> compute type, matches the single-SDMA engine setup
            }
            if (ch[12] == 2U) {
                ch[12] = 0U; // only when index 12 is still a channel type, never blindly
            }
            MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
        }
    }

    // Kernel-side Addr::Lib::Create (0x8D -> 0x8E)
    static constexpr uint8_t kAddr144Orig[] = {0x41, 0x8B, 0x46, 0x08, 0x3D, 0x8F, 0x00, 0x00, 0x00, 0x74, 0x00,
                                               0x3D, 0x8D, 0x00, 0x00, 0x00, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00};
    static constexpr uint8_t kAddr144Mask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
                                               0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00};
    static constexpr uint8_t kAddr144Repl[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                               0x00, 0x8E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static constexpr uint8_t kAddr144Rmsk[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                               0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    if (PatchUtils::findAndPatchPattern(slide, size, kAddr144Orig, kAddr144Mask, kAddr144Repl, kAddr144Rmsk,
                                        sizeof(kAddr144Orig), 1) == 0) {
        static constexpr uint8_t kAddrOldOrig[] = {0x41, 0x81, 0x7D, 0x08, 0x8D, 0x00, 0x00, 0x00};
        static constexpr uint8_t kAddrOldRepl[] = {0x41, 0x81, 0x7D, 0x08, 0x8E, 0x00, 0x00, 0x00};
        PatchUtils::findAndPatchPattern(slide, size, kAddrOldOrig, nullptr, kAddrOldRepl, nullptr,
                                        sizeof(kAddrOldOrig), 1);
    }

    // AMDSWScheduler::advance null peer channel guard
    if (const auto advAddr = patcher.solveSymbol(
            id, "__ZN29AMDRadeonX5000_AMDSWScheduler7advanceERNS_12HwChannelCtxE", slide, size);
        advAddr != 0) {
        // Observation-only route on top of the existing byte patch below: only attach
        // under -tadbg so normal/Release boots have zero scheduler hot-path overhead.
        if (Config::current().debug) {
            PatchUtils::routeSymbolSafe(patcher, id,
                                        "__ZN29AMDRadeonX5000_AMDSWScheduler7advanceERNS_12HwChannelCtxE",
                                        reinterpret_cast<mach_vm_address_t>(wrapSwsAdvance), gOrgSwsAdvance, slide,
                                        size);
        }
        static constexpr uint8_t kAdvOrig[] = {0x49, 0x8B, 0x7C, 0x24, 0x68, 0x48, 0x83, 0x7F, 0x48, 0x00};
        static constexpr uint8_t kAdvRepl[] = {0x49, 0x8B, 0x7C, 0x24, 0x68, 0x48, 0x85, 0xFF, 0x90, 0x90};
        PatchUtils::findAndPatchPattern(advAddr, 0x400, kAdvOrig, nullptr, kAdvRepl, nullptr, sizeof(kAdvOrig), 1);
    } else {
        patcher.clearError();
    }

    // Gfx9Lib::HwlConvertChipFamily (0x8E -> 0x8D + chipSettings)
    static constexpr uint8_t kHwlFamPat[] = {0x81, 0xFE, 0x8D, 0x00, 0x00, 0x00, 0x0F};
    if (const auto hwlFamAddr = PatchUtils::solveSymbolOrPattern(
            patcher, id, "__ZN4Addr2V27Gfx9Lib20HwlConvertChipFamilyEjj", slide, size, kHwlFamPat, nullptr,
            sizeof(kHwlFamPat));
        hwlFamAddr != 0) {
        gOrgHwlConvertChipFamily = patcher.routeFunction(
            hwlFamAddr, reinterpret_cast<mach_vm_address_t>(wrapHwlConvertChipFamily), true, true);
        patcher.clearError();
    }

    // obtainAccelChannelGroup (SDMA1 -> SDMA0)
    PatchUtils::routeSymbolSafe(
        patcher, id,
        "__ZN37AMDRadeonX5000_AMDGraphicsAccelerator23obtainAccelChannelGroupE11SS_PRIORITYP27AMDRadeonX5000_AMDAccelTask",
        reinterpret_cast<mach_vm_address_t>(wrapObtainAccelChannelGroup), gOrgObtainAccelChannelGroup, slide, size);

    // Disable GFXOFF flag after AMDRTHardware::hardwareDidStart. The route result
    // is logged so a missed symbol can never again masquerade as "GFXOFF is off".
    const bool gfxOffRouted =
        PatchUtils::routeSymbolSafe(patcher, id, "__ZN28AMDRadeonX5000_AMDRTHardware16hardwareDidStartEv",
                                    reinterpret_cast<mach_vm_address_t>(wrapRTHardwareDidStart), gOrgRTHardwareDidStart,
                                    slide, size, false);
    gGfxOffRouted = gfxOffRouted;
    SYSLOG("TurboAPU", "AccelX5000: GFXOFF route=%d fieldOff=0x%X", gfxOffRouted ? 1 : 0, gGfxOffSupportedOffset);

    // DCN 2.1 display swizzle mode masks (Renoir / Lucienne / Cezanne / Barcelo)
    if (profile.dcn == DcnVersion::Dcn21) {
        static constexpr uint32_t kDcn1Bpp64    = 0x06660661U;
        static constexpr uint32_t kDcn2Bpp64    = 0x06060601U;
        static constexpr uint32_t kDcn1NonBpp64 = 0x02220221U;
        static constexpr uint32_t kDcn2NonBpp64 = 0x02020201U;
        PatchUtils::findAndPatchPattern(slide, size, reinterpret_cast<const uint8_t*>(&kDcn1Bpp64), nullptr,
                                        reinterpret_cast<const uint8_t*>(&kDcn2Bpp64), nullptr, sizeof(uint32_t), 8);
        PatchUtils::findAndPatchPattern(slide, size, reinterpret_cast<const uint8_t*>(&kDcn1NonBpp64), nullptr,
                                        reinterpret_cast<const uint8_t*>(&kDcn2NonBpp64), nullptr, sizeof(uint32_t), 8);
    }

    // IOAccelMemoryAllocator2::allocPages non-contiguous hole underflow (je 0x84 -> jle 0x8E)
    if (const auto allocNonContig = patcher.solveSymbol(
            id,
            "__ZN26AMDRadeonX5000_AMDHWMemory21allocateNonContiguousEP16AMDMemoryElementyyyybby15_eOP_ORIGINATOR9_eOP_TYPE",
            slide, size);
        allocNonContig != 0) {
        const auto* fnBytes = reinterpret_cast<const uint8_t*>(allocNonContig);
        mach_vm_address_t allocPages = 0;
        for (size_t i = 0; i < 0x110U; ++i) {
            if (fnBytes[i] == 0xE8 && fnBytes[i + 5] == 0x48 && fnBytes[i + 6] == 0x83 && fnBytes[i + 7] == 0xC4 &&
                fnBytes[i + 8] == 0x10 && fnBytes[i + 9] == 0x84 && fnBytes[i + 10] == 0xC0) {
                int32_t rel = 0;
                memcpy(&rel, fnBytes + i + 1, sizeof(rel));
                allocPages = allocNonContig + i + 5 + static_cast<mach_vm_address_t>(static_cast<int64_t>(rel));
                break;
            }
        }
        if (allocPages != 0) {
            auto* targetBytes = reinterpret_cast<uint8_t*>(allocPages);
            for (size_t off = 0x40U; off < 0x160U; ++off) {
                if (targetBytes[off] == 0x41 && targetBytes[off + 1] == 0x29 && targetBytes[off + 2] == 0xC9 &&
                    targetBytes[off + 3] == 0x44 && targetBytes[off + 4] == 0x23 && targetBytes[off + 5] == 0x4D &&
                    targetBytes[off + 7] == 0x0F && targetBytes[off + 8] == 0x84 &&
                    targetBytes[off + 13] == 0x4D && targetBytes[off + 14] == 0x8D &&
                    targetBytes[off + 15] == 0x34 && targetBytes[off + 16] == 0x09) {
                    const uint8_t jle = 0x8EU;
                    PatchUtils::patchBytesSafe(targetBytes + off + 8, &jle, nullptr, 1);
                    break;
                }
            }
        }
    } else {
        patcher.clearError();
    }
}

void AccelX5000::processHWLibs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                               const HardwareProfile& profile) {
    HwLibsPatcher::processHWLibs(patcher, id, slide, size, profile);
}

void AccelX5000::processHWServices(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile) {
    (void)patcher;
    (void)id;
    (void)slide;
    (void)size;
    DBGLOG("TurboAPU", "AccelX5000: AMDRadeonX5000HWServices loaded for %s", profile.name);
}

void AccelX5000::publishDiagnostics(IORegistryEntry* target) {
    __atomic_store_n(&gDiagTarget, target, __ATOMIC_RELEASE);
    publishSubsystemDiagnostic(target, "turboapu-sub-accelx5000", gAccelStatus);
    refreshVramFallbackProperty(target);
    refreshLowUmaProperty(target);
    uint32_t smuResets   = 0U;
    uint32_t smuResetRes = 0xFFFFFFFFU;
    HwLibsPatcher::smuResetCounters(smuResets, smuResetRes);
    char pmBuf[128] {};
    snprintf(pmBuf, sizeof(pmBuf),
             "staticMgPgDis=0,v10Off=0x%X,v10Before=%u,v10After=%u,smuResets=%u,smuResetRes=0x%X",
             gVega10WorkaroundFlagOffset, __atomic_load_n(&gVega10FlagBefore, __ATOMIC_RELAXED),
             __atomic_load_n(&gVega10FlagAfter, __ATOMIC_RELAXED), smuResets, smuResetRes);
    publishDiagnosticProperty(target, "turboapu-apu-pm-probe", pmBuf);
}

void AccelX5000::publishHwLibsDiagnostics(IORegistryEntry* target) {
    HwLibsPatcher::publishDiagnostics(target);
}

AccelX5000::GfxOffProbe AccelX5000::gfxOffProbe() {
    GfxOffProbe p {};
    p.routed      = gGfxOffRouted;
    p.fieldOffset = gGfxOffSupportedOffset;
    p.ran         = __atomic_load_n(&gRTHardwareDidStartRan, __ATOMIC_RELAXED) ? 1U : 0U;
    p.before      = __atomic_load_n(&gRTHardwareDidStartBefore, __ATOMIC_RELAXED);
    p.after       = __atomic_load_n(&gRTHardwareDidStartAfter, __ATOMIC_RELAXED);
    p.cleared     = (p.ran != 0U && p.after == 0U) ? 1U : 0U;
    p.gfx9Ran     = __atomic_load_n(&gGfx9DidStartRan, __ATOMIC_RELAXED);
    p.gfx9Before  = __atomic_load_n(&gGfx9DidStartBefore, __ATOMIC_RELAXED);
    p.gfx9After   = __atomic_load_n(&gGfx9DidStartAfter, __ATOMIC_RELAXED);
    p.gfx9GfxOff  = __atomic_load_n(&gGfx9GfxOffEnabled, __ATOMIC_RELAXED);
    return p;
}

void AccelX5000::publishDiagnosticsStructural(IORegistryEntry* target) {
    if (!Config::current().debug) {
        return;
    }
    const auto p = gfxOffProbe();
    char buf[96] {};
    snprintf(buf, sizeof(buf),
             "routed=%u,field=0x%X,rtRan=%u,rtCleared=%u,rtBefore=%u,rtAfter=%u,"
             "gfx9Ran=%u,gfx9Before=%u,gfx9After=%u,gfx9GfxOff=%u",
             p.routed ? 1U : 0U, p.fieldOffset, p.ran, p.cleared, p.before, p.after, p.gfx9Ran, p.gfx9Before,
             p.gfx9After, p.gfx9GfxOff);
    publishDiagnosticProperty(target, "turboapu-gfxoff-probe", buf);
    // Compute submissions only exist once WindowServer / SecurityAgent talk to Metal,
    // so this counter doubling across a boot is independent proof the hook is live.
    snprintf(buf, sizeof(buf), "%u", __atomic_load_n(&DcnDisplayDetail::gComputeSubmitLogCount, __ATOMIC_RELAXED));
    publishDiagnosticProperty(target, "turboapu-compute-submits", buf);
}

const SubsystemStatus& AccelX5000::status() {
    return gAccelStatus;
}

const SubsystemStatus& AccelX5000::hwLibsStatus() {
    return HwLibsPatcher::status();
}

} // namespace TurboAPU::VegaGfx9
