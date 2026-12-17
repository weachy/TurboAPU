//
//  VcnMediaController.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/Config.hpp>
#include <Core/HardwareProfile.hpp>
#include <Core/ISubsystem.hpp>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_patcher.hpp>
#include <IOKit/IORegistryEntry.h>
#endif

namespace TurboAPU::Subsystems::Media {

enum CodecMask : uint8_t {
    CodecNone = 0,
    CodecAvc  = 1 << 0,
    CodecHevc = 1 << 1,
    CodecVp9  = 1 << 2,
};

/**
 * Computes enabled hardware video codec bitmask from APU VCN generation and boot-args.
 * Note: VCN 1.0 (Raven/Picasso/Raven2) is disabled by default due to hardware decode
 * instability unless overridden with -taforcevda.
 */
inline constexpr uint8_t selectCodecMask(const HardwareProfile& profile, const Config& cfg, bool hasExternalAmdGpu) {
    if (cfg.disableVda) {
        return CodecNone;
    }
    if (hasExternalAmdGpu && !cfg.forceVda) {
        return CodecNone;
    }
    if (profile.vcn == VcnVersion::Vcn10 && !cfg.forceVda) {
        return CodecNone;
    }
    if (profile.vcn == VcnVersion::None) {
        return CodecNone;
    }
    uint8_t mask = CodecAvc;
    if (!cfg.disableHevc) {
        mask |= CodecHevc;
    }
    if (profile.vcn == VcnVersion::Vcn22 && !cfg.disableVp9) {
        mask |= CodecVp9;
    }
    return mask;
}

class VcnQuotaTracker {
public:
    static constexpr uint32_t kDefaultMaxConcurrent = 4;
    static constexpr uint32_t kDefaultCooldownMs    = 2000;

    bool tryAcquire(uint64_t nowMs) {
        if (isInCooldown(nowMs) || activeSessions >= kDefaultMaxConcurrent) {
            return false;
        }
        ++activeSessions;
        lastStartMs = nowMs;
        return true;
    }

    void release() {
        if (activeSessions > 0) {
            --activeSessions;
        }
    }

    void recordFault(uint64_t nowMs) { cooldownUntilMs = nowMs + kDefaultCooldownMs; }

    bool isInCooldown(uint64_t nowMs) const { return nowMs < cooldownUntilMs; }

    static bool shouldDelayHardwareRelease(uint64_t nowMs, uint64_t lastStart, uint32_t minOnMs) {
        return nowMs >= lastStart && (nowMs - lastStart) < minOnMs;
    }

    uint32_t activeCount() const { return activeSessions; }
    uint64_t lastStart() const { return lastStartMs; }

private:
    uint32_t activeSessions {0};
    uint64_t lastStartMs {0};
    uint64_t cooldownUntilMs {0};
};

#ifdef KERNEL
class VcnMediaController {
public:
    static void processX5000(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                             const HardwareProfile& profile, bool hasExternalAmdGpu);
    static void processX6000(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                             const HardwareProfile& profile, bool hasExternalAmdGpu);
    static void requestX6000Load();
    static bool isVcnReady();
    static OSObject* allocVcn2Engine();
    static void publishAcceleratorProperties(IORegistryEntry* accelService);
    static void publishDiagnostics(IORegistryEntry* target);
};
#endif

} // namespace TurboAPU::Subsystems::Media
