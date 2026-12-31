//
//  Rdna2Gfx103Backend.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/Rdna2Gfx103/Rdna2Accel.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Display.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Gfx.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Gfx103Backend.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Smu.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Vbios.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Vcn31.hpp>
#include <Backends/VegaGfx9/AudioDcn.hpp>
#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <Firmware/FirmwareStore.hpp>
#include <Headers/kern_util.hpp>
#include <Subsystems/Display/AgdpPolicy.hpp>
#include <Subsystems/Display/Backlight.hpp>
#include <Subsystems/UserSpace/UserPatchEngine.hpp>

namespace TurboAPU::Rdna2Gfx103 {

namespace {
Rdna2Gfx103Backend gRdna2Gfx103Backend {};
} // namespace

Rdna2Gfx103Backend& Rdna2Gfx103Backend::singleton() {
    return gRdna2Gfx103Backend;
}

void Rdna2Gfx103Backend::configure(const PciDevice& pci) {
    pciDev = &pci;
}

bool Rdna2Gfx103Backend::init() {
    if (initialized) {
        return true;
    }
    Subsystems::Display::Backlight::init();
    initialized = true;
    return true;
}

void Rdna2Gfx103Backend::processPatcher(KernelPatcher& patcher) {
    if (pciDev == nullptr || Config::current().disableRdna2) {
        return;
    }
    const auto& hwProfile = Controller::singleton().profile();
    const size_t preloaded = Firmware::FirmwareStore::preloadForProfile(hwProfile);
    const bool fwOk        = sliceRembrandtFirmware(hwProfile, fwBundle);
    SYSLOG("TurboAPU", "Rdna2Gfx103: preloaded=%zu fwSliced=%d", preloaded, fwOk ? 1 : 0);

    // Send DisallowGfxOff before HWLibs / PSP initialization touches GC power rails.
    const uint32_t smuVer = Rdna2Smu::querySmuVersion(*pciDev);
    const bool gfxOffOk   = Rdna2Smu::disallowGfxOff(*pciDev);
    SYSLOG("TurboAPU", "Rdna2Gfx103: smuVer=0x%08X disallowGfxOff=%d", smuVer, gfxOffOk ? 1 : 0);

    Rdna2Gfx::applyGoldenSettings(*pciDev);
    Rdna2Gfx::mirrorShaderArrayConfig(*pciDev);
    Rdna2Gfx::syncSdmaAddrConfig(*pciDev);

    // Read THM_TCON_CUR_TMP once for initial diagnostic telemetry.
    const uint32_t rawTemp = pciDev->isMmioReady() ? pciDev->readReg32(kThmTconCurTmp) : 0xFFFFFFFFU;
    const uint32_t tempMc  = decodeThmTconCurTmpMilliC(rawTemp);
    if (tempMc > 0U && pciDev->igpu() != nullptr) {
        pciDev->igpu()->setProperty("turboapu-temp-mc", tempMc, 32);
        SYSLOG("TurboAPU", "Rdna2Gfx103: THM_TCON_CUR_TMP=%u mC", tempMc);
    }

    Rdna2Vbios::init(patcher, *pciDev);
    Subsystems::UserSpace::UserPatchEngine::processPatcher(patcher);
    Subsystems::UserSpace::UserPatchEngine::publishDiagnostics(pciDev->igpu());
}

void Rdna2Gfx103Backend::processKext(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
    const auto& hwProfile = Controller::singleton().profile();
    if (pciDev == nullptr || Config::current().disableRdna2 || !hwProfile.supported ||
        hwProfile.architecture != ApuArchitecture::Rdna2Gfx103) {
        return;
    }
    if (id == Controller::kextLoadIndex(KextSlot::X6000HWLibs)) {
        Rdna2Firmware::processHwLibs(patcher, id, slide, size, fwBundle);
        Rdna2Smu::processHwLibs(patcher, id, slide, size, *pciDev);
        Rdna2Gfx::processHwLibs(patcher, id, slide, size, *pciDev);
        Rdna2Vcn31::processHwLibs(patcher, id, slide, size, *pciDev, fwBundle);
        Rdna2Accel::markHwLibsReady();
    } else if (id == Controller::kextLoadIndex(KextSlot::X6000)) {
        Rdna2Accel::processX6000(patcher, id, slide, size, *pciDev);
        Rdna2Vcn31::processX6000(patcher, id, slide, size);
    } else if (id == Controller::kextLoadIndex(KextSlot::X6000FB)) {
        Rdna2Accel::processX6000Fb(patcher, id, slide, size, *pciDev);
        Rdna2Display::processX6000Fb(patcher, id, slide, size, *pciDev, hwProfile);
    } else if (id == Controller::kextLoadIndex(KextSlot::AGDP)) {
        Subsystems::Display::AgdpPolicy::processKext(patcher, Controller::kextInfo(KextSlot::AGDP));
    } else if (id == Controller::kextLoadIndex(KextSlot::AppleGfxHda)) {
        VegaGfx9::AudioDcn::processAppleGfxHda(patcher, id, slide, size, hwProfile);
    } else if (id == Controller::kextLoadIndex(KextSlot::AppleBacklight)) {
        Subsystems::Display::Backlight::processAppleBacklight(patcher, Controller::kextInfo(KextSlot::AppleBacklight),
                                                              id, slide, size);
    } else if (id == Controller::kextLoadIndex(KextSlot::AppleMccs)) {
        Subsystems::Display::Backlight::processAppleMccsControl(patcher, id, slide, size);
    } else if (id == Controller::kextLoadIndex(KextSlot::Apfs)) {
        Subsystems::UserSpace::UserPatchEngine::processApfs(patcher, id, slide, size);
    }
}

} // namespace TurboAPU::Rdna2Gfx103
