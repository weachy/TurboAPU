//
//  test_backlight_vram.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AtomVramPsp.hpp>
#include <Subsystems/Display/Backlight.hpp>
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

    // Internal eDP PWM vs OLED AUX nits
    assert(selectBacklightMode(true, false, false) == BacklightMode::PwmEdp);
    assert(selectBacklightMode(true, true, false) == BacklightMode::AuxOledNits);
    assert(selectBacklightMode(true, false, true) == BacklightMode::AuxOledNits);

    // Brightness clamping
    assert(clampBrightnessLevel(0, 10, 1000) == 10);
    assert(clampBrightnessLevel(500, 10, 1000) == 500);
    assert(clampBrightnessLevel(1500, 10, 1000) == 1000);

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
