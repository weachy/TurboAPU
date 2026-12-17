//
//  DisplayPipeVrr.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_patcher.hpp>
#endif

namespace TurboAPU::VegaGfx9 {

struct VrrRange {
    uint32_t minHz {0};
    uint32_t maxHz {0};
    bool supported {false};
};

inline constexpr bool isValidVrrRange(const VrrRange& r) {
    return r.supported && r.minHz >= 24 && r.maxHz > r.minHz && r.maxHz <= 360;
}

inline constexpr uint32_t computeVBlankGuardUsec(uint32_t refreshHz) {
    if (refreshHz == 0) {
        return 0;
    }
    // 5% of frame period in microseconds, clamped to [100, 2000] us.
    const uint32_t guard = 50000u / refreshHz;
    if (guard < 100u) {
        return 100u;
    }
    if (guard > 2000u) {
        return 2000u;
    }
    return guard;
}

#ifdef KERNEL
class DisplayPipeVrr {
public:
    static void processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile);
    static void processIOAccelerator(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size);
};
#endif

} // namespace TurboAPU::VegaGfx9
