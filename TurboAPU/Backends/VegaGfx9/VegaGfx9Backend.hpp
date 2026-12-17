//
//  VegaGfx9Backend.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Backends/IApuBackend.hpp>
#include <Core/HardwareProfile.hpp>
#include <Core/PciDevice.hpp>

namespace TurboAPU::VegaGfx9 {

class VegaGfx9Backend final : public IApuBackend {
public:
    VegaGfx9Backend() = default;
    static VegaGfx9Backend& singleton();

    /// Only a pointer to Controller's PciDevice is retained; the resolved
    /// HardwareProfile is always read from Controller::singleton().profile().
    void configure(const PciDevice& pci);

    ApuArchitecture architecture() const override { return ApuArchitecture::VegaGfx9; }
    const char* name() const override { return "VegaGfx9"; }

    bool init() override;
    void processPatcher(KernelPatcher& patcher) override;
    void processKext(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) override;

private:
    const PciDevice* pciDev {nullptr};
    bool initialized {false};
};

} // namespace TurboAPU::VegaGfx9
