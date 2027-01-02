//
//  DriverMatch.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AtomVramPsp.hpp>
#include <Backends/VegaGfx9/DriverMatch.hpp>
#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <Subsystems/Media/VcnMediaController.hpp>
#include <Headers/kern_patcher.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOCatalogue.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <string.h>

namespace TurboAPU::VegaGfx9 {

namespace {

constexpr size_t kAtomBiosRomSize   = 0x10000;
constexpr size_t kAcpiRomChunkBytes = 0x1000;

bool gPersonalitiesRegistered = false;
bool gAddDriversHooked        = false;
uint16_t gTargetDeviceId      = 0;
ApuFamily gTargetFamily       = ApuFamily::Unknown;
DcnVersion gTargetDcn         = DcnVersion::None;
mach_vm_address_t gOrgAddDrivers = 0;

void setBoolProp(OSDictionary* dict, const char* key, bool val) {
    if (dict == nullptr || key == nullptr) {
        return;
    }
    if (auto* b = OSBoolean::withBoolean(val)) {
        dict->setObject(key, b);
        b->release();
    }
}

void setU32Prop(OSDictionary* dict, const char* key, uint32_t val) {
    if (dict == nullptr || key == nullptr) {
        return;
    }
    if (auto* n = OSNumber::withNumber(val, 32)) {
        dict->setObject(key, n);
        n->release();
    }
}

void setStringProp(OSDictionary* dict, const char* key, const char* val) {
    if (dict == nullptr || key == nullptr || val == nullptr) {
        return;
    }
    if (auto* s = OSString::withCString(val)) {
        dict->setObject(key, s);
        s->release();
    }
}

/**
 * Mirrors VcnMediaController::publishAcceleratorProperties() into the X5000
 * accelerator personality. Apple's stock X5000 personality ships the GVA keys
 * for VCN 2.x, so cloned personalities must be rewritten to the active VCN
 * generation's capability set (VCN 1.0 decode-only by default; HEVC decode and
 * AVC/HEVC encode only when explicitly enabled by boot-args).
 */
void applyVcnGvaPersonalityProperties(OSDictionary* dict) {
    namespace Media = TurboAPU::Subsystems::Media;
    if (dict == nullptr) {
        return;
    }
    const auto& ctrl    = Controller::singleton();
    const auto& profile = ctrl.profile();
    const auto& cfg     = Config::current();
    const bool external = ctrl.pci().hasExternalAmdGpu();
    if (Media::selectCodecMask(profile, cfg, external) == Media::CodecNone) {
        return;
    }
    const auto caps = Media::selectVcnCodecCapabilities(profile, cfg, external);

    setStringProp(dict, "IODVDBundleName", "AMDRadeonVADriver2");
    setStringProp(dict, "IOGVACodec", "AMDVCN2");

    dict->removeObject("IOGVAH264EncodeCapabilities");
    if (caps.h264Encode) {
        if (auto* h264Enc = OSDictionary::withCapacity(2)) {
            setU32Prop(h264Enc, "VTQualityRating", 50U);
            setU32Prop(h264Enc, "VTRating", 350U);
            dict->setObject("IOGVAH264EncodeCapabilities", h264Enc);
            h264Enc->release();
        }
    }

    dict->removeObject("IOGVAHEVCDecode");
    dict->removeObject("IOGVAHEVCDecodeCapabilities");
    if (caps.hevcDecode) {
        setStringProp(dict, "IOGVAHEVCDecode", "1");
        uint32_t profiles[3] {};
        uint32_t profileCount = 0U;
        profiles[profileCount++] = 1U;
        if (caps.hevcDecodeMain10) {
            profiles[profileCount++] = 2U;
        }
        if (caps.hevcDecodeMainStillPicture) {
            profiles[profileCount++] = 3U;
        }
        if (auto* hevcDec = OSDictionary::withCapacity(2)) {
            if (auto* details = OSDictionary::withCapacity(profileCount)) {
                const char* const profileKeys[3] = {"1", "2", "3"};
                for (uint32_t i = 0U; i < profileCount; ++i) {
                    if (auto* det = OSDictionary::withCapacity(1)) {
                        setU32Prop(det, "VTMaxDecodeLevel", 153U);
                        details->setObject(profileKeys[profiles[i] - 1U], det);
                        det->release();
                    }
                }
                hevcDec->setObject("VTPerProfileDetails", details);
                details->release();
            }
            if (auto* arr = OSArray::withCapacity(profileCount)) {
                for (uint32_t i = 0U; i < profileCount; ++i) {
                    if (auto* n = OSNumber::withNumber(profiles[i], 32)) {
                        arr->setObject(n);
                        n->release();
                    }
                }
                hevcDec->setObject("VTSupportedProfileArray", arr);
                arr->release();
            }
            dict->setObject("IOGVAHEVCDecodeCapabilities", hevcDec);
            hevcDec->release();
        }
    }

    dict->removeObject("IOGVAHEVCEncode");
    dict->removeObject("IOGVAHEVCEncodeCapabilities");
    if (caps.hevcEncode) {
        setStringProp(dict, "IOGVAHEVCEncode", "1");
        if (auto* hevcEnc = OSDictionary::withCapacity(4)) {
            if (auto* details = OSDictionary::withCapacity(1)) {
                if (auto* det = OSDictionary::withCapacity(1)) {
                    setU32Prop(det, "VTMaxEncodeLevel", 153U);
                    details->setObject("1", det);
                    det->release();
                }
                hevcEnc->setObject("VTPerProfileDetails", details);
                details->release();
            }
            setU32Prop(hevcEnc, "VTQualityRating", 50U);
            setU32Prop(hevcEnc, "VTRating", 350U);
            if (auto* arr = OSArray::withCapacity(1)) {
                if (auto* n = OSNumber::withNumber(1U, 32)) {
                    arr->setObject(n);
                    n->release();
                }
                hevcEnc->setObject("VTSupportedProfileArray", arr);
                arr->release();
            }
            dict->setObject("IOGVAHEVCEncodeCapabilities", hevcEnc);
            hevcEnc->release();
        }
    }
}

/**
 * Evaluates the ACPI _ROM(offset, length) method on `igpu`'s acpi-device
 * in 4KB chunks up to 64KB. Returns a retained OSData* if a valid 0x55AA
 * ATOMBIOS image is returned, or nullptr otherwise.
 */
OSData* readAcpiRomImage(IORegistryEntry* igpu) {
    if (igpu == nullptr) {
        return nullptr;
    }
    auto* acpiDev = OSDynamicCast(IOACPIPlatformDevice, igpu->getProperty("acpi-device"));
    if (acpiDev == nullptr) {
        return nullptr;
    }

    auto* rom = OSData::withCapacity(static_cast<unsigned int>(kAtomBiosRomSize));
    if (rom == nullptr) {
        return nullptr;
    }

    for (uint32_t offset = 0; offset < kAtomBiosRomSize; offset += kAcpiRomChunkBytes) {
        OSObject* params[2] = {
            OSNumber::withNumber(offset, 32),
            OSNumber::withNumber(static_cast<uint32_t>(kAcpiRomChunkBytes), 32),
        };
        if (params[0] == nullptr || params[1] == nullptr) {
            OSSafeReleaseNULL(params[0]);
            OSSafeReleaseNULL(params[1]);
            break;
        }
        OSObject* result   = nullptr;
        const IOReturn ret = acpiDev->evaluateObject("_ROM", &result, params, 2);
        params[0]->release();
        params[1]->release();

        if (ret != kIOReturnSuccess || result == nullptr) {
            OSSafeReleaseNULL(result);
            break;
        }
        auto* chunk = OSDynamicCast(OSData, result);
        if (chunk == nullptr || chunk->getLength() == 0) {
            result->release();
            break;
        }
        rom->appendBytes(chunk->getBytesNoCopy(), chunk->getLength());
        const uint32_t got = chunk->getLength();
        result->release();
        if (got < kAcpiRomChunkBytes) {
            break;
        }
    }

    const auto* bytes = static_cast<const uint8_t*>(rom->getBytesNoCopy());
    if (rom->getLength() < 512 || bytes == nullptr || bytes[0] != 0x55 || bytes[1] != 0xAA) {
        rom->release();
        return nullptr;
    }
    return rom;
}

void injectAtomBiosProperty(IORegistryEntry* igpu, const HardwareProfile& profile) {
    if (igpu == nullptr || igpu->getProperty("ATY,bin_image") != nullptr) {
        return;
    }

    if (auto* acpiRom = readAcpiRomImage(igpu)) {
        igpu->setProperty("ATY,bin_image", acpiRom);
        igpu->setProperty("turboapu-rom-source", "acpi-_ROM");
        SYSLOG("TurboAPU", "DriverMatch: injected ATY,bin_image from ACPI _ROM (%u bytes)", acpiRom->getLength());
        acpiRom->release();
        return;
    }

    if (auto* pciDev = OSDynamicCast(IOPCIDevice, igpu)) {
        if (AtomVramPsp::publishVfctAtomBios(pciDev)) {
            return;
        }
    }

    (void)profile;
    igpu->setProperty("turboapu-rom-source", "deferred-to-vfct");
}

OSDictionary* buildPersonalityDict(const char* bundleId, const char* ioClass, const char* matchStr,
                                   uint32_t probeScore) {
    auto* dict = OSDictionary::withCapacity(6);
    if (dict == nullptr) {
        return nullptr;
    }

    auto setStr = [&](const char* key, const char* val) {
        if (auto* s = OSString::withCString(val)) {
            dict->setObject(key, s);
            s->release();
        }
    };

    setStr("CFBundleIdentifier", bundleId);
    setStr("IOClass", ioClass);
    setStr("IOProviderClass", "IOPCIDevice");
    setStr("IOPCIMatch", matchStr);

    setU32Prop(dict, "IOProbeScore", probeScore);
    return dict;
}

/**
 * Restores the Apple loading gate on a hand-built personality.
 *
 * Apple ships four personalities against the *same* IOPCIDevice and serialises
 * them with IOPropertyMatch. `LoadHWServices`, `LoadController` and
 * `LoadAccelerator` are all set by AMDRadeonX6000Framebuffer's
 * AmdGpuWrangler (all three strings live in that kext's __TEXT at
 * 0xC14F4A3 / 0xC14F4B2 / 0xC14F4C1), so the wrangler must start first and
 * hand the device on. A personality without the gate matches immediately,
 * starts before the controller exists, fails to register and never retries.
 */
void setPersonalityGate(OSDictionary* dict, const char* matchCategory, const char* gateProperty) {
    if (dict == nullptr) {
        return;
    }
    if (matchCategory != nullptr) {
        if (auto* cat = OSString::withCString(matchCategory)) {
            dict->setObject("IOMatchCategory", cat);
            cat->release();
        }
    }
    if (gateProperty != nullptr) {
        if (auto* gate = OSDictionary::withCapacity(1)) {
            if (auto* bTrue = OSBoolean::withBoolean(true)) {
                gate->setObject(gateProperty, bTrue);
                bTrue->release();
            }
            dict->setObject("IOPropertyMatch", gate);
            gate->release();
        }
    }
}

void tuneClonedPersonality(const char* bundleId, OSDictionary* dict, const char* matchStr,
                           ApuFamily family, DcnVersion dcn) {
    if (dict == nullptr || bundleId == nullptr || matchStr == nullptr) {
        return;
    }
    if (auto* match = OSString::withCString(matchStr)) {
        if (dict->getObject("IOPCIPrimaryMatch") != nullptr) {
            dict->setObject("IOPCIPrimaryMatch", match);
        }
        if (dict->getObject("IOPCIMatch") != nullptr) {
            dict->setObject("IOPCIMatch", match);
        }
        if (dict->getObject("IOPCIPrimaryMatch") == nullptr && dict->getObject("IOPCIMatch") == nullptr) {
            dict->setObject("IOPCIMatch", match);
        }
        match->release();
    }

    if (strcmp(bundleId, "com.apple.kext.AMDRadeonX6000Framebuffer") == 0) {
        setBoolProp(dict, "IOPCITunnelCompatible", true);
        auto* existing = OSDynamicCast(OSDictionary, dict->getObject("aty_properties"));
        auto* props    = existing != nullptr ? OSDictionary::withDictionary(existing) : OSDictionary::withCapacity(2);
        if (props != nullptr) {
            setU32Prop(props, "DalForceSingleDispPipeSplit", 1U);
            dict->setObject("aty_properties", props);
            props->release();
        }
        auto* existingCfg = OSDynamicCast(OSDictionary, dict->getObject("aty_config"));
        auto* cfg = existingCfg != nullptr ? OSDictionary::withDictionary(existingCfg) : OSDictionary::withCapacity(6);
        if (cfg != nullptr) {
            auto setCfgIfAbsent = [&](const char* k, bool v) {
                if (cfg->getObject(k) == nullptr) {
                    setBoolProp(cfg, k, v);
                }
            };
            setCfgIfAbsent("CFG_CORRECT_BLPT", true);
            setCfgIfAbsent("CFG_TRANS_WSRV", true);
            setCfgIfAbsent("CFG_UFL_CHK", false);
            setCfgIfAbsent("CFG_UFL_STP", false);
            setCfgIfAbsent("CFG_USE_DPT", true);
            dict->setObject("aty_config", cfg);
            cfg->release();
        }
    } else if (strcmp(bundleId, "com.apple.kext.AMDRadeonX5000") == 0) {
        applyVcnGvaPersonalityProperties(dict);
        setBoolProp(dict, "GPUTaskSingleChannel", true);
        setBoolProp(dict, "GPUDCCDisplayable", true);
        setU32Prop(dict, "GPUDebugNullClientMask", 0U);
        setU32Prop(dict, "GpuDebugPolicy", 0U);
        setU32Prop(dict, "IOKitDebug", 0U);
        setU32Prop(dict, "IOVARendererID", 16908288U);

        auto* existingSwip = OSDynamicCast(OSDictionary, dict->getObject("SWIP_properties"));
        auto* swip = existingSwip != nullptr ? OSDictionary::withDictionary(existingSwip) : OSDictionary::withCapacity(4);
        if (swip != nullptr) {
            setU32Prop(swip, "EnableSwVCNFWLoading", 0U);
            setU32Prop(swip, "EnableswGcFwLoading", 0U);
            setU32Prop(swip, "EnableswSdmaFwLoading", 0U);
            setU32Prop(swip, "EnableVCNDPG", dcn == DcnVersion::Dcn21 ? 1U : 0U);
            dict->setObject("SWIP_properties", swip);
            swip->release();
        }

        auto* existing = OSDynamicCast(OSDictionary, dict->getObject("cail_properties"));
        auto* cail     = existing != nullptr ? OSDictionary::withDictionary(existing) : OSDictionary::withCapacity(16);
        if (cail != nullptr) {
            setU32Prop(cail, "CAIL_DisableCailLoadUcode", 1U);
            setU32Prop(cail, "CAIL_DisableDynamicGfxMGPowerGating", 1U);
            setU32Prop(cail, "CAIL_DisableGfxCGPowerGating", 1U);
            setU32Prop(cail, "CAIL_DisableAllClockGating", 0U);
            setU32Prop(cail, "CAIL_DisableCpPowerGating", 0U);
            setU32Prop(cail, "CAIL_DisableGfxClockGating", 0U);
            setU32Prop(cail, "CAIL_DisablePCIConfigAsicReset", 0U);
            setU32Prop(cail, "CAIL_DisablePowerGating", 0U);
            setU32Prop(cail, "CAIL_DisableRlcSmuPGHandshake", 0U);
            setU32Prop(cail, "CAIL_DisableSAMUPowerGating", 0U);
            setU32Prop(cail, "CAIL_DisableStaticGfxMGPowerGating", 0U);
            setU32Prop(cail, "CAIL_EnableLBPWSupport", 0U);
            if (family == ApuFamily::Raven || family == ApuFamily::Raven2) {
                setU32Prop(cail, "CAIL_AsicRevForRlcFw", 161U);
                setU32Prop(cail, "CAIL_DisableSysClockGating", 1U);
            } else if (family == ApuFamily::Picasso) {
                setU32Prop(cail, "CAIL_AsicRevForRlcFw", 177U);
                setU32Prop(cail, "CAIL_DisableSysClockGating", 0U);
            } else {
                setU32Prop(cail, "CAIL_DisableSysClockGating", 0U);
            }
            dict->setObject("cail_properties", cail);
            cail->release();
        }
    } else if (strcmp(bundleId, "com.apple.kext.AMDRadeonX5000HWServices") == 0) {
        setBoolProp(dict, "IOPCITunnelCompatible", true);
    }
    setBoolProp(dict, "TurboAPUCloned", true);
}

bool wrapAddDrivers(void* self, OSArray* drivers, bool doNubMatching) {
    if (drivers != nullptr && gTargetDeviceId != 0) {
        char matchStr[16] {};
        if (formatPciPrimaryMatch(gTargetDeviceId, matchStr, sizeof(matchStr))) {
            const uint32_t origCount = drivers->getCount();
            for (uint32_t i = 0; i < origCount; ++i) {
                auto* orig = OSDynamicCast(OSDictionary, drivers->getObject(i));
                if (orig == nullptr || orig->getObject("TurboAPUCloned") != nullptr) {
                    continue;
                }
                auto* bid = OSDynamicCast(OSString, orig->getObject("CFBundleIdentifier"));
                if (bid == nullptr) {
                    continue;
                }
                const char* bstr = bid->getCStringNoCopy();
                if (bstr == nullptr) {
                    continue;
                }
                auto* ioClassObj = OSDynamicCast(OSString, orig->getObject("IOClass"));
                const char* ioClassStr = ioClassObj != nullptr ? ioClassObj->getCStringNoCopy() : nullptr;
                if (ioClassStr == nullptr) {
                    continue;
                }
                const bool isTarget =
                    (strcmp(bstr, "com.apple.kext.AMDRadeonX6000Framebuffer") == 0 &&
                     (strcmp(ioClassStr, "AMDRadeonX6000_AmdGpuWrangler") == 0 ||
                      strcmp(ioClassStr, "AMDRadeonX6000_AmdRadeonControllerNavi10") == 0)) ||
                    (strcmp(bstr, "com.apple.kext.AMDRadeonX5000") == 0 &&
                     strcmp(ioClassStr, "AMDRadeonX5000_AMDVega10GraphicsAccelerator") == 0) ||
                    (strcmp(bstr, "com.apple.kext.AMDRadeonX5000HWServices") == 0 &&
                     strcmp(ioClassStr, "AMDRadeonX5000_AMDRadeonHWServicesVega") == 0);
                if (!isTarget) {
                    continue;
                }
                if (auto* cloned = OSDictionary::withDictionary(orig)) {
                    tuneClonedPersonality(bstr, cloned, matchStr, gTargetFamily, gTargetDcn);
                    drivers->setObject(cloned);
                    cloned->release();
                    gPersonalitiesRegistered = true;
                }
            }
        }
    }
    if (gOrgAddDrivers != 0) {
        return reinterpret_cast<bool (*)(void*, OSArray*, bool)>(gOrgAddDrivers)(self, drivers, doNubMatching);
    }
    return true;
}

void registerApuPersonalities(uint16_t deviceId, const HardwareProfile& profile) {
    gTargetDeviceId = deviceId;
    gTargetFamily   = profile.family;
    gTargetDcn      = profile.dcn;
    if (gPersonalitiesRegistered || gIOCatalogue == nullptr) {
        return;
    }
    char matchStr[16] {};
    if (!formatPciPrimaryMatch(deviceId, matchStr, sizeof(matchStr))) {
        return;
    }

    auto* arr = OSArray::withCapacity(4);
    if (arr == nullptr) {
        return;
    }

    if (auto* wrangler = buildPersonalityDict("com.apple.kext.AMDRadeonX6000Framebuffer",
                                              "AMDRadeonX6000_AmdGpuWrangler", matchStr, 60000)) {
        // The wrangler is intentionally ungated: it is the component that sets
        // LoadHWServices / LoadController / LoadAccelerator on the provider.
        setBoolProp(wrangler, "IOPCITunnelCompatible", true);
        setPersonalityGate(wrangler, "IOFramebuffer", nullptr);
        arr->setObject(wrangler);
        wrangler->release();
    }

    if (auto* ctrl = buildPersonalityDict("com.apple.kext.AMDRadeonX6000Framebuffer",
                                          "AMDRadeonX6000_AmdRadeonControllerNavi10", matchStr, 6000)) {
        if (auto* cat = OSString::withCString("ATIFramebuffer")) {
            ctrl->setObject("IOMatchCategory", cat);
            cat->release();
        }
        setBoolProp(ctrl, "IOPCITunnelCompatible", true);
        setBoolProp(ctrl, "IOPCIUseDeviceMapper", true);
        if (auto* propMatch = OSDictionary::withCapacity(1)) {
            setBoolProp(propMatch, "LoadController", true);
            ctrl->setObject("IOPropertyMatch", propMatch);
            propMatch->release();
        }
        tuneClonedPersonality("com.apple.kext.AMDRadeonX6000Framebuffer", ctrl, matchStr, profile.family, profile.dcn);
        arr->setObject(ctrl);
        ctrl->release();
    }

    if (auto* x5000 = buildPersonalityDict("com.apple.kext.AMDRadeonX5000",
                                           "AMDRadeonX5000_AMDVega10GraphicsAccelerator", matchStr, 65000)) {
        tuneClonedPersonality("com.apple.kext.AMDRadeonX5000", x5000, matchStr, profile.family, profile.dcn);
        setPersonalityGate(x5000, "IOAccelerator", "LoadAccelerator");
        arr->setObject(x5000);
        x5000->release();
    }

    if (auto* hw = buildPersonalityDict("com.apple.kext.AMDRadeonX5000HWServices",
                                        "AMDRadeonX5000_AMDRadeonHWServicesVega", matchStr, 65000)) {
        tuneClonedPersonality("com.apple.kext.AMDRadeonX5000HWServices", hw, matchStr, profile.family, profile.dcn);
        setPersonalityGate(hw, "AMDRadeonX5000HWServices", "LoadHWServices");
        arr->setObject(hw);
        hw->release();
    }

    if (auto* gfxHda = buildPersonalityDict("com.apple.driver.AppleGFXHDA", "AppleGFXHDAController",
                                            "0x15DE1002 0x16371002", 0)) {
        setBoolProp(gfxHda, "IOPCITunnelCompatible", true);
        setBoolProp(gfxHda, "IOPCIUseDeviceMapper", true);
        arr->setObject(gfxHda);
        gfxHda->release();
    }

    if (arr->getCount() > 0) {
        const bool ok            = gIOCatalogue->addDrivers(arr, true);
        gPersonalitiesRegistered = ok;
        SYSLOG("TurboAPU", "DriverMatch: IOCatalogue::addDrivers(%s) -> %s (%u personalities)", matchStr,
               ok ? "ok" : "failed", static_cast<unsigned>(arr->getCount()));
        SYSLOG("TurboAPU", "DriverMatch: gates wrangler=IOFramebuffer ctrl=ATIFramebuffer/LoadController "
                           "accel=IOAccelerator/LoadAccelerator hws=HWServices/LoadHWServices");
    }
    arr->release();
}

} // namespace

void DriverMatch::processPatcher(KernelPatcher& patcher, const HardwareProfile& profile) {
    gTargetDeviceId = profile.deviceId;
    gTargetFamily   = profile.family;
    gTargetDcn      = profile.dcn;
    if (gAddDriversHooked) {
        return;
    }
    KernelPatcher::RouteRequest req {"__ZN11IOCatalogue10addDriversEP7OSArrayb",
                                     reinterpret_cast<mach_vm_address_t>(wrapAddDrivers), gOrgAddDrivers};
    if (patcher.routeMultipleLong(KernelPatcher::KernelID, &req, 1)) {
        gAddDriversHooked = true;
    } else {
        patcher.clearError();
    }
}

void DriverMatch::apply(const PciDevice& pci, const HardwareProfile& profile) {
    auto* igpu = pci.igpu();
    if (igpu == nullptr) {
        return;
    }

    igpu->setProperty("turboapu-backend", "VegaGfx9");
    igpu->setProperty("turboapu-dcn", dcnVersionName(profile.dcn));
    igpu->setProperty("device_type", "display");

    char matchStr[16] {};
    if (formatPciPrimaryMatch(pci.deviceId(), matchStr, sizeof(matchStr))) {
        igpu->setProperty("turboapu-pci-match", matchStr);
    }

    if (igpu->getProperty("AAPL,slot-name") == nullptr) {
        const char slotName[] = "built-in";
        if (auto* data = OSData::withBytes(slotName, sizeof(slotName))) {
            igpu->setProperty("AAPL,slot-name", data);
            data->release();
        }
    }
    if (igpu->getProperty("hda-gfx") == nullptr) {
        igpu->setProperty("hda-gfx", "onboard-1");
    }
    if (igpu->getProperty("built-in") == nullptr) {
        const uint8_t builtInVal = 0x00;
        if (auto* data = OSData::withBytes(&builtInVal, sizeof(builtInVal))) {
            igpu->setProperty("built-in", data);
            data->release();
        }
    }

    injectAtomBiosProperty(igpu, profile);
    registerApuPersonalities(pci.deviceId(), profile);

    DBGLOG("TurboAPU", "VegaGfx9 DriverMatch applied for %s (0x%04X, %s)", profile.name, pci.deviceId(),
           dcnVersionName(profile.dcn));
}

} // namespace TurboAPU::VegaGfx9
