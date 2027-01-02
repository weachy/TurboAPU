//
//  Config.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace TurboAPU {

enum class GpuPerfMode : uint8_t {
    Eco      = 0, // taperf=0: 40% of firmware max GFXCLK floor
    Balanced = 1, // taperf=1 (default): 50% of firmware max GFXCLK floor
    Extreme  = 2, // taperf=2: 75% of firmware max GFXCLK floor
};

inline constexpr GpuPerfMode gpuPerfModeForValue(uint32_t value) {
    return value == 0 ? GpuPerfMode::Eco : value == 2 ? GpuPerfMode::Extreme : GpuPerfMode::Balanced;
}

// XNU treats arguments starting with '-' as booleans. For the old spelling
// only, read complete tokens from /chosen's length-delimited boot-args data.
inline constexpr GpuPerfMode legacyGpuPerfMode(const char* args, size_t length) {
    constexpr char prefix[] = "-taperf=";
    constexpr size_t prefixLength = sizeof(prefix) - 1;
    auto mode = GpuPerfMode::Balanced;
    for (size_t pos = 0; args && pos < length && args[pos] != '\0';) {
        if (args[pos] == ' ' || args[pos] == '\t') {
            ++pos;
            continue;
        }
        const auto start = pos;
        while (pos < length && args[pos] && args[pos] != ' ' && args[pos] != '\t') { ++pos; }
        if (pos - start != prefixLength + 1) { continue; }
        size_t i = 0;
        while (i < prefixLength && args[start + i] == prefix[i]) { ++i; }
        if (i == prefixLength) { mode = gpuPerfModeForValue(args[start + i] - '0'); }
    }
    return mode;
}

/// Computes the target minimum GFXCLK (in MHz) from firmware-reported bounds
/// without hardcoding per-SKU frequencies. Returns 0 when bounds are invalid.
inline constexpr uint32_t computeTargetMinGfxclk(uint32_t minFreq, uint32_t maxFreq, GpuPerfMode mode) {
    if (minFreq == 0U || maxFreq < minFreq || maxFreq > UINT16_MAX) {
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
    GpuPerfMode gpuPerfMode {GpuPerfMode::Balanced}; // taperf=0|1|2 (default 1)
    bool disableVda {false};    // -tanovda
    bool disableHevc {false};   // -tanohevc
    bool disableGlFix {false};  // -tanoglfix
    bool disablePspPayloadReplacement {false}; // -tanopsp
    bool useRealSmuRunning {true}; // -tasmustub restores the legacy forced-true probe
    bool forceOledAux {false};  // -taoled
    bool edpPowerDelay {false}; // -taedpdelay: opt-in 250 ms settling delay on embedded eDP power-on
    bool forceVda {false};      // -taforcevda
    bool vcn1Decode {false};    // -tavcn1: opt-in VCN 1.0 (Raven/Picasso/Raven2) decode via VCN2-to-VCN1 register remap
    bool vcn1Hevc {false};      // -tavcn1hevc: also expose HEVC Main (8-bit) decode on VCN 1.0
    bool vcn1Hevc10 {false};    // -tavcn1hevc10: also expose HEVC Main 10 (10-bit) decode on VCN 1.0
    bool vcn1AvcEncode {false}; // -tavcn1avcenc: expose VCN 1.0 H.264/AVC hardware encode (requires VCN1 encoder page patches)
    bool vcn1HevcEncode {false};// -tavcn1hevcenc: expose VCN 1.0 HEVC Main (8-bit) hardware encode
    bool forceIgpu {false};     // -taforceigpu
    bool unifiedMemory {false}; // -tauma: pageable backing, native-small, hot cache, PTE coalescing
    bool suppressGpuFatal {false}; // -tasuppressgpu (diagnostic only): log & return from
                                 // doGPUPanic / missing-accel IRI3 instead of panicking.
                                 // Default is false so real failures are never masked.
    bool dumpPowerUpState {false}; // -tadump: panic inside wrapPowerUp with the
                                 // accelerator/HW-services probe before Apple's powerUp runs.

    static void init();
    static const Config& current();
};

} // namespace TurboAPU
