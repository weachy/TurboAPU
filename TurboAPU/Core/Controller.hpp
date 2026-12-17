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

namespace TurboAPU {

class Controller {
public:
    Controller() = default;
    static Controller& singleton();

    void init();

    const PciDevice& pci() const { return pciDevice; }
    const HardwareProfile& profile() const { return hwProfile; }

private:
    void onPatcherLoad(KernelPatcher& patcher);

    PciDevice pciDevice {};
    HardwareProfile hwProfile {};
    IApuBackend* activeBackend {nullptr};
    bool initialized {false};
};

} // namespace TurboAPU
