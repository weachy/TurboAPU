//
//  FirmwareStore.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/FirmwareStore.hpp>

#if defined(__has_include) && __has_include(<Firmware/generated/FirmwareBundle.inc>)
#include <Firmware/generated/FirmwareBundle.inc>
#else
struct EmbeddedFirmwareEntry {
    const char* name;
    const uint8_t* data;
    size_t size;
};
static const EmbeddedFirmwareEntry kEmbeddedFirmwareTable[] = {{nullptr, nullptr, 0}};
#endif

namespace TurboAPU::VegaGfx9 {

namespace {

bool strEqual(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

} // namespace

FirmwareSet FirmwareStore::requiredFirmware(const HardwareProfile& profile) {
    switch (profile.family) {
        case ApuFamily::Raven:
            return {"raven_gpu_info.bin", "raven_dmcu.bin"};
        case ApuFamily::Picasso:
            return {"picasso_gpu_info.bin", "raven_dmcu.bin"};
        case ApuFamily::Raven2:
            return {"raven2_gpu_info.bin", "raven_dmcu.bin"};
        case ApuFamily::Renoir:
        case ApuFamily::Lucienne:
            return {"renoir_gpu_info.bin", "renoir_dmcub.bin"};
        case ApuFamily::Cezanne:
        case ApuFamily::Barcelo:
            return {"renoir_gpu_info.bin", "green_sardine_dmcub.bin"};
        default:
            return {nullptr, nullptr};
    }
}

const char* FirmwareStore::firmwareNameForRole(const HardwareProfile& profile, FirmwareRole role) {
    switch (profile.family) {
        case ApuFamily::Raven:
            switch (role) {
                case FirmwareRole::GpuInfo: return "raven_gpu_info.bin";
                case FirmwareRole::Dmcu: return "raven_dmcu.bin";
                case FirmwareRole::Ce: return "raven_ce.bin";
                case FirmwareRole::Me: return "raven_me.bin";
                case FirmwareRole::Mec: return "raven_mec.bin";
                case FirmwareRole::Mec2: return "raven_mec2.bin";
                case FirmwareRole::Pfp: return "raven_pfp.bin";
                case FirmwareRole::Rlc: return "raven_rlc.bin";
                case FirmwareRole::Sdma: return "raven_sdma.bin";
                case FirmwareRole::Vcn: return "raven_vcn.bin";
                case FirmwareRole::Asd: return "raven_asd.bin";
                case FirmwareRole::Ta: return "raven_ta.bin";
            }
            break;
        case ApuFamily::Picasso:
            switch (role) {
                case FirmwareRole::GpuInfo: return "picasso_gpu_info.bin";
                case FirmwareRole::Dmcu: return "raven_dmcu.bin";
                case FirmwareRole::Ce: return "picasso_ce.bin";
                case FirmwareRole::Me: return "picasso_me.bin";
                case FirmwareRole::Mec: return "picasso_mec.bin";
                case FirmwareRole::Mec2: return "picasso_mec2.bin";
                case FirmwareRole::Pfp: return "picasso_pfp.bin";
                case FirmwareRole::Rlc: return "picasso_rlc.bin";
                case FirmwareRole::Sdma: return "picasso_sdma.bin";
                case FirmwareRole::Vcn: return "picasso_vcn.bin";
                case FirmwareRole::Asd: return "picasso_asd.bin";
                case FirmwareRole::Ta: return "picasso_ta.bin";
            }
            break;
        case ApuFamily::Raven2:
            switch (role) {
                case FirmwareRole::GpuInfo: return "raven2_gpu_info.bin";
                case FirmwareRole::Dmcu: return "raven_dmcu.bin";
                case FirmwareRole::Ce: return "raven2_ce.bin";
                case FirmwareRole::Me: return "raven2_me.bin";
                case FirmwareRole::Mec: return "raven2_mec.bin";
                case FirmwareRole::Mec2: return "raven2_mec2.bin";
                case FirmwareRole::Pfp: return "raven2_pfp.bin";
                case FirmwareRole::Rlc: return "raven2_rlc.bin";
                case FirmwareRole::Sdma: return "raven2_sdma.bin";
                case FirmwareRole::Vcn: return "raven2_vcn.bin";
                case FirmwareRole::Asd: return "raven2_asd.bin";
                case FirmwareRole::Ta: return "raven2_ta.bin";
            }
            break;
        case ApuFamily::Renoir:
        case ApuFamily::Lucienne:
            switch (role) {
                case FirmwareRole::GpuInfo: return "renoir_gpu_info.bin";
                case FirmwareRole::Dmcu: return "renoir_dmcub.bin";
                case FirmwareRole::Ce: return "renoir_ce.bin";
                case FirmwareRole::Me: return "renoir_me.bin";
                case FirmwareRole::Mec: return "renoir_mec.bin";
                case FirmwareRole::Mec2: return "renoir_mec2.bin";
                case FirmwareRole::Pfp: return "renoir_pfp.bin";
                case FirmwareRole::Rlc: return "renoir_rlc.bin";
                case FirmwareRole::Sdma: return "renoir_sdma.bin";
                case FirmwareRole::Vcn: return "renoir_vcn.bin";
                case FirmwareRole::Asd: return "renoir_asd.bin";
                case FirmwareRole::Ta: return "renoir_ta.bin";
            }
            break;
        case ApuFamily::Cezanne:
        case ApuFamily::Barcelo:
            switch (role) {
                case FirmwareRole::GpuInfo: return "renoir_gpu_info.bin";
                case FirmwareRole::Dmcu: return "green_sardine_dmcub.bin";
                case FirmwareRole::Ce: return "green_sardine_ce.bin";
                case FirmwareRole::Me: return "green_sardine_me.bin";
                case FirmwareRole::Mec: return "green_sardine_mec.bin";
                case FirmwareRole::Mec2: return "green_sardine_mec2.bin";
                case FirmwareRole::Pfp: return "green_sardine_pfp.bin";
                case FirmwareRole::Rlc: return "green_sardine_rlc.bin";
                case FirmwareRole::Sdma: return "green_sardine_sdma.bin";
                case FirmwareRole::Vcn: return "green_sardine_vcn.bin";
                case FirmwareRole::Asd: return "green_sardine_asd.bin";
                case FirmwareRole::Ta: return "green_sardine_ta.bin";
            }
            break;
        default:
            break;
    }
    return nullptr;
}

const uint8_t* FirmwareStore::getFirmwareForRole(const HardwareProfile& profile, FirmwareRole role, size_t& outSize) {
    const char* fwName = firmwareNameForRole(profile, role);
    if (fwName == nullptr) {
        outSize = 0;
        return nullptr;
    }
    return findEmbedded(fwName, outSize);
}

const uint8_t* FirmwareStore::findEmbedded(const char* name, size_t& outSize) {
    outSize = 0;
    for (size_t i = 0; kEmbeddedFirmwareTable[i].name != nullptr; ++i) {
        if (strEqual(kEmbeddedFirmwareTable[i].name, name)) {
            outSize = kEmbeddedFirmwareTable[i].size;
            return kEmbeddedFirmwareTable[i].data;
        }
    }
    return nullptr;
}

size_t FirmwareStore::embeddedCount() {
    size_t count = 0;
    while (kEmbeddedFirmwareTable[count].name != nullptr) {
        ++count;
    }
    return count;
}

} // namespace TurboAPU::VegaGfx9
