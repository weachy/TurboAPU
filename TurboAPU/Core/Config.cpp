//
//  Config.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Core/Config.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IORegistryEntry.h>
#include <libkern/c++/OSData.h>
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
    gConfig.vcn1Decode    = !gConfig.disableVda && hasBootArg("-tavcn1");
    gConfig.vcn1Hevc      = gConfig.vcn1Decode && hasBootArg("-tavcn1hevc");
    gConfig.vcn1Hevc10    = gConfig.vcn1Decode && hasBootArg("-tavcn1hevc10");
    gConfig.vcn1AvcEncode = gConfig.vcn1Decode && hasBootArg("-tavcn1avcenc");
    gConfig.vcn1HevcEncode = gConfig.vcn1Decode && !gConfig.disableHevc && hasBootArg("-tavcn1hevcenc");
    gConfig.forceIgpu        = hasBootArg("-taforceigpu");
    gConfig.unifiedMemory    = hasBootArg("-tauma");
    gConfig.suppressGpuFatal = hasBootArg("-tasuppressgpu");
    gConfig.dumpPowerUpState = hasBootArg("-tadump");

    uint32_t perfVal = static_cast<uint32_t>(GpuPerfMode::Balanced);
    if (PE_parse_boot_argn("taperf", &perfVal, sizeof(perfVal))) {
        gConfig.gpuPerfMode = gpuPerfModeForValue(perfVal);
        SYSLOG("TurboAPU", "taperf=%u -> gpuPerfMode=%u", perfVal, static_cast<uint32_t>(gConfig.gpuPerfMode));
    } else if (hasBootArg("-taperf")) {
        if (auto* chosen = IORegistryEntry::fromPath("IODeviceTree:/chosen")) {
            auto* property = chosen->copyProperty("boot-args");
            if (const auto* data = OSDynamicCast(OSData, property)) {
                gConfig.gpuPerfMode = legacyGpuPerfMode(static_cast<const char*>(data->getBytesNoCopy()),
                                                        data->getLength());
            }
            if (property) { property->release(); }
            chosen->release();
        }
        SYSLOG("TurboAPU", "legacy -taperf -> gpuPerfMode=%u", static_cast<uint32_t>(gConfig.gpuPerfMode));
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
    if (gConfig.vcn1Decode) {
        SYSLOG("TurboAPU", "boot-arg -tavcn1: VCN 1.0 opt-in (hevc=%d hevc10=%d avcenc=%d hevcenc=%d)",
               gConfig.vcn1Hevc ? 1 : 0, gConfig.vcn1Hevc10 ? 1 : 0, gConfig.vcn1AvcEncode ? 1 : 0,
               gConfig.vcn1HevcEncode ? 1 : 0);
    }
}

const Config& Config::current() {
    return gConfig;
}

} // namespace TurboAPU
