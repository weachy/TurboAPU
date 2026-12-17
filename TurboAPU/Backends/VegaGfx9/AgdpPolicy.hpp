//
//  AgdpPolicy.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Headers/kern_patcher.hpp>

namespace TurboAPU::VegaGfx9 {

class AgdpPolicy {
public:
    static void processKext(KernelPatcher& patcher, KernelPatcher::KextInfo* kext);
};

} // namespace TurboAPU::VegaGfx9
