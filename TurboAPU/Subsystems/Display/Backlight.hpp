//
//  Backlight.hpp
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

namespace TurboAPU::Subsystems::Display {

enum class BacklightMode : uint8_t {
    None = 0,
    PwmEdp,
    AuxOledNits,
};

/**
 * Selects the backlight control mode for a display connector.
 * CRITICAL: Must ALWAYS return BacklightMode::None when isInternalEdp is false.
 * Running backlight polling or IOSleep retries on external HDMI/DP/Type-C
 * channels can stall WindowServer and trigger display state-machine timeouts.
 */
inline constexpr BacklightMode selectBacklightMode(bool isInternalEdp, bool dpcdAuxCapable, bool forceOledFlag) {
    if (!isInternalEdp) {
        return BacklightMode::None;
    }
    if (dpcdAuxCapable || forceOledFlag) {
        return BacklightMode::AuxOledNits;
    }
    return BacklightMode::PwmEdp;
}

inline constexpr uint32_t clampBrightnessLevel(uint32_t level, uint32_t minLevel, uint32_t maxLevel) {
    if (minLevel > maxLevel) {
        return maxLevel;
    }
    if (level < minLevel) {
        return minLevel;
    }
    if (level > maxLevel) {
        return maxLevel;
    }
    return level;
}

#ifdef KERNEL
class Backlight {
public:
    using TimingRecorderFn = void (*)(const char*);
    static void setTimingRecorder(TimingRecorderFn fn);
    static void init();
    static void processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile);
    static void processAppleBacklight(KernelPatcher& patcher, KernelPatcher::KextInfo* kext, size_t id,
                                      mach_vm_address_t slide, size_t size);
    static void processAppleMccsControl(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size);
    static void onControllerPowerUp();
    static bool hasEmbeddedPanel();
    static void* embeddedLink();
};
#endif

} // namespace TurboAPU::Subsystems::Display

namespace TurboAPU::VegaGfx9 {
using Subsystems::Display::BacklightMode;
using Subsystems::Display::clampBrightnessLevel;
using Subsystems::Display::selectBacklightMode;
#ifdef KERNEL
using Subsystems::Display::Backlight;
#endif
} // namespace TurboAPU::VegaGfx9
