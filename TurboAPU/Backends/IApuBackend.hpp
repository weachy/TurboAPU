//
//  IApuBackend.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <Headers/kern_patcher.hpp>
#include <stdint.h>

namespace TurboAPU {

class IApuBackend {
public:
    virtual ~IApuBackend() = default;

    virtual ApuArchitecture architecture() const = 0;
    virtual const char* name() const             = 0;

    virtual bool init()                                                                                 = 0;
    virtual void processPatcher(KernelPatcher& patcher)                                                 = 0;
    virtual void processKext(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) = 0;
};

} // namespace TurboAPU
