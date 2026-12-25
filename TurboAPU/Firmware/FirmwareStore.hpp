//
//  FirmwareStore.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <stddef.h>
#include <stdint.h>

namespace TurboAPU::Firmware {

enum class FirmwareRole : uint8_t {
    GpuInfo = 0,
    Dmcu,
    Ce,
    Me,
    Mec,
    Mec2,
    Pfp,
    Rlc,
    Sdma,
    Vcn,
    Asd,
    Ta,
    Toc,
};

struct FirmwareSet {
    const char* gpuInfoName {nullptr};
    const char* dmcuName {nullptr};
};

class FirmwareStore {
public:
    static FirmwareSet requiredFirmware(const HardwareProfile& profile);
    static const char* firmwareNameForRole(const HardwareProfile& profile, FirmwareRole role);
    static const uint8_t* getFirmwareForRole(const HardwareProfile& profile, FirmwareRole role, size_t& outSize);
    static const uint8_t* findEmbedded(const char* name, size_t& outSize);
    static size_t preloadForProfile(const HardwareProfile& profile);
    static size_t embeddedCount();
};

} // namespace TurboAPU::Firmware

namespace TurboAPU::VegaGfx9 {
using Firmware::FirmwareRole;
using Firmware::FirmwareSet;
using Firmware::FirmwareStore;
} // namespace TurboAPU::VegaGfx9
