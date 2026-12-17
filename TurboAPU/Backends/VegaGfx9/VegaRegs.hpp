//
//  VegaRegs.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <stdint.h>

namespace TurboAPU::VegaGfx9 {

struct GoldenRegEntry {
    uint32_t regIndex {0};
    uint32_t mask {0};
    uint32_t value {0};
};

// Public GFX9 power/clock gating baseline registers.
// IMPORTANT: Always apply via read-modify-write using `mask` so unrelated
// hardware-initialized bits in the same MMIO register are preserved.
inline constexpr GoldenRegEntry kGfx9GoldenSettings[] = {
    {0x2198, 0x00000001u, 0x00000000u}, // RLC_CGTT_MGCG_OVERRIDE baseline
    {0x219C, 0x00000001u, 0x00000000u}, // RLC_CGCG_CGLS_CTRL baseline
};

inline constexpr size_t kGfx9GoldenSettingsCount = sizeof(kGfx9GoldenSettings) / sizeof(kGfx9GoldenSettings[0]);

struct DcnDisplayOffsets {
    DcnVersion dcn {DcnVersion::None};
    uint32_t maxPipes {0};
    uint32_t hubpBase {0};
    uint32_t otgBase {0};
    uint32_t dceAuxBase {0};
    bool supportsDmcu {false};
    bool supportsDmcub {false};
};

inline constexpr DcnDisplayOffsets getDcnDisplayOffsets(DcnVersion dcn) {
    switch (dcn) {
        case DcnVersion::Dcn10:
            return {DcnVersion::Dcn10, 4, 0x0900, 0x0500, 0x4A00, true, false};
        case DcnVersion::Dcn21:
            return {DcnVersion::Dcn21, 4, 0x0900, 0x0500, 0x4A00, false, true};
        default:
            return {};
    }
}

} // namespace TurboAPU::VegaGfx9
