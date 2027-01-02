//
//  VegaGfx9Backend.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AccelX5000.hpp>
#include <Subsystems/Display/AgdpPolicy.hpp>
#include <Backends/VegaGfx9/AtomVramPsp.hpp>
#include <Backends/VegaGfx9/AudioDcn.hpp>
#include <Subsystems/Display/Backlight.hpp>
#include <Backends/VegaGfx9/DisplayPipeVrr.hpp>
#include <Backends/VegaGfx9/DisplayX6000.hpp>
#include <Backends/VegaGfx9/DriverMatch.hpp>
#include <Firmware/FirmwareStore.hpp>
#include <Backends/VegaGfx9/VegaGfx9Backend.hpp>
#include <Core/Controller.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Subsystems/Media/VcnMediaController.hpp>
#include <Subsystems/Memory/X5000Memory.hpp>
#include <Subsystems/UserSpace/UserPatchEngine.hpp>

namespace TurboAPU::VegaGfx9 {

namespace {

VegaGfx9Backend gVegaGfx9Backend {};

} // namespace

VegaGfx9Backend& VegaGfx9Backend::singleton() {
    return gVegaGfx9Backend;
}

void VegaGfx9Backend::configure(const PciDevice& pci) {
    pciDev = &pci;
}

bool VegaGfx9Backend::init() {
    if (initialized) {
        return true;
    }
    initialized = true;
    Backlight::setTimingRecorder(DisplayX6000::recordTiming);
    Backlight::init();
    X5000Memory::init();
    return true;
}

void VegaGfx9Backend::processPatcher(KernelPatcher& patcher) {
    if (pciDev == nullptr) {
        return;
    }
    const auto& hwProfile = Controller::singleton().profile();
    DriverMatch::processPatcher(patcher, hwProfile);
    DriverMatch::apply(*pciDev, hwProfile);
    const auto fw = FirmwareStore::requiredFirmware(hwProfile);
    const size_t preloaded = FirmwareStore::preloadForProfile(hwProfile);
    DBGLOG("TurboAPU", "VegaGfx9 firmware profile: gpu_info=%s dmcu=%s preloaded=%zu",
           fw.gpuInfoName != nullptr ? fw.gpuInfoName : "none", fw.dmcuName != nullptr ? fw.dmcuName : "none",
           preloaded);
    Subsystems::UserSpace::UserPatchEngine::processPatcher(patcher);
    auto* igpu = pciDev->igpu();
    Subsystems::UserSpace::UserPatchEngine::publishDiagnostics(igpu);
    Subsystems::Media::VcnMediaController::publishDiagnostics(igpu);
    AtomVramPsp::publishDiagnostics(igpu);
    AccelX5000::publishDiagnostics(igpu);
    AccelX5000::publishDiagnosticsStructural(igpu);
    DisplayX6000::publishDiagnostics(igpu);
}

void VegaGfx9Backend::processKext(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
    const auto& hwProfile = Controller::singleton().profile();
    if (pciDev == nullptr || !hwProfile.supported || hwProfile.architecture != ApuArchitecture::VegaGfx9) {
        DBGLOG("TurboAPU", "VegaGfx9: kext early-out");
        return;
    }
    const bool hasExtAmd = pciDev->hasExternalAmdGpu();
    if (id == Controller::kextLoadIndex(KextSlot::X5000)) {
        DBGLOG("TurboAPU", "VegaGfx9: kext X5000 accel");
        X5000Memory::processX5000(patcher, id, slide, size);
        AccelX5000::processX5000(patcher, id, slide, size, hwProfile);
        Subsystems::Media::VcnMediaController::processX5000(patcher, id, slide, size, hwProfile, hasExtAmd);
        if (pciDev != nullptr) {
            AccelX5000::publishDiagnostics(pciDev->igpu());
            AccelX5000::publishDiagnosticsStructural(pciDev->igpu());
            Subsystems::Media::VcnMediaController::publishDiagnostics(pciDev->igpu());
        }
    } else if (id == Controller::kextLoadIndex(KextSlot::X5000HWServices)) {
        DBGLOG("TurboAPU", "VegaGfx9: kext X5000HWServices");
        AccelX5000::processHWServices(patcher, id, slide, size, hwProfile);
    } else if (id == Controller::kextLoadIndex(KextSlot::X5000HWLibs)) {
        DBGLOG("TurboAPU", "VegaGfx9: kext X5000HWLibs");
        AccelX5000::processHWLibs(patcher, id, slide, size, hwProfile);
        Subsystems::Media::VcnMediaController::processHWLibs(patcher, id, slide, size, hwProfile, hasExtAmd);
        if (pciDev != nullptr) {
            AccelX5000::publishHwLibsDiagnostics(pciDev->igpu());
            Subsystems::Media::VcnMediaController::publishDiagnostics(pciDev->igpu());
        }
    } else if (id == Controller::kextLoadIndex(KextSlot::X6000FB)) {
        DBGLOG("TurboAPU", "VegaGfx9: kext X6000FB");
        DisplayX6000::processFramebuffer(patcher, id, slide, size, hwProfile);
        if (pciDev != nullptr) {
            AtomVramPsp::publishDiagnostics(pciDev->igpu());
            DisplayX6000::publishDiagnostics(pciDev->igpu());
        }
    } else if (id == Controller::kextLoadIndex(KextSlot::AGDP)) {
        DBGLOG("TurboAPU", "VegaGfx9: kext AGDP");
        AgdpPolicy::processKext(patcher, Controller::kextInfo(KextSlot::AGDP));
    } else if (id == Controller::kextLoadIndex(KextSlot::IOAccel)) {
        DBGLOG("TurboAPU", "VegaGfx9: kext IOAccel");
        X5000Memory::processIOAccelerator(patcher, id, slide, size);
        DisplayPipeVrr::processIOAccelerator(patcher, id, slide, size);
    } else if (id == Controller::kextLoadIndex(KextSlot::X6000)) {
        DBGLOG("TurboAPU", "VegaGfx9: kext X6000 accel");
        Subsystems::Media::VcnMediaController::processX6000(patcher, id, slide, size, hwProfile, hasExtAmd);
        if (pciDev != nullptr) {
            Subsystems::Media::VcnMediaController::publishDiagnostics(pciDev->igpu());
        }
    } else if (id == Controller::kextLoadIndex(KextSlot::AppleGfxHda)) {
        DBGLOG("TurboAPU", "VegaGfx9: kext AppleGFXHDA");
        AudioDcn::processAppleGfxHda(patcher, id, slide, size, hwProfile);
    } else if (id == Controller::kextLoadIndex(KextSlot::Apfs)) {
        DBGLOG("TurboAPU", "VegaGfx9: kext apfs");
        Subsystems::UserSpace::UserPatchEngine::processApfs(patcher, id, slide, size);
    } else if (id == Controller::kextLoadIndex(KextSlot::AppleBacklight)) {
        DBGLOG("TurboAPU", "VegaGfx9: kext AppleBacklight");
        Backlight::processAppleBacklight(patcher, Controller::kextInfo(KextSlot::AppleBacklight), id, slide, size);
    } else if (id == Controller::kextLoadIndex(KextSlot::AppleMccs)) {
        DBGLOG("TurboAPU", "VegaGfx9: kext AppleMCCSControl");
        Backlight::processAppleMccsControl(patcher, id, slide, size);
    }
}

} // namespace TurboAPU::VegaGfx9
