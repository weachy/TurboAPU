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
#include <Backends/VegaGfx9/HwLibsTables.hpp>
#include <Backends/VegaGfx9/X5000MemoryFallback.hpp>
#include <Backends/VegaGfx9/VegaRegs.hpp>
#include <Core/Config.hpp>
#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <Subsystems/Media/VcnMediaController.hpp>
#include <libkern/c++/OSMetaClass.h>
#include <mach/i386/vm_param.h>

namespace TurboAPU::VegaGfx9 {

namespace {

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
mach_vm_address_t gOrgPopulateFirmwareDirectory   = 0;
mach_vm_address_t gOrgInitializeFamilyType        = 0;
mach_vm_address_t gOrgInitializeGFXEngine         = 0;
mach_vm_address_t gOrgInitializeVmHardware        = 0;
mach_vm_address_t gOrgInitializeMicroEngine       = 0;
mach_vm_address_t gOrgStartME                     = 0;
mach_vm_address_t gOrgVega10Workarounds           = 0;
mach_vm_address_t gFnCreateFirmware               = 0;
mach_vm_address_t gFnPutFirmware                  = 0;
mach_vm_address_t gOrgGetFirmware                 = 0;
mach_vm_address_t gOrgTtlIsVega10                 = 0;
mach_vm_address_t gOrgIpDiscoveryVega10           = 0;
mach_vm_address_t gOrgGetHWChannel                = 0;
mach_vm_address_t gOrgGfx9SetupCaps               = 0;
mach_vm_address_t gOrgAdjustVRAMAddress           = 0;
mach_vm_address_t gOrgAllocateLargeBlocks         = 0;
mach_vm_address_t gOrgHwlConvertChipFamily        = 0;
mach_vm_address_t gOrgObtainAccelChannelGroup     = 0;
mach_vm_address_t gOrgRTHardwareDidStart          = 0;
mach_vm_address_t gOrgSwsAdvance                  = 0;
mach_vm_address_t gOrgProcessTransactionInterrupt = 0;
uint32_t gGfxOffSupportedOffset                   = 0x206B8U;
uint32_t gVega10WorkaroundFlagOffset              = 0U;
uint8_t gVega10FlagBefore                         = 0xFFU;
uint8_t gVega10FlagAfter                          = 0xFFU;
uint32_t gSmuResetCalls                           = 0U;
uint32_t gSmuResetLastRes                         = 0xFFFFFFFFU;
// AMDRTHardware::hardwareDidStart returns void on macOS 13-26 (byte-for-byte
// identical bodies in macOS KC samples 13.6.7/14.3/14.8.9/15.8.1/26.7.1:
// the body tests the very field we clear and tail-calls the channel update, so
// the incoming AL/RAX carry no verdict). Reading it as a bool and gating the
// clear on it would silently depend on a register the callee never defined.
bool gRTHardwareDidStartRan                       = false;
bool gGfxOffRouted                                = false;
uint8_t gRTHardwareDidStartBefore                  = 0xFFU;
uint8_t gRTHardwareDidStartAfter                   = 0xFFU;
// GFX9-side validation of the same capability byte (AMDGFX9Hardware::hardwareDidStart).
uint32_t gGfx9HwInitObjId                  = 0;
mach_vm_address_t gOrgGfx9DidStart         = 0;
mach_vm_address_t gOrgRtIsGfxOffEnabled    = 0;
uint32_t gGfx9DidStartRan                  = 0;
uint32_t gGfx9DidStartBefore               = 0xFFU;
uint32_t gGfx9DidStartAfter                = 0xFFU;
uint32_t gGfx9GfxOffEnabled                = 0xFFU;
mach_vm_address_t gOrgPspCmdKmSubmit              = 0;
mach_vm_address_t gOrgSmuInitFuncPtrList          = 0;
// Apple's own "fill every SMU slot with a kCAILResultOK dummy" helper. It is
// not routed, only resolved, so the SMU 12 rebuild can start from a complete
// Apple-authored baseline instead of leaving most slots NULL.
mach_vm_address_t gFnSmuUpdateFuncPtrs            = 0;
mach_vm_address_t gOrgGcSetFwEntryInfo            = 0;
mach_vm_address_t gOrgSdmaInitFuncPtrList         = 0;
// _dmcu_get_dcn1_fw_constants has three call sites (two of them inside
// _dmcu_backdoor_load_fw), so the two DMCU routes must keep separate originals;
// sharing one slot would make one wrapper re-enter the other.
mach_vm_address_t gOrgDmcuDcn1Fw                  = 0;
mach_vm_address_t gOrgDmcuDcn21Fw                 = 0;
uint32_t (*gSmu90SendMsg)(void*, uint32_t, uint32_t)                         = nullptr;
uint32_t (*gSmuCosWaitFor)(void*, bool (*)(void*), void*, uint32_t)          = nullptr;
uint32_t (*gSmuCgsReadReg)(void*, uint32_t, uint32_t, uint32_t, uint32_t)    = nullptr;
void (*gSmuCgsWriteReg)(void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) = nullptr;
uint32_t (*gSmuCgsReadIndReg)(void*, uint32_t, uint32_t)                     = nullptr;
uint32_t (*gSdmaCgsReadReg)(void*, uint32_t, uint32_t, uint32_t)             = nullptr;
void (*gSdmaCgsWriteReg)(void*, uint32_t, uint32_t, uint32_t, uint32_t)      = nullptr;
const OSMetaClass* gPm4EngineMC                   = nullptr;
const OSMetaClass* gSdmaEngineMC                  = nullptr;

// Single source of truth: Controller owns the resolved HardwareProfile.
// This alias is a read-only accessor, not a per-TU copy.
const HardwareProfile& activeProfile() { return Controller::singleton().profile(); }

SubsystemStatus gAccelStatus {"AccelX5000", SubsystemHealth::Uninitialized, "none", 0, 0};
SubsystemStatus gHwLibsStatus {"HWLibsX5000", SubsystemHealth::Uninitialized, "none", 0, 0};

uint32_t wrapPspIsSosRunning(void* ctx) {
    (void)ctx;
    return 1U; // kCAILResultInvalidParameters -> triggers psp_bootloader_load_sos_3_1
}

uint32_t wrapPspLoadSos(void* ctx) {
    if (ctx != nullptr) {
        const auto& pci = Controller::singleton().pci();
        const auto base = reinterpret_cast<uintptr_t>(ctx);
        *reinterpret_cast<uint32_t*>(base + 0x391CU) = pci.readReg32(kMp0Base0 + kMp0SmnC2pMsg100);
        const uint32_t tos = pci.readReg32(kMp0Base0 + kMp0SmnC2pMsg58);
        *reinterpret_cast<uint32_t*>(base + 0x3920U) = tos;
        *reinterpret_cast<uint32_t*>(base + 0x3924U) = tos;
    }
    return 0U;
}

uint32_t wrapPspSecurityCaps(void* ctx) {
    if (ctx != nullptr) {
        const auto base = reinterpret_cast<uintptr_t>(ctx);
        auto* caps = reinterpret_cast<uint32_t*>(base + 0x3918U);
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

uint32_t gPspCmdCnt  = 0;
uint32_t gPspFailCmd = 0xFFU;
uint32_t gPspFailFw  = 0xFFU;
uint32_t gPspFailSz  = 0;
uint32_t gPspFailRes = 0xFFFFFFFFU;

uint32_t wrapPspCmdKmSubmit(void* ctx, void* cmd, void* outData, void* outResponse) {
    const bool bypass = Config::current().disablePspPayloadReplacement;
    __atomic_fetch_add(&gPspCmdCnt, 1U, __ATOMIC_RELAXED);

    if (ctx != nullptr && cmd != nullptr) {
        const uint32_t pspCmd = *reinterpret_cast<const uint32_t*>(cmd);
        const uint32_t fwId   = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(cmd) + 4U);
        auto* dataSize        = reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(cmd) + 0x0CU);
        const uint32_t inSize = dataSize != nullptr ? *dataSize : 0U;
        auto* data            = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(ctx) + 0xB48U);

        if (pspCmd == 4U) { // LOAD_ASD
            const uint32_t logIndex = nextPspLogIndex();
            size_t sz               = 0;
            const uint8_t* fw  = FirmwareStore::getFirmwareForRole(activeProfile(), FirmwareRole::Asd, sz);
            const char* fwName = FirmwareStore::firmwareNameForRole(activeProfile(), FirmwareRole::Asd);
            Gfx9UcodeHeader asdHdr {};
            const bool hdrOk   = parseFirmwareHeader(fw, sz, asdHdr);
            const size_t off   = hdrOk ? asdHdr.ucodeArrayOffsetBytes : 0U;
            const size_t payload = hdrOk ? asdHdr.ucodeSizeBytes : 0U;
            uint32_t hdr0      = 0U;
            uint32_t hdr1      = 0U;
            if (hdrOk && payload >= 24U) {
                // PSP payload header: 16 zero bytes, "$PS1" magic at +0x10, version/size at +0x14.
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
        } else if (pspCmd == 1U) { // LOAD_TA
            const uint32_t logIndex = nextPspLogIndex();
            char safeName[24]       {};
            if (data != nullptr) {
                copyPrintableName(reinterpret_cast<const char*>(data) + 0x8DBU, safeName, sizeof(safeName));
            }

            size_t sz                 = 0;
            const uint8_t* fw         = FirmwareStore::getFirmwareForRole(activeProfile(), FirmwareRole::Ta, sz);
            const char* fwName        = FirmwareStore::firmwareNameForRole(activeProfile(), FirmwareRole::Ta);
            const bool isHdcp         = safeName[0] != '\0' && strncmp(safeName, "AMD HDCP Application", 20) == 0;
            const bool isDtm          = safeName[0] != '\0' && strncmp(safeName, "AMD DTM Application", 19) == 0;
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
            const uint32_t sliceSz = taSlice.sizeBytes;

            if (logIndex < 16U) {
                DBGLOG("TurboAPU",
                       "PSP[%u] LOAD_TA fw=%u in=%u name=%s src=%s off=%u sz=%u repl=%d bypass=%d",
                       logIndex, fwId, inSize, safeName, fwName != nullptr ? fwName : "none", taSlice.offsetBytes,
                       sliceSz, replaced ? 1 : 0, bypass ? 1 : 0);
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

// ---------------------------------------------------------------------------
// SMU 12 (Renoir / Lucienne / Cezanne / Barcelo, _smu_get_hw_version -> 0xD)
//
// _smu_init_function_pointer_list zeroes ctx+0x6C0 .. +0x7B0 (0xF0 bytes) and
// then dispatches on the hw version, but its jump table only covers 0..0xA.
// 12.0.1 maps to 0xD, so Apple asserts and returns 2 while the block stays
// empty. These helpers rebuild the block with reference SMU12 semantics.
// ---------------------------------------------------------------------------

// Slots that Apple's own _smu_update_function_pointers fills with _dummy_smu_*.
// Every one of those dummies is literally `return kCAILResultOK`, so installing
// a plain OK stub is behaviourally identical. This matters on macOS 13/14,
// where the HWLibs local symbols are stripped and the Apple helper cannot be
// resolved at all.
constexpr uint32_t kSmuDummySlots[] = {
    0x6C8U, 0x6D8U, 0x6F0U, 0x700U, 0x708U, 0x710U, 0x718U, 0x720U, 0x728U, 0x730U,
    0x738U, 0x740U, 0x748U, 0x750U, 0x758U, 0x760U, 0x768U, 0x770U, 0x780U,
};

uint32_t smuSendMsg(void* ctx, uint32_t msg, uint32_t param) {
    // A missing mailbox helper must not turn into a hard failure here: the SMU
    // is already running when the BIOS handed the GPU over, so treat the
    // absence as "nothing to send" rather than as an error.
    return gSmu90SendMsg != nullptr ? gSmu90SendMsg(ctx, msg, param) : kCailResultOK;
}

bool smu12FwLoaded(void* ctx) {
    if (gSmuCgsReadReg == nullptr) {
        // Without a register accessor we cannot tell, and blocking power-up on
        // an unobservable condition is worse than proceeding.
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
    // Bounded fallback: one MMIO read costs roughly a microsecond, so the same
    // 2000 unit budget still lands close to the intended 2 ms ceiling.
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
        uint32_t gfxclk = 0U;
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
    // Reference SMU12 waits for MP1_FIRMWARE_FLAGS before touching the mailbox.
    // A timeout is logged but deliberately not propagated: propagating it would
    // add a brand new failure exit to _smu_sw_init / _smu_hw_init, while the
    // PowerUp messages below are harmless no-ops when the SMU is already up.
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

uint32_t smu10NotifyEvent(void* ctx, void* input) {
    if (input == nullptr) {
        return kCailResultOK;
    }
    const uint32_t eventArg = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(input) + 4U);
    if (eventArg >= kSmuEventCount) {
        return kCailResultInvalidParameters;
    }
    if (eventArg == kSmuEventPowerUp || eventArg == 4U || eventArg == 8U ||
        eventArg == kSmuEventReinitialise) {
        return smu10PowerUpConfig(ctx);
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
    if (eventArg == kSmuEventPowerUp || eventArg == 4U || eventArg == 8U ||
        eventArg == kSmuEventReinitialise) {
        const uint32_t res = smu12PowerUpConfig(ctx);
        smu12ApplyPerfPolicy(ctx);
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

void wrapPopulateFirmwareDirectory(void* self) {
    if (gOrgPopulateFirmwareDirectory != 0) {
        reinterpret_cast<void (*)(void*)>(gOrgPopulateFirmwareDirectory)(self);
    }
    if (self != nullptr && gFnCreateFirmware != 0 && gFnPutFirmware != 0) {
        void* fwDir = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(self) + 0xB0U);
        auto regFw  = [&](const char* blobName, const char* amdName, uint32_t ver) {
            size_t sz = 0;
            const uint8_t* raw = FirmwareStore::findEmbedded(blobName, sz);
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
    DBGLOG("TurboAPU", "AccelX5000: populateFirmwareDirectory completed (fw=%u/%u)", fwReady.presentCount,
           fwReady.requiredCount);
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
    return X5000Memory::allocateLargeBlocksFallback(self, elem, size, align, minBlockSize, orig, opType, onlyNonVisible);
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
                    SYSLOG("TurboAPU", "AccelX5000: invalid header for AMDFirmware '%s' (size=%zu)", name, sz);
                    return nullptr;
                }
                payloadOff  = hdr.ucodeArrayOffsetBytes;
                payloadSize = hdr.ucodeSizeBytes;
            }
            void* created = reinterpret_cast<void* (*)(const uint8_t*, uint32_t, uint32_t, const char*)>(gFnCreateFirmware)(
                fw + payloadOff, payloadSize, 0, name);
            if (created != nullptr) {
                DBGLOG("TurboAPU", "AccelX5000: supplied AMDFirmware '%s' (%u bytes, off=%u)", name, payloadSize,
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
    DBGLOG("TurboAPU", "AccelX5000: DevGetHwIpDiscoveryInfoWorkaroundVega10 completed (res=%u)", res);
    return res;
}

// --- DMCU firmware-constants routes ---------------------------------------
//
// Both DMCU routes are reached only from _dmcu_backdoor_load_fw, which memsets the
// 0x90-byte DmcuFirmwareInfo and then *forces* ctx->dmcuEnablePSPFWLoad to 1
// immediately before the call. The "== 2 => PSP already loaded it" short circuit
// inside Apple's implementation is therefore unreachable from its only call site,
// so the previous unconditional `return true` was handing the driver an empty
// table without saying so. Apple owns the ERAM/ISR blob table (indexed by ABM
// level), so the original is consulted first and an empty but well-formed table is
// only synthesised when the route is missing.
//
// The decision deliberately does not depend on a version-gated offset: both
// candidate slot pairs are logged instead, which keeps macOS 13.0-13.4 (pre-shift
// layout) and 13.5+ (current layout) equally safe and surfaces any future drift.
constexpr uint32_t kDmcuCtxEnablePspNew = 0x298U; // Darwin 22.6+ / macOS 14-26
constexpr uint32_t kDmcuCtxAbmLevelNew  = 0x29CU;
constexpr uint32_t kDmcuCtxEnablePspOld = 0x248U; // Darwin 22.0-22.5 / macOS 13.0-13.4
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
    auto* info = reinterpret_cast<DmcuFirmwareInfo*>(fwData);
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
        // Apple rejected the ABM level or the route is missing: keep the caller's
        // contract (a zeroed table) instead of leaving stale entry pointers behind.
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
mach_vm_address_t gOrgTtlServicesInit     = 0;
mach_vm_address_t gOrgTtlServicesInitVoid = 0;
mach_vm_address_t gOrgTtlCoreInit         = 0;
mach_vm_address_t gOrgTtlSwInit           = 0;
mach_vm_address_t gOrgTtlHwInit           = 0;
mach_vm_address_t gOrgPspSwInit           = 0;
mach_vm_address_t gOrgPspHwInit           = 0;
mach_vm_address_t gOrgPspRingCreate       = 0;
mach_vm_address_t gOrgPspTmrLoad          = 0;
mach_vm_address_t gOrgPspDtmInit          = 0;
mach_vm_address_t gOrgPspNpFwLoad         = 0;
mach_vm_address_t gOrgSmuSwInit           = 0;
mach_vm_address_t gOrgSmuHwInit           = 0;
mach_vm_address_t gOrgGcSwInit            = 0;
mach_vm_address_t gOrgGcHwInit            = 0;
mach_vm_address_t gOrgSdmaSwInit          = 0;
mach_vm_address_t gOrgSdmaHwInit          = 0;

uint32_t gInitTtlCalls        = 0;
uint32_t gInitTtlOk           = 0;
uint32_t gTtlInitRet          = 0xFFFFFFFFU;
uint32_t gTtlFbCalls          = 0;
uint32_t gTtlFbReady          = 0;
uint32_t gTtlRematchTriggered = 0;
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
    __atomic_fetch_add(&gInitTtlCalls, 1U, __ATOMIC_RELAXED);
    if (ok) {
        __atomic_fetch_add(&gInitTtlOk, 1U, __ATOMIC_RELAXED);
    }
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
    probe.initTtlCalls       = __atomic_load_n(&gInitTtlCalls, __ATOMIC_RELAXED);
    probe.initTtlOk          = __atomic_load_n(&gInitTtlOk, __ATOMIC_RELAXED);
    probe.ttlInitRet         = __atomic_load_n(&gTtlInitRet, __ATOMIC_RELAXED);
    probe.ttlFbCalls         = __atomic_load_n(&gTtlFbCalls, __ATOMIC_RELAXED);
    probe.ttlIcmPresent      = __atomic_load_n(&gTtlIcmPresent, __ATOMIC_RELAXED);
    probe.ttlVoidRet         = __atomic_load_n(&gTtlVoidRet, __ATOMIC_RELAXED);
    probe.ttlCoreRet         = __atomic_load_n(&gTtlCoreRet, __ATOMIC_RELAXED);
    probe.ttlSwOk            = __atomic_load_n(&gTtlSwOk, __ATOMIC_RELAXED);
    probe.ttlHwOk            = __atomic_load_n(&gTtlHwOk, __ATOMIC_RELAXED);
    probe.pspSwRet           = __atomic_load_n(&gPspSwRet, __ATOMIC_RELAXED);
    probe.pspHwRet           = __atomic_load_n(&gPspHwRet, __ATOMIC_RELAXED);
    probe.pspCmdCnt          = __atomic_load_n(&gPspCmdCnt, __ATOMIC_RELAXED);
    probe.pspFailCmd         = __atomic_load_n(&gPspFailCmd, __ATOMIC_RELAXED);
    probe.pspFailFw          = __atomic_load_n(&gPspFailFw, __ATOMIC_RELAXED);
    probe.pspFailSz          = __atomic_load_n(&gPspFailSz, __ATOMIC_RELAXED);
    probe.pspFailRes         = __atomic_load_n(&gPspFailRes, __ATOMIC_RELAXED);
    probe.pspRngRet          = __atomic_load_n(&gPspRngRet, __ATOMIC_RELAXED);
    probe.pspTmrRet          = __atomic_load_n(&gPspTmrRet, __ATOMIC_RELAXED);
    probe.pspDtmRet          = __atomic_load_n(&gPspDtmRet, __ATOMIC_RELAXED);
    probe.pspNpRet           = __atomic_load_n(&gPspNpRet, __ATOMIC_RELAXED);
    probe.smuSwRet           = __atomic_load_n(&gSmuSwRet, __ATOMIC_RELAXED);
    probe.smuHwRet           = __atomic_load_n(&gSmuHwRet, __ATOMIC_RELAXED);
    probe.gcSwRet            = __atomic_load_n(&gGcSwRet, __ATOMIC_RELAXED);
    probe.gcHwRet            = __atomic_load_n(&gGcHwRet, __ATOMIC_RELAXED);
    probe.sdmaSwRet          = __atomic_load_n(&gSdmaSwRet, __ATOMIC_RELAXED);
    probe.sdmaHwRet          = __atomic_load_n(&gSdmaHwRet, __ATOMIC_RELAXED);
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
    tx.routeRequired(id, "__ZN32AMDRadeonX5000_AMDVega10Hardware23initializeHWWorkaroundsEv",
                     reinterpret_cast<mach_vm_address_t>(wrapVega10Workarounds), gOrgVega10Workarounds, slide, size,
                     false);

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
    tx.routeRequired(id, "__ZN43AMDRadeonX5000_AMDVega10GraphicsAccelerator13setDeviceTypeEP11IOPCIDevice",
                     reinterpret_cast<mach_vm_address_t>(wrapVega10SetDeviceType), gOrgVega10SetDeviceType, slide,
                     size);
    tx.commit();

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

    DcnDisplayX5000::install(patcher, id, slide, size, profile);

    PatchUtils::routeSymbolSafe(patcher, id, "__ZN37AMDRadeonX5000_AMDGraphicsAccelerator5probeEP9IOServicePi",
                                reinterpret_cast<mach_vm_address_t>(wrapAccelProbe), gOrgAccelProbe, slide, size);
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
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN28AMDRadeonX5000_AMDRTHardware13initializeTtlEP16_GART_PARAMETERS",
                                reinterpret_cast<mach_vm_address_t>(wrapInitializeTtl), gOrgInitializeTtl, slide, size);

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
    (void)profile;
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
    // Scan _CAILAsicCapsInitTable first so we preserve Apple's native ddiCaps
    // table pointer rather than overwriting it with a synthetic placeholder.
    const uint8_t devRev      = pci.readDevRevision();
    const uint32_t extRev     = static_cast<uint32_t>(profile.enumeratedRevision) + devRev;
    const uint32_t targetDevId = (profile.dcn == DcnVersion::Dcn21) ? 0x1636U : pci.deviceId();
    const void* nativeDdiCaps = nullptr;

    static constexpr uint8_t kCapsInitPat[] = {0x6E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x98, 0x67,
                                               0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    if (const auto addr = PatchUtils::solveSymbolOrPattern(patcher, id, "_CAILAsicCapsInitTable", slide, size,
                                                           kCapsInitPat, nullptr, sizeof(kCapsInitPat));
        addr != 0) {
        if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
            auto patchInitCaps = [&](uint32_t matchId) -> bool {
                for (auto* row = reinterpret_cast<CailAsicCapsInitEntry*>(addr); row->deviceId != 0xFFFFFFFFULL;
                     ++row) {
                    if (row->familyId == 0x8EU && row->deviceId == matchId) {
                        row->deviceId    = pci.deviceId();
                        row->revision    = devRev;
                        row->extRevision = extRev;
                        row->pciRevision = 0xFFFFFFFFULL;
                        nativeDdiCaps    = row->ddiCaps;
                        return true;
                    }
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
        const AmdDeviceTypeEntry entry {pci.deviceId(), 8U}; // kAMDDeviceTypeNavi10
        PatchUtils::patchBytesSafe(reinterpret_cast<void*>(addr), reinterpret_cast<const uint8_t*>(&entry), nullptr,
                                   sizeof(entry));
    }

    // DeviceCapabilityTbl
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

    // PowerTuneServices part 2 (bypass revision check)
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
    SYSLOG("TurboAPU", "AccelX5000: psp_cmd_km_submit route=%d org=0x%llX", gOrgPspCmdKmSubmit != 0 ? 1 : 0,
           static_cast<unsigned long long>(gOrgPspCmdKmSubmit));
    if (gOrgPspCmdKmSubmit != 0) {
        SYSLOG("TurboAPU", "AccelX5000: PSP route OK");
    } else {
        SYSLOG("TurboAPU", "AccelX5000: PSP route MISS");
    }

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
    // Helper only (never routed): installs Apple's 19 dummy slots so the SMU 12
    // rebuild cannot leave a slot NULL.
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
            // Apple built a table of its own: never touch it.
            if (ret == 0U || (ipVer.major != 10U && ipVer.major != 12U) || ctx == nullptr) {
                return ret;
            }
            const auto base = reinterpret_cast<uintptr_t>(ctx);
            // _smu_sw_init derives this word from the caller's SMU capability
            // bits before calling us. bit0 selects the "SMU managed externally"
            // path, bit10 enables the signed power-play table probe, and
            // [ctx+0x338] gates _smu_update_function_pointers. Together they
            // decide which of _smu_sw_init's exits is reachable.
            const uint16_t smuFlags = *reinterpret_cast<const uint16_t*>(base + 0x2D8U);
            SYSLOG("TurboAPU", "SMU: ctx d2d8=0x%X ppt=%d ext=%d d338=%u orig=%u", smuFlags,
                   (smuFlags & 0x0400U) != 0U ? 1 : 0, (smuFlags & 0x0001U) != 0U ? 1 : 0,
                   *reinterpret_cast<const uint32_t*>(base + 0x338U), ret);
            // Apple zeroed ctx+0x6C0 .. +0x7B0 and then bailed out, so every slot
            // is NULL. Start from Apple's own dummy set (19 slots, all returning
            // kCAILResultOK) so no dispatcher can follow a null pointer, then
            // override the slots that actually drive the hardware.
            const bool baseline =
                gFnSmuUpdateFuncPtrs != 0 &&
                reinterpret_cast<uint32_t (*)(void*)>(gFnSmuUpdateFuncPtrs)(ctx) == kCailResultOK;
            SYSLOG("TurboAPU", "SMU: block base=%d", baseline ? 1 : 0);
            if (!baseline) {
                // macOS 13/14: the helper is not resolvable (local symbols are
                // stripped), so install the equivalent OK stubs ourselves.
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
            // notify_event is the entry PPLIB uses to ask the SMU to power up;
            // dispatch SMU 10 vs SMU 12 power-up sequences by IP major version.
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
                // Deliberately OK even when the mailbox call failed: this slot is
                // only the fallback inside _smu_get_fw_constants, and a non-zero
                // return there aborts _smu_sw_init outright.
                return kCailResultOK;
            });
            SYSLOG("TurboAPU", "AccelX5000: hooked SMU %u.%u.%u", ipVer.major, ipVer.minor, ipVer.patch);
            SYSLOG("TurboAPU", "SMU: list installed");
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
                size_t sz = 0;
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
            auto* fwInfo = reinterpret_cast<GcFirmwareInfo*>(reinterpret_cast<uintptr_t>(ctx) + 0x340U);
            fwInfo->count = 0U;
            for (size_t i = 0U; i < kGcFwTypeCount; ++i) {
                fwInfo->entry[i]  = nullptr;
                fwInfo->handle[i] = nullptr;
            }
            auto addGc = [&](uint32_t idIdx, const GcFirmwareConstant* desc) {
                if (desc == nullptr || idIdx >= kGcFwTypeCount) {
                    return;
                }
                OSObject* h = OSBoolean::withBoolean(false);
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
                    SYSLOG("TurboAPU", "AccelX5000: unexpected RLC header version/size (bytes=%zu)", rlcSz);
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
                    SYSLOG("TurboAPU", "AccelX5000: unexpected MEC header version/size (bytes=%zu)", mecSz);
                }
            }
            auto* entries = reinterpret_cast<GcFirmwareEntry*>(reinterpret_cast<uintptr_t>(initData) + 0x18U);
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

            // Indices 0/1/2 (RLCSRListCntl/GPM/SRM), 3 RLC, 4 ME, 5 CE, 6 PFP,
            // 7 MEC and 9 MECJT1 are the entries TEE_ERROR_ITEM_NOT_FOUND
            // (0xffff0008) complains about when the GC table is short.
            static constexpr uint32_t kGcRequired[] = {0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 9U};
            uint32_t missing = 0U;
            for (const uint32_t idx : kGcRequired) {
                if (fwInfo->entry[idx] == nullptr) {
                    ++missing;
                }
            }
            SYSLOG("TurboAPU", "GC: table n=%u entries=%u missing=%u", fwInfo->count, swIdx, missing);
            if (missing == 0U) {
                SYSLOG("TurboAPU", "GC: table complete");
            } else {
                SYSLOG("TurboAPU", "GC: table missing");
            }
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
                size_t sz = 0;
                const uint8_t* raw = FirmwareStore::getFirmwareForRole(activeProfile(), FirmwareRole::Sdma, sz);
                Gfx9UcodeHeader hdr {};
                if (!parseFirmwareHeader(raw, sz, hdr) || hdr.ucodeSizeBytes == 0U) {
                    return false;
                }
                gSdmaDesc = {"40", hdr.ucodeSizeBytes, raw + hdr.ucodeArrayOffsetBytes, 0x29U, 0U, 0U};
                *out = &gSdmaDesc;
                return true;
            };
            const auto base = reinterpret_cast<uintptr_t>(ctx);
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
    // because _dmcu_get_dcn1_fw_constants has three call sites of its own.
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

void AccelX5000::processHWServices(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile) {
    (void)patcher;
    (void)id;
    (void)slide;
    (void)size;
    DBGLOG("TurboAPU", "AccelX5000: AMDRadeonX5000HWServices loaded for %s", profile.name);
}

void AccelX5000::publishDiagnostics(IORegistryEntry* target) {
    publishSubsystemDiagnostic(target, "turboapu-sub-accelx5000", gAccelStatus);
    char vramBuf[128] {};
    const auto& vram = X5000Memory::gVramFallback;
    snprintf(vramBuf, sizeof(vramBuf), "routed=%d,contig=%u,nonContig=%u,fullUma=%u,fine=%u,fail=%u",
             gOrgAllocateLargeBlocks != 0 ? 1 : 0, __atomic_load_n(&vram.contigOk, __ATOMIC_RELAXED),
             __atomic_load_n(&vram.nonContigOk, __ATOMIC_RELAXED),
             __atomic_load_n(&vram.fullUmaOk, __ATOMIC_RELAXED),
             __atomic_load_n(&vram.fineOk, __ATOMIC_RELAXED),
             __atomic_load_n(&vram.fail, __ATOMIC_RELAXED));
    publishDiagnosticProperty(target, "turboapu-vram-fallback", vramBuf);
    char pmBuf[128] {};
    snprintf(pmBuf, sizeof(pmBuf),
             "staticMgPgDis=0,v10Off=0x%X,v10Before=%u,v10After=%u,smuResets=%u,smuResetRes=0x%X",
             gVega10WorkaroundFlagOffset, __atomic_load_n(&gVega10FlagBefore, __ATOMIC_RELAXED),
             __atomic_load_n(&gVega10FlagAfter, __ATOMIC_RELAXED),
             __atomic_load_n(&gSmuResetCalls, __ATOMIC_RELAXED),
             __atomic_load_n(&gSmuResetLastRes, __ATOMIC_RELAXED));
    publishDiagnosticProperty(target, "turboapu-apu-pm-probe", pmBuf);
}

void AccelX5000::publishHwLibsDiagnostics(IORegistryEntry* target) {
    publishSubsystemDiagnostic(target, "turboapu-sub-hwlibs", gHwLibsStatus);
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
    return gHwLibsStatus;
}

} // namespace TurboAPU::VegaGfx9
