//
//  Rdna2Display.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Backends/Rdna2Gfx103/Rdna2DcnRemapTable.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Regs.hpp>
#include <Core/HardwareProfile.hpp>
#include <stddef.h>
#include <stdint.h>

#ifdef KERNEL
#include <Core/PciDevice.hpp>
#include <Headers/kern_patcher.hpp>
#endif

namespace TurboAPU::Rdna2Gfx103 {

inline uint32_t remapDcn302To312Reg(uint32_t dcn302Reg) {
    size_t lo = 0U;
    size_t hi = kDcn302To312RemapCount;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2U;
        const uint32_t k = kDcn302To312RemapTable[mid].dcn302;
        if (k == dcn302Reg) {
            return kDcn302To312RemapTable[mid].dcn312;
        }
        if (k < dcn302Reg) {
            lo = mid + 1U;
        } else {
            hi = mid;
        }
    }
    return dcn302Reg;
}

constexpr bool isDalSmuMailboxReg(uint32_t regIndex) {
    return regIndex == kDalSmuMailboxReg;
}

constexpr uint32_t maskDcnPipeDisable(uint32_t rawPipeDis) {
    // Cap 5-pipe Navi 23 DCN 3.0.2 to 4-pipe Rembrandt DCN 3.1.2.
    return rawPipeDis | 0x10U;
}

constexpr uint32_t rescaleDpDtoPhase(uint32_t phase, uint32_t dcn302RefMhz = 600U, uint32_t dcn312RefMhz = 730U) {
    if (phase == 0U || dcn312RefMhz == 0U) {
        return phase;
    }
    return static_cast<uint32_t>((static_cast<uint64_t>(phase) * dcn302RefMhz) / dcn312RefMhz);
}

enum class HybridPolicy : uint8_t {
    SingleIgpu = 0,
    YieldToDgpu,
    HybridActive,
    ConflictNavi23Refused,
};

constexpr HybridPolicy evaluateRdna2HybridPolicy(ExternalDgpuKind dgpuKind, uint16_t extAmdDeviceId, bool forceIgpu,
                                                 bool hybridGpu) {
    if (dgpuKind == ExternalDgpuKind::None || dgpuKind == ExternalDgpuKind::NvidiaInactive) {
        return HybridPolicy::SingleIgpu;
    }
    if (hybridGpu) {
        if (dgpuKind == ExternalDgpuKind::AmdX6000 && extAmdDeviceId == 0x73FFU) {
            return HybridPolicy::ConflictNavi23Refused;
        }
        return HybridPolicy::HybridActive;
    }
    if (forceIgpu) {
        return HybridPolicy::SingleIgpu;
    }
    return HybridPolicy::YieldToDgpu;
}

#ifdef KERNEL
class Rdna2Display {
public:
    static void prepareDmub(const PciDevice& pci);
    static void processX6000Fb(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                               const PciDevice& pci, const HardwareProfile& profile);
};
#endif

} // namespace TurboAPU::Rdna2Gfx103
