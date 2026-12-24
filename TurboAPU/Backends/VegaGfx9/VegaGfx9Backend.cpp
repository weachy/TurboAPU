//
//  VegaGfx9Backend.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AccelX5000.hpp>
#include <Backends/VegaGfx9/AgdpPolicy.hpp>
#include <Backends/VegaGfx9/AtomVramPsp.hpp>
#include <Backends/VegaGfx9/AudioDcn.hpp>
#include <Backends/VegaGfx9/Backlight.hpp>
#include <Backends/VegaGfx9/DisplayPipeVrr.hpp>
#include <Backends/VegaGfx9/DisplayX6000.hpp>
#include <Backends/VegaGfx9/DriverMatch.hpp>
#include <Backends/VegaGfx9/FirmwareStore.hpp>
#include <Backends/VegaGfx9/VegaGfx9Backend.hpp>
#include <Core/Controller.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Subsystems/Media/VcnMediaController.hpp>
#include <Subsystems/Memory/X5000Memory.hpp>
#include <Subsystems/UserSpace/UserPatchEngine.hpp>

namespace TurboAPU::VegaGfx9 {

namespace {

const char* kPathX5000[] = {
    "/System/Library/Extensions/AMDRadeonX5000.kext/Contents/MacOS/AMDRadeonX5000",
};
const char* kPathX5000HW[] = {
    "/System/Library/Extensions/AMDRadeonX5000HWServices.kext/Contents/MacOS/AMDRadeonX5000HWServices",
};
const char* kPathX5000HWLibs[] = {
    "/System/Library/Extensions/AMDRadeonX5000HWServices.kext/Contents/PlugIns/AMDRadeonX5000HWLibs.kext/Contents/MacOS/AMDRadeonX5000HWLibs",
};
const char* kPathX6000FB[] = {
    "/System/Library/Extensions/AMDRadeonX6000Framebuffer.kext/Contents/MacOS/AMDRadeonX6000Framebuffer",
};
const char* kPathAGDP[] = {
    "/System/Library/Extensions/AppleGraphicsControl.kext/Contents/PlugIns/AppleGraphicsDevicePolicy.kext/Contents/MacOS/AppleGraphicsDevicePolicy",
};
const char* kPathIOAccel[] = {
    "/System/Library/Extensions/IOAcceleratorFamily2.kext/Contents/MacOS/IOAcceleratorFamily2",
};
const char* kPathX6000[] = {
    "/System/Library/Extensions/AMDRadeonX6000.kext/Contents/MacOS/AMDRadeonX6000",
};
const char* kPathAppleGfxHda[] = {
    "/System/Library/Extensions/AppleGFXHDA.kext/Contents/MacOS/AppleGFXHDA",
};
const char* kPathApfs[] = {
    "/System/Library/Extensions/apfs.kext/Contents/MacOS/apfs",
};
const char* kPathAppleBacklight[] = {
    "/System/Library/Extensions/AppleBacklight.kext/Contents/MacOS/AppleBacklight",
};
const char* kPathAppleMccs[] = {
    "/System/Library/Extensions/AppleMCCSControl.kext/Contents/MacOS/AppleMCCSControl",
};

enum KextIndex : size_t {
    kKextX5000 = 0,
    kKextX5000HW,
    kKextX5000HWLibs,
    kKextX6000FB,
    kKextAGDP,
    kKextIOAccel,
    kKextX6000,
    kKextAppleGfxHda,
    kKextApfs,
    kKextAppleBacklight,
    kKextAppleMccs,
    kKextCount,
};

KernelPatcher::KextInfo kTargetKexts[kKextCount] = {
    {"com.apple.kext.AMDRadeonX5000", kPathX5000, arrsize(kPathX5000), {true}, {}, KernelPatcher::KextInfo::Unloaded},
    {"com.apple.kext.AMDRadeonX5000HWServices", kPathX5000HW, arrsize(kPathX5000HW), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
    {"com.apple.kext.AMDRadeonX5000HWLibs", kPathX5000HWLibs, arrsize(kPathX5000HWLibs), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
    {"com.apple.kext.AMDRadeonX6000Framebuffer", kPathX6000FB, arrsize(kPathX6000FB), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
    {"com.apple.driver.AppleGraphicsDevicePolicy", kPathAGDP, arrsize(kPathAGDP), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
    {"com.apple.iokit.IOAcceleratorFamily2", kPathIOAccel, arrsize(kPathIOAccel), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
    {"com.apple.kext.AMDRadeonX6000", kPathX6000, arrsize(kPathX6000), {true}, {}, KernelPatcher::KextInfo::Unloaded},
    {"com.apple.driver.AppleGFXHDA", kPathAppleGfxHda, arrsize(kPathAppleGfxHda), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
    {"com.apple.filesystems.apfs", kPathApfs, arrsize(kPathApfs), {true}, {}, KernelPatcher::KextInfo::Unloaded},
    {"com.apple.driver.AppleBacklight", kPathAppleBacklight, arrsize(kPathAppleBacklight), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
    {"com.apple.driver.AppleMCCSControl", kPathAppleMccs, arrsize(kPathAppleMccs), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
};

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
    Backlight::init();
    X5000Memory::init();

    lilu.onKextLoadForce(
        kTargetKexts, kKextCount,
        [](void* user, KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
            static_cast<VegaGfx9Backend*>(user)->processKext(patcher, id, slide, size);
        },
        this);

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
    if (pciDev == nullptr || !hwProfile.supported) {
        DBGLOG("TurboAPU", "VegaGfx9: kext early-out");
        return;
    }
    const bool hasExtAmd = pciDev->hasExternalAmdGpu();
    if (id == kTargetKexts[kKextX5000].loadIndex) {
        DBGLOG("TurboAPU", "VegaGfx9: kext X5000 accel");
        X5000Memory::processX5000(patcher, id, slide, size);
        AccelX5000::processX5000(patcher, id, slide, size, hwProfile);
        Subsystems::Media::VcnMediaController::processX5000(patcher, id, slide, size, hwProfile, hasExtAmd);
        if (pciDev != nullptr) {
            AccelX5000::publishDiagnostics(pciDev->igpu());
            AccelX5000::publishDiagnosticsStructural(pciDev->igpu());
            Subsystems::Media::VcnMediaController::publishDiagnostics(pciDev->igpu());
        }
    } else if (id == kTargetKexts[kKextX5000HW].loadIndex) {
        DBGLOG("TurboAPU", "VegaGfx9: kext X5000HWServices");
        AccelX5000::processHWServices(patcher, id, slide, size, hwProfile);
    } else if (id == kTargetKexts[kKextX5000HWLibs].loadIndex) {
        DBGLOG("TurboAPU", "VegaGfx9: kext X5000HWLibs");
        AccelX5000::processHWLibs(patcher, id, slide, size, hwProfile);
        if (pciDev != nullptr) {
            AccelX5000::publishHwLibsDiagnostics(pciDev->igpu());
        }
    } else if (id == kTargetKexts[kKextX6000FB].loadIndex) {
        DBGLOG("TurboAPU", "VegaGfx9: kext X6000FB");
        DisplayX6000::processFramebuffer(patcher, id, slide, size, hwProfile);
        if (pciDev != nullptr) {
            AtomVramPsp::publishDiagnostics(pciDev->igpu());
            DisplayX6000::publishDiagnostics(pciDev->igpu());
        }
    } else if (id == kTargetKexts[kKextAGDP].loadIndex) {
        DBGLOG("TurboAPU", "VegaGfx9: kext AGDP");
        AgdpPolicy::processKext(patcher, &kTargetKexts[kKextAGDP]);
    } else if (id == kTargetKexts[kKextIOAccel].loadIndex) {
        DBGLOG("TurboAPU", "VegaGfx9: kext IOAccel");
        X5000Memory::processIOAccelerator(patcher, id, slide, size);
        DisplayPipeVrr::processIOAccelerator(patcher, id, slide, size);
    } else if (id == kTargetKexts[kKextX6000].loadIndex) {
        DBGLOG("TurboAPU", "VegaGfx9: kext X6000 accel");
        Subsystems::Media::VcnMediaController::processX6000(patcher, id, slide, size, hwProfile, hasExtAmd);
        if (pciDev != nullptr) {
            Subsystems::Media::VcnMediaController::publishDiagnostics(pciDev->igpu());
        }
    } else if (id == kTargetKexts[kKextAppleGfxHda].loadIndex) {
        DBGLOG("TurboAPU", "VegaGfx9: kext AppleGFXHDA");
        AudioDcn::processAppleGfxHda(patcher, id, slide, size, hwProfile);
    } else if (id == kTargetKexts[kKextApfs].loadIndex) {
        DBGLOG("TurboAPU", "VegaGfx9: kext apfs");
        Subsystems::UserSpace::UserPatchEngine::processApfs(patcher, id, slide, size);
    } else if (id == kTargetKexts[kKextAppleBacklight].loadIndex) {
        DBGLOG("TurboAPU", "VegaGfx9: kext AppleBacklight");
        Backlight::processAppleBacklight(patcher, &kTargetKexts[kKextAppleBacklight], id, slide, size);
    } else if (id == kTargetKexts[kKextAppleMccs].loadIndex) {
        DBGLOG("TurboAPU", "VegaGfx9: kext AppleMCCSControl");
        Backlight::processAppleMccsControl(patcher, id, slide, size);
    }
}

} // namespace TurboAPU::VegaGfx9
