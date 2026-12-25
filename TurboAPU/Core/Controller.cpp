//
//  Controller.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/VegaGfx9Backend.hpp>
#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>

namespace TurboAPU {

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
const char* kPathX6000HW[] = {
    "/System/Library/Extensions/AMDRadeonX6000HWServices.kext/Contents/MacOS/AMDRadeonX6000HWServices",
};
const char* kPathX6000HWLibs[] = {
    "/System/Library/Extensions/AMDRadeonX6000HWServices.kext/Contents/PlugIns/AMDRadeonX6000HWLibs.kext/Contents/MacOS/AMDRadeonX6000HWLibs",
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

KernelPatcher::KextInfo kTargetKexts[static_cast<size_t>(KextSlot::Count)] = {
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
    {"com.apple.kext.AMDRadeonX6000HWServices", kPathX6000HW, arrsize(kPathX6000HW), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
    {"com.apple.kext.AMDRadeonX6000HWLibs", kPathX6000HWLibs, arrsize(kPathX6000HWLibs), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
    {"com.apple.driver.AppleGFXHDA", kPathAppleGfxHda, arrsize(kPathAppleGfxHda), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
    {"com.apple.filesystems.apfs", kPathApfs, arrsize(kPathApfs), {true}, {}, KernelPatcher::KextInfo::Unloaded},
    {"com.apple.driver.AppleBacklight", kPathAppleBacklight, arrsize(kPathAppleBacklight), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
    {"com.apple.driver.AppleMCCSControl", kPathAppleMccs, arrsize(kPathAppleMccs), {true}, {},
     KernelPatcher::KextInfo::Unloaded},
};

Controller gController {};
} // namespace

Controller& Controller::singleton() {
    return gController;
}

KernelPatcher::KextInfo* Controller::kextInfo(KextSlot slot) {
    const size_t idx = static_cast<size_t>(slot);
    if (idx >= static_cast<size_t>(KextSlot::Count)) {
        return nullptr;
    }
    return &kTargetKexts[idx];
}

size_t Controller::kextLoadIndex(KextSlot slot) {
    const auto* info = kextInfo(slot);
    return info != nullptr ? info->loadIndex : KernelPatcher::KextInfo::Unloaded;
}

void Controller::init() {
    if (initialized) {
        return;
    }
    initialized = true;

    Config::init();

    // Register a single centralized target kext listener table during plugin-start
    // so Lilu tracks all candidate kexts from early boot, then dispatch strictly to
    // the active backend selected in onPatcherLoad().
    lilu.onKextLoadForce(
        kTargetKexts, static_cast<size_t>(KextSlot::Count),
        [](void* user, KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
            static_cast<Controller*>(user)->onKextLoad(patcher, id, slide, size);
        },
        this);

    lilu.onPatcherLoadForce([](void* user, KernelPatcher& patcher) {
        static_cast<Controller*>(user)->onPatcherLoad(patcher);
    }, this);

    SYSLOG("TurboAPU", "TurboAPU %s initialized (Phase 1 Core)", xStringify(MODULE_VERSION));
}

void Controller::onKextLoad(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
    if (activeBackend == nullptr) {
        return;
    }
    activeBackend->processKext(patcher, id, slide, size);
}

void Controller::onPatcherLoad(KernelPatcher& patcher) {
    if (!pciDevice.probe()) {
        DBGLOG("TurboAPU", "No supported AMD APU detected on PCI bus");
        return;
    }

    hwProfile = lookupApuProfile(pciDevice.deviceId(), pciDevice.pciRevision());

    const auto dualGpu = evaluateDualGpuPolicy(pciDevice.externalDgpuKind(), Config::current().forceIgpu);
    if (dualGpu == DualGpuDecision::YieldToAmdX6000) {
        SYSLOG("TurboAPU",
               "Detected Apple AMDRadeonX6000 dGPU (0x%04X); prioritizing dGPU and skipping iGPU %s (0x%04X)",
               pciDevice.externalAmdX6000DeviceId(), hwProfile.name, pciDevice.deviceId());
        pciDevice.publishDiagnostics(hwProfile, "yielded-to-x6000-dgpu");
        activeBackend = nullptr;
        return;
    }
    if (dualGpu == DualGpuDecision::YieldToNvidiaDriver) {
        SYSLOG("TurboAPU",
               "Detected active NVIDIA dGPU (0x%04X); yielding to NVIDIA driver and skipping iGPU %s (0x%04X)",
               pciDevice.externalNvidiaDeviceId(), hwProfile.name, pciDevice.deviceId());
        pciDevice.publishDiagnostics(hwProfile, "yielded-to-nvidia-dgpu");
        activeBackend = nullptr;
        return;
    }

    if (!hwProfile.supported) {
        SYSLOG("TurboAPU", "Detected %s APU (0x%04X rev 0x%02X) — architecture reserved, backend not active",
               hwProfile.name, pciDevice.deviceId(), pciDevice.pciRevision());
        pciDevice.publishDiagnostics(hwProfile, "reserved-arch");
        activeBackend = nullptr;
        return;
    }

    if (hwProfile.architecture == ApuArchitecture::VegaGfx9) {
        auto& backend = VegaGfx9::VegaGfx9Backend::singleton();
        backend.configure(pciDevice);
        if (backend.init()) {
            activeBackend = &backend;
            pciDevice.mapMmio();
            hwProfile     = refineApuProfileWithDevRevision(hwProfile, pciDevice.readDevRevision());
            SYSLOG("TurboAPU",
                   "APU=%s (0x%04X rev 0x%02X devRev 0x%X) DCN=%s VCN=%s extGPU=%d extAmdX6000=%d",
                   hwProfile.name, pciDevice.deviceId(), pciDevice.pciRevision(), pciDevice.readDevRevision(),
                   dcnVersionName(hwProfile.dcn), vcnVersionName(hwProfile.vcn), pciDevice.hasExternalGpu() ? 1 : 0,
                   pciDevice.hasExternalAmdX6000Gpu() ? 1 : 0);
            pciDevice.publishDiagnostics(hwProfile, "vega-gfx9-active");
            activeBackend->processPatcher(patcher);
            return;
        }
    }

    SYSLOG("TurboAPU",
           "APU=%s (0x%04X rev 0x%02X) DCN=%s VCN=%s extGPU=%d extAmdX6000=%d",
           hwProfile.name, pciDevice.deviceId(), pciDevice.pciRevision(), dcnVersionName(hwProfile.dcn),
           vcnVersionName(hwProfile.vcn), pciDevice.hasExternalGpu() ? 1 : 0,
           pciDevice.hasExternalAmdX6000Gpu() ? 1 : 0);
    pciDevice.publishDiagnostics(hwProfile, "phase1-ready");
}

} // namespace TurboAPU

extern "C" void turboapu_controller_init() {
    TurboAPU::Controller::singleton().init();
}
