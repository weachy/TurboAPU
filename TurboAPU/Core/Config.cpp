//
//  Config.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Core/Config.hpp>
#include <Headers/kern_util.hpp>
#include <pexpert/pexpert.h>

namespace TurboAPU {

namespace {

Config gConfig {};

bool hasBootArg(const char* name) {
    int dummy = 0;
    return PE_parse_boot_argn(name, &dummy, sizeof(dummy));
}

} // namespace

void Config::init() {
    gConfig.debug         = hasBootArg("-tadbg");
    gConfig.disableVda    = hasBootArg("-tanovda");
    gConfig.disableHevc   = hasBootArg("-tanohevc");
    gConfig.disableGlFix  = hasBootArg("-tanoglfix");
    gConfig.disablePspPayloadReplacement = hasBootArg("-tanopsp");
    gConfig.useRealSmuRunning = !hasBootArg("-tasmustub");
    gConfig.forceOledAux  = hasBootArg("-taoled");
    gConfig.edpPowerDelay = hasBootArg("-taedpdelay");
    gConfig.forceVda      = hasBootArg("-taforcevda");
    gConfig.forceIgpu        = hasBootArg("-taforceigpu");
    gConfig.unifiedMemory    = hasBootArg("-tauma");
    gConfig.suppressGpuFatal = hasBootArg("-tasuppressgpu");
    gConfig.dumpPowerUpState = hasBootArg("-tadump");

    uint32_t perfVal = static_cast<uint32_t>(GpuPerfMode::Balanced);
    if (PE_parse_boot_argn("-taperf", &perfVal, sizeof(perfVal))) {
        if (perfVal == 0U) {
            gConfig.gpuPerfMode = GpuPerfMode::Eco;
        } else if (perfVal >= 2U) {
            gConfig.gpuPerfMode = GpuPerfMode::Extreme;
        } else {
            gConfig.gpuPerfMode = GpuPerfMode::Balanced;
        }
        SYSLOG("TurboAPU", "boot-arg -taperf=%u -> gpuPerfMode=%u", perfVal,
               static_cast<uint32_t>(gConfig.gpuPerfMode));
    }

    if (!gConfig.useRealSmuRunning) {
        SYSLOG("TurboAPU", "boot-arg -tasmustub: isSMURunning forced true (legacy A/B path)");
    }
    if (gConfig.disablePspPayloadReplacement) {
        SYSLOG("TurboAPU", "boot-arg -tanopsp: PSP TA/ASD payload replacement bypassed");
    }
    if (gConfig.suppressGpuFatal) {
        SYSLOG("TurboAPU", "boot-arg -tasuppressgpu: doGPUPanic and missing-accel IRI3 suppressed (diagnostic)");
    }
    if (gConfig.dumpPowerUpState) {
        SYSLOG("TurboAPU", "boot-arg -tadump: power-up probe will panic with its payload");
    }
    if (gConfig.unifiedMemory) {
        SYSLOG("TurboAPU", "boot-arg -tauma: enabling the experimental unified-memory path");
    }
}

const Config& Config::current() {
    return gConfig;
}

} // namespace TurboAPU
