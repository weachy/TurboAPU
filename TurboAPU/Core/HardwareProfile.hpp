//
//  HardwareProfile.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <stdint.h>

namespace TurboAPU {

enum class ApuArchitecture : uint8_t {
    Unknown = 0,
    VegaGfx9,    // Raven Ridge, Picasso, Raven2, Renoir, Lucienne, Cezanne, Barcelo
    Rdna2Gfx103, // Reserved for future RDNA 2 APU support (Rembrandt / 660M / 680M)
};

enum class ApuFamily : uint8_t {
    Unknown = 0,
    Raven,
    Picasso,
    Raven2,
    Renoir,
    Lucienne,
    Cezanne,
    Barcelo,
    Rembrandt,
    Mendocino,
    Raphael,
    GraniteRidge,
    VanGogh,
};

enum class DcnVersion : uint8_t {
    None = 0,
    Dcn10,
    Dcn21,
    Dcn31,
};

enum class VcnVersion : uint8_t {
    None = 0,
    Vcn10,
    Vcn22,
    Vcn31,
};

enum class ExternalDgpuKind : uint8_t {
    None = 0,
    AmdX6000,
    AmdOther,
    NvidiaActive,
    NvidiaInactive,
};

enum class DualGpuDecision : uint8_t {
    DriveIgpu = 0,
    YieldToAmdX6000,
    YieldToNvidiaDriver,
};

struct HardwareProfile {
    uint16_t deviceId {0};
    ApuFamily family {ApuFamily::Unknown};
    ApuArchitecture architecture {ApuArchitecture::Unknown};
    DcnVersion dcn {DcnVersion::None};
    VcnVersion vcn {VcnVersion::None};
    const char* name {"Unknown"};
    bool supported {false};
    bool supportsUnifiedMemory {false};
    uint16_t enumeratedRevision {0x01};
};

/**
 * Looks up the static APU hardware profile from PCI Vendor/Device/Revision IDs.
 * Note: PCI Revision thresholds (0xC0 for Picasso/Lucienne, 0xD0 for Barcelo)
 * distinguish silicon steppings sharing the same PCI Device ID; do not alter
 * these thresholds without cross-checking AMD PCI ID tables.
 */
HardwareProfile lookupApuProfile(uint16_t deviceId, uint8_t pciRevision);

/**
 * Refines a DCN 1.0 APU profile (0x15DD / 0x15D8) using the NBIO hardware
 * device revision (RCC_DEV0_EPF0_STRAP0[27:24]): devRevision >= 8 denotes
 * Raven2 silicon regardless of PCI revision ID.
 */
HardwareProfile refineApuProfileWithDevRevision(const HardwareProfile& profile, uint8_t devRevision);

/**
 * Returns true when (vendorId, deviceId) belongs to an AMD discrete GPU
 * natively supported by Apple's AMDRadeonX6000 (Navi 10/12/14/21/22/23).
 */
bool isAppleX6000AmdDgpu(uint16_t vendorId, uint16_t deviceId);

/**
 * Returns true when vendorId is NVIDIA (0x10DE).
 */
bool isNvidiaGpu(uint16_t vendorId);

bool shouldYieldToExternalDgpu(bool hasAppleX6000Dgpu, bool forceIgpu);

/**
 * Evaluates dual-GPU arbitration policy.
 * When an active AMD X6000 or NVIDIA dGPU driver is present, TurboAPU yields
 * to avoid multi-GPU kext conflicts unless -taforceigpu is explicitly set.
 */
DualGpuDecision evaluateDualGpuPolicy(ExternalDgpuKind dgpuKind, bool forceIgpu);

struct ApuBrandingEntry {
    uint16_t deviceId {0};
    uint16_t revId {0};
    uint32_t reserved {0};
    const char* prefix {nullptr};
    const char* suffix {nullptr};
};
static_assert(sizeof(ApuBrandingEntry) == 24, "ApuBrandingEntry ABI mismatch");

/**
 * Returns the AMDRadeonX6000 AmdAsicBrandingTableEntry-compatible branding list
 * for the given APU family (terminated by deviceId == 0).
 */
const ApuBrandingEntry* lookupApuBrandingTable(ApuFamily family);

/**
 * Returns the full human-readable marketing GPU model name (e.g.
 * "AMD Radeon RX Vega 8", "AMD Radeon Graphics", "AMD Radeon 680M")
 * for Vega and RDNA2 APUs.
 */
const char* lookupApuMarketingName(uint16_t deviceId, uint8_t pciRevision, uint8_t devRevision = 0);

const char* dcnVersionName(DcnVersion dcn);
const char* vcnVersionName(VcnVersion vcn);

} // namespace TurboAPU
