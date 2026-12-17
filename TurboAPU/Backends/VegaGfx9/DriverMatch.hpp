//
//  DriverMatch.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <stddef.h>
#include <stdint.h>

#ifdef KERNEL
#include <Core/PciDevice.hpp>
#include <Headers/kern_patcher.hpp>
#endif

namespace TurboAPU::VegaGfx9 {

/**
 * Formats an AMD PCI device ID into Apple's IOPCIPrimaryMatch string
 * ("0xXXXX1002", uppercase hex) for dynamic IOCatalogue personality injection.
 */
inline bool formatPciPrimaryMatch(uint16_t deviceId, char* out, size_t outSize) {
    if (out == nullptr || outSize < 11) {
        return false;
    }
    constexpr char kHex[] = "0123456789ABCDEF";
    out[0]                = '0';
    out[1]                = 'x';
    out[2]                = kHex[(deviceId >> 12) & 0xF];
    out[3]                = kHex[(deviceId >> 8) & 0xF];
    out[4]                = kHex[(deviceId >> 4) & 0xF];
    out[5]                = kHex[deviceId & 0xF];
    out[6]                = '1';
    out[7]                = '0';
    out[8]                = '0';
    out[9]                = '2';
    out[10]               = '\0';
    return true;
}

#ifdef KERNEL
class DriverMatch {
public:
    static void processPatcher(KernelPatcher& patcher, const HardwareProfile& profile);
    static void apply(const PciDevice& pci, const HardwareProfile& profile);
};
#endif

} // namespace TurboAPU::VegaGfx9
