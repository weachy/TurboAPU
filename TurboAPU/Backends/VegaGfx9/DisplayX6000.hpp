//
//  DisplayX6000.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <Core/ISubsystem.hpp>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_patcher.hpp>
#include <IOKit/IORegistryEntry.h>
#endif

namespace TurboAPU::VegaGfx9 {

struct DcnLinkPolicy {
    uint8_t maxLanes {0};
    uint32_t maxLinkRateKhz {0};
    bool supportsDsc {false};
};

/**
 * Returns DisplayPort/eDP link capabilities for DCN 1.0 (HBR2) and DCN 2.1 (HBR3 + DSC).
 */
inline constexpr DcnLinkPolicy getDcnLinkPolicy(DcnVersion dcn) {
    if (dcn == DcnVersion::Dcn10) {
        return {4, 540000, false};
    }
    if (dcn == DcnVersion::Dcn21) {
        return {4, 810000, true};
    }
    return {};
}

struct ApuIpDiscoveryProfile {
    uint8_t gcMajor {0};
    uint8_t gcMinor {0};
    uint8_t dcnMajor {0};
    uint8_t dcnMinor {0};
    uint8_t sdmaMajor {0};
    uint8_t sdmaMinor {0};
    uint8_t vcnMajor {0};
    uint8_t vcnMinor {0};
};

/**
 * Returns the synthesized IP Discovery version table for DCN 1.0 (Raven/Picasso)
 * and DCN 2.1 (Renoir/Cezanne/Barcelo 7730U) APUs.
 */
inline constexpr ApuIpDiscoveryProfile buildApuIpDiscoveryProfile(const HardwareProfile& profile) {
    if (profile.dcn == DcnVersion::Dcn10) {
        return {9, 1, 1, 0, 4, 1, 1, 0};
    }
    if (profile.dcn == DcnVersion::Dcn21) {
        return {9, 3, 2, 1, 4, 2, 2, 2};
    }
    return {};
}

#ifdef KERNEL
class DisplayX6000 {
public:
    static void processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile);
    static void publishDiagnostics(IORegistryEntry* target);
    static void recordTiming(const char* line);
    static const SubsystemStatus& status();
};
#endif

} // namespace TurboAPU::VegaGfx9
