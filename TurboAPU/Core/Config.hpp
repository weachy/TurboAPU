//
//  Config.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <stdint.h>

namespace TurboAPU {

enum class GpuPerfMode : uint8_t {
    Eco      = 0, // -taperf=0: 40% of firmware max GFXCLK floor
    Balanced = 1, // -taperf=1 (default): 50% of firmware max GFXCLK floor
    Extreme  = 2, // -taperf=2: 75% of firmware max GFXCLK floor
};

/// Computes the target minimum GFXCLK (in MHz) from firmware-reported bounds
/// without hardcoding per-SKU frequencies. Returns 0 when bounds are invalid.
inline constexpr uint32_t computeTargetMinGfxclk(uint32_t minFreq, uint32_t maxFreq, GpuPerfMode mode) {
    if (maxFreq == 0U || maxFreq < minFreq) {
        return 0U;
    }
    uint32_t target = 0U;
    switch (mode) {
    case GpuPerfMode::Eco:
        target = (maxFreq * 2U) / 5U;
        break;
    case GpuPerfMode::Extreme:
        target = (maxFreq * 3U) / 4U;
        break;
    case GpuPerfMode::Balanced:
    default:
        target = maxFreq / 2U;
        break;
    }
    if (target < minFreq) {
        target = minFreq;
    }
    if (target > maxFreq) {
        target = maxFreq;
    }
    return target;
}

struct Config {
    bool debug {false};         // -tadbg
    GpuPerfMode gpuPerfMode {GpuPerfMode::Balanced}; // -taperf=0|1|2 (default 1)
    bool disableVda {false};    // -tanovda
    bool disableHevc {false};   // -tanohevc
    bool disableGlFix {false};  // -tanoglfix
    bool disablePspPayloadReplacement {false}; // -tanopsp
    bool disableLowUmaVisDefer {false};       // -tanovisdefer: keep pool=0 in Pass 1 on low-UMA APUs (A/B test)
    bool useRealSmuRunning {true}; // -tasmustub restores the legacy forced-true probe
    bool forceOledAux {false};  // -taoled
    bool edpPowerDelay {false}; // -taedpdelay: opt-in 250 ms settling delay on embedded eDP power-on
    bool forceVda {false};      // -taforcevda
    bool forceIgpu {false};     // -taforceigpu
    bool suppressGpuFatal {false}; // -tasuppressgpu (diagnostic only): log & return from
                                 // doGPUPanic / missing-accel IRI3 instead of panicking.
                                 // Default is false so real failures are never masked.
    bool dumpPowerUpState {false}; // -tadump: panic inside wrapPowerUp with the
                                 // accelerator/HW-services probe before Apple's powerUp runs.

    static void init();
    static const Config& current();
};

} // namespace TurboAPU
