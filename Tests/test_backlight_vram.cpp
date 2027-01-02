//
//  test_backlight_vram.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AtomVramPsp.hpp>
#include <Subsystems/Display/Backlight.hpp>
#include <Subsystems/Display/BacklightPanelData.hpp>
#include <Backends/VegaGfx9/DriverMatch.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace TurboAPU;
using namespace TurboAPU::VegaGfx9;

int main() {
    // External display must never enable internal backlight polling/control
    assert(selectBacklightMode(false, false, false) == BacklightMode::None);
    assert(selectBacklightMode(false, true, true) == BacklightMode::None);

    // Internal eDP PWM vs OLED AUX nits (legacy signature preserved)
    assert(selectBacklightMode(true, false, false) == BacklightMode::PwmEdp);
    assert(selectBacklightMode(true, true, false) == BacklightMode::AuxOledNits);
    assert(selectBacklightMode(true, false, true) == BacklightMode::AuxOledNits);

    // Multi-panel backlight mode matrix (external, PWM LCD, OLED, HDR LCD SDR/HDR, pure VESA DPCD, AMD SDR AUX)
    constexpr DpcdSinkExtCaps kCapsNone {0x00U};
    constexpr DpcdSinkExtCaps kCapsSdrAux {1U << 0U};
    constexpr DpcdSinkExtCaps kCapsHdrAux {1U << 1U};
    constexpr DpcdSinkExtCaps kCapsSdrHdrAux {(1U << 1U) | (1U << 0U)};
    constexpr DpcdSinkExtCaps kCapsOled {(1U << 4U) | (1U << 1U) | (1U << 0U)};

    assert(!kCapsNone.oled() && !kCapsNone.hdrAuxBacklight() && !kCapsNone.sdrAuxBacklight());
    assert(kCapsOled.oled() && kCapsOled.hdrAuxBacklight() && kCapsOled.sdrAuxBacklight());
    assert(selectPanelBacklightMode(false, kCapsOled, true, true, true, true) == BacklightMode::None);
    assert(selectPanelBacklightMode(true, kCapsOled, false, true, false, true) == BacklightMode::AuxOledNits);
    assert(selectPanelBacklightMode(true, kCapsNone, true, true, false, true) == BacklightMode::AuxOledNits);
    // IPS HDR LCD: SDR uses VESA DPCD 0x722/0x723, HDR uses native AUX nits
    assert(selectPanelBacklightMode(true, kCapsHdrAux, false, true, false, true) == BacklightMode::AuxSdrDpcd);
    assert(selectPanelBacklightMode(true, kCapsHdrAux, false, true, true, true) == BacklightMode::AuxHdrNits);
    // Pure VESA DPCD LCD (no AMD hdrAuxBacklight cap): stays on VESA DPCD in both SDR and HDR
    assert(selectPanelBacklightMode(true, kCapsNone, false, true, false, true) == BacklightMode::AuxSdrDpcd);
    assert(selectPanelBacklightMode(true, kCapsNone, false, true, true, true) == BacklightMode::AuxSdrDpcd);
    // Non-OLED LCD with AMD SDR/HDR AUX (no VESA DPCD)
    assert(selectPanelBacklightMode(true, kCapsSdrAux, false, true, false, false) == BacklightMode::AuxHdrNits);
    assert(selectPanelBacklightMode(true, kCapsSdrHdrAux, false, true, false, false) == BacklightMode::AuxHdrNits);
    assert(selectPanelBacklightMode(true, kCapsSdrHdrAux, false, true, true, false) == BacklightMode::AuxHdrNits);
    // Classic PWM LCD (neither AUX nor VESA DPCD)
    assert(selectPanelBacklightMode(true, kCapsNone, false, true, false, false) == BacklightMode::PwmEdp);
    assert(selectPanelBacklightMode(true, kCapsNone, false, false, false, false) == BacklightMode::PwmEdp);
    // Unknown dynamic range fallbacks (early boot / async wake restore)
    assert(selectPanelBacklightMode(true, kCapsHdrAux, false, false, false, true) == BacklightMode::AuxSdrDpcd);
    assert(selectPanelBacklightMode(true, kCapsHdrAux, false, false, false, false) == BacklightMode::AuxHdrNits);
    assert(selectPanelBacklightMode(true, kCapsSdrAux, false, false, false, false) == BacklightMode::AuxHdrNits);

    // Brightness clamping
    assert(clampBrightnessLevel(0, 10, 1000) == 10);
    assert(clampBrightnessLevel(500, 10, 1000) == 500);
    assert(clampBrightnessLevel(1500, 10, 1000) == 1000);

    // 17-point quadratic brightness curve: entry 0 = 0 (off), entries 1..15 = (maxPwm * i^2) / 256, entry 16 = maxPwm
    uint8_t curve[kBrightnessCurveBytes] {};
    buildBrightnessCurve(0xFF7BU, curve);
    assert(curve[0] == 0x00U && curve[1] == 0x11U);
    auto readCurvePoint = [&curve](uint32_t idx) -> uint16_t {
        return static_cast<uint16_t>((static_cast<uint32_t>(curve[2U + idx * 2U]) << 8U) | curve[3U + idx * 2U]);
    };
    assert(readCurvePoint(0U) == 0U);
    assert(readCurvePoint(1U) == 255U);
    assert(readCurvePoint(16U) == 0xFF7BU);
    for (uint32_t i = 1U; i < kBrightnessCurvePointCount; ++i) {
        assert(readCurvePoint(i) > readCurvePoint(i - 1U));
    }

    buildBrightnessCurve(0x0710U, curve);
    assert(readCurvePoint(0U) == 0U);
    assert(readCurvePoint(1U) == 7U);
    assert(readCurvePoint(16U) == 0x0710U);
    for (uint32_t i = 1U; i < kBrightnessCurvePointCount; ++i) {
        assert(readCurvePoint(i) > readCurvePoint(i - 1U));
    }

    // LCD paths allow 0% = backlight off; OLED AuxOledNits keeps the 2% minimum floor
    assert(scaleBacklightWithFloor(0U, 65403U, 0xFFFFU) == 0U);
    assert(scaleBacklightWithFloor(0U, 65403U, 0xFFU) == 0U);
    assert(scaleBacklightWithFloor(0U, 65403U, 496741U) == 0U);
    assert(scaleBacklightWithFloor(0U, 65403U, 400000U, kOledBacklightMinPercent) == 8000U);

    // ATOMBIOS VRAM descriptors
    auto dcn10Vram = buildIgpVramDescriptor(lookupApuProfile(0x15DD, 0x81));
    assert(dcn10Vram.umaSupported);
    assert(dcn10Vram.vramInfoVersion == 0x24);
    assert(dcn10Vram.skipPspDirectory);

    auto dcn21Vram = buildIgpVramDescriptor(lookupApuProfile(0x1636, 0x00));
    assert(dcn21Vram.umaSupported);
    assert(dcn21Vram.vramInfoVersion == 0x25);
    assert(dcn21Vram.skipPspDirectory);

    // Synthesized ATOMBIOS VRAM table & clock fallbacks
    const auto ravenProf = lookupApuProfile(0x15DD, 0x81);
    const auto barceloProf = lookupApuProfile(0x15E7, 0x00);
    assert(buildSynthesizedVramTable(ravenProf).header.contentRevision == 4);
    assert(buildSynthesizedVramTable(barceloProf).header.contentRevision == 5);
    assert(getApuClockFallbacks(ravenProf).engineClockKhz == 1100000u);
    assert(getApuClockFallbacks(barceloProf).engineClockKhz == 1600000u);

    // Dynamic PCI primary match formatting
    char matchStr[16] {};
    assert(formatPciPrimaryMatch(0x15E7, matchStr, sizeof(matchStr)));
    assert(std::strcmp(matchStr, "0x15E71002") == 0);

    // Minimal synthesized ATOMBIOS ROM image (fallback when ACPI _ROM is absent)
    uint8_t romBuf[1024] {};
    assert(buildMinimalAtomBiosImage(barceloProf, romBuf, sizeof(romBuf)));
    assert(romBuf[0x00] == 0x55 && romBuf[0x01] == 0xAA);
    assert(romBuf[0x48] == 0x00 && romBuf[0x49] == 0x01); // 0x0100
    assert(romBuf[0x0104] == 'A' && romBuf[0x0105] == 'T' && romBuf[0x0106] == 'O' && romBuf[0x0107] == 'M');

    std::printf("All TurboAPU Backlight (OLED) & AtomVramPsp tests passed.\n");
    return 0;
}
