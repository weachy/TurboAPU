//
//  Controller.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Backends/IApuBackend.hpp>
#include <Core/HardwareProfile.hpp>
#include <Core/PciDevice.hpp>
#include <Headers/kern_patcher.hpp>
#include <stddef.h>

namespace TurboAPU {

enum class KextSlot : size_t {
    X5000 = 0,
    X5000HWServices,
    X5000HWLibs,
    X6000FB,
    AGDP,
    IOAccel,
    X6000,
    X6000HWServices,
    X6000HWLibs,
    AppleGfxHda,
    Apfs,
    AppleBacklight,
    AppleMccs,
    Count,
};

class Controller {
public:
    Controller() = default;
    static Controller& singleton();

    static KernelPatcher::KextInfo* kextInfo(KextSlot slot);
    static size_t kextLoadIndex(KextSlot slot);

    void init();

    const PciDevice& pci() const { return pciDevice; }
    const HardwareProfile& profile() const { return hwProfile; }

private:
    void onPatcherLoad(KernelPatcher& patcher);
    void onKextLoad(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size);

    PciDevice pciDevice {};
    HardwareProfile hwProfile {};
    IApuBackend* activeBackend {nullptr};
    bool initialized {false};
};

} // namespace TurboAPU
