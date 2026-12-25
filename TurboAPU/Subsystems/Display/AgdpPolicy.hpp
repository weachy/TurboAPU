//
//  AgdpPolicy.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Headers/kern_patcher.hpp>

namespace TurboAPU::Subsystems::Display {

class AgdpPolicy {
public:
    static void processKext(KernelPatcher& patcher, KernelPatcher::KextInfo* kext);
};

} // namespace TurboAPU::Subsystems::Display

namespace TurboAPU::VegaGfx9 {
using Subsystems::Display::AgdpPolicy;
} // namespace TurboAPU::VegaGfx9
