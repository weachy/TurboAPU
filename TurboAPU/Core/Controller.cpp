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
Controller gController {};
} // namespace

Controller& Controller::singleton() {
    return gController;
}

void Controller::init() {
    if (initialized) {
        return;
    }
    initialized = true;

    Config::init();

    // Register target kext listeners during plugin-start so Lilu tracks them from early boot.
    VegaGfx9::VegaGfx9Backend::singleton().init();

    lilu.onPatcherLoadForce([](void* user, KernelPatcher& patcher) {
        static_cast<Controller*>(user)->onPatcherLoad(patcher);
    }, this);

    SYSLOG("TurboAPU", "TurboAPU %s initialized (Phase 1 Core)", xStringify(MODULE_VERSION));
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
