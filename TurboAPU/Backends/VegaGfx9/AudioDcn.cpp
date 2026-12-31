//
//  AudioDcn.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AudioDcn.hpp>
#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_iokit.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/libkern.h>

namespace TurboAPU::VegaGfx9 {

namespace {

namespace hw {

// DCCG / DCN1-2 audio register map (32-bit MMIO dword offsets).
constexpr uint32_t kDccgAudioDtoSrc   = 0x00ABU;
constexpr uint32_t kDccgAudioDtoPhase = 0x00ACU;
constexpr uint32_t kDccgAudioDtoMod   = 0x00ADU;

constexpr uint32_t kOtgControl        = 0x1B41U;
constexpr uint32_t kAfmtPacket2       = 0x207CU;
constexpr uint32_t kAfmtStatus        = 0x20A9U;
constexpr uint32_t kAfmtPacket        = 0x20AAU;
constexpr uint32_t kAfmtInfo0         = 0x20ACU;
constexpr uint32_t kAfmtSrc           = 0x20ADU;
constexpr uint32_t kDigBeCntl         = 0x20B0U;
constexpr uint32_t kAfmtCntl          = 0x20E6U;

constexpr uint32_t kDpSecCtrl         = 0x212BU;
constexpr uint32_t kDpSecN            = 0x2131U;
constexpr uint32_t kDpSecTs           = 0x2135U;
constexpr uint32_t kDpSecMask         = 0x00001111U;

constexpr uint32_t kAzIndexBase       = 0x0386U;
constexpr uint32_t kAzStride          = 6U;
constexpr uint32_t kAzSubFmt          = 0x02U;
constexpr uint32_t kAzSubSpk          = 0x25U;
constexpr uint32_t kAzSubDescBase     = 0x28U;
constexpr uint32_t kAzSubPinCtrl      = 0x54U;

constexpr uint32_t kRefAudioHz        = 240000U; // 24 MHz / 100
constexpr uint32_t kPinEnBit          = 1U << 31U;
constexpr uint32_t kPinGateBit        = 1U << 0U;

} // namespace hw

constexpr uint32_t kConnectorLvds     = 2U;
constexpr uint32_t kConnectorDp       = 1024U;
constexpr uint32_t kConnectorHdmi     = 2048U;

constexpr uint16_t kAmdVendorId          = 0x1002U;
constexpr uint16_t kRavenHdaDeviceId     = 0x15DEU;
constexpr uint16_t kRenoirHdaDeviceId    = 0x1637U;
constexpr uint16_t kRembrandtHdaDeviceId = 0x1640U;

constexpr bool isSupportedApuHdaDevice(uint16_t vendorId, uint32_t deviceId) {
    return vendorId == kAmdVendorId &&
           (deviceId == kRavenHdaDeviceId || deviceId == kRenoirHdaDeviceId || deviceId == kRembrandtHdaDeviceId);
}

mach_vm_address_t gOrgSetPowerState         = 0;
mach_vm_address_t gOrgHdaProbe              = 0;
mach_vm_address_t gOrgCreateFunctionGroup   = 0;
mach_vm_address_t gOrgCreateWidget          = 0;
OSMetaClass*      gMetaFunctionGroupTahiti  = nullptr;
OSMetaClass*      gMetaWidget1002AAA0       = nullptr;
thread_call_t     gDelayedProbeCall         = nullptr;
uint32_t          gSettleRetries            = 0;
bool              gPostLinkPassDone         = false;

void setIgpuProp32(const char* key, uint32_t value) {
    if (auto* igpu = Controller::singleton().pci().igpu()) {
        igpu->setProperty(key, value, 32);
    }
}

uint32_t readPropU32(IOService* svc, const char* key) {
    if (svc == nullptr || key == nullptr) {
        return 0;
    }
    auto* obj = svc->getProperty(key);
    if (auto* num = OSDynamicCast(OSNumber, obj)) {
        return num->unsigned32BitValue();
    }
    if (auto* data = OSDynamicCast(OSData, obj)) {
        if (data->getLength() >= sizeof(uint32_t)) {
            return *static_cast<const uint32_t*>(data->getBytesNoCopy());
        }
    }
    return 0;
}

inline void rmwReg32(const PciDevice& pci, uint32_t reg, uint32_t clearMask, uint32_t setMask) {
    const uint32_t cur  = pci.readReg32(reg);
    const uint32_t next = (cur & ~clearMask) | setMask;
    if (next != cur) {
        pci.writeReg32(reg, next);
    }
}

struct AzaliaIndirectIo {
    const PciDevice& pci;
    uint32_t portBase;

    AzaliaIndirectIo(const PciDevice& dev, uint32_t dcnBase, uint32_t ep)
        : pci(dev), portBase(dcnBase + hw::kAzIndexBase + ep * hw::kAzStride) {}

    uint32_t get(uint32_t subReg) const {
        pci.writeReg32(portBase, subReg);
        return pci.readReg32(portBase + 1U);
    }

    void put(uint32_t subReg, uint32_t val) const {
        pci.writeReg32(portBase, subReg);
        pci.writeReg32(portBase + 1U, val);
    }
};

void programAudioDto(const PciDevice& pci, const DcnAudioIpBlock& blk, uint32_t otgIdx, uint32_t pixelClockHz) {
    if (pixelClockHz < 25000000U || pixelClockHz > 1200000000U) {
        return;
    }
    rmwReg32(pci, blk.dccgBase + hw::kDccgAudioDtoSrc, 0x01000037U, otgIdx & 0x7U);
    pci.writeReg32(blk.dccgBase + hw::kDccgAudioDtoMod, pixelClockHz / 100U);
    pci.writeReg32(blk.dccgBase + hw::kDccgAudioDtoPhase, hw::kRefAudioHz);
}

void configureAzaliaEndpoint(const PciDevice& pci, const DcnAudioIpBlock& blk, uint32_t ep, bool isDp) {
    const AzaliaIndirectIo az(pci, blk.dcnBase, ep);
    const uint32_t pinState = az.get(hw::kAzSubPinCtrl);
    if (pinState == 0xFFFFFFFFU) {
        return;
    }

    const uint32_t connBit   = isDp ? 0x00020000U : 0x00010000U;
    const uint32_t connMask  = 0x00030000U;
    const uint32_t curSpk    = az.get(hw::kAzSubSpk);
    if ((pinState & hw::kPinEnBit) != 0U && (curSpk & connMask) == connBit && (curSpk & 0x7U) == 0x3U) {
        return;
    }

    // Hold clock gating while updating endpoint speaker/channel descriptors.
    az.put(hw::kAzSubPinCtrl, pinState | hw::kPinGateBit);
    az.put(hw::kAzSubSpk, (curSpk & ~(0x0000FF7FU | connMask)) | 0x00000303U | connBit);

    const uint32_t lpcm2ch = 1U | (0x07U << 8U) | (0x07U << 16U) | (0x07U << 24U);
    for (uint32_t slot = 0; slot < 4U; ++slot) {
        az.put(hw::kAzSubDescBase + slot, slot == 0U ? lpcm2ch : 0U);
    }

    const uint32_t activePin = pinState | hw::kPinEnBit | hw::kPinGateBit;
    az.put(hw::kAzSubPinCtrl, activePin);
    az.put(hw::kAzSubPinCtrl, activePin & ~hw::kPinGateBit);
}

void configureAfmt(const PciDevice& pci, const DcnAudioIpBlock& blk, uint32_t dig, uint32_t ep) {
    const uint32_t base = blk.dcnBase + dig * blk.digStride;
    rmwReg32(pci, base + hw::kAfmtSrc, 0x00000007U, ep & 0x7U);

    if ((pci.readReg32(base + hw::kAfmtPacket2) & 0x0000FF00U) == 0U) {
        rmwReg32(pci, base + hw::kAfmtPacket2, 0x0000FF00U, 0x00000300U);
    }
    rmwReg32(pci, base + hw::kAfmtCntl, 0x0U, 0x1U);

    const uint32_t pkt = pci.readReg32(base + hw::kAfmtPacket);
    if ((pkt & 0x04000001U) != 0x04000001U) {
        uint32_t next = pkt | 0x04000000U;
        if ((pkt & 0x1U) == 0U) {
            next |= 0x00800800U;
            pci.writeReg32(base + hw::kAfmtPacket, next);
            next |= 0x1U;
        }
        pci.writeReg32(base + hw::kAfmtPacket, next);
    }
    rmwReg32(pci, base + hw::kAfmtInfo0, 0x0U, 0x00000080U);
}

void configureDpSec(const PciDevice& pci, const DcnAudioIpBlock& blk, uint32_t dig) {
    const uint32_t base = blk.dcnBase + dig * blk.digStride;
    if ((pci.readReg32(base + hw::kDpSecN) & 0x00FFFFFFU) == 0U) {
        rmwReg32(pci, base + hw::kDpSecN, 0x00FFFFFFU, 0x00008000U);
    }
    rmwReg32(pci, base + hw::kDpSecTs, 0x0U, 0x1U);

    const uint32_t cur = pci.readReg32(base + hw::kDpSecCtrl);
    if ((cur & hw::kDpSecMask) != hw::kDpSecMask) {
        const uint32_t stages[3] = {0x00000010U, 0x00001100U, 0x00000001U};
        uint32_t val = cur;
        for (uint32_t bits : stages) {
            val |= bits;
            pci.writeReg32(base + hw::kDpSecCtrl, val);
        }
    }
}

void scheduleDelayedProbe(uint32_t delayMs);

void delayedProbeCallback(thread_call_param_t, thread_call_param_t) {
    static constexpr uint32_t kRetryDelaysMs[] = {500U, 1000U, 1000U, 1500U, 1500U};
    const bool settled                         = AudioDcn::configureAudio(gPostLinkPassDone);
    AudioDcn::probeTopology();
    if (!settled && gSettleRetries < (sizeof(kRetryDelaysMs) / sizeof(kRetryDelaysMs[0]))) {
        const uint32_t delayMs = kRetryDelaysMs[gSettleRetries++];
        scheduleDelayedProbe(delayMs);
    } else if (settled && !gPostLinkPassDone) {
        // Re-latch DP_SEC once 2s after mode-set settles.
        gPostLinkPassDone = true;
        scheduleDelayedProbe(2000U);
    }
}

void scheduleDelayedProbe(uint32_t delayMs) {
    if (gDelayedProbeCall == nullptr) {
        gDelayedProbeCall = thread_call_allocate(delayedProbeCallback, nullptr);
    }
    if (gDelayedProbeCall != nullptr) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(delayMs, kMillisecondScale, &deadline);
        thread_call_enter_delayed(gDelayedProbeCall, deadline);
    }
}

uint32_t wrapSetPowerState(void* self, uint32_t state, bool wait) {
    uint32_t res = 0;
    if (gOrgSetPowerState != 0) {
        res = reinterpret_cast<uint32_t (*)(void*, uint32_t, bool)>(gOrgSetPowerState)(self, state, wait);
    }
    DBGLOG("TurboAPU", "AudioDcn: AppleGFXHDANode::setPowerState(state=%u, wait=%d)", state, wait ? 1 : 0);
    return res;
}

template <typename T>
inline T& hdaFieldAt(void* obj, size_t off) {
    return *reinterpret_cast<T*>(reinterpret_cast<uint8_t*>(obj) + off);
}

bool isAlreadyRouted(KernelPatcher& patcher, size_t id, const char* symbol, mach_vm_address_t slide, size_t size) {
    const auto addr = patcher.solveSymbol(id, symbol, slide, size);
    if (addr == 0) {
        patcher.clearError();
        return false;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(addr);
    return bytes[0] == 0xE9 || bytes[0] == 0xEB || (bytes[0] == 0xFF && bytes[1] == 0x25);
}

IOService* wrapGfxHdaProbe(IOService* self, IOService* provider, SInt32* score) {
    auto* pciDev = OSDynamicCast(IOPCIDevice, provider);
    if (pciDev == nullptr) {
        return gOrgHdaProbe != 0
                   ? reinterpret_cast<IOService* (*)(IOService*, IOService*, SInt32*)>(gOrgHdaProbe)(self, provider,
                                                                                                      score)
                   : nullptr;
    }
    const uint16_t vendorId = static_cast<uint16_t>(WIOKit::readPCIConfigValue(pciDev, WIOKit::kIOPCIConfigVendorID));
    const uint16_t deviceId = static_cast<uint16_t>(WIOKit::readPCIConfigValue(pciDev, WIOKit::kIOPCIConfigDeviceID));
    if (!isSupportedApuHdaDevice(vendorId, deviceId)) {
        return gOrgHdaProbe != 0
                   ? reinterpret_cast<IOService* (*)(IOService*, IOService*, SInt32*)>(gOrgHdaProbe)(self, provider,
                                                                                                      score)
                   : nullptr;
    }

    provider->setName("HDAU");
    uint8_t builtInZero = 0x00U;
    pciDev->setProperty("built-in", &builtInZero, sizeof(builtInZero));
    char hdaGfx[] = "onboard-1";
    pciDev->setProperty("hda-gfx", hdaGfx, sizeof(hdaGfx));
    self->setProperty("TurboAPUGFXHDA", &builtInZero, sizeof(builtInZero));

    // AppleGFXHDAController layout on macOS 10.15+ (verified across macOS 13-26).
    hdaFieldAt<IOService*>(self, 0x98U)  = provider;
    hdaFieldAt<uint32_t>(self, 0xEF0U)   = vendorId;
    hdaFieldAt<uint32_t>(self, 0xEF4U)   = deviceId;
    hdaFieldAt<uint16_t>(self, 0x2CAU)   = 0x1U;
    hdaFieldAt<uint16_t>(self, 0x2CCU)   = 0x1U;
    hdaFieldAt<bool>(self, 0x414U)       = true;
    hdaFieldAt<uint32_t>(self, 0x418U)   = 9U;
    hdaFieldAt<uint8_t>(self, 0xE69U)    = 1U;
    hdaFieldAt<uint32_t>(self, 0xE6CU)   = 1U;
    hdaFieldAt<uint32_t>(self, 0xE70U)   = 1U;
    hdaFieldAt<uint32_t>(self, 0xE74U)   = 0x28U;
    hdaFieldAt<uint32_t>(self, 0xE78U)   = 0x28U;
    hdaFieldAt<uint32_t>(self, 0xE7CU)   = 0x28U;
    hdaFieldAt<uint32_t>(self, 0xE80U)   = 0x28U;
    hdaFieldAt<uint32_t>(self, 0x420U)   = 0x3000U;
    hdaFieldAt<uint32_t>(self, 0x424U)   = 0x3000U;
    hdaFieldAt<bool>(self, 0xEDCU)       = true;
    if (score != nullptr) {
        *score = 1;
    }
    SYSLOG("TurboAPU", "AudioDcn: AppleGFXHDAController probed HDAU (0x%04X:0x%04X)", vendorId, deviceId);
    return self;
}

void* wrapCreateFunctionGroup(void* devId) {
    if (devId != nullptr && gMetaFunctionGroupTahiti != nullptr) {
        const uint16_t vendorId = *reinterpret_cast<const uint16_t*>(reinterpret_cast<const uint8_t*>(devId) + 0x2U);
        const uint32_t deviceId = *reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(devId) + 0x8U);
        if (isSupportedApuHdaDevice(vendorId, deviceId)) {
            return gMetaFunctionGroupTahiti->alloc();
        }
    }
    return gOrgCreateFunctionGroup != 0
               ? reinterpret_cast<void* (*)(void*)>(gOrgCreateFunctionGroup)(devId)
               : nullptr;
}

void* wrapCreateWidget(void* devId) {
    if (devId != nullptr && gMetaWidget1002AAA0 != nullptr) {
        const uint16_t vendorId = *reinterpret_cast<const uint16_t*>(reinterpret_cast<const uint8_t*>(devId) + 0x2U);
        const uint32_t deviceId = *reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(devId) + 0x8U);
        if (isSupportedApuHdaDevice(vendorId, deviceId)) {
            return gMetaWidget1002AAA0->alloc();
        }
    }
    return gOrgCreateWidget != 0 ? reinterpret_cast<void* (*)(void*)>(gOrgCreateWidget)(devId) : nullptr;
}

} // namespace

void AudioDcn::processAppleGfxHda(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                  const HardwareProfile& profile) {
    const auto cfg = getDcnAudioConfig(profile.dcn);
    if (!cfg.supported) {
        return;
    }

    const auto fgMeta = patcher.solveSymbol(id, "__ZN34AppleGFXHDAFunctionGroupATI_Tahiti10gMetaClassE", slide, size);
    patcher.clearError();
    const auto wdMeta = patcher.solveSymbol(id, "__ZN26AppleGFXHDAWidget_1002AAA010gMetaClassE", slide, size);
    patcher.clearError();
    gMetaFunctionGroupTahiti = reinterpret_cast<OSMetaClass*>(fgMeta);
    gMetaWidget1002AAA0      = reinterpret_cast<OSMetaClass*>(wdMeta);

    if (!isAlreadyRouted(patcher, id, "__ZN21AppleGFXHDAController5probeEP9IOServicePi", slide, size)) {
        PatchUtils::routeSymbolSafe(patcher, id, "__ZN21AppleGFXHDAController5probeEP9IOServicePi",
                                    reinterpret_cast<mach_vm_address_t>(wrapGfxHdaProbe), gOrgHdaProbe, slide, size);
    }
    if (!isAlreadyRouted(patcher, id, "__ZN31AppleGFXHDAFunctionGroupFactory27createAppleHDAFunctionGroupEP11DevIdStruct",
                         slide, size)) {
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN31AppleGFXHDAFunctionGroupFactory27createAppleHDAFunctionGroupEP11DevIdStruct",
            reinterpret_cast<mach_vm_address_t>(wrapCreateFunctionGroup), gOrgCreateFunctionGroup, slide, size);
    }
    if (!isAlreadyRouted(patcher, id, "__ZN24AppleGFXHDAWidgetFactory20createAppleHDAWidgetEP11DevIdStruct", slide,
                         size)) {
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN24AppleGFXHDAWidgetFactory20createAppleHDAWidgetEP11DevIdStruct",
            reinterpret_cast<mach_vm_address_t>(wrapCreateWidget), gOrgCreateWidget, slide, size);
    }
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN15AppleGFXHDANode13setPowerStateEjb",
                                reinterpret_cast<mach_vm_address_t>(wrapSetPowerState), gOrgSetPowerState, slide,
                                size);
    SYSLOG("TurboAPU", "AudioDcn: AppleGFXHDA hooks installed (fgMeta=%d wdMeta=%d)", fgMeta != 0 ? 1 : 0,
           wdMeta != 0 ? 1 : 0);
}

void AudioDcn::onControllerPowerUp() {
    gSettleRetries    = 0;
    gPostLinkPassDone = false;
    probeTopology();
    scheduleDelayedProbe(500U);
}

void AudioDcn::onLinkCapabilitiesReported() {
    gSettleRetries    = 0;
    gPostLinkPassDone = false;
    probeTopology();
    scheduleDelayedProbe(500U);
}

bool AudioDcn::configureAudio(bool pulseDpSec) {
    const auto& ctrl = Controller::singleton();
    const auto& pci  = ctrl.pci();
    const auto blk   = resolveDcnAudioIpBlock(ctrl.profile().dcn);
    if (blk.dcn == DcnVersion::None || !pci.isMmioReady()) {
        return true;
    }

    struct ExtFbInfo {
        uint32_t connType {0};
        uint32_t pixClk {0};
        uint32_t ep {0};
        bool valid {false};
    };

    bool hasInternalPanel    = false;
    bool internalPanelActive = false;
    bool haveExtConn         = false;
    ExtFbInfo firstExtFb {};
    ExtFbInfo dpExtFb {};
    ExtFbInfo hdmiExtFb {};

    if (auto* match = IOService::serviceMatching("IOFramebuffer")) {
        if (auto* iter = IOService::getMatchingServices(match)) {
            while (auto* fb = OSDynamicCast(IOService, iter->getNextObject())) {
                const uint32_t connType = readPropU32(fb, "connector-type");
                const uint32_t pixClk   = readPropU32(fb, "IOFBCurrentPixelClock");
                if (connType == kConnectorLvds) {
                    hasInternalPanel = true;
                    if (pixClk != 0U) {
                        internalPanelActive = true;
                    }
                    continue;
                }
                if (connType == kConnectorDp || connType == kConnectorHdmi) {
                    haveExtConn = true;
                }
                if ((connType == kConnectorDp || connType == kConnectorHdmi) && pixClk != 0U) {
                    uint32_t ep = 0;
                    if (auto* codecData = OSDynamicCast(OSData, fb->getProperty("audio-codec-info"))) {
                        if (codecData->getLength() == 4U) {
                            const auto* b = static_cast<const uint8_t*>(codecData->getBytesNoCopy());
                            if (b != nullptr && b[1] == 0x01U && b[2] >= 3U) {
                                ep = static_cast<uint32_t>((b[2] - 3U) / 2U);
                            }
                        }
                    }
                    const ExtFbInfo info {connType, pixClk, ep, true};
                    if (!firstExtFb.valid) {
                        firstExtFb = info;
                    }
                    if (connType == kConnectorDp && !dpExtFb.valid) {
                        dpExtFb = info;
                    }
                    if (connType == kConnectorHdmi && !hdmiExtFb.valid) {
                        hdmiExtFb = info;
                    }
                }
            }
            iter->release();
        }
    }

    if (!firstExtFb.valid) {
        return !haveExtConn;
    }

    uint32_t extDig = 0xFFFFFFFFU;
    for (uint32_t dig = 0; dig < blk.maxDig; ++dig) {
        if (hasInternalPanel && dig == 0U) {
            continue;
        }
        const uint32_t digBe = pci.readReg32(blk.dcnBase + hw::kDigBeCntl + (dig * blk.digStride));
        if ((digBe & 0x1U) != 0U) {
            extDig = dig;
            break;
        }
    }
    if (extDig == 0xFFFFFFFFU) {
        return false;
    }

    const uint32_t digOff = extDig * blk.digStride;
    ExtFbInfo chosen      = firstExtFb;
    if (dpExtFb.valid && hdmiExtFb.valid) {
        const uint32_t dpSec = pci.readReg32(blk.dcnBase + hw::kDpSecCtrl + digOff);
        chosen               = (dpSec != 0U) ? dpExtFb : hdmiExtFb;
    }

    const uint32_t extConnType = chosen.connType;
    const uint32_t extPixClk   = chosen.pixClk;
    const uint32_t extEp       = chosen.ep;
    if (extEp >= blk.maxAzEp) {
        DBGLOG("TurboAPU", "AudioDcn: skipping out-of-range Azalia endpoint %u (max %u)", extEp, blk.maxAzEp);
        return true;
    }

    uint32_t extOtg = 0xFFFFFFFFU;
    for (uint32_t otg = 0; otg < blk.maxOtg; ++otg) {
        if (internalPanelActive && otg == 0U) {
            continue;
        }
        if ((pci.readReg32(blk.dcnBase + blk.otgMasterEnOffset + (otg * blk.otgStride)) & 1U) != 0U) {
            extOtg = otg;
            break;
        }
    }
    if (extOtg == 0xFFFFFFFFU) {
        return false;
    }

    const uint32_t afmtStat   = pci.readReg32(blk.dcnBase + hw::kAfmtStatus + digOff);
    const uint32_t afmtSrc    = pci.readReg32(blk.dcnBase + hw::kAfmtSrc + digOff) & 0x7U;
    const bool afmtActive     = ((afmtStat & 0x10U) != 0U) && (afmtSrc == extEp);
    const bool isDp           = (extConnType == kConnectorDp);

    configureAzaliaEndpoint(pci, blk, extEp, isDp);

    const uint32_t targetMod = extPixClk / 100U;
    const uint32_t curSrc    = pci.readReg32(blk.dccgBase + hw::kDccgAudioDtoSrc);
    const uint32_t curMod    = pci.readReg32(blk.dccgBase + hw::kDccgAudioDtoMod);
    const uint32_t curPhase  = pci.readReg32(blk.dccgBase + hw::kDccgAudioDtoPhase);
    const bool dtoMismatch   = ((curSrc & 0x7U) != extOtg) || ((curSrc & 0x01000030U) != 0U) ||
                               (curMod != targetMod) || (curPhase != hw::kRefAudioHz);

    if (!afmtActive) {
        programAudioDto(pci, blk, extOtg, extPixClk);
        configureAfmt(pci, blk, extDig, extEp);
    } else if (isDp) {
        if (dtoMismatch) {
            programAudioDto(pci, blk, extOtg, extPixClk);
        }
        if ((pci.readReg32(blk.dcnBase + hw::kAfmtPacket2 + digOff) & 0x0000FF00U) == 0U) {
            configureAfmt(pci, blk, extDig, extEp);
        }
    }

    if (isDp) {
        if (pulseDpSec && (afmtStat & 0x10U) == 0U) {
            rmwReg32(pci, blk.dcnBase + hw::kAfmtInfo0 + digOff, 0x0U, 0x00000080U);
            rmwReg32(pci, blk.dcnBase + hw::kDpSecCtrl + digOff, 0x00001110U, 0x0U);
        }
        configureDpSec(pci, blk, extDig);
    }

    setIgpuProp32("turboapu-audio-dig", extDig);
    setIgpuProp32("turboapu-audio-otg", extOtg);
    setIgpuProp32("turboapu-audio-ep", extEp);
    DBGLOG("TurboAPU", "AudioDcn: configured dig=%u otg=%u ep=%u isDp=%d pixClk=%u", extDig, extOtg, extEp,
           isDp ? 1 : 0, extPixClk);
    return true;
}

void AudioDcn::probeTopology() {
    const auto& ctrl = Controller::singleton();
    const auto& pci  = ctrl.pci();
    const auto blk   = resolveDcnAudioIpBlock(ctrl.profile().dcn);

    setIgpuProp32("turboapu-audio-dcngen", static_cast<uint32_t>(blk.dcn));
    if (!Config::current().debug) {
        return;
    }

    uint32_t fbCount = 0;
    if (auto* match = IOService::serviceMatching("IOFramebuffer")) {
        if (auto* iter = IOService::getMatchingServices(match)) {
            char key[48];
            while (auto* fb = OSDynamicCast(IOService, iter->getNextObject())) {
                if (fbCount < 6U) {
                    const uint32_t connType = readPropU32(fb, "connector-type");
                    const uint32_t pixClk   = readPropU32(fb, "IOFBCurrentPixelClock");
                    uint32_t codecPin       = 0;
                    if (auto* codecData = OSDynamicCast(OSData, fb->getProperty("audio-codec-info"))) {
                        if (codecData->getLength() == 4U) {
                            const auto* b = static_cast<const uint8_t*>(codecData->getBytesNoCopy());
                            if (b != nullptr) {
                                codecPin = (static_cast<uint32_t>(b[0]) << 24) |
                                           (static_cast<uint32_t>(b[1]) << 16) |
                                           (static_cast<uint32_t>(b[2]) << 8) | static_cast<uint32_t>(b[3]);
                            }
                        }
                    }
                    snprintf(key, sizeof(key), "turboapu-audio-fb%u-conn", fbCount);
                    setIgpuProp32(key, connType);
                    snprintf(key, sizeof(key), "turboapu-audio-fb%u-clk", fbCount);
                    setIgpuProp32(key, pixClk);
                    snprintf(key, sizeof(key), "turboapu-audio-fb%u-codec", fbCount);
                    setIgpuProp32(key, codecPin);
                }
                ++fbCount;
            }
            iter->release();
        }
    }
    setIgpuProp32("turboapu-audio-fb-count", fbCount);

    if (blk.dcn == DcnVersion::None || !pci.isMmioReady()) {
        return;
    }

    setIgpuProp32("turboapu-audio-dto-src", pci.readReg32(blk.dccgBase + hw::kDccgAudioDtoSrc));
    setIgpuProp32("turboapu-audio-dto-phase", pci.readReg32(blk.dccgBase + hw::kDccgAudioDtoPhase));
    setIgpuProp32("turboapu-audio-dto-mod", pci.readReg32(blk.dccgBase + hw::kDccgAudioDtoMod));

    uint32_t otgCtlMask = 0;
    uint32_t otgMenMask = 0;
    for (uint32_t i = 0; i < blk.maxOtg; ++i) {
        const uint32_t off = i * blk.otgStride;
        if ((pci.readReg32(blk.dcnBase + hw::kOtgControl + off) & 1U) != 0U) {
            otgCtlMask |= (1U << i);
        }
        if ((pci.readReg32(blk.dcnBase + blk.otgMasterEnOffset + off) & 1U) != 0U) {
            otgMenMask |= (1U << i);
        }
    }
    setIgpuProp32("turboapu-audio-otg-mask", otgCtlMask);
    setIgpuProp32("turboapu-audio-otg-mast", otgMenMask);

    char key[48];
    for (uint32_t dig = 0; dig < blk.maxDig; ++dig) {
        const uint32_t off = dig * blk.digStride;
        snprintf(key, sizeof(key), "turboapu-audio-dig%u-be", dig);
        setIgpuProp32(key, pci.readReg32(blk.dcnBase + hw::kDigBeCntl + off));
        snprintf(key, sizeof(key), "turboapu-audio-dig%u-stat", dig);
        setIgpuProp32(key, pci.readReg32(blk.dcnBase + hw::kAfmtStatus + off));
        snprintf(key, sizeof(key), "turboapu-audio-dp%u-sec", dig);
        setIgpuProp32(key, pci.readReg32(blk.dcnBase + hw::kDpSecCtrl + off));
    }

    for (uint32_t ep = 0; ep < blk.maxAzEp; ++ep) {
        const AzaliaIndirectIo az(pci, blk.dcnBase, ep);
        snprintf(key, sizeof(key), "turboapu-audio-az%u-hot", ep);
        setIgpuProp32(key, az.get(hw::kAzSubPinCtrl));
        snprintf(key, sizeof(key), "turboapu-audio-az%u-spk", ep);
        setIgpuProp32(key, az.get(hw::kAzSubSpk));
        snprintf(key, sizeof(key), "turboapu-audio-az%u-cfmt", ep);
        setIgpuProp32(key, az.get(hw::kAzSubFmt));
    }
}

} // namespace TurboAPU::VegaGfx9
