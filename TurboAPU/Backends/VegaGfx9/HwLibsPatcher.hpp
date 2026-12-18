//
//  HwLibsPatcher.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Backends/VegaGfx9/AccelX5000.hpp>
#include <Core/HardwareProfile.hpp>
#include <Core/ISubsystem.hpp>
#include <Headers/kern_patcher.hpp>
#include <IOKit/IORegistryEntry.h>
#include <stddef.h>
#include <stdint.h>

namespace TurboAPU::VegaGfx9 {

/**
 * Patches AMDRadeonX5000HWLibs for Vega/GFX9 APUs across macOS 13-26:
 * CAIL/DeviceCapability tables, firmware directory population, PSP 3.1,
 * SMU 10/12 mailbox & function pointer tables, GC 9.x, SDMA 4.1, DMCU, and TTL.
 */
class HwLibsPatcher {
public:
    static void processHWLibs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                              const HardwareProfile& profile);
    static void publishDiagnostics(IORegistryEntry* target);
    static const SubsystemStatus& status();

    /// Called by AccelX5000::wrapInitializeTtl to track whether X5000 initialized TTL
    /// before AMDRadeonX6000Framebuffer registered icmCallbacks.
    static void notifyX5000InitializeTtlResult(bool ok);

    /// Reads SMU reset telemetry for AccelX5000 PM diagnostics.
    static void smuResetCounters(uint32_t& outCalls, uint32_t& outLastRes);

    /// Populates TTL/PSP/SMU/GC/SDMA attach probe fields for AccelX5000::attachProbe().
    static void fillAttachProbe(AccelAttachProbe& probe);
};

} // namespace TurboAPU::VegaGfx9
