//
//  Rdna2Vcn31.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef KERNEL
#include <Backends/Rdna2Gfx103/Rdna2Firmware.hpp>
#include <Core/PciDevice.hpp>
#include <Headers/kern_patcher.hpp>
#endif

namespace TurboAPU::Rdna2Gfx103 {

// Public MMHUB 2.1.1 (seg 0) -> MMHUB 2.3.0 (seg 1, Rembrandt) VM register offset mapping.
inline constexpr uint32_t kMmhub211Seg0Base  = 0x18000U;
inline constexpr uint32_t kMmhub211Seg0End   = 0x19000U;
inline constexpr uint32_t kMmhub230Seg1Delta = 0x02000U;
inline constexpr size_t kMmhubVmRegEntryCount = 214U;

constexpr uint32_t remapMmhub211To230Reg(uint32_t reg) {
    if (reg >= kMmhub211Seg0Base && reg < kMmhub211Seg0End) {
        return reg + kMmhub230Seg1Delta;
    }
    return reg;
}

inline size_t remapMmhubVmRegisterBlock(uint32_t* regs, size_t count) {
    if (regs == nullptr) {
        return 0U;
    }
    size_t changed = 0U;
    for (size_t i = 0U; i < count; ++i) {
        const uint32_t next = remapMmhub211To230Reg(regs[i]);
        if (next != regs[i]) {
            regs[i] = next;
            ++changed;
        }
    }
    return changed;
}

inline bool isVcn31FirmwareRequest(const char* name) {
    if (name == nullptr) {
        return false;
    }
    // Simple substring match for "vcn3_1" or "vcn_3_1" (host- and kernel-safe).
    for (const char* p = name; *p != '\0'; ++p) {
        if (p[0] == 'v' && p[1] == 'c' && p[2] == 'n') {
            if (p[3] == '3' && p[4] == '_' && p[5] == '1') {
                return true;
            }
            if (p[3] == '_' && p[4] == '3' && p[5] == '_' && p[6] == '1') {
                return true;
            }
        }
    }
    return false;
}

// Public AMD THM_TCON_CUR_TMP (0x16600) encoding: bits [31:21] in 0.125 deg C steps.
constexpr uint32_t decodeThmTconCurTmpMilliC(uint32_t rawReg) {
    if (rawReg == 0xFFFFFFFFU) {
        return 0U;
    }
    return (rawReg >> 21U) * 125U;
}

#ifdef KERNEL
class Rdna2Vcn31 {
public:
    static void processX6000(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size);
    static void processHwLibs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                              const PciDevice& pci, const RembrandtFirmwareBundle& fw);
};
#endif

} // namespace TurboAPU::Rdna2Gfx103
