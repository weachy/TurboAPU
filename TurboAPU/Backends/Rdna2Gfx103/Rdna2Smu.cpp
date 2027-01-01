//
//  Rdna2Smu.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/Rdna2Gfx103/Rdna2Smu.hpp>

#ifdef KERNEL
#include <Backends/Rdna2Gfx103/Rdna2HwLibsSignatures.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>

namespace TurboAPU::Rdna2Gfx103 {

namespace {

inline constexpr uint32_t kSmuRespOk     = 0x01U;
inline constexpr uint32_t kMaxPollCycles = 5000U;

const PciDevice* gSmuPci {nullptr};
mach_vm_address_t gOrgSmuSwInit {0};
mach_vm_address_t gOrgSmuHwInit {0};
mach_vm_address_t gOrgSmuHwExit {0};
mach_vm_address_t gOrgSmuSwExit {0};
mach_vm_address_t gOrgApplyClocksAdjust {0};
mach_vm_address_t gOrgPemExecuteEventChain {0};

uint32_t wrapSmuReturnZero(void* ctx) {
    (void)ctx;
    return 0U;
}

uint32_t wrapSmuHwInit(void* ctx) {
    (void)ctx;
    if (gSmuPci != nullptr) {
        Rdna2Smu::disallowGfxOff(*gSmuPci);
    }
    return 0U;
}

uint32_t wrapApplyClocksAdjustReturnOne(void* ctx) {
    (void)ctx;
    return 1U;
}

uint32_t wrapPemExecuteEventChain(void* a, void* b, void* c) {
    (void)a;
    (void)b;
    (void)c;
    return 0U;
}

bool waitForResponse(const PciDevice& pci, uint32_t& outResp) {
    for (uint32_t i = 0; i < kMaxPollCycles; ++i) {
        const uint32_t r = pci.readReg32(kSmuRespReg);
        if (r == 0xFFFFFFFFU) {
            return false;
        }
        if (r != 0U) {
            outResp = r;
            return true;
        }
        IODelay(100);
    }
    return false;
}

} // namespace

bool Rdna2Smu::sendMessage(const PciDevice& pci, Smu1301Msg msg, uint32_t arg, uint32_t* respOut) {
    if (!pci.isMmioReady() || !isAllowedSmu1301Msg(msg)) {
        return false;
    }
    uint32_t prevResp = 0;
    if (pci.readReg32(kSmuRespReg) == 0U && !waitForResponse(pci, prevResp)) {
        SYSLOG("TurboAPU", "Rdna2Smu: mailbox busy before msg=0x%02X", static_cast<uint32_t>(msg));
        return false;
    }
    pci.writeReg32(kSmuRespReg, 0U);
    pci.writeReg32(kSmuArgReg, arg);
    pci.writeReg32(kSmuMsgReg, static_cast<uint32_t>(msg));

    uint32_t resp = 0;
    if (!waitForResponse(pci, resp)) {
        SYSLOG("TurboAPU", "Rdna2Smu: timeout waiting for msg=0x%02X", static_cast<uint32_t>(msg));
        return false;
    }
    if (respOut != nullptr) {
        *respOut = pci.readReg32(kSmuArgReg);
    }
    return resp == kSmuRespOk;
}

bool Rdna2Smu::disallowGfxOff(const PciDevice& pci) {
    return sendMessage(pci, Smu1301Msg::DisallowGfxOff, 0U);
}

uint32_t Rdna2Smu::querySmuVersion(const PciDevice& pci) {
    uint32_t ver = 0;
    return sendMessage(pci, Smu1301Msg::GetSmuVersion, 0U, &ver) ? ver : 0U;
}

void Rdna2Smu::processHwLibs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                             const PciDevice& pci) {
    gSmuPci = &pci;

    size_t routed = 0;
    if (PatchUtils::routeSymbolSafe(patcher, id, "_smu_sw_init",
                                    reinterpret_cast<mach_vm_address_t>(wrapSmuReturnZero), gOrgSmuSwInit, slide,
                                    size, true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_smu_hw_init", kSigSmuHwInit,
                                   reinterpret_cast<mach_vm_address_t>(wrapSmuHwInit), gOrgSmuHwInit, slide, size,
                                   true)) {
        ++routed;
    }
    if (PatchUtils::routeSymbolSafe(patcher, id, "_smu_hw_exit",
                                    reinterpret_cast<mach_vm_address_t>(wrapSmuReturnZero), gOrgSmuHwExit, slide,
                                    size, true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_smu_sw_exit", kSigSmuSwExit,
                                   reinterpret_cast<mach_vm_address_t>(wrapSmuReturnZero), gOrgSmuSwExit, slide,
                                   size, true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_Phw_CommonDynamicState_ApplyClocksAdjustRules",
                                   kSigApplyClocksAdjustRules,
                                   reinterpret_cast<mach_vm_address_t>(wrapApplyClocksAdjustReturnOne),
                                   gOrgApplyClocksAdjust, slide, size, true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_PEM_ExcuteEventChain", kSigPemExecuteEventChain,
                                   reinterpret_cast<mach_vm_address_t>(wrapPemExecuteEventChain),
                                   gOrgPemExecuteEventChain, slide, size, true)) {
        ++routed;
    }
    SYSLOG("TurboAPU", "Rdna2Smu: routed %zu/6 HWLibs hooks", routed);
}

} // namespace TurboAPU::Rdna2Gfx103
#endif
