//
//  HardwareProfile.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Core/HardwareProfile.hpp>

namespace TurboAPU {

namespace {

constexpr uint16_t kVendorAmd    = 0x1002;
constexpr uint16_t kVendorNvidia = 0x10DE;

} // namespace

HardwareProfile lookupApuProfile(uint16_t deviceId, uint8_t pciRevision) {
    switch (deviceId) {
        case 0x15DD:
            if (pciRevision >= 0xC0) {
                return {deviceId, ApuFamily::Picasso, ApuArchitecture::VegaGfx9, DcnVersion::Dcn10, VcnVersion::Vcn10,
                        "Picasso", true, false, 0x41};
            }
            return {deviceId, ApuFamily::Raven, ApuArchitecture::VegaGfx9, DcnVersion::Dcn10, VcnVersion::Vcn10,
                    "Raven", true, false, 0x01};

        case 0x15D8:
            if (pciRevision >= 0xC0) {
                return {deviceId, ApuFamily::Picasso, ApuArchitecture::VegaGfx9, DcnVersion::Dcn10, VcnVersion::Vcn10,
                        "Picasso", true, false, 0x41};
            }
            return {deviceId, ApuFamily::Raven2, ApuArchitecture::VegaGfx9, DcnVersion::Dcn10, VcnVersion::Vcn10,
                    "Raven2", true, false, 0x79};

        case 0x1636:
            if (pciRevision >= 0xC0) {
                return {deviceId, ApuFamily::Lucienne, ApuArchitecture::VegaGfx9, DcnVersion::Dcn21, VcnVersion::Vcn22,
                        "Lucienne", true, true, 0x91};
            }
            return {deviceId, ApuFamily::Renoir, ApuArchitecture::VegaGfx9, DcnVersion::Dcn21, VcnVersion::Vcn22,
                    "Renoir", true, true, 0x91};

        case 0x1638:
            if (pciRevision >= 0xD0) {
                return {deviceId, ApuFamily::Barcelo, ApuArchitecture::VegaGfx9, DcnVersion::Dcn21, VcnVersion::Vcn22,
                        "Barcelo", true, true, 0xA1};
            }
            return {deviceId, ApuFamily::Cezanne, ApuArchitecture::VegaGfx9, DcnVersion::Dcn21, VcnVersion::Vcn22,
                    "Cezanne", true, true, 0xA1};

        case 0x164C:
            return {deviceId, ApuFamily::Lucienne, ApuArchitecture::VegaGfx9, DcnVersion::Dcn21, VcnVersion::Vcn22,
                    "Lucienne", true, true, 0x91};

        case 0x15E7:
            return {deviceId, ApuFamily::Barcelo, ApuArchitecture::VegaGfx9, DcnVersion::Dcn21, VcnVersion::Vcn22,
                    "Barcelo", true, true, 0xA1};

        // Reserved RDNA 2 APUs (architecture extension point)
        case 0x1681:
        case 0x164D:
            return {deviceId, ApuFamily::Rembrandt, ApuArchitecture::Rdna2Gfx103, DcnVersion::Dcn31, VcnVersion::Vcn31,
                    "Rembrandt", false, false};

        case 0x1506:
            return {deviceId, ApuFamily::Mendocino, ApuArchitecture::Rdna2Gfx103, DcnVersion::Dcn31, VcnVersion::Vcn31,
                    "Mendocino", false, false};

        case 0x164E:
            return {deviceId, ApuFamily::Raphael, ApuArchitecture::Rdna2Gfx103, DcnVersion::Dcn31, VcnVersion::Vcn31,
                    "Raphael", false, false};

        case 0x13C0:
            return {deviceId, ApuFamily::GraniteRidge, ApuArchitecture::Rdna2Gfx103, DcnVersion::Dcn31, VcnVersion::Vcn31,
                    "GraniteRidge", false, false};

        case 0x163F:
            return {deviceId, ApuFamily::VanGogh, ApuArchitecture::Rdna2Gfx103, DcnVersion::Dcn31, VcnVersion::Vcn31,
                    "VanGogh", false, false};

        default:
            return {deviceId, ApuFamily::Unknown, ApuArchitecture::Unknown, DcnVersion::None, VcnVersion::None,
                    "Unknown", false, false};
    }
}

HardwareProfile refineApuProfileWithDevRevision(const HardwareProfile& profile, uint8_t devRevision) {
    if (profile.dcn != DcnVersion::Dcn10) {
        return profile;
    }
    if (profile.deviceId == 0x15DD || profile.deviceId == 0x15D8) {
        if (devRevision >= 0x08U) {
            return {profile.deviceId, ApuFamily::Raven2, ApuArchitecture::VegaGfx9, DcnVersion::Dcn10,
                    VcnVersion::Vcn10, "Raven2", true, false, 0x79};
        }
        if (profile.deviceId == 0x15D8) {
            return {profile.deviceId, ApuFamily::Picasso, ApuArchitecture::VegaGfx9, DcnVersion::Dcn10,
                    VcnVersion::Vcn10, "Picasso", true, false, 0x41};
        }
    }
    return profile;
}

bool isAppleX6000AmdDgpu(uint16_t vendorId, uint16_t deviceId) {
    if (vendorId != kVendorAmd) {
        return false;
    }

    switch (deviceId) {
        // Navi 10
        case 0x7310:
        case 0x7312:
        case 0x7318:
        case 0x7319:
        case 0x731A:
        case 0x731B:
        case 0x731E:
        case 0x731F:
        // Navi 14
        case 0x7340:
        case 0x7341:
        case 0x7347:
        case 0x734F:
        // Navi 12
        case 0x7360:
        case 0x7362:
        // Navi 21
        case 0x73A0:
        case 0x73A1:
        case 0x73A2:
        case 0x73A3:
        case 0x73A5:
        case 0x73AB:
        case 0x73AE:
        case 0x73AF:
        case 0x73BF:
        // Navi 22
        case 0x73DF:
        // Navi 23
        case 0x73EF:
        case 0x73FF:
            return true;

        default:
            return false;
    }
}

bool isNvidiaGpu(uint16_t vendorId) {
    return vendorId == kVendorNvidia;
}

bool shouldYieldToExternalDgpu(bool hasAppleX6000Dgpu, bool forceIgpu) {
    return hasAppleX6000Dgpu && !forceIgpu;
}

DualGpuDecision evaluateDualGpuPolicy(ExternalDgpuKind dgpuKind, bool forceIgpu) {
    if (forceIgpu) {
        return DualGpuDecision::DriveIgpu;
    }
    switch (dgpuKind) {
        case ExternalDgpuKind::AmdX6000:
            return DualGpuDecision::YieldToAmdX6000;
        case ExternalDgpuKind::NvidiaActive:
            return DualGpuDecision::YieldToNvidiaDriver;
        default:
            return DualGpuDecision::DriveIgpu;
    }
}

namespace {

// Vega / GFX9 APU branding tables (24-byte AmdAsicInfo entry layout).
constexpr ApuBrandingEntry kRavenBranding[] = {
    {0x15DD, 0x00, 0, "Radeon RX", "Vega Graphics"},
    {0, 0, 0, "Radeon RX", "Vega Graphics"},
};

constexpr ApuBrandingEntry kPicassoBranding[] = {
    {0x15DD, 0x00, 0, "Radeon RX", "Vega Graphics"},
    {0, 0, 0, "Radeon RX", "Vega Graphics"},
};

constexpr ApuBrandingEntry kRaven2Branding[] = {
    {0x15D8, 0x00, 0, "Radeon RX", "Vega Graphics"},
    {0, 0, 0, "Radeon RX", "Vega Graphics"},
};

constexpr ApuBrandingEntry kRenoirFamilyBranding[] = {
    {0x1636, 0xD1, 0, "Radeon Pro", "Graphics"},
    {0x1636, 0xD3, 0, "Radeon Pro", "Graphics"},
    {0x1636, 0x00, 0, "Radeon", "Graphics"},
    {0x164C, 0x00, 0, "Radeon", "Graphics"},
    {0x1638, 0x00, 0, "Radeon", "Graphics"},
    {0x15E7, 0x00, 0, "Radeon", "Graphics"},
    {0, 0, 0, "Radeon", "Graphics"},
};

// RDNA2 / GFX10.3 APU branding tables (reserved architecture extension point).
constexpr ApuBrandingEntry kRembrandtBranding[] = {
    {0x1681, 0x00, 0, "Radeon", "680M"},
    {0x164D, 0x00, 0, "Radeon", "Graphics"},
    {0, 0, 0, "Radeon", "Graphics"},
};

constexpr ApuBrandingEntry kMendocinoBranding[] = {
    {0x1506, 0x00, 0, "Radeon", "610M"},
    {0, 0, 0, "Radeon", "Graphics"},
};

constexpr ApuBrandingEntry kRaphaelBranding[] = {
    {0x164E, 0x00, 0, "Radeon", "610M"},
    {0, 0, 0, "Radeon", "Graphics"},
};

constexpr ApuBrandingEntry kGraniteRidgeBranding[] = {
    {0x13C0, 0x00, 0, "Radeon", "Graphics"},
    {0, 0, 0, "Radeon", "Graphics"},
};

constexpr ApuBrandingEntry kVanGoghBranding[] = {
    {0x163F, 0x00, 0, "Radeon", "Graphics"},
    {0, 0, 0, "Radeon", "Graphics"},
};

} // namespace

const ApuBrandingEntry* lookupApuBrandingTable(ApuFamily family) {
    switch (family) {
        case ApuFamily::Raven:
            return kRavenBranding;
        case ApuFamily::Picasso:
            return kPicassoBranding;
        case ApuFamily::Raven2:
            return kRaven2Branding;
        case ApuFamily::Renoir:
        case ApuFamily::Lucienne:
        case ApuFamily::Cezanne:
        case ApuFamily::Barcelo:
            return kRenoirFamilyBranding;
        case ApuFamily::Rembrandt:
            return kRembrandtBranding;
        case ApuFamily::Mendocino:
            return kMendocinoBranding;
        case ApuFamily::Raphael:
            return kRaphaelBranding;
        case ApuFamily::GraniteRidge:
            return kGraniteRidgeBranding;
        case ApuFamily::VanGogh:
            return kVanGoghBranding;
        default:
            return kRenoirFamilyBranding;
    }
}

const char* lookupApuMarketingName(uint16_t deviceId, uint8_t pciRevision, uint8_t devRevision) {
    const auto profile = lookupApuProfile(deviceId, pciRevision);
    switch (profile.family) {
        case ApuFamily::Raven:
        case ApuFamily::Picasso:
        case ApuFamily::Raven2:
            return "AMD Radeon RX Vega Graphics";
        case ApuFamily::Renoir:
            if (devRevision == 0xD1 || devRevision == 0xD3) {
                return "AMD Radeon Pro Graphics";
            }
            return "AMD Radeon Graphics";
        case ApuFamily::Lucienne:
        case ApuFamily::Cezanne:
        case ApuFamily::Barcelo:
            return "AMD Radeon Graphics";
        case ApuFamily::Rembrandt:
            return "AMD Radeon 680M";
        case ApuFamily::Mendocino:
        case ApuFamily::Raphael:
            return "AMD Radeon 610M";
        case ApuFamily::GraniteRidge:
        case ApuFamily::VanGogh:
            return "AMD Radeon Graphics";
        default:
            return "AMD Radeon Graphics";
    }
}

const char* dcnVersionName(DcnVersion dcn) {
    switch (dcn) {
        case DcnVersion::Dcn10:
            return "DCN 1.0";
        case DcnVersion::Dcn21:
            return "DCN 2.1";
        case DcnVersion::Dcn31:
            return "DCN 3.1";
        default:
            return "None";
    }
}

const char* vcnVersionName(VcnVersion vcn) {
    switch (vcn) {
        case VcnVersion::Vcn10:
            return "VCN 1.0";
        case VcnVersion::Vcn22:
            return "VCN 2.2";
        case VcnVersion::Vcn31:
            return "VCN 3.1";
        default:
            return "None";
    }
}

} // namespace TurboAPU
