//
//  PciDevice.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <stdint.h>

namespace TurboAPU {

class PciDevice {
public:
    bool probe();

    bool hasIgpu() const { return igpuEntry != nullptr; }
    IORegistryEntry* igpu() const { return igpuEntry; }
    IOPCIDevice* pciDevice() const { return pciDev; }
    IORegistryEntry* audioHda() const { return audioEntry; }

    uint16_t vendorId() const { return igpuVendorId; }
    uint16_t deviceId() const { return igpuDeviceId; }
    uint8_t pciRevision() const { return igpuRevision; }
    uint16_t subsystemVendorId() const { return igpuSubVendorId; }
    uint16_t subsystemId() const { return igpuSubId; }

    bool hasExternalGpu() const { return extGpu; }
    bool hasExternalAmdGpu() const { return extAmdGpu; }
    bool hasExternalAmdX6000Gpu() const { return extAmdX6000Gpu; }
    uint16_t externalAmdX6000DeviceId() const { return extAmdX6000DevId; }
    bool hasExternalNvidiaGpu() const { return extNvidiaGpu; }
    bool hasActiveExternalNvidiaGpu() const { return extNvidiaActive; }
    uint16_t externalNvidiaDeviceId() const { return extNvidiaDevId; }
    ExternalDgpuKind externalDgpuKind() const;

    bool mapMmio(uint32_t fbOffsetReg = 0x2000U + 0x096BU);
    void unmapMmio();
    bool isMmioReady() const { return mmioPtr != nullptr && mmioMap != nullptr; }
    bool isInD0() const;

    uint32_t readReg32(uint32_t regIndex) const;
    void writeReg32(uint32_t regIndex, uint32_t value) const;
    uint64_t readFramebufferOffset(uint32_t fbOffsetReg = 0x2000U + 0x096BU) const;
    uint8_t readDevRevision(uint32_t strapReg = 0x0D2FU) const;

    void publishDiagnostics(const HardwareProfile& profile, const char* status) const;

private:
    IORegistryEntry* igpuEntry {nullptr};
    IORegistryEntry* audioEntry {nullptr};
    IOPCIDevice* pciDev {nullptr};
    IOMemoryMap* mmioMap {nullptr};
    volatile uint32_t* mmioPtr {nullptr};

    uint16_t igpuVendorId {0};
    uint16_t igpuDeviceId {0};
    uint8_t igpuRevision {0};
    uint16_t igpuSubVendorId {0};
    uint16_t igpuSubId {0};

    bool extGpu {false};
    bool extAmdGpu {false};
    bool extAmdX6000Gpu {false};
    uint16_t extAmdX6000DevId {0};
    bool extNvidiaGpu {false};
    bool extNvidiaActive {false};
    uint16_t extNvidiaDevId {0};
    uint64_t cachedFbOffset {0};
};

} // namespace TurboAPU
