//
//  BacklightPanelData.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <stdint.h>

namespace TurboAPU::Subsystems::Display {

/**
 * ApplePanel maximum PWM ceilings observed in AppleBacklight.kext Info.plist
 * panel profiles for generic eDP fallback curve generation.
 */
struct PanelCurveSpec {
    const char* key;
    uint16_t maxPwm;
};

inline constexpr PanelCurveSpec kPanelSpecs[] = {
    {"F14Txxxx", 0x0710U}, {"F15Txxxx", 0x0AD9U}, {"F16Txxxx", 0x056CU}, {"F17Txxxx", 0x07A1U},
    {"F18Txxxx", 0x1499U}, {"F19Txxxx", 0xFF7BU}, {"F24Txxxx", 0x0710U},
};

/// Generates a 17-point big-endian AppleBacklight PWM curve (`[0x00, 0x11]` header + 17 entries).
inline void buildBrightnessCurve(uint16_t maxPwm, uint8_t out[36]) {
    out[0] = 0x00U;
    out[1] = 0x11U;
    for (uint32_t i = 0; i < 17U; ++i) {
        const uint32_t val    = (i == 0U) ? 0U : (i == 16U ? maxPwm : (static_cast<uint32_t>(maxPwm) * i * i) / 256U);
        out[2U + i * 2U]      = static_cast<uint8_t>((val >> 8U) & 0xFFU);
        out[2U + i * 2U + 1U] = static_cast<uint8_t>(val & 0xFFU);
    }
}

} // namespace TurboAPU::Subsystems::Display

namespace TurboAPU::VegaGfx9 {
using Subsystems::Display::buildBrightnessCurve;
using Subsystems::Display::kPanelSpecs;
using Subsystems::Display::PanelCurveSpec;
} // namespace TurboAPU::VegaGfx9
