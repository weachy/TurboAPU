//
//  AudioDcn.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_patcher.hpp>
#endif

namespace TurboAPU::VegaGfx9 {

struct DcnAudioConfig {
    bool supported {false};
    uint32_t azaliaBase {0};
    uint8_t maxEndpoints {0};
};

inline constexpr DcnAudioConfig getDcnAudioConfig(DcnVersion dcn) {
    switch (dcn) {
        case DcnVersion::Dcn10:
            return {true, 0x5B00, 4};
        case DcnVersion::Dcn21:
            return {true, 0x5B00, 5};
        case DcnVersion::Dcn31:
            return {true, 0x5B00, 4};
        default:
            return {};
    }
}

struct DcnAudioIpBlock {
    DcnVersion dcn {DcnVersion::None};
    uint32_t dccgBase {0};
    uint32_t dcnBase {0};
    uint32_t otgMasterEnOffset {0};
    uint32_t digStride {0x100U};
    uint32_t otgStride {0x080U};
    uint8_t maxDig {5};
    uint8_t maxOtg {4};
    uint8_t maxAzEp {4};
};

inline constexpr DcnAudioIpBlock resolveDcnAudioIpBlock(DcnVersion dcn) {
    switch (dcn) {
        case DcnVersion::Dcn10:
            return {DcnVersion::Dcn10, 0x00C0U, 0x34C0U, 0x1B5FU, 0x100U, 0x080U, 4, 4, 4};
        case DcnVersion::Dcn21:
            return {DcnVersion::Dcn21, 0x00C0U, 0x34C0U, 0x1B5CU, 0x100U, 0x080U, 5, 4, 5};
        case DcnVersion::Dcn31:
            return {DcnVersion::Dcn31, 0x00C0U, 0x34C0U, 0x1B5CU, 0x100U, 0x080U, 4, 4, 4};
        default:
            return {};
    }
}

#ifdef KERNEL
class AudioDcn {
public:
    static void processAppleGfxHda(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile);

    /// Event-driven DCN HDMI/DP audio entry points (no polling thread).
    static void onControllerPowerUp();
    static void onLinkCapabilitiesReported();

    /// Programs DCCG DTO, Azalia endpoint, AFMT, and DP_SEC for active external outputs.
    /// Returns false when an external framebuffer is active before its DIG backend is enabled.
    static bool configureAudio(bool pulseDpSec = false);

    /// Publishes IORegistry audio topology and register snapshot (verbose when -tadbg is active).
    static void probeTopology();
};
#endif

} // namespace TurboAPU::VegaGfx9
