//
//  DisplayTopology.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Subsystems/Display/DisplayTopology.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_util.hpp>

namespace TurboAPU::Subsystems::Display {

namespace {

mach_vm_address_t gOrgProbeAction  = 0;
mach_vm_address_t gOrgConnectFlags = 0;

uint32_t wrapProbeAction(void* self, uint32_t action) {
    uint32_t res = 0;
    if (gOrgProbeAction != 0) {
        res = reinterpret_cast<uint32_t (*)(void*, uint32_t)>(gOrgProbeAction)(self, action);
    }
    DBGLOG("TurboAPU", "DisplayTopology: probeAction(action=%u) -> %u", action, res);
    return res;
}

uint32_t wrapConnectFlags(void* self, int32_t index, int32_t mode, uint32_t* flags) {
    uint32_t res = 0;
    if (gOrgConnectFlags != 0) {
        res = reinterpret_cast<uint32_t (*)(void*, int32_t, int32_t, uint32_t*)>(gOrgConnectFlags)(self, index, mode,
                                                                                                    flags);
    }
    return res;
}

} // namespace

void DisplayTopology::processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                         const HardwareProfile& profile) {
    (void)profile;
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer11probeActionEj",
                                reinterpret_cast<mach_vm_address_t>(wrapProbeAction), gOrgProbeAction, slide, size);
    PatchUtils::routeSymbolSafe(patcher, id, "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer12connectFlagsEiiPj",
                                reinterpret_cast<mach_vm_address_t>(wrapConnectFlags), gOrgConnectFlags, slide, size,
                                false);
}

} // namespace TurboAPU::Subsystems::Display
