//
//  PciDevice.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Core/PciDevice.hpp>
#include <Headers/kern_devinfo.hpp>
#include <Headers/kern_iokit.hpp>
#include <Headers/kern_util.hpp>

namespace TurboAPU {

namespace {

constexpr uint16_t kVendorAmd      = 0x1002;
constexpr uint32_t kPciBar5Offset  = 0x24;

bool isAmdApuEntry(IORegistryEntry* entry, uint16_t& outDevId, uint8_t& outRev) {
    if (entry == nullptr) {
        return false;
    }
    const auto vendor = static_cast<uint16_t>(WIOKit::readPCIConfigValue(entry, WIOKit::kIOPCIConfigVendorID));
    if (vendor != kVendorAmd) {
        return false;
    }
    outDevId = static_cast<uint16_t>(WIOKit::readPCIConfigValue(entry, WIOKit::kIOPCIConfigDeviceID));
    outRev   = static_cast<uint8_t>(WIOKit::readPCIConfigValue(entry, WIOKit::kIOPCIConfigRevisionID));
    return lookupApuProfile(outDevId, outRev).family != ApuFamily::Unknown;
}

} // namespace

bool PciDevice::probe() {
    auto* devInfo = DeviceInfo::create();
    if (devInfo == nullptr) {
        SYSLOG("TurboAPU", "Failed to allocate Lilu DeviceInfo");
        return false;
    }

    uint16_t devId = 0;
    uint8_t rev    = 0;

    if (isAmdApuEntry(devInfo->videoBuiltin, devId, rev)) {
        igpuEntry = devInfo->videoBuiltin;
    } else {
        // Desktop / mini PC fallback: Lilu may classify an iGPU without internal display as external.
        for (size_t i = 0; i < devInfo->videoExternal.size(); ++i) {
            auto* candidate = devInfo->videoExternal[i].video;
            if (isAmdApuEntry(candidate, devId, rev)) {
                igpuEntry = candidate;
                break;
            }
        }
    }

    if (igpuEntry == nullptr) {
        DeviceInfo::deleter(devInfo);
        return false;
    }

    audioEntry      = devInfo->audioBuiltinDigital;
    pciDev          = OSDynamicCast(IOPCIDevice, igpuEntry);
    igpuVendorId    = kVendorAmd;
    igpuDeviceId    = devId;
    igpuRevision    = rev;
    igpuSubVendorId = static_cast<uint16_t>(WIOKit::readPCIConfigValue(igpuEntry, WIOKit::kIOPCIConfigSubSystemVendorID));
    igpuSubId       = static_cast<uint16_t>(WIOKit::readPCIConfigValue(igpuEntry, WIOKit::kIOPCIConfigSubSystemID));

    for (size_t i = 0; i < devInfo->videoExternal.size(); ++i) {
        auto* extVideo = devInfo->videoExternal[i].video;
        if (extVideo == nullptr || extVideo == igpuEntry) {
            continue;
        }
        extGpu = true;
        const auto extVendor =
            static_cast<uint16_t>(WIOKit::readPCIConfigValue(extVideo, WIOKit::kIOPCIConfigVendorID));
        const auto extDevId =
            static_cast<uint16_t>(WIOKit::readPCIConfigValue(extVideo, WIOKit::kIOPCIConfigDeviceID));
        if (extVendor == kVendorAmd) {
            extAmdGpu = true;
            if (isAppleX6000AmdDgpu(extVendor, extDevId)) {
                extAmdX6000Gpu   = true;
                extAmdX6000DevId = extDevId;
            }
        } else if (isNvidiaGpu(extVendor)) {
            extNvidiaGpu   = true;
            extNvidiaDevId = extDevId;
            if (extVideo->getProperty("NVDA,Features") != nullptr || extVideo->getProperty("NVArch") != nullptr ||
                extVideo->getChildEntry(gIOServicePlane) != nullptr) {
                extNvidiaActive = true;
            }
        }
    }

    DeviceInfo::deleter(devInfo);
    return true;
}

bool PciDevice::mapMmio(uint32_t fbOffsetReg) {
    if (isMmioReady()) {
        return true;
    }
    if (pciDev == nullptr) {
        return false;
    }
    pciDev->setMemoryEnable(true);
    pciDev->setBusMasterEnable(true);
    mmioMap = pciDev->mapDeviceMemoryWithRegister(kPciBar5Offset, kIOMapInhibitCache | kIOMapAnywhere);
    if (mmioMap == nullptr) {
        SYSLOG("TurboAPU", "Failed to map BAR5 MMIO");
        return false;
    }
    mmioPtr = reinterpret_cast<volatile uint32_t*>(mmioMap->getVirtualAddress());
    if (mmioPtr == nullptr) {
        unmapMmio();
        return false;
    }
    const uint32_t rawFbOff = readReg32(fbOffsetReg);
    if (rawFbOff != 0xFFFFFFFFU) {
        cachedFbOffset = static_cast<uint64_t>(rawFbOff & 0xFFFFFFU) << 24U;
    }
    DBGLOG("TurboAPU", "PciDevice: mapped BAR5 MMIO, fbOffset=0x%llX", cachedFbOffset);
    return true;
}

void PciDevice::unmapMmio() {
    mmioPtr = nullptr;
    cachedFbOffset = 0;
    if (mmioMap != nullptr) {
        mmioMap->release();
        mmioMap = nullptr;
    }
}

bool PciDevice::isInD0() const {
    if (pciDev == nullptr) {
        return false;
    }
    const UInt8 pmCap = pciDev->findPCICapability(kIOPCIPowerManagementCapability);
    if (pmCap == 0) {
        return true;
    }
    const UInt16 pmcsr = pciDev->configRead16(pmCap + 4U);
    if (pmcsr == 0xFFFFU) {
        return false;
    }
    return (pmcsr & 0x0003U) == 0U;
}

uint32_t PciDevice::readReg32(uint32_t regIndex) const {
    if (!isMmioReady()) {
        return 0xFFFFFFFFu;
    }
    if (static_cast<uint64_t>(regIndex) * sizeof(uint32_t) >= mmioMap->getLength()) {
        return 0xFFFFFFFFu;
    }
    return mmioPtr[regIndex];
}

void PciDevice::writeReg32(uint32_t regIndex, uint32_t value) const {
    if (!isMmioReady()) {
        return;
    }
    if (static_cast<uint64_t>(regIndex) * sizeof(uint32_t) >= mmioMap->getLength()) {
        return;
    }
    mmioPtr[regIndex] = value;
}

uint64_t PciDevice::readFramebufferOffset(uint32_t fbOffsetReg) const {
    if (cachedFbOffset != 0) {
        return cachedFbOffset;
    }
    // Defaults to Vega GC_BASE_0 (0x2000) + MC_VM_FB_OFFSET (0x096B)
    const uint32_t raw = readReg32(fbOffsetReg);
    if (raw == 0xFFFFFFFFU) {
        return 0;
    }
    return static_cast<uint64_t>(raw & 0xFFFFFFU) << 24U;
}

uint8_t PciDevice::readDevRevision(uint32_t strapReg) const {
    // Defaults to Vega NBIO_BASE_2 + RCC_DEV0_EPF0_STRAP0 (0x0D2F)
    const uint32_t raw = readReg32(strapReg);
    if (raw == 0xFFFFFFFFU) {
        return 0;
    }
    return static_cast<uint8_t>((raw >> 24U) & 0x0FU);
}

void PciDevice::publishDiagnostics(const HardwareProfile& profile, const char* status) const {
    if (igpuEntry == nullptr) {
        return;
    }
    igpuEntry->setProperty("turboapu-version", xStringify(MODULE_VERSION));
    igpuEntry->setProperty("turboapu-family", profile.name);
    igpuEntry->setProperty("turboapu-dcn", dcnVersionName(profile.dcn));
    igpuEntry->setProperty("turboapu-vcn", vcnVersionName(profile.vcn));
    if (status != nullptr) {
        igpuEntry->setProperty("turboapu-status", status);
    }
    if (extAmdX6000Gpu) {
        igpuEntry->setProperty("turboapu-ext-x6000", extAmdX6000DevId, 16);
    }
    if (extNvidiaGpu) {
        igpuEntry->setProperty("turboapu-ext-nvidia", extNvidiaDevId, 16);
    }
}

ExternalDgpuKind PciDevice::externalDgpuKind() const {
    if (extAmdX6000Gpu) {
        return ExternalDgpuKind::AmdX6000;
    }
    if (extNvidiaActive) {
        return ExternalDgpuKind::NvidiaActive;
    }
    if (extNvidiaGpu) {
        return ExternalDgpuKind::NvidiaInactive;
    }
    if (extAmdGpu) {
        return ExternalDgpuKind::AmdOther;
    }
    return ExternalDgpuKind::None;
}

} // namespace TurboAPU
