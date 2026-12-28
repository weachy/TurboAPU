//
//  HwLibsPatcher.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AccelX5000.hpp>
#include <Firmware/FirmwareStore.hpp>
#include <Backends/VegaGfx9/HwLibsPatcher.hpp>
#include <Backends/VegaGfx9/HwLibsTables.hpp>
#include <Backends/VegaGfx9/VegaRegs.hpp>
#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSBoolean.h>

namespace TurboAPU::VegaGfx9 {

namespace {

const HardwareProfile& activeProfile() {
    return Controller::singleton().profile();
}

uint32_t nextPspLogIndex() {
    static uint32_t count {0};
    return __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED);
}

void copyPrintableName(const char* src, char* dst, size_t capacity) {
    if (src == nullptr || capacity == 0U) {
        if (capacity != 0U) {
            dst[0] = '\0';
        }
        return;
    }
    size_t i = 0;
    for (; i + 1U < capacity; ++i) {
        const uint8_t ch = static_cast<uint8_t>(src[i]);
        if (ch == 0U || ch < 0x20U || ch >= 0x7FU) {
            break;
        }
        dst[i] = static_cast<char>(ch);
    }
    dst[i] = '\0';
}

SubsystemStatus gHwLibsStatus {"HWLibsX5000", SubsystemHealth::Uninitialized, "none", 0, 0};

mach_vm_address_t gOrgPopulateFirmwareDirectory = 0;
mach_vm_address_t gFnCreateFirmware             = 0;
mach_vm_address_t gFnPutFirmware                = 0;
mach_vm_address_t gOrgGetFirmware               = 0;
mach_vm_address_t gOrgTtlIsVega10               = 0;
mach_vm_address_t gOrgIpDiscoveryVega10         = 0;
mach_vm_address_t gOrgPspCmdKmSubmit            = 0;
mach_vm_address_t gOrgSmuInitFuncPtrList        = 0;
mach_vm_address_t gFnSmuUpdateFuncPtrs          = 0;
mach_vm_address_t gOrgGcSetFwEntryInfo          = 0;
mach_vm_address_t gOrgSdmaInitFuncPtrList       = 0;
mach_vm_address_t gOrgDmcuDcn1Fw                = 0;
mach_vm_address_t gOrgDmcuDcn21Fw               = 0;
mach_vm_address_t gOrgTtlServicesInit           = 0;
mach_vm_address_t gOrgTtlServicesInitVoid       = 0;
mach_vm_address_t gOrgTtlCoreInit               = 0;
mach_vm_address_t gOrgTtlSwInit                 = 0;
mach_vm_address_t gOrgTtlHwInit                 = 0;
mach_vm_address_t gOrgPspSwInit                 = 0;
mach_vm_address_t gOrgPspHwInit                 = 0;
mach_vm_address_t gOrgPspRingCreate             = 0;
mach_vm_address_t gOrgPspTmrLoad                = 0;
mach_vm_address_t gOrgPspDtmInit                = 0;
mach_vm_address_t gOrgPspNpFwLoad               = 0;
mach_vm_address_t gOrgSmuSwInit                 = 0;
mach_vm_address_t gOrgSmuHwInit                 = 0;
mach_vm_address_t gOrgGcSwInit                  = 0;
mach_vm_address_t gOrgGcHwInit                  = 0;
mach_vm_address_t gOrgSdmaSwInit                = 0;
mach_vm_address_t gOrgSdmaHwInit                = 0;

uint32_t (*gSmu90SendMsg)(void*, uint32_t, uint32_t)                              = nullptr;
uint32_t (*gSmuCosWaitFor)(void*, bool (*)(void*), void*, uint32_t)               = nullptr;
uint32_t (*gSmuCgsReadReg)(void*, uint32_t, uint32_t, uint32_t, uint32_t)         = nullptr;
void (*gSmuCgsWriteReg)(void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)  = nullptr;
uint32_t (*gSmuCgsReadIndReg)(void*, uint32_t, uint32_t)                          = nullptr;
uint32_t (*gSdmaCgsReadReg)(void*, uint32_t, uint32_t, uint32_t)                  = nullptr;
void (*gSdmaCgsWriteReg)(void*, uint32_t, uint32_t, uint32_t, uint32_t)           = nullptr;

uint32_t gSmuResetCalls       = 0U;
uint32_t gSmuResetLastRes     = 0xFFFFFFFFU;
uint32_t gPspCmdCnt           = 0U;
uint32_t gPspFailCmd          = 0xFFU;
uint32_t gPspFailFw           = 0xFFU;
uint32_t gPspFailSz           = 0U;
uint32_t gPspFailRes          = 0xFFFFFFFFU;
uint32_t gInitTtlCalls        = 0U;
uint32_t gInitTtlOk           = 0U;
uint32_t gTtlInitRet          = 0xFFFFFFFFU;
uint32_t gTtlFbCalls          = 0U;
uint32_t gTtlFbReady          = 0U;
uint32_t gTtlRematchTriggered = 0U;
uint32_t gTtlIcmPresent       = 0xFFU;
uint32_t gTtlVoidRet          = 0xFFFFFFFFU;
uint32_t gTtlCoreRet          = 0xFFFFFFFFU;
uint32_t gTtlSwOk             = 0xFFU;
uint32_t gTtlHwOk             = 0xFFU;
uint32_t gPspSwRet            = 0xFFFFFFFFU;
uint32_t gPspHwRet            = 0xFFFFFFFFU;
uint32_t gPspRngRet           = 0xFFFFFFFFU;
uint32_t gPspTmrRet           = 0xFFFFFFFFU;
uint32_t gPspDtmRet           = 0xFFFFFFFFU;
uint32_t gPspNpRet            = 0xFFFFFFFFU;
uint32_t gSmuSwRet            = 0xFFFFFFFFU;
uint32_t gSmuHwRet            = 0xFFFFFFFFU;
uint32_t gGcSwRet             = 0xFFFFFFFFU;
uint32_t gGcHwRet             = 0xFFFFFFFFU;
uint32_t gSdmaSwRet           = 0xFFFFFFFFU;
uint32_t gSdmaHwRet           = 0xFFFFFFFFU;

uint32_t wrapPspIsSosRunning(void* ctx) {
    (void)ctx;
    return 1U;
}

uint32_t wrapPspLoadSos(void* ctx) {
    if (ctx != nullptr) {
        const auto& pci = Controller::singleton().pci();
        const auto base = reinterpret_cast<uintptr_t>(ctx);
        *reinterpret_cast<uint32_t*>(base + 0x391CU) = pci.readReg32(kMp0Base0 + kMp0SmnC2pMsg100);
        const uint32_t tos                           = pci.readReg32(kMp0Base0 + kMp0SmnC2pMsg58);
        *reinterpret_cast<uint32_t*>(base + 0x3920U) = tos;
        *reinterpret_cast<uint32_t*>(base + 0x3924U) = tos;
    }
    return 0U;
}

uint32_t wrapPspSecurityCaps(void* ctx) {
    if (ctx != nullptr) {
        const auto base = reinterpret_cast<uintptr_t>(ctx);
        auto* caps      = reinterpret_cast<uint32_t*>(base + 0x3918U);
        *caps &= ~1U;
        const uint32_t tos = *reinterpret_cast<const uint32_t*>(base + 0x3920U);
        const uint32_t pol = Controller::singleton().pci().readReg32(kMp0Base0 + kMp0SmnC2pMsg91);
        if (activeProfile().dcn == DcnVersion::Dcn21) {
            if ((tos & 0xFFFF0000U) == 0x110000U && (tos & 0xFFU) > 0x2AU &&
                (pol & 0xFFFF0000U) == 0xB090000U && (pol & 0xFEU) > 0x35U) {
                *caps |= 1U;
            }
        } else if ((tos & 0xFFFF0000U) == 0x80000U && (tos & 0xFFU) > 0x50U) {
            if (pol == 0xA02031AU || ((pol & 0xFFFFFF00U) == 0xA020400U && (pol & 0xFCU) > 0x23U) ||
                ((pol & 0xFFFFFF00U) == 0xA020300U && (pol & 0xFEU) > 0x1DU)) {
                *caps |= 1U;
            }
        }
    }
    return 0U;
}

uint32_t wrapPspCmdKmSubmit(void* ctx, void* cmd, void* outData, void* outResponse) {
    const bool bypass = Config::current().disablePspPayloadReplacement;
    __atomic_fetch_add(&gPspCmdCnt, 1U, __ATOMIC_RELAXED);

    if (ctx != nullptr && cmd != nullptr) {
        const uint32_t pspCmd = *reinterpret_cast<const uint32_t*>(cmd);
        const uint32_t fwId   = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(cmd) + 4U);
        auto* dataSize        = reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(cmd) + 0x0CU);
        const uint32_t inSize = dataSize != nullptr ? *dataSize : 0U;
        auto* data            = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(ctx) + 0xB48U);

        if (pspCmd == 4U) {
            const uint32_t logIndex = nextPspLogIndex();
            size_t sz               = 0;
            const uint8_t* fw       = FirmwareStore::getFirmwareForRole(activeProfile(), FirmwareRole::Asd, sz);
            const char* fwName      = FirmwareStore::firmwareNameForRole(activeProfile(), FirmwareRole::Asd);
            Gfx9UcodeHeader asdHdr {};
            const bool hdrOk     = parseFirmwareHeader(fw, sz, asdHdr);
            const size_t off     = hdrOk ? asdHdr.ucodeArrayOffsetBytes : 0U;
            const size_t payload = hdrOk ? asdHdr.ucodeSizeBytes : 0U;
            uint32_t hdr0        = 0U;
            uint32_t hdr1        = 0U;
            if (hdrOk && payload >= 24U) {
                hdr0 = *reinterpret_cast<const uint32_t*>(fw + off + 16U);
                hdr1 = *reinterpret_cast<const uint32_t*>(fw + off + 20U);
            }

            bool replaced = false;
            if (!bypass && hdrOk && data != nullptr && dataSize != nullptr && payload > 0U &&
                payload <= kPspStagingBufferBytes) {
                memcpy(data, fw + off, payload);
                *dataSize = static_cast<uint32_t>(payload);
                replaced  = true;
            } else if (!bypass && fw != nullptr && !hdrOk) {
                SYSLOG("TurboAPU", "PSP LOAD_ASD invalid firmware header for %s (size=%zu)",
                       fwName != nullptr ? fwName : "none", sz);
            } else if (!bypass && payload > kPspStagingBufferBytes) {
                SYSLOG("TurboAPU", "PSP LOAD_ASD payload %zu exceeds 1MB staging buffer", payload);
            }

            if (logIndex < 16U) {
                DBGLOG("TurboAPU",
                       "PSP[%u] LOAD_ASD fw=%u in=%u src=%s bytes=%zu magic=0x%08X ver=0x%08X repl=%d bypass=%d",
                       logIndex, fwId, inSize, fwName != nullptr ? fwName : "none", payload, hdr0, hdr1,
                       replaced ? 1 : 0, bypass ? 1 : 0);
            }
        } else if (pspCmd == 1U) {
            const uint32_t logIndex = nextPspLogIndex();
            char safeName[24] {};
            if (data != nullptr) {
                copyPrintableName(reinterpret_cast<const char*>(data) + 0x8DBU, safeName, sizeof(safeName));
            }

            size_t sz          = 0;
            const uint8_t* fw  = FirmwareStore::getFirmwareForRole(activeProfile(), FirmwareRole::Ta, sz);
            const char* fwName = FirmwareStore::firmwareNameForRole(activeProfile(), FirmwareRole::Ta);
            const bool isHdcp  = safeName[0] != '\0' && strncmp(safeName, "AMD HDCP Application", 20) == 0;
            const bool isDtm   = safeName[0] != '\0' && strncmp(safeName, "AMD DTM Application", 19) == 0;
            TaV1Slice taSlice {};
            const bool taOk = parseTaV1Slice(fw, sz, isHdcp, isDtm, taSlice);

            bool replaced = false;
            if (!bypass && taOk && data != nullptr && dataSize != nullptr && taSlice.sizeBytes > 0U &&
                taSlice.sizeBytes <= kPspStagingBufferBytes) {
                memcpy(data, fw + taSlice.offsetBytes, taSlice.sizeBytes);
                *dataSize = taSlice.sizeBytes;
                replaced  = true;
            } else if (!bypass && fw != nullptr && !taOk) {
                SYSLOG("TurboAPU", "PSP LOAD_TA invalid firmware header for %s (size=%zu)",
                       fwName != nullptr ? fwName : "none", sz);
            }

            if (logIndex < 16U) {
                DBGLOG("TurboAPU",
                       "PSP[%u] LOAD_TA fw=%u in=%u name=%s src=%s off=%u sz=%u repl=%d bypass=%d",
                       logIndex, fwId, inSize, safeName, fwName != nullptr ? fwName : "none", taSlice.offsetBytes,
                       taSlice.sizeBytes, replaced ? 1 : 0, bypass ? 1 : 0);
            }
        }
    }

    if (gOrgPspCmdKmSubmit != 0) {
        const uint32_t res = reinterpret_cast<uint32_t (*)(void*, void*, void*, void*)>(gOrgPspCmdKmSubmit)(
            ctx, cmd, outData, outResponse);
        if (res != 0U && cmd != nullptr) {
            const uint32_t pspCmd = *reinterpret_cast<const uint32_t*>(cmd);
            const uint32_t fwId   = (pspCmd == 6U)
                                        ? *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(cmd) + 0x10U)
                                        : *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(cmd) + 4U);
            const uint32_t sz     = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(cmd) + 0x0CU);
            __atomic_store_n(&gPspFailCmd, pspCmd, __ATOMIC_RELAXED);
            __atomic_store_n(&gPspFailFw, fwId, __ATOMIC_RELAXED);
            __atomic_store_n(&gPspFailSz, sz, __ATOMIC_RELAXED);
            __atomic_store_n(&gPspFailRes, res, __ATOMIC_RELAXED);
            SYSLOG("TurboAPU", "PSP cmd=%u fw=%u size=%u ret=0x%X bypass=%d", pspCmd, fwId, sz, res,
                   bypass ? 1 : 0);
        }
        return res;
    }
    return 0U;
}

uint32_t wrapPspRetOk(void* ctx) {
    (void)ctx;
    return 0;
}

uint32_t wrapPspRetUnsupported(void* ctx) {
    (void)ctx;
    return kCailResultUnsupported;
}

constexpr uint32_t kSmuDummySlots[] = {
    0x6C8U, 0x6D8U, 0x6F0U, 0x700U, 0x708U, 0x710U, 0x718U, 0x720U, 0x728U, 0x730U,
    0x738U, 0x740U, 0x748U, 0x750U, 0x758U, 0x760U, 0x768U, 0x770U, 0x780U,
};

uint32_t smuSendMsg(void* ctx, uint32_t msg, uint32_t param) {
    return gSmu90SendMsg != nullptr ? gSmu90SendMsg(ctx, msg, param) : kCailResultOK;
}

bool smu12FwLoaded(void* ctx) {
    if (gSmuCgsReadReg == nullptr) {
        return true;
    }
    const uint32_t flags = gSmuCgsReadReg(ctx, kMp1FwFlags, 0U, kCailHwBlockMp1, kMp1Public);
    return (flags & kMp1FwFlagsIrqEn) != 0U;
}

uint32_t smu12WaitForFwLoaded(void* ctx) {
    if (gSmuCosWaitFor != nullptr) {
        const uint32_t res = gSmuCosWaitFor(ctx, smu12FwLoaded, ctx, kSmuWaitOnRegisterTimeout);
        SYSLOG("TurboAPU", "SMU: fw wait res=%u", res);
        return res;
    }
    for (uint32_t i = 0; i < kSmuWaitOnRegisterTimeout; ++i) {
        if (smu12FwLoaded(ctx)) {
            SYSLOG("TurboAPU", "SMU: fw wait res=0 (poll)");
            return kCailResultOK;
        }
    }
    SYSLOG("TurboAPU", "SMU: fw wait res=1 (poll timeout)");
    return kCailResultInvalidParameters;
}

uint32_t smu12PowerUpConfig(void* ctx) {
    uint32_t res = smuSendMsg(ctx, kSmuMsgPowerUpSdma, 0U);
    if (res != kCailResultOK) {
        SYSLOG("TurboAPU", "SMU: powerUpSdma res=%u", res);
        return res;
    }
    res = smuSendMsg(ctx, kSmuMsgPowerUpGfx, 0U);
    if (res != kCailResultOK) {
        SYSLOG("TurboAPU", "SMU: powerUpGfx res=%u", res);
        return res;
    }
    res = smuSendMsg(ctx, kSmuMsgPowerGateAtHub, 0U);
    if (res != kCailResultOK && res != kCailResultUnsupported) {
        SYSLOG("TurboAPU", "SMU: powerGateAtHub res=%u", res);
        return res;
    }
    SYSLOG("TurboAPU", "SMU: power up config ok");
    return kCailResultOK;
}

uint32_t smu12QueryArg(void* ctx, uint32_t msg, uint32_t& outVal) {
    outVal = 0U;
    const uint32_t res = smuSendMsg(ctx, msg, 0U);
    if (res == kCailResultOK && gSmuCgsReadReg != nullptr) {
        outVal = gSmuCgsReadReg(ctx, kMp1SmnC2pMsg82, 0U, kCailHwBlockMp1, 0U);
    }
    return res;
}

void smu12ApplyPerfPolicy(void* ctx) {
    uint32_t minGfx = 0U, maxGfx = 0U, fclk = 0U;
    const uint32_t rMin = smu12QueryArg(ctx, kSmuMsgGetMinGfxclkFreq, minGfx);
    const uint32_t rMax = smu12QueryArg(ctx, kSmuMsgGetMaxGfxclkFreq, maxGfx);
    const uint32_t rOff = smuSendMsg(ctx, kSmuMsgDisableGfxOff, 0U);

    uint32_t targetMin = 0U;
    uint32_t rSetMax   = kCailResultUnsupported;
    uint32_t rSetMin   = kCailResultUnsupported;
    if (rMin == kCailResultOK && rMax == kCailResultOK && maxGfx >= minGfx && maxGfx > 0U) {
        rSetMax   = smuSendMsg(ctx, kSmuMsgSetSoftMaxGfxClk, maxGfx);
        targetMin = computeTargetMinGfxclk(minGfx, maxGfx, Config::current().gpuPerfMode);
        if (targetMin > 0U) {
            rSetMin = smuSendMsg(ctx, kSmuMsgSetHardMinGfxClk, targetMin);
        }
    }

    if (Config::current().debug) {
        uint32_t gfxclk     = 0U;
        const uint32_t rGfx = smu12QueryArg(ctx, kSmuMsgGetGfxclkFreq, gfxclk);
        const uint32_t rF   = smu12QueryArg(ctx, kSmuMsgGetFclkFreq, fclk);
        char probeStr[200] {};
        snprintf(probeStr, sizeof(probeStr),
                 "mode=%u gfxclk=%u(r=%u) fclk=%u(r=%u) min=%u max=%u targetMin=%u setMin=%u setMax=%u disableGfxOff=%u",
                 static_cast<uint32_t>(Config::current().gpuPerfMode), gfxclk, rGfx, fclk, rF, minGfx, maxGfx,
                 targetMin, rSetMin, rSetMax, rOff);
        SYSLOG("TurboAPU", "SMU12: perf %s", probeStr);
        if (auto* igpu = Controller::singleton().pci().igpu()) {
            igpu->setProperty("turboapu-smu12-probe", probeStr);
        }
    }
}

uint32_t smu12InternalHwInit(void* ctx) {
    const uint32_t waited = smu12WaitForFwLoaded(ctx);
    if (waited != kCailResultOK) {
        SYSLOG("TurboAPU", "SMU: fw not ready, continuing");
    }
    const uint32_t res = smu12PowerUpConfig(ctx);
    if (res != kCailResultOK) {
        SYSLOG("TurboAPU", "SMU: power up config failed res=%u (swallowed)", res);
    }
    smu12ApplyPerfPolicy(ctx);
    return kCailResultOK;
}

uint32_t smu10PowerUpConfig(void* ctx) {
    smuSendMsg(ctx, kSmuMsgForceGfxSave, 0U);
    smuSendMsg(ctx, kSmuMsgPowerUpSdma, 0U);
    smuSendMsg(ctx, kSmuMsgPowerUpGfx, 0U);
    smuSendMsg(ctx, kSmuMsgPowerGateMmHub, 0U);
    return kCailResultOK;
}

uint32_t gSmuPowerDownCount    = 0;
uint32_t gSmuPowerUpCount      = 0;
uint32_t gSmuFwWaitOnWakeCount = 0;
uint32_t gSmuWakeConfigRetries = 0;
bool     gSmuPoweredDown       = false;

void publishSmuS3Stats() {
    if (!Config::current().debug) {
        return;
    }
    if (auto* igpu = Controller::singleton().pci().igpu()) {
        char stats[128] {};
        snprintf(stats, sizeof(stats), "down=%u up=%u fwWait=%u retry=%u",
                 __atomic_load_n(&gSmuPowerDownCount, __ATOMIC_RELAXED),
                 __atomic_load_n(&gSmuPowerUpCount, __ATOMIC_RELAXED),
                 __atomic_load_n(&gSmuFwWaitOnWakeCount, __ATOMIC_RELAXED),
                 __atomic_load_n(&gSmuWakeConfigRetries, __ATOMIC_RELAXED));
        igpu->setProperty("turboapu-s3-smu-stats", stats);
    }
}

uint32_t smu10NotifyEvent(void* ctx, void* input) {
    if (input == nullptr) {
        return kCailResultOK;
    }
    const uint32_t eventArg = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(input) + 4U);
    if (eventArg >= kSmuEventCount) {
        return kCailResultInvalidParameters;
    }
    if (eventArg == kSmuEventPowerDown) {
        __atomic_store_n(&gSmuPoweredDown, true, __ATOMIC_RELEASE);
        __atomic_fetch_add(&gSmuPowerDownCount, 1U, __ATOMIC_RELAXED);
        publishSmuS3Stats();
        return kCailResultOK;
    }
    if (eventArg == kSmuEventPowerUp || eventArg == 4U || eventArg == 8U || eventArg == kSmuEventReinitialise) {
        __atomic_store_n(&gSmuPoweredDown, false, __ATOMIC_RELEASE);
        __atomic_fetch_add(&gSmuPowerUpCount, 1U, __ATOMIC_RELAXED);
        const uint32_t res = smu10PowerUpConfig(ctx);
        publishSmuS3Stats();
        return res;
    }
    return kCailResultOK;
}

uint32_t smu12NotifyEvent(void* ctx, void* input) {
    if (input == nullptr) {
        return kCailResultOK;
    }
    const uint32_t eventArg = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(input) + 4U);
    SYSLOG("TurboAPU", "SMU: notify arg=%u", eventArg);
    if (eventArg >= kSmuEventCount) {
        SYSLOG("TurboAPU", "SMU: notify arg out of range");
        return kCailResultInvalidParameters;
    }
    if (eventArg == kSmuEventPowerDown) {
        __atomic_store_n(&gSmuPoweredDown, true, __ATOMIC_RELEASE);
        __atomic_fetch_add(&gSmuPowerDownCount, 1U, __ATOMIC_RELAXED);
        publishSmuS3Stats();
        return kCailResultOK;
    }
    if (eventArg == kSmuEventPowerUp || eventArg == 4U || eventArg == 8U || eventArg == kSmuEventReinitialise) {
        const bool wasDown = __atomic_exchange_n(&gSmuPoweredDown, false, __ATOMIC_ACQ_REL);
        // After S3 power-loss, MP1 SMU firmware may still be booting when Apple's controller resumes.
        if (wasDown || !smu12FwLoaded(ctx)) {
            __atomic_fetch_add(&gSmuFwWaitOnWakeCount, 1U, __ATOMIC_RELAXED);
            const uint32_t waited = smu12WaitForFwLoaded(ctx);
            if (waited != kCailResultOK) {
                SYSLOG("TurboAPU", "SMU: wake fw wait res=%u, continuing", waited);
            }
        }
        uint32_t res = smu12PowerUpConfig(ctx);
        if (res != kCailResultOK) {
            __atomic_fetch_add(&gSmuWakeConfigRetries, 1U, __ATOMIC_RELAXED);
            SYSLOG("TurboAPU", "SMU: wake powerUpConfig failed res=%u, retrying after fw wait", res);
            (void)smu12WaitForFwLoaded(ctx);
            res = smu12PowerUpConfig(ctx);
        }
        smu12ApplyPerfPolicy(ctx);
        __atomic_fetch_add(&gSmuPowerUpCount, 1U, __ATOMIC_RELAXED);
        publishSmuS3Stats();
        return res;
    }
    return kCailResultOK;
}

uint32_t smuFullscreenEvent(void* ctx, uint32_t event) {
    if (gSmuCgsReadReg == nullptr || gSmuCgsWriteReg == nullptr) {
        return kCailResultOK;
    }
    if (event == kFullscreenEventIncrease) {
        const uint32_t cur = gSmuCgsReadReg(ctx, kMp1SmnFpsCnt, 0U, kCailHwBlockMp1, 0U);
        gSmuCgsWriteReg(ctx, kMp1SmnFpsCnt, 0U, cur + 1U, kCailHwBlockMp1, 0U);
        return kCailResultOK;
    }
    if (event == kFullscreenEventReset) {
        gSmuCgsWriteReg(ctx, kMp1SmnFpsCnt, 0U, 0U, kCailHwBlockMp1, 0U);
        return kCailResultOK;
    }
    SYSLOG("TurboAPU", "SMU: fullscreen event=%u invalid", event);
    return kCailResultInvalidParameters;
}

void wrapPopulateFirmwareDirectory(void* self) {
    if (gOrgPopulateFirmwareDirectory != 0) {
        reinterpret_cast<void (*)(void*)>(gOrgPopulateFirmwareDirectory)(self);
    }
    if (self != nullptr && gFnCreateFirmware != 0 && gFnPutFirmware != 0) {
        void* fwDir = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(self) + 0xB0U);
        auto regFw  = [&](const char* blobName, const char* amdName, uint32_t ver) {
            size_t sz            = 0;
            const uint8_t* raw   = FirmwareStore::findEmbedded(blobName, sz);
            Gfx9UcodeHeader hdr {};
            if (fwDir != nullptr && parseFirmwareHeader(raw, sz, hdr) && hdr.ucodeSizeBytes > 0U) {
                void* fw = reinterpret_cast<void* (*)(const uint8_t*, uint32_t, uint32_t, const char*)>(
                    gFnCreateFirmware)(raw + hdr.ucodeArrayOffsetBytes, hdr.ucodeSizeBytes, ver, amdName);
                if (fw != nullptr) {
                    reinterpret_cast<void (*)(void*, uint32_t, void*)>(gFnPutFirmware)(fwDir, 8U, fw);
                }
            }
        };
        regFw("raven_vcn.bin", "ativvaxy_rv.dat", 0x0100U);
        regFw("green_sardine_vcn.bin", "ativvaxy_nv.dat", 0x0202U);
        regFw("green_sardine_dmcub.bin", "atidmcub_0.dat", 0x0201U);
    }
    const auto fwReady = verifyRequiredFirmwareSet(activeProfile());
    DBGLOG("TurboAPU", "HWLibs: populateFirmwareDirectory completed (fw=%u/%u)", fwReady.presentCount,
           fwReady.requiredCount);
}

void* wrapGetFirmware(void* self, uint32_t devType, const char* name) {
    if (gOrgGetFirmware != 0) {
        if (void* existing = reinterpret_cast<void* (*)(void*, uint32_t, const char*)>(gOrgGetFirmware)(self, devType, name)) {
            return existing;
        }
    }
    FirmwareRole role {};
    if (gFnCreateFirmware != 0 && mapFirmwareNameToRole(name, role)) {
        size_t sz         = 0;
        const uint8_t* fw = FirmwareStore::getFirmwareForRole(activeProfile(), role, sz);
        if (fw != nullptr && sz > 0) {
            uint32_t payloadOff  = 0U;
            uint32_t payloadSize = static_cast<uint32_t>(sz);
            if (role != FirmwareRole::GpuInfo) {
                Gfx9UcodeHeader hdr {};
                if (!parseFirmwareHeader(fw, sz, hdr)) {
                    SYSLOG("TurboAPU", "HWLibs: invalid header for AMDFirmware '%s' (size=%zu)", name, sz);
                    return nullptr;
                }
                payloadOff  = hdr.ucodeArrayOffsetBytes;
                payloadSize = hdr.ucodeSizeBytes;
            }
            void* created = reinterpret_cast<void* (*)(const uint8_t*, uint32_t, uint32_t, const char*)>(gFnCreateFirmware)(
                fw + payloadOff, payloadSize, 0, name);
            if (created != nullptr) {
                DBGLOG("TurboAPU", "HWLibs: supplied AMDFirmware '%s' (%u bytes, off=%u)", name, payloadSize,
                       payloadOff);
                return created;
            }
        }
    }
    return nullptr;
}

bool wrapTtlIsVega10(void* dev) {
    (void)dev;
    return true;
}

uint32_t wrapIpDiscoveryVega10(void* ctx, void* info) {
    uint32_t res = 0;
    if (gOrgIpDiscoveryVega10 != 0) {
        res = reinterpret_cast<uint32_t (*)(void*, void*)>(gOrgIpDiscoveryVega10)(ctx, info);
    }
    DBGLOG("TurboAPU", "HWLibs: DevGetHwIpDiscoveryInfoWorkaroundVega10 completed (res=%u)", res);
    return res;
}

constexpr uint32_t kDmcuCtxEnablePspNew = 0x298U;
constexpr uint32_t kDmcuCtxAbmLevelNew  = 0x29CU;
constexpr uint32_t kDmcuCtxEnablePspOld = 0x248U;
constexpr uint32_t kDmcuCtxAbmLevelOld  = 0x24CU;

uint32_t readCtxU32(const void* ctx, uint32_t offset) {
    if (ctx == nullptr) {
        return 0U;
    }
    return *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(ctx) + offset);
}

void resetDmcuTable(void* fwData) {
    if (fwData == nullptr) {
        return;
    }
    auto* info  = reinterpret_cast<DmcuFirmwareInfo*>(fwData);
    info->count = 0U;
    for (uint32_t i = 0U; i < kDmcuFwTypeCount; ++i) {
        info->entry[i] = DmcuFirmwareEntry {};
    }
}

bool dmcuFwCommon(void* ctx, void* fwData, mach_vm_address_t org, bool dcn21) {
    DBGLOG("TurboAPU", "DMCU: %s fw enter (psp298=%u abm29C=%u psp248=%u abm24C=%u org=%d)",
           dcn21 ? "dcn21" : "dcn1", readCtxU32(ctx, kDmcuCtxEnablePspNew), readCtxU32(ctx, kDmcuCtxAbmLevelNew),
           readCtxU32(ctx, kDmcuCtxEnablePspOld), readCtxU32(ctx, kDmcuCtxAbmLevelOld), org != 0 ? 1 : 0);

    bool ok = false;
    if (org != 0) {
        ok = reinterpret_cast<bool (*)(void*, void*)>(org)(ctx, fwData);
    }
    const uint32_t appleCount = (ok && fwData != nullptr) ? *reinterpret_cast<uint32_t*>(fwData) : 0U;
    if (!ok || appleCount == 0U) {
        resetDmcuTable(fwData);
        DBGLOG("TurboAPU", "DMCU: fw table empty (ok=%d)", ok ? 1 : 0);
        return true;
    }

    DBGLOG("TurboAPU", "DMCU: fw count=%u ok=1", appleCount);
    return true;
}

bool wrapDmcuDcn1Fw(void* ctx, void* fwData) {
    return dmcuFwCommon(ctx, fwData, gOrgDmcuDcn1Fw, false);
}

bool wrapDmcuDcn21Fw(void* ctx, void* fwData) {
    return dmcuFwCommon(ctx, fwData, gOrgDmcuDcn21Fw, true);
}

uint32_t wrapTtlServicesInit(void* self, void* input) {
    const uint64_t inIcm = input != nullptr
                               ? *reinterpret_cast<const uint64_t*>(reinterpret_cast<uintptr_t>(input) + 0x10U)
                               : 0ULL;
    if (inIcm != 0ULL) {
        const uint32_t ret = gOrgTtlServicesInit != 0
                                 ? reinterpret_cast<uint32_t (*)(void*, void*)>(gOrgTtlServicesInit)(self, input)
                                 : 0xFFFFFFFFU;
        __atomic_store_n(&gTtlFbReady, 1U, __ATOMIC_RELEASE);
        __atomic_fetch_add(&gTtlFbCalls, 1U, __ATOMIC_RELAXED);
        if (__atomic_load_n(&gInitTtlCalls, __ATOMIC_RELAXED) > 0U &&
            __atomic_load_n(&gInitTtlOk, __ATOMIC_RELAXED) == 0U &&
            !__atomic_exchange_n(&gTtlRematchTriggered, 1U, __ATOMIC_ACQ_REL)) {
            if (auto* igpuSvc = OSDynamicCast(IOService, Controller::singleton().pci().igpu())) {
                igpuSvc->registerService();
                SYSLOG("TurboAPU", "TTL: FB registered icmCallbacks after accel failed; re-triggered iGPU matching");
            }
        }
        return ret;
    }

    if (__atomic_load_n(&gTtlFbReady, __ATOMIC_ACQUIRE) == 0U) {
        uint32_t waited = 0;
        for (; waited < 300U; ++waited) {
            if (__atomic_load_n(&gTtlFbReady, __ATOMIC_ACQUIRE) != 0U) {
                break;
            }
            IOSleep(10);
        }
        const uint32_t ready = __atomic_load_n(&gTtlFbReady, __ATOMIC_ACQUIRE);
        SYSLOG("TurboAPU", "TTL: accel waited %u ms for FB icmCallbacks (ready=%u)", waited * 10U, ready);
    }

    const uint32_t ret = gOrgTtlServicesInit != 0
                             ? reinterpret_cast<uint32_t (*)(void*, void*)>(gOrgTtlServicesInit)(self, input)
                             : 0xFFFFFFFFU;
    const uint64_t icm578 = self != nullptr
                                ? *reinterpret_cast<const uint64_t*>(reinterpret_cast<uintptr_t>(self) + 0x578U)
                                : 0ULL;
    __atomic_store_n(&gTtlIcmPresent, icm578 != 0ULL ? 1U : 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&gTtlInitRet, ret, __ATOMIC_RELAXED);
    return ret;
}

uint32_t wrapTtlServicesInitVoid(void* self) {
    const uint32_t ret = gOrgTtlServicesInitVoid != 0
                             ? reinterpret_cast<uint32_t (*)(void*)>(gOrgTtlServicesInitVoid)(self)
                             : 0xFFFFFFFFU;
    __atomic_store_n(&gTtlVoidRet, ret, __ATOMIC_RELAXED);
    return ret;
}

uint32_t wrapTtlCoreInit(void* a0, void* a1) {
    const uint32_t ret = gOrgTtlCoreInit != 0
                             ? reinterpret_cast<uint32_t (*)(void*, void*)>(gOrgTtlCoreInit)(a0, a1)
                             : 0xFFFFFFFFU;
    __atomic_store_n(&gTtlCoreRet, ret, __ATOMIC_RELAXED);
    return ret;
}

bool wrapTtlSwInit(void* a0) {
    const bool ok = gOrgTtlSwInit != 0 ? reinterpret_cast<bool (*)(void*)>(gOrgTtlSwInit)(a0) : false;
    __atomic_store_n(&gTtlSwOk, ok ? 1U : 0U, __ATOMIC_RELAXED);
    return ok;
}

bool wrapTtlHwInit(void* a0) {
    const bool ok = gOrgTtlHwInit != 0 ? reinterpret_cast<bool (*)(void*)>(gOrgTtlHwInit)(a0) : false;
    __atomic_store_n(&gTtlHwOk, ok ? 1U : 0U, __ATOMIC_RELAXED);
    return ok;
}

template <mach_vm_address_t* OrgFn, uint32_t* RetStore>
uint32_t wrapPspUnary(void* a0) {
    const uint32_t ret = *OrgFn != 0 ? reinterpret_cast<uint32_t (*)(void*)>(*OrgFn)(a0) : 0xFFFFFFFFU;
    __atomic_store_n(RetStore, ret, __ATOMIC_RELAXED);
    return ret;
}

uint32_t wrapPspRingCreate(void* a0, uint32_t a1) {
    const uint32_t ret = gOrgPspRingCreate != 0
                             ? reinterpret_cast<uint32_t (*)(void*, uint32_t)>(gOrgPspRingCreate)(a0, a1)
                             : 0xFFFFFFFFU;
    __atomic_store_n(&gPspRngRet, ret, __ATOMIC_RELAXED);
    return ret;
}

template <mach_vm_address_t* OrgFn, uint32_t* RetStore>
uint32_t wrapIpInit3(void* a0, void* a1, void* a2) {
    const uint32_t ret = *OrgFn != 0
                             ? reinterpret_cast<uint32_t (*)(void*, void*, void*)>(*OrgFn)(a0, a1, a2)
                             : 0xFFFFFFFFU;
    __atomic_store_n(RetStore, ret, __ATOMIC_RELAXED);
    return ret;
}

} // namespace

void HwLibsPatcher::notifyX5000InitializeTtlResult(bool ok) {
    __atomic_fetch_add(&gInitTtlCalls, 1U, __ATOMIC_RELAXED);
    if (ok) {
        __atomic_fetch_add(&gInitTtlOk, 1U, __ATOMIC_RELAXED);
    }
}

void HwLibsPatcher::smuResetCounters(uint32_t& outCalls, uint32_t& outLastRes) {
    outCalls   = __atomic_load_n(&gSmuResetCalls, __ATOMIC_RELAXED);
    outLastRes = __atomic_load_n(&gSmuResetLastRes, __ATOMIC_RELAXED);
}

void HwLibsPatcher::fillAttachProbe(AccelAttachProbe& probe) {
    probe.initTtlCalls  = __atomic_load_n(&gInitTtlCalls, __ATOMIC_RELAXED);
    probe.initTtlOk     = __atomic_load_n(&gInitTtlOk, __ATOMIC_RELAXED);
    probe.ttlInitRet    = __atomic_load_n(&gTtlInitRet, __ATOMIC_RELAXED);
    probe.ttlFbCalls    = __atomic_load_n(&gTtlFbCalls, __ATOMIC_RELAXED);
    probe.ttlIcmPresent = __atomic_load_n(&gTtlIcmPresent, __ATOMIC_RELAXED);
    probe.ttlVoidRet    = __atomic_load_n(&gTtlVoidRet, __ATOMIC_RELAXED);
    probe.ttlCoreRet    = __atomic_load_n(&gTtlCoreRet, __ATOMIC_RELAXED);
    probe.ttlSwOk       = __atomic_load_n(&gTtlSwOk, __ATOMIC_RELAXED);
    probe.ttlHwOk       = __atomic_load_n(&gTtlHwOk, __ATOMIC_RELAXED);
    probe.pspSwRet      = __atomic_load_n(&gPspSwRet, __ATOMIC_RELAXED);
    probe.pspHwRet      = __atomic_load_n(&gPspHwRet, __ATOMIC_RELAXED);
    probe.pspCmdCnt     = __atomic_load_n(&gPspCmdCnt, __ATOMIC_RELAXED);
    probe.pspFailCmd    = __atomic_load_n(&gPspFailCmd, __ATOMIC_RELAXED);
    probe.pspFailFw     = __atomic_load_n(&gPspFailFw, __ATOMIC_RELAXED);
    probe.pspFailSz     = __atomic_load_n(&gPspFailSz, __ATOMIC_RELAXED);
    probe.pspFailRes    = __atomic_load_n(&gPspFailRes, __ATOMIC_RELAXED);
    probe.pspRngRet     = __atomic_load_n(&gPspRngRet, __ATOMIC_RELAXED);
    probe.pspTmrRet     = __atomic_load_n(&gPspTmrRet, __ATOMIC_RELAXED);
    probe.pspDtmRet     = __atomic_load_n(&gPspDtmRet, __ATOMIC_RELAXED);
    probe.pspNpRet      = __atomic_load_n(&gPspNpRet, __ATOMIC_RELAXED);
    probe.smuSwRet      = __atomic_load_n(&gSmuSwRet, __ATOMIC_RELAXED);
    probe.smuHwRet      = __atomic_load_n(&gSmuHwRet, __ATOMIC_RELAXED);
    probe.gcSwRet       = __atomic_load_n(&gGcSwRet, __ATOMIC_RELAXED);
    probe.gcHwRet       = __atomic_load_n(&gGcHwRet, __ATOMIC_RELAXED);
    probe.sdmaSwRet     = __atomic_load_n(&gSdmaSwRet, __ATOMIC_RELAXED);
    probe.sdmaHwRet     = __atomic_load_n(&gSdmaHwRet, __ATOMIC_RELAXED);
}

void HwLibsPatcher::processHWLibs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                  const HardwareProfile& profile) {
    DBGLOG("TurboAPU", "VegaGfx9: HWLibs enter");
    const auto& pci = Controller::singleton().pci();

    static constexpr uint8_t kCreateFwPat[]  = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54,
                                                0x53, 0x40, 0x89, 0xC0, 0x41, 0x89, 0xD0, 0x41, 0x89, 0xF0,
                                                0x40, 0x89, 0xF0, 0xBF, 0x20, 0x00, 0x00, 0x00, 0xE8};
    static constexpr uint8_t kCreateFwMask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                                0xFF, 0xF0, 0xFF, 0xF0, 0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xF0,
                                                0xF0, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    gFnCreateFirmware = PatchUtils::solveSymbolOrPattern(patcher, id, "__ZN11AMDFirmware14createFirmwareEPhjjPKc",
                                                         slide, size, kCreateFwPat, kCreateFwMask, sizeof(kCreateFwPat));
    static constexpr uint8_t kPutFwPat[] = {0x55, 0x48, 0x89, 0xE5, 0x83, 0xFE, 0x08, 0x7F};
    gFnPutFirmware = PatchUtils::solveSymbolOrPattern(
        patcher, id, "__ZN20AMDFirmwareDirectory11putFirmwareE16_AMD_DEVICE_TYPEP11AMDFirmware", slide, size,
        kPutFwPat, nullptr, sizeof(kPutFwPat));

    // 1. CAILAsicCapsInitTable, CAIL_ASIC_CAPS_TABLE & deviceTypeTable
    const uint8_t devRev       = pci.readDevRevision();
    const uint32_t extRev      = static_cast<uint32_t>(profile.enumeratedRevision) + devRev;
    const uint32_t targetDevId = (profile.dcn == DcnVersion::Dcn21) ? 0x1636U : pci.deviceId();
    const void* nativeDdiCaps  = nullptr;

    static constexpr uint8_t kCapsInitPat[] = {0x6E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x98, 0x67,
                                               0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    if (const auto addr = PatchUtils::solveSymbolOrPattern(patcher, id, "_CAILAsicCapsInitTable", slide, size,
                                                           kCapsInitPat, nullptr, sizeof(kCapsInitPat));
        addr != 0) {
        if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
            auto patchInitCaps = [&](uint32_t matchId) -> bool {
                CailAsicCapsInitEntry* target = nullptr;
                for (auto* row = reinterpret_cast<CailAsicCapsInitEntry*>(addr); row->deviceId != 0xFFFFFFFFULL;
                     ++row) {
                    if (row->familyId == 0x8EU && row->deviceId == matchId) {
                        if (row->revision == devRev) {
                            target = row;
                            break;
                        }
                        if (target == nullptr) {
                            target = row;
                        }
                    }
                }
                if (target != nullptr) {
                    target->deviceId    = pci.deviceId();
                    target->revision    = devRev;
                    target->extRevision = extRev;
                    target->pciRevision = 0xFFFFFFFFULL;
                    nativeDdiCaps       = target->ddiCaps;
                    return true;
                }
                return false;
            };
            if (!patchInitCaps(pci.deviceId())) {
                patchInitCaps(targetDevId);
            }
            MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
        }
    }

    static constexpr uint8_t kCailPat[] = {0x6E, 0x00, 0x00, 0x00, 0x98, 0x67, 0x00, 0x00,
                                           0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
                                           0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00};
    if (const auto addr = PatchUtils::solveSymbolOrPattern(patcher, id, "__ZL20CAIL_ASIC_CAPS_TABLE", slide, size,
                                                           kCailPat, nullptr, sizeof(kCailPat));
        addr != 0) {
        if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
            auto* tbl = reinterpret_cast<uint32_t*>(addr);
            tbl[0]    = 0x8EU;
            tbl[1]    = pci.deviceId();
            tbl[2]    = devRev;
            tbl[3]    = extRev;
            tbl[4]    = pci.pciRevision();
            if (nativeDdiCaps != nullptr) {
                *reinterpret_cast<const void**>(addr + 0x18U) = nativeDdiCaps;
            }
            MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
        }
    }

    static constexpr uint8_t kDevTypePat[] = {0x60, 0x68, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                              0x61, 0x68, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    if (const auto addr = PatchUtils::solveSymbolOrPattern(patcher, id, "__ZL15deviceTypeTable", slide, size,
                                                           kDevTypePat, nullptr, sizeof(kDevTypePat));
        addr != 0) {
        const AmdDeviceTypeEntry entry {pci.deviceId(), 8U};
        PatchUtils::patchBytesSafe(reinterpret_cast<void*>(addr), reinterpret_cast<const uint8_t*>(&entry), nullptr,
                                   sizeof(entry));
    }

    static constexpr uint8_t kDevCapPat[] = {0x82, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00,
                                             0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    if (const auto addr = PatchUtils::solveSymbolOrPattern(patcher, id, "_DeviceCapabilityTbl", slide, size,
                                                           kDevCapPat, nullptr, sizeof(kDevCapPat));
        addr != 0) {
        if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
            auto patchDevCaps = [&](uint32_t matchId) -> bool {
                for (auto* row = reinterpret_cast<AmdDeviceCapabilities*>(addr); row->familyId != 0; ++row) {
                    if (row->familyId == 0x8EU && row->deviceId == matchId) {
                        row->deviceId     = pci.deviceId();
                        row->extRevision  = extRev;
                        row->revision     = kDeviceCapRevDontCare;
                        row->enumRevision = kDeviceCapRevDontCare;
                        return true;
                    }
                }
                return false;
            };
            if (!patchDevCaps(pci.deviceId())) {
                patchDevCaps(targetDevId);
            }
            MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
        }
    }

    // 2. CAILQueryAdapterInfo & createPowerTuneServices
    static constexpr uint8_t kQaiOrig[] = {0x83, 0xC0, 0x92, 0x83, 0xF8, 0x21};
    static constexpr uint8_t kQaiRepl[] = {0x83, 0xC0, 0x91, 0x83, 0xF8, 0x21};
    PatchUtils::findAndPatchPattern(slide, size, kQaiOrig, nullptr, kQaiRepl, nullptr, sizeof(kQaiOrig), 1);

    static constexpr uint8_t kPt144Orig[] = {0xB8, 0x7E, 0xFF, 0xFF, 0xFF, 0x03, 0x43, 0x18, 0x83, 0xF8, 0x0F};
    static constexpr uint8_t kPt144Repl[] = {0xB8, 0x7D, 0xFF, 0xFF, 0xFF, 0x03, 0x43, 0x18, 0x83, 0xF8, 0x0F};
    if (PatchUtils::findAndPatchPattern(slide, size, kPt144Orig, nullptr, kPt144Repl, nullptr, sizeof(kPt144Orig), 1) ==
        0) {
        static constexpr uint8_t kPt12Orig[] = {0xB8, 0x7E, 0xFF, 0xFF, 0xFF, 0x41,
                                                0x03, 0x47, 0x18, 0x83, 0xF8, 0x0F};
        static constexpr uint8_t kPt12Repl[] = {0xB8, 0x7D, 0xFF, 0xFF, 0xFF, 0x41,
                                                0x03, 0x47, 0x18, 0x83, 0xF8, 0x0F};
        PatchUtils::findAndPatchPattern(slide, size, kPt12Orig, nullptr, kPt12Repl, nullptr, sizeof(kPt12Orig), 1);
    }

    static constexpr uint8_t kPt2_144Orig[] = {0x8B, 0x43, 0x1C, 0x83, 0xF8, 0x13, 0x77, 0x00};
    static constexpr uint8_t kPt2_144Mask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    static constexpr uint8_t kPt2_144Repl[] = {0x8B, 0x43, 0x1C, 0x66, 0x90, 0x66, 0x90, 0x90};
    if (PatchUtils::findAndPatchPattern(slide, size, kPt2_144Orig, kPt2_144Mask, kPt2_144Repl, nullptr,
                                        sizeof(kPt2_144Orig), 1) == 0) {
        static constexpr uint8_t kPt2_OldOrig[] = {0x41, 0x8B, 0x47, 0x1C, 0x83, 0xF8, 0x13, 0x77, 0x00};
        static constexpr uint8_t kPt2_OldMask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
        static constexpr uint8_t kPt2_OldRepl[] = {0x41, 0x8B, 0x47, 0x1C, 0x66, 0x90, 0x66, 0x90, 0x90};
        PatchUtils::findAndPatchPattern(slide, size, kPt2_OldOrig, kPt2_OldMask, kPt2_OldRepl, nullptr,
                                        sizeof(kPt2_OldOrig), 1);
    }

    // gc_sw_init & psp_sw_init
    static constexpr uint8_t kGcSwOrig[] = {0x0C, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x41, 0x89, 0xC7};
    static constexpr uint8_t kGcSwMask[] = {0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF};
    static constexpr uint8_t kGcSwRepl[] = {0x00, 0xB8, 0x01, 0x00, 0x09, 0x00, 0x00, 0x00, 0x00};
    static constexpr uint8_t kGcSwRmsk[] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00};
    PatchUtils::findAndPatchPattern(slide, size, kGcSwOrig, kGcSwMask, kGcSwRepl, kGcSwRmsk, sizeof(kGcSwOrig), 1);

    static constexpr uint8_t kPspSw1_144Orig[] = {0x41, 0x8B, 0x46, 0x08, 0x83, 0xC0, 0xF7, 0x83, 0xF8, 0x04};
    static constexpr uint8_t kPspSw1_144Repl[] = {0x90, 0xC7, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x83, 0xF8, 0x04};
    if (PatchUtils::findAndPatchPattern(slide, size, kPspSw1_144Orig, nullptr, kPspSw1_144Repl, nullptr,
                                        sizeof(kPspSw1_144Orig), 1) == 0) {
        static constexpr uint8_t kPspSw1_OldOrig[] = {0x8B, 0x43, 0x0C, 0x83, 0xC0, 0xF7, 0x83, 0xF8, 0x04};
        static constexpr uint8_t kPspSw1_OldRepl[] = {0xC7, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x83, 0xF8, 0x04};
        PatchUtils::findAndPatchPattern(slide, size, kPspSw1_OldOrig, nullptr, kPspSw1_OldRepl, nullptr,
                                        sizeof(kPspSw1_OldOrig), 1);
    }

    static constexpr uint8_t kPspSw2_144Orig[] = {0x41, 0x83, 0x7E, 0x0C, 0x00, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00,
                                                  0x41, 0x83, 0x7E, 0x10, 0x01, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00};
    static constexpr uint8_t kPspSw2_144Mask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
                                                  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00};
    static constexpr uint8_t kPspSw2_144Repl[] = {0x66, 0x90, 0x66, 0x90, 0x66, 0x90, 0x66, 0x90, 0x66, 0x90, 0x66,
                                                  0x90, 0x66, 0x90, 0x66, 0x90, 0x66, 0x90, 0x66, 0x90, 0x66, 0x90};
    if (PatchUtils::findAndPatchPattern(slide, size, kPspSw2_144Orig, kPspSw2_144Mask, kPspSw2_144Repl, nullptr,
                                        sizeof(kPspSw2_144Orig), 1) == 0) {
        static constexpr uint8_t kPspSw2_OldOrig[] = {0x83, 0x7B, 0x10, 0x00, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00,
                                                      0x83, 0x7B, 0x14, 0x01, 0x0F, 0x85, 0x00, 0x00, 0x00, 0x00};
        static constexpr uint8_t kPspSw2_OldMask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
                                                      0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00};
        PatchUtils::findAndPatchPattern(slide, size, kPspSw2_OldOrig, kPspSw2_OldMask, kPspSw2_144Repl, nullptr,
                                        sizeof(kPspSw2_OldOrig), 1);
    }

    // 3. PSP 3.1 & SMU 10/12 routes
    PatchTransaction tx(patcher, gHwLibsStatus);
    tx.routeRequired(id, "__ZN35AMDRadeonX5000_AMDRadeonHWLibsX500025populateFirmwareDirectoryEv",
                     reinterpret_cast<mach_vm_address_t>(wrapPopulateFirmwareDirectory),
                     gOrgPopulateFirmwareDirectory, slide, size);
    tx.commit();

    auto routeSymOrPat = [&](const char* sym, const uint8_t* pat, const uint8_t* msk, size_t len,
                             mach_vm_address_t repl, mach_vm_address_t& org) {
        if (const auto addr = PatchUtils::solveSymbolOrPattern(patcher, id, sym, slide, size, pat, msk, len);
            addr != 0) {
            org = patcher.routeFunction(addr, repl, true, true);
            patcher.clearError();
        }
    };

    mach_vm_address_t unusedOrig = 0;
    static constexpr uint8_t kIsSosPat[] = {0x55, 0x48, 0x89, 0xE5, 0xBE, 0x91, 0x00, 0x00,
                                            0x00, 0x31, 0xD2, 0xB9, 0x4B, 0x00, 0x00, 0x00};
    routeSymOrPat("_psp_bootloader_is_sos_running_3_1", kIsSosPat, nullptr, sizeof(kIsSosPat),
                  reinterpret_cast<mach_vm_address_t>(wrapPspIsSosRunning), unusedOrig);

    auto routeSymOrPat2 = [&](const char* sym, const uint8_t* pat1, const uint8_t* msk1, size_t len1,
                              const uint8_t* pat2, const uint8_t* msk2, size_t len2, mach_vm_address_t repl,
                              mach_vm_address_t& org) {
        mach_vm_address_t addr = PatchUtils::solveSymbolOrPattern(patcher, id, sym, slide, size, pat1, msk1, len1);
        if (addr == 0 && pat2 != nullptr) {
            addr = PatchUtils::solveSymbolOrPattern(patcher, id, sym, slide, size, pat2, msk2, len2);
        }
        if (addr != 0) {
            org = patcher.routeFunction(addr, repl, true, true);
            patcher.clearError();
        }
    };

    static constexpr uint8_t kLoadSos144Pat[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48,
                                                 0x83, 0xEC, 0x20, 0x48, 0x89, 0xFB, 0x48, 0xC7, 0x45, 0xD0, 0x00, 0x00,
                                                 0x00, 0x00, 0x4C, 0x8B, 0xB7, 0x38, 0x0B, 0x00, 0x00, 0x4C, 0x8B, 0xA7,
                                                 0x48, 0x0B, 0x00, 0x00, 0x45, 0x31, 0xFF, 0xBE, 0x91, 0x00, 0x00, 0x00};
    static constexpr uint8_t kLoadSosOldPat[] = {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x49, 0x89, 0xFF, 0x31,
        0xDB, 0x48, 0x89, 0x5D, 0xD8, 0x48, 0x89, 0x5D, 0xD0, 0x48, 0x89, 0x5D, 0xC8, 0x48, 0x89, 0x5D, 0xC0, 0x4C, 0x8B,
        0xB7, 0x00, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xA7, 0x00, 0x00, 0x00, 0x00, 0xBE, 0x91, 0x00, 0x00, 0x00};
    static constexpr uint8_t kLoadSosOldMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    routeSymOrPat2("_psp_bootloader_load_sos_3_1", kLoadSos144Pat, nullptr, sizeof(kLoadSos144Pat), kLoadSosOldPat,
                   kLoadSosOldMask, sizeof(kLoadSosOldPat), reinterpret_cast<mach_vm_address_t>(wrapPspLoadSos),
                   unusedOrig);

    static constexpr uint8_t kSecCaps13Pat[] = {0x55, 0x48, 0x89, 0xE5, 0x8B, 0x87, 0x18, 0x39, 0x00, 0x00};
    routeSymOrPat("_psp_security_feature_caps_set_3_1", kSecCaps13Pat, nullptr, sizeof(kSecCaps13Pat),
                  reinterpret_cast<mach_vm_address_t>(wrapPspSecurityCaps), unusedOrig);

    static constexpr uint8_t kLoadSys144Pat[] = {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x28,
        0x48, 0x89, 0xFB, 0x48, 0xC7, 0x45, 0xC8, 0x00, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xB7, 0x38, 0x0B, 0x00,
        0x00, 0x4C, 0x8B, 0xBF, 0x48, 0x0B, 0x00, 0x00, 0x45, 0x31, 0xE4, 0xBE, 0x91, 0x00, 0x00, 0x00};
    static constexpr uint8_t kLoadSysOldPat[] = {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x49, 0x89,
        0xFC, 0x31, 0xDB, 0x48, 0x89, 0x5D, 0xD0, 0x48, 0x89, 0x5D, 0xC8, 0x48, 0x89, 0x5D, 0xC0, 0x48, 0x89, 0x5D, 0xB8,
        0x4C, 0x8B, 0xB7, 0x00, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xBF, 0x00, 0x00, 0x00, 0x00, 0xBE, 0x91, 0x00, 0x00, 0x00};
    static constexpr uint8_t kLoadSysOldMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    routeSymOrPat2("_psp_bootloader_load_sysdrv_3_1", kLoadSys144Pat, nullptr, sizeof(kLoadSys144Pat), kLoadSysOldPat,
                   kLoadSysOldMask, sizeof(kLoadSysOldPat), reinterpret_cast<mach_vm_address_t>(wrapPspRetOk),
                   unusedOrig);

    static constexpr uint8_t kSetEcc144Pat[] = {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x41,
        0x89, 0xF7, 0x48, 0x89, 0xFB, 0x48, 0xC7, 0x45, 0xD0, 0x00, 0x00, 0x00, 0x00, 0x45, 0x31, 0xF6,
        0xBE, 0xA4, 0x00, 0x00, 0x00};
    static constexpr uint8_t kSetEccOldPat[] = {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x41, 0x89, 0xF7,
        0x49, 0x89, 0xFE, 0x31, 0xDB, 0x48, 0x89, 0x5D, 0xD8, 0x48, 0x89, 0x5D, 0xD0, 0x48, 0x89, 0x5D, 0xC8, 0x48,
        0x89, 0x5D, 0xC0, 0xBE, 0xA4, 0x00, 0x00, 0x00, 0x31, 0xD2, 0xB9, 0x4B, 0x00, 0x00, 0x00};
    routeSymOrPat2("_psp_bootloader_set_ecc_mode_3_1", kSetEcc144Pat, nullptr, sizeof(kSetEcc144Pat), kSetEccOldPat,
                   nullptr, sizeof(kSetEccOldPat), reinterpret_cast<mach_vm_address_t>(wrapPspRetOk), unusedOrig);

    static constexpr uint8_t kReset144Pat[] = {0x55, 0x48, 0x89, 0xE5, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x48, 0xC7,
                                               0x45, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xB8, 0x01, 0x00, 0x00, 0x00};
    static constexpr uint8_t kResetOldPat[] = {0x55, 0x48, 0x89, 0xE5, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x31, 0xC0, 0x48,
                                               0x89, 0x45, 0xF0, 0x48, 0x89, 0x45, 0xE8, 0x48, 0x89, 0x45, 0xE0, 0x48,
                                               0x89, 0x45, 0xD8, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x85, 0xFF};
    routeSymOrPat2("_psp_reset_3_1", kReset144Pat, nullptr, sizeof(kReset144Pat), kResetOldPat, nullptr,
                   sizeof(kResetOldPat), reinterpret_cast<mach_vm_address_t>(wrapPspRetUnsupported), unusedOrig);

    static constexpr uint8_t kCmdKm144Pat[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41,
                                               0x54, 0x53, 0x48, 0x83, 0xEC, 0x18, 0x49, 0x89, 0xCD, 0x49, 0x89,
                                               0xD7, 0x49, 0x89, 0xF4, 0x49, 0x89, 0xFE, 0x48, 0x8D, 0x75, 0xD0};
    static constexpr uint8_t kCmdKmOldPat[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41,
                                               0x54, 0x53, 0x50, 0x49, 0x89, 0xCD, 0x49, 0x89, 0xD7, 0x49, 0x89,
                                               0xF4, 0x48, 0x89, 0xFB, 0x48, 0x8D, 0x75, 0xD0, 0xC7, 0x06, 0x00,
                                               0x00, 0x00, 0x00, 0xE8, 0x00, 0x00, 0x00, 0x00};
    static constexpr uint8_t kCmdKmOldMask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                                0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                                0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                                0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00};
    routeSymOrPat2("_psp_cmd_km_submit", kCmdKm144Pat, nullptr, sizeof(kCmdKm144Pat), kCmdKmOldPat, kCmdKmOldMask,
                   sizeof(kCmdKmOldPat), reinterpret_cast<mach_vm_address_t>(wrapPspCmdKmSubmit), gOrgPspCmdKmSubmit);
    SYSLOG("TurboAPU", "HWLibs: psp_cmd_km_submit route=%d org=0x%llX", gOrgPspCmdKmSubmit != 0 ? 1 : 0,
           static_cast<unsigned long long>(gOrgPspCmdKmSubmit));

    // SMU 10/12 mailbox helpers & smu_init_function_pointer_list
    static constexpr uint8_t kSmuSendPat[] = {0xBE, 0x45, 0x00, 0x00, 0x00, 0x5D, 0xE9};
    if (const auto symSmuSend = patcher.solveSymbol(id, "_smu_9_0_send_message_with_parameter", slide, size);
        symSmuSend != 0) {
        gSmu90SendMsg = reinterpret_cast<decltype(gSmu90SendMsg)>(symSmuSend);
    } else {
        patcher.clearError();
        gSmu90SendMsg = reinterpret_cast<decltype(gSmu90SendMsg)>(
            PatchUtils::solveCallTarget(slide, size, kSmuSendPat, nullptr, sizeof(kSmuSendPat), 6));
    }
    if (const auto waitAddr = patcher.solveSymbol(id, "_smu_cos_wait_for", slide, size); waitAddr != 0) {
        gSmuCosWaitFor = reinterpret_cast<decltype(gSmuCosWaitFor)>(waitAddr);
    } else {
        patcher.clearError();
    }
    if (const auto rAddr = patcher.solveSymbol(id, "_smu_cgs_read_register", slide, size); rAddr != 0) {
        gSmuCgsReadReg = reinterpret_cast<decltype(gSmuCgsReadReg)>(rAddr);
    } else {
        patcher.clearError();
    }
    if (const auto wAddr = patcher.solveSymbol(id, "_smu_cgs_write_register", slide, size); wAddr != 0) {
        gSmuCgsWriteReg = reinterpret_cast<decltype(gSmuCgsWriteReg)>(wAddr);
    } else {
        patcher.clearError();
    }
    if (const auto indAddr = patcher.solveSymbol(id, "_smu_cgs_read_indirect_register", slide, size); indAddr != 0) {
        gSmuCgsReadIndReg = reinterpret_cast<decltype(gSmuCgsReadIndReg)>(indAddr);
    } else {
        patcher.clearError();
    }
    if (const auto updAddr = patcher.solveSymbol(id, "_smu_update_function_pointers", slide, size); updAddr != 0) {
        gFnSmuUpdateFuncPtrs = updAddr;
    } else {
        patcher.clearError();
    }
    SYSLOG("TurboAPU", "SMU: helpers send=%d wait=%d rd=%d wr=%d ind=%d upd=%d", gSmu90SendMsg != nullptr ? 1 : 0,
           gSmuCosWaitFor != nullptr ? 1 : 0, gSmuCgsReadReg != nullptr ? 1 : 0, gSmuCgsWriteReg != nullptr ? 1 : 0,
           gSmuCgsReadIndReg != nullptr ? 1 : 0, gFnSmuUpdateFuncPtrs != 0 ? 1 : 0);

    static constexpr uint8_t kSmuInitPat[]  = {0x49, 0x8B, 0x00, 0x0C, 0x40, 0x8B, 0x00, 0x14, 0xE8};
    static constexpr uint8_t kSmuInitMask[] = {0xFF, 0xFF, 0x00, 0xFF, 0xF0, 0xFF, 0x00, 0xFF, 0xFF};
    if (const auto smuInitTarget = PatchUtils::solveCallTarget(slide, size, kSmuInitPat, kSmuInitMask,
                                                               sizeof(kSmuInitPat), 8);
        smuInitTarget != 0) {
        auto wrapSmuInit = +[](void* ctx, SwIpVersion ipVer) -> uint32_t {
            DBGLOG("TurboAPU", "SMU: init enter (%u.%u.%u)", ipVer.major, ipVer.minor, ipVer.patch);
            const uint32_t ret =
                gOrgSmuInitFuncPtrList != 0
                    ? reinterpret_cast<uint32_t (*)(void*, SwIpVersion)>(gOrgSmuInitFuncPtrList)(ctx, ipVer)
                    : 1U;
            if (ret == 0U || (ipVer.major != 10U && ipVer.major != 12U) || ctx == nullptr) {
                return ret;
            }
            const auto base       = reinterpret_cast<uintptr_t>(ctx);
            const uint16_t smuFlg = *reinterpret_cast<const uint16_t*>(base + 0x2D8U);
            SYSLOG("TurboAPU", "SMU: ctx d2d8=0x%X ppt=%d ext=%d d338=%u orig=%u", smuFlg,
                   (smuFlg & 0x0400U) != 0U ? 1 : 0, (smuFlg & 0x0001U) != 0U ? 1 : 0,
                   *reinterpret_cast<const uint32_t*>(base + 0x338U), ret);
            const bool baseline =
                gFnSmuUpdateFuncPtrs != 0 &&
                reinterpret_cast<uint32_t (*)(void*)>(gFnSmuUpdateFuncPtrs)(ctx) == kCailResultOK;
            SYSLOG("TurboAPU", "SMU: block base=%d", baseline ? 1 : 0);
            if (!baseline) {
                for (const uint32_t off : kSmuDummySlots) {
                    *reinterpret_cast<void**>(base + off) = reinterpret_cast<void*>(wrapPspRetOk);
                }
            }
            *reinterpret_cast<void**>(base + 0x6C0U) = reinterpret_cast<void*>(+[](void* c, void*, void*) -> uint32_t {
                if (c != nullptr) {
                    *reinterpret_cast<bool*>(reinterpret_cast<uintptr_t>(c) + 0x2D0U) = true;
                }
                return kCailResultOK;
            });
            *reinterpret_cast<void**>(base + 0x6C8U) = reinterpret_cast<void*>(
                ipVer.major == 10U ? +[](void* c) -> uint32_t { return smu10PowerUpConfig(c); }
                                   : +[](void* c) -> uint32_t { return smu12InternalHwInit(c); });
            *reinterpret_cast<void**>(base + 0x6D0U) = reinterpret_cast<void*>(wrapPspRetOk);
            *reinterpret_cast<void**>(base + 0x6D8U) = reinterpret_cast<void*>(wrapPspRetOk);
            *reinterpret_cast<void**>(base + 0x6E8U) = reinterpret_cast<void*>(+[](void* c, void* d) -> uint32_t {
                const uint32_t res =
                    d != nullptr
                        ? smuSendMsg(c, kSmuMsgDeviceDriverReset,
                                     *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(d) + 4U))
                        : kCailResultOK;
                __atomic_fetch_add(&gSmuResetCalls, 1U, __ATOMIC_RELAXED);
                __atomic_store_n(&gSmuResetLastRes, res, __ATOMIC_RELAXED);
                if (res == kCailResultOK && activeProfile().dcn == DcnVersion::Dcn21) {
                    (void)smuSendMsg(c, kSmuMsgDisableGfxOff, 0U);
                }
                return res;
            });
            *reinterpret_cast<void**>(base + 0x6F0U) = reinterpret_cast<void*>(
                ipVer.major == 10U ? smu10NotifyEvent : smu12NotifyEvent);
            *reinterpret_cast<void**>(base + 0x708U) = reinterpret_cast<void*>(smuFullscreenEvent);
            *reinterpret_cast<void**>(base + 0x7A8U) = reinterpret_cast<void*>(+[](void* c, void* consts) -> uint32_t {
                if (consts == nullptr) {
                    return kCailResultInvalidParameters;
                }
                if (gSmu90SendMsg != nullptr && gSmu90SendMsg(c, kSmuMsgGetSmuVersion, 0U) == kCailResultOK &&
                    gSmuCgsReadReg != nullptr) {
                    *reinterpret_cast<uint32_t*>(consts) = gSmuCgsReadReg(c, kMp1SmnC2pMsg82, 0U, kCailHwBlockMp1, 0U);
                }
                return kCailResultOK;
            });
            SYSLOG("TurboAPU", "HWLibs: hooked SMU %u.%u.%u", ipVer.major, ipVer.minor, ipVer.patch);
            return kCailResultOK;
        };
        gOrgSmuInitFuncPtrList = patcher.routeFunction(smuInitTarget, reinterpret_cast<mach_vm_address_t>(wrapSmuInit),
                                                       true, true);
        patcher.clearError();
    }

    // GC 9.x, SDMA 4.1, and DMCU firmware constants routes
    static constexpr uint8_t kGcSetFwPat[]  = {0x14, 0x4C, 0x89, 0xF1, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x80, 0xC0};
    static constexpr uint8_t kGcSetFwMask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xF0, 0xF0};
    mach_vm_address_t gcTarget = patcher.solveSymbol(id, "_gc_set_fw_entry_info", slide, size);
    if (gcTarget == 0) {
        patcher.clearError();
        gcTarget = PatchUtils::solveCallTarget(slide, size, kGcSetFwPat, kGcSetFwMask, sizeof(kGcSetFwPat), 4);
    }
    if (gcTarget != 0) {
        auto wrapGcSetFw = +[](void* ctx, SwIpVersion ipVer, void* initData) -> uint32_t {
            DBGLOG("TurboAPU", "GC: set fw enter");
            if (ipVer.major != 9U || (ipVer.minor != 1U && ipVer.minor != 2U && ipVer.minor != 3U)) {
                return gOrgGcSetFwEntryInfo != 0
                           ? reinterpret_cast<uint32_t (*)(void*, SwIpVersion, void*)>(gOrgGcSetFwEntryInfo)(
                                 ctx, ipVer, initData)
                           : 1U;
            }
            static GcFirmwareConstant gGcDescs[12] {};
            static char gGcVers[12][16] {};
            auto fillGcDesc = [&](size_t slot, FirmwareRole role, uint32_t featVer, uint32_t jtOff, uint32_t jtSz,
                                  uint32_t f10, uint32_t f14) -> const GcFirmwareConstant* {
                size_t sz          = 0;
                const uint8_t* raw = FirmwareStore::getFirmwareForRole(activeProfile(), role, sz);
                Gfx9UcodeHeader hdr {};
                if (!parseFirmwareHeader(raw, sz, hdr) || hdr.ucodeSizeBytes == 0U) {
                    return nullptr;
                }
                snprintf(gGcVers[slot], sizeof(gGcVers[slot]), "#%u", hdr.ucodeVersion);
                gGcDescs[slot] = {gGcVers[slot], featVer, hdr.ucodeSizeBytes, jtOff, jtSz, f10, f14,
                                  raw + hdr.ucodeArrayOffsetBytes, 0U, 0U, 0U, 0U};
                return &gGcDescs[slot];
            };
            auto fillSliceDesc = [&](size_t slot, const uint8_t* ptr, uint32_t usz, uint32_t featVer, uint32_t jtOff,
                                     uint32_t jtSz, const char* ver) -> const GcFirmwareConstant* {
                if (ptr == nullptr || usz == 0U) {
                    return nullptr;
                }
                snprintf(gGcVers[slot], sizeof(gGcVers[slot]), "%s", ver);
                gGcDescs[slot] = {gGcVers[slot], featVer, usz, jtOff, jtSz, 1U, 0U, ptr, 0U, 0U, 0U, 0U};
                return &gGcDescs[slot];
            };
            auto* fwInfo  = reinterpret_cast<GcFirmwareInfo*>(reinterpret_cast<uintptr_t>(ctx) + 0x340U);
            fwInfo->count = 0U;
            for (size_t i = 0U; i < kGcFwTypeCount; ++i) {
                fwInfo->entry[i]  = nullptr;
                fwInfo->handle[i] = nullptr;
            }
            auto addGc = [&](uint32_t idIdx, const GcFirmwareConstant* desc) {
                if (desc == nullptr || idIdx >= kGcFwTypeCount) {
                    return;
                }
                OSObject* h         = OSBoolean::withBoolean(false);
                fwInfo->entry[idIdx] = desc;
                fwInfo->handle[idIdx] = h;
                reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(ctx) + 0x18U)[idIdx] = h;
                fwInfo->count += 1U;
            };
            size_t rlcSz = 0;
            if (const uint8_t* rlcRaw = FirmwareStore::getFirmwareForRole(activeProfile(), FirmwareRole::Rlc, rlcSz);
                rlcRaw != nullptr) {
                RlcV21Slices rlcSlices {};
                if (parseRlcV21Slices(rlcRaw, rlcSz, rlcSlices)) {
                    if (rlcSlices.cntlSz > 0U) {
                        addGc(0U, fillSliceDesc(5U, rlcRaw + rlcSlices.cntlOff, rlcSlices.cntlSz, 1U, 0U, 0U, "#1"));
                    }
                    if (rlcSlices.gpmSz > 0U) {
                        addGc(1U, fillSliceDesc(6U, rlcRaw + rlcSlices.gpmOff, rlcSlices.gpmSz, 1U, 0U, 0U, "#1"));
                    }
                    if (rlcSlices.srmSz > 0U) {
                        addGc(2U, fillSliceDesc(7U, rlcRaw + rlcSlices.srmOff, rlcSlices.srmSz, 1U, 0U, 0U, "#1"));
                    }
                } else {
                    SYSLOG("TurboAPU", "HWLibs: unexpected RLC header version/size (bytes=%zu)", rlcSz);
                }
            }
            addGc(3U, fillGcDesc(0U, FirmwareRole::Rlc, 1U, 0x1000U, 0U, 1U, 0U));
            addGc(4U, fillGcDesc(1U, FirmwareRole::Me, 0x36U, 0x1000U, 0x60U, 1U, 0U));
            addGc(5U, fillGcDesc(2U, FirmwareRole::Ce, 0x36U, 0x800U, 0x60U, 1U, 0U));
            addGc(6U, fillGcDesc(3U, FirmwareRole::Pfp, 0x36U, 0x1400U, 0x60U, 1U, 0U));
            addGc(7U, fillGcDesc(4U, FirmwareRole::Mec, 0x36U, 0U, 0U, 0U, 0U));
            size_t mecSz = 0;
            if (const uint8_t* mecRaw = FirmwareStore::getFirmwareForRole(activeProfile(), FirmwareRole::Mec, mecSz);
                mecRaw != nullptr) {
                MecV1JumpTable mecJt {};
                if (parseMecV1JumpTable(mecRaw, mecSz, mecJt)) {
                    if (mecJt.jtOffsetBytes > 0U && mecJt.jtOffsetBytes < gGcDescs[4U].romSize) {
                        gGcDescs[4U].romSize = mecJt.jtOffsetBytes;
                    }
                    if (mecJt.jtSizeBytes > 0U) {
                        const auto* jtDesc = fillSliceDesc(
                            8U, mecRaw + mecJt.ucodeOffsetBytes + mecJt.jtOffsetBytes, mecJt.jtSizeBytes, 0x36U,
                            0x10000U, 0U, "#480");
                        addGc(9U, jtDesc);
                        if (ipVer.minor != 3U) {
                            addGc(10U, jtDesc);
                        }
                    }
                } else {
                    SYSLOG("TurboAPU", "HWLibs: unexpected MEC header version/size (bytes=%zu)", mecSz);
                }
            }
            auto* entries  = reinterpret_cast<GcFirmwareEntry*>(reinterpret_cast<uintptr_t>(initData) + 0x18U);
            uint32_t swIdx = 0U;
            for (uint32_t i = 0U; i < kGcFwTypeCount; ++i) {
                if (fwInfo->entry[i] == nullptr) {
                    continue;
                }
                entries[swIdx].valid      = true;
                entries[swIdx].id         = i;
                entries[swIdx].rom        = fwInfo->entry[i]->rom;
                entries[swIdx].romSize    = fwInfo->entry[i]->romSize;
                entries[swIdx].handle     = fwInfo->handle[i];
                entries[swIdx].payloadOff = (i == 7U || i == 8U) ? 0x1000U : 0U;
                entries[swIdx].version    = static_cast<uint32_t>(strtoul(fwInfo->entry[i]->version + 1, nullptr, 10));
                entries[swIdx].field24    = fwInfo->entry[i]->field8;
                ++swIdx;
            }
            *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(initData) + 0x10U) = swIdx;

            static constexpr uint32_t kGcRequired[] = {0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 9U};
            uint32_t missing                        = 0U;
            for (const uint32_t idx : kGcRequired) {
                if (fwInfo->entry[idx] == nullptr) {
                    ++missing;
                }
            }
            SYSLOG("TurboAPU", "GC: table n=%u entries=%u missing=%u", fwInfo->count, swIdx, missing);
            return 0U;
        };
        gOrgGcSetFwEntryInfo = patcher.routeFunction(gcTarget, reinterpret_cast<mach_vm_address_t>(wrapGcSetFw),
                                                     true, true);
        patcher.clearError();
    }

    if (const auto srAddr = patcher.solveSymbol(id, "_sdma_cgs_read_register", slide, size); srAddr != 0) {
        gSdmaCgsReadReg = reinterpret_cast<decltype(gSdmaCgsReadReg)>(srAddr);
    } else {
        patcher.clearError();
    }
    if (const auto swAddr = patcher.solveSymbol(id, "_sdma_cgs_write_register", slide, size); swAddr != 0) {
        gSdmaCgsWriteReg = reinterpret_cast<decltype(gSdmaCgsWriteReg)>(swAddr);
    } else {
        patcher.clearError();
    }

    static constexpr uint8_t kSdmaInitPat[]  = {0x44, 0x89, 0x00, 0x44, 0x89, 0x00, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x48,
                                                0x8B, 0x00, 0x00, 0x85};
    static constexpr uint8_t kSdmaInitMask[] = {0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF,
                                                0xFF, 0x00, 0x00, 0xFF};
    mach_vm_address_t sdmaTarget = patcher.solveSymbol(id, "_sdma_init_function_pointer_list", slide, size);
    if (sdmaTarget == 0) {
        patcher.clearError();
        sdmaTarget = PatchUtils::solveCallTarget(slide, size, kSdmaInitPat, kSdmaInitMask, sizeof(kSdmaInitPat), 6);
    }
    if (sdmaTarget != 0) {
        auto wrapSdmaInit = +[](void* ctx, uint32_t major, uint32_t minor, uint32_t patch) -> uint32_t {
            DBGLOG("TurboAPU", "SDMA: init enter");
            if (major != 4U || minor != 1U) {
                return gOrgSdmaInitFuncPtrList != 0
                           ? reinterpret_cast<uint32_t (*)(void*, uint32_t, uint32_t, uint32_t)>(
                                 gOrgSdmaInitFuncPtrList)(ctx, major, minor, patch)
                           : 1U;
            }
            static SdmaFirmwareConstant gSdmaDesc {};
            auto getSdmaConsts = +[](void*, const SdmaFirmwareConstant** out) -> bool {
                size_t sz          = 0;
                const uint8_t* raw = FirmwareStore::getFirmwareForRole(activeProfile(), FirmwareRole::Sdma, sz);
                Gfx9UcodeHeader hdr {};
                if (!parseFirmwareHeader(raw, sz, hdr) || hdr.ucodeSizeBytes == 0U) {
                    return false;
                }
                gSdmaDesc = {"40", hdr.ucodeSizeBytes, raw + hdr.ucodeArrayOffsetBytes, 0x29U, 0U, 0U};
                *out      = &gSdmaDesc;
                return true;
            };
            const auto base                        = reinterpret_cast<uintptr_t>(ctx);
            *reinterpret_cast<void**>(base + 0x2C8U) = reinterpret_cast<void*>(getSdmaConsts);
            if (patch == 2U && gSdmaCgsReadReg != nullptr && gSdmaCgsWriteReg != nullptr) {
                *reinterpret_cast<void**>(base + 0x2F0U) = reinterpret_cast<void*>(+[](void* c) -> bool {
                    const uint32_t cur = gSdmaCgsReadReg(c, kSdma0F32Cntl, 0U, kCailHwBlockSdma0);
                    gSdmaCgsWriteReg(c, kSdma0F32Cntl, 0U, cur & ~kSdma0F32CntlHalt, kCailHwBlockSdma0);
                    return true;
                });
            }
            return 0U;
        };
        gOrgSdmaInitFuncPtrList = patcher.routeFunction(sdmaTarget, reinterpret_cast<mach_vm_address_t>(wrapSdmaInit),
                                                        true, true);
        patcher.clearError();
    }

    // DMCU firmware constants: DCN 1.0 and DCN 2.1 keep independent originals
    PatchUtils::routeSymbolSafe(patcher, id, "_dmcu_get_dcn1_fw_constants",
                                reinterpret_cast<mach_vm_address_t>(wrapDmcuDcn1Fw), gOrgDmcuDcn1Fw, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_dmcu_get_dcn21_fw_constants",
                                reinterpret_cast<mach_vm_address_t>(wrapDmcuDcn21Fw), gOrgDmcuDcn21Fw, slide, size);
    if (gOrgDmcuDcn1Fw == 0 || gOrgDmcuDcn21Fw == 0) {
        static constexpr uint8_t kDmcuBranchPat[] = {0x8D, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x83, 0xF8,
                                                     0x02, 0x0F, 0x82, 0x00, 0x00, 0x00, 0x00};
        static constexpr uint8_t kDmcuBranchMask[] = {0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                                      0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00};
        size_t dmcuOff = 0;
        if (KernelPatcher::findPattern(kDmcuBranchPat, kDmcuBranchMask, sizeof(kDmcuBranchPat),
                                       reinterpret_cast<const void*>(slide), size, &dmcuOff)) {
            const mach_vm_address_t match = slide + dmcuOff;
            const mach_vm_address_t end   = slide + size;
            auto solveDmcuCall = [&](mach_vm_address_t probe) -> mach_vm_address_t {
                for (size_t i = 0; i < 2; ++i) {
                    const mach_vm_address_t p = probe + i;
                    if (p + 13U > end) {
                        break;
                    }
                    const auto* b = reinterpret_cast<const uint8_t*>(p);
                    if (b[0] == 0xE8U && b[5] == 0x84U && b[6] == 0xC0U && b[7] == 0x0FU && b[8] == 0x84U) {
                        int32_t rel = 0;
                        memcpy(&rel, b + 1, sizeof(rel));
                        return p + 5U + static_cast<int64_t>(rel);
                    }
                }
                return 0;
            };
            int32_t jbRel = 0;
            memcpy(&jbRel, reinterpret_cast<const void*>(match + 0x9U + 2U), sizeof(jbRel));
            const mach_vm_address_t branch = match + 0x9U + 6U + static_cast<int64_t>(jbRel);
            if (gOrgDmcuDcn1Fw == 0) {
                if (const auto addr = solveDmcuCall(branch + 0x24U); addr != 0) {
                    gOrgDmcuDcn1Fw = patcher.routeFunction(addr, reinterpret_cast<mach_vm_address_t>(wrapDmcuDcn1Fw),
                                                           true, true);
                    patcher.clearError();
                }
            }
            if (gOrgDmcuDcn21Fw == 0) {
                if (const auto addr = solveDmcuCall(match + 0x4CU); addr != 0) {
                    gOrgDmcuDcn21Fw = patcher.routeFunction(addr, reinterpret_cast<mach_vm_address_t>(wrapDmcuDcn21Fw),
                                                            true, true);
                    patcher.clearError();
                }
            }
        }
    }
    SYSLOG("TurboAPU", "DMCU: route dcn1=%d dcn21=%d", gOrgDmcuDcn1Fw != 0 ? 1 : 0, gOrgDmcuDcn21Fw != 0 ? 1 : 0);

    PatchUtils::routeSymbolSafe(patcher, id, "__ZN20AMDFirmwareDirectory11getFirmwareE16_AMD_DEVICE_TYPEPKc",
                                reinterpret_cast<mach_vm_address_t>(wrapGetFirmware), gOrgGetFirmware, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_ttlDevIsVega10Device",
                                reinterpret_cast<mach_vm_address_t>(wrapTtlIsVega10), gOrgTtlIsVega10, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_DevGetHwIpDiscoveryInfoWorkaroundVega10",
                                reinterpret_cast<mach_vm_address_t>(wrapIpDiscoveryVega10), gOrgIpDiscoveryVega10,
                                slide, size);

    static constexpr uint8_t kTtlInitPat[] = {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x40,
        0x48, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x00, 0x48, 0x89, 0x45, 0xD8,
        0x45, 0x31, 0xF6, 0x80, 0xBF, 0xA0, 0x05, 0x00, 0x00, 0x00};
    static constexpr uint8_t kTtlInitMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static constexpr uint8_t kTtlInit13Pat[] = {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48,
        0x83, 0xEC, 0x38, 0x48, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x00, 0x48,
        0x89, 0x45, 0xD0, 0x45, 0x31, 0xF6, 0x80, 0xBF, 0xA0, 0x05, 0x00, 0x00, 0x00};
    static constexpr uint8_t kTtlInit13Mask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    mach_vm_address_t ttlAddr = PatchUtils::solveSymbolOrPattern(
        patcher, id, "__ZN14AmdTtlServices10initializeEP30_TtlLibraryInitializationInput", slide, size,
        kTtlInitPat, kTtlInitMask, sizeof(kTtlInitPat));
    if (ttlAddr == 0) {
        ttlAddr = PatchUtils::solveSymbolOrPattern(
            patcher, id, "__ZN14AmdTtlServices10initializeEP30_TtlLibraryInitializationInput", slide, size,
            kTtlInit13Pat, kTtlInit13Mask, sizeof(kTtlInit13Pat));
    }
    if (ttlAddr != 0) {
        gOrgTtlServicesInit =
            patcher.routeFunction(ttlAddr, reinterpret_cast<mach_vm_address_t>(wrapTtlServicesInit), true, true);
        patcher.clearError();
    }
    SYSLOG("TurboAPU", "TTL: init route=%d", gOrgTtlServicesInit != 0 ? 1 : 0);
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN14AmdTtlServices10initializeEv",
                                reinterpret_cast<mach_vm_address_t>(wrapTtlServicesInitVoid),
                                gOrgTtlServicesInitVoid, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_ttl_initialize",
                                reinterpret_cast<mach_vm_address_t>(wrapTtlCoreInit), gOrgTtlCoreInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_ttl_sw_init",
                                reinterpret_cast<mach_vm_address_t>(wrapTtlSwInit), gOrgTtlSwInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_ttl_hw_init",
                                reinterpret_cast<mach_vm_address_t>(wrapTtlHwInit), gOrgTtlHwInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_psp_sw_init",
                                reinterpret_cast<mach_vm_address_t>(wrapIpInit3<&gOrgPspSwInit, &gPspSwRet>),
                                gOrgPspSwInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_psp_hw_init",
                                reinterpret_cast<mach_vm_address_t>(wrapIpInit3<&gOrgPspHwInit, &gPspHwRet>),
                                gOrgPspHwInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_psp_ring_create",
                                reinterpret_cast<mach_vm_address_t>(wrapPspRingCreate), gOrgPspRingCreate, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_psp_tmr_load",
                                reinterpret_cast<mach_vm_address_t>(wrapPspUnary<&gOrgPspTmrLoad, &gPspTmrRet>),
                                gOrgPspTmrLoad, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_psp_dtm_init",
                                reinterpret_cast<mach_vm_address_t>(wrapPspUnary<&gOrgPspDtmInit, &gPspDtmRet>),
                                gOrgPspDtmInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_psp_np_fw_load",
                                reinterpret_cast<mach_vm_address_t>(wrapPspUnary<&gOrgPspNpFwLoad, &gPspNpRet>),
                                gOrgPspNpFwLoad, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_smu_sw_init",
                                reinterpret_cast<mach_vm_address_t>(wrapIpInit3<&gOrgSmuSwInit, &gSmuSwRet>),
                                gOrgSmuSwInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_smu_hw_init",
                                reinterpret_cast<mach_vm_address_t>(wrapIpInit3<&gOrgSmuHwInit, &gSmuHwRet>),
                                gOrgSmuHwInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_gc_sw_init",
                                reinterpret_cast<mach_vm_address_t>(wrapIpInit3<&gOrgGcSwInit, &gGcSwRet>),
                                gOrgGcSwInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_gc_hw_init",
                                reinterpret_cast<mach_vm_address_t>(wrapIpInit3<&gOrgGcHwInit, &gGcHwRet>),
                                gOrgGcHwInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_sdma_sw_init",
                                reinterpret_cast<mach_vm_address_t>(wrapIpInit3<&gOrgSdmaSwInit, &gSdmaSwRet>),
                                gOrgSdmaSwInit, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "_sdma_hw_init",
                                reinterpret_cast<mach_vm_address_t>(wrapIpInit3<&gOrgSdmaHwInit, &gSdmaHwRet>),
                                gOrgSdmaHwInit, slide, size);
}

void HwLibsPatcher::publishDiagnostics(IORegistryEntry* target) {
    publishSubsystemDiagnostic(target, "turboapu-sub-hwlibs", gHwLibsStatus);
}

const SubsystemStatus& HwLibsPatcher::status() {
    return gHwLibsStatus;
}

} // namespace TurboAPU::VegaGfx9
