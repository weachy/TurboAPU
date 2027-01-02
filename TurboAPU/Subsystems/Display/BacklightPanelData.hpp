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

/// Number of 16-bit brightness stops in an AppleBacklight curve table.
inline constexpr uint32_t kBrightnessCurvePointCount = 17U;
/// Index of the full-scale ceiling entry in the 17-point table.
inline constexpr uint32_t kBrightnessCurveLastIndex = kBrightnessCurvePointCount - 1U;
/// Quadratic denominator (16 * 16) mapping indices 1..15 between 0 and maxPwm.
inline constexpr uint32_t kBrightnessCurveQuadDenom = kBrightnessCurveLastIndex * kBrightnessCurveLastIndex;
/// Serialized curve size in bytes: 2-byte big-endian point count header (0x00, 0x11) plus 17 uint16 entries.
inline constexpr uint32_t kBrightnessCurveBytes = 2U + kBrightnessCurvePointCount * 2U;

/**
 * @brief AppleBacklight panel profile key and maximum PWM ceiling.
 *
 * Derived from AppleBacklight.kext Info.plist panel families for generic eDP curve synthesis.
 */
struct PanelCurveSpec {
    /// ApplePanel dictionary lookup key (for example "F19Txxxx").
    const char* key;
    /// Full-scale PWM ceiling written to curve entry 16.
    uint16_t maxPwm;
};

/// Built-in panel family ceilings populated into ApplePanel.
inline constexpr PanelCurveSpec kPanelSpecs[] = {
    {"F14Txxxx", 0x0710U}, {"F15Txxxx", 0x0AD9U}, {"F16Txxxx", 0x056CU}, {"F17Txxxx", 0x07A1U},
    {"F18Txxxx", 0x1499U}, {"F19Txxxx", 0xFF7BU}, {"F24Txxxx", 0x0710U},
};

/**
 * @brief Synthesizes a 17-point big-endian AppleBacklight quadratic PWM curve.
 *
 * Entry 0 is 0 (backlight off), entries 1..15 scale quadratically as (maxPwm * i * i) / 256,
 * and entry 16 equals maxPwm.
 *
 * @param[in]  maxPwm Full-scale PWM ceiling for entry 16.
 * @param[out] out    Caller buffer of size kBrightnessCurveBytes (36 bytes) receiving the table.
 */
inline constexpr void buildBrightnessCurve(uint16_t maxPwm, uint8_t out[kBrightnessCurveBytes]) {
    out[0] = 0x00U;
    out[1] = static_cast<uint8_t>(kBrightnessCurvePointCount);
    for (uint32_t i = 0; i < kBrightnessCurvePointCount; ++i) {
        const uint32_t val =
            (i == 0U)
                ? 0U
                : (i == kBrightnessCurveLastIndex ? maxPwm
                                                  : (static_cast<uint32_t>(maxPwm) * i * i) / kBrightnessCurveQuadDenom);
        out[2U + i * 2U]      = static_cast<uint8_t>((val >> 8U) & 0xFFU);
        out[2U + i * 2U + 1U] = static_cast<uint8_t>(val & 0xFFU);
    }
}

} // namespace TurboAPU::Subsystems::Display

namespace TurboAPU::VegaGfx9 {
using Subsystems::Display::buildBrightnessCurve;
using Subsystems::Display::kBrightnessCurveBytes;
using Subsystems::Display::kBrightnessCurvePointCount;
using Subsystems::Display::kPanelSpecs;
using Subsystems::Display::PanelCurveSpec;
} // namespace TurboAPU::VegaGfx9
