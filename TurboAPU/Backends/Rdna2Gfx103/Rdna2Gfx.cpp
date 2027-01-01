//
//  Rdna2Gfx.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/Rdna2Gfx103/Rdna2Gfx.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Regs.hpp>

#ifdef KERNEL
#include <Backends/Rdna2Gfx103/Rdna2HwLibsSignatures.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_util.hpp>

namespace TurboAPU::Rdna2Gfx103 {

namespace {

const PciDevice* gGfxPci {nullptr};
mach_vm_address_t gOrgExecuteGolden {0};
mach_vm_address_t gOrgGc1031InitRegs {0};

void reapplyGfxState() {
    if (gGfxPci != nullptr) {
        Rdna2Gfx::applyGoldenSettings(*gGfxPci);
        Rdna2Gfx::mirrorShaderArrayConfig(*gGfxPci);
        Rdna2Gfx::syncSdmaAddrConfig(*gGfxPci);
    }
}

uint32_t wrapExecuteGolden(void* a, void* b, void* c) {
    uint32_t ret = 0U;
    if (gOrgExecuteGolden != 0) {
        ret = reinterpret_cast<uint32_t (*)(void*, void*, void*)>(gOrgExecuteGolden)(a, b, c);
    }
    reapplyGfxState();
    return ret;
}

uint32_t wrapGc1031InitRegs(void* ctx) {
    uint32_t ret = 0U;
    if (gOrgGc1031InitRegs != 0) {
        ret = reinterpret_cast<uint32_t (*)(void*)>(gOrgGc1031InitRegs)(ctx);
    }
    reapplyGfxState();
    return ret;
}

} // namespace

void Rdna2Gfx::applyGoldenSettings(const PciDevice& pci) {
    if (!pci.isMmioReady()) {
        return;
    }
    for (size_t i = 0; i < kGoldenGc1033Count; ++i) {
        const auto& entry = kGoldenGc1033[i];
        const uint32_t cur = pci.readReg32(entry.regIndex);
        if (cur == 0xFFFFFFFFU) {
            continue;
        }
        const uint32_t next = (cur & ~entry.mask) | (entry.value & entry.mask);
        if (next != cur) {
            pci.writeReg32(entry.regIndex, next);
        }
    }
    DBGLOG("TurboAPU", "Rdna2Gfx: applied %zu GC 10.3.3 golden registers", kGoldenGc1033Count);
}

void Rdna2Gfx::mirrorShaderArrayConfig(const PciDevice& pci) {
    if (!pci.isMmioReady()) {
        return;
    }
    const uint32_t cc = pci.readReg32(kGcBase0 + kCcGcShaderArrayConfig);
    if (cc != 0xFFFFFFFFU) {
        pci.writeReg32(kGcBase0 + kGcUserShaderArrayConfig, cc);
        DBGLOG("TurboAPU", "Rdna2Gfx: mirrored SHADER_ARRAY_CONFIG=0x%08X", cc);
    }
}

void Rdna2Gfx::syncSdmaAddrConfig(const PciDevice& pci) {
    if (!pci.isMmioReady()) {
        return;
    }
    const uint32_t gb = pci.readReg32(kGcBase0 + kGbAddrConfig);
    if (gb != 0xFFFFFFFFU) {
        pci.writeReg32(kGcBase0 + kSdma0GbAddrConfig, gb);
        pci.writeReg32(kGcBase0 + kSdma0GbAddrConfigRead, gb);
        DBGLOG("TurboAPU", "Rdna2Gfx: synced SDMA0 GB_ADDR_CONFIG=0x%08X", gb);
    }
}

void Rdna2Gfx::processHwLibs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                             const PciDevice& pci) {
    gGfxPci = &pci;

    size_t routed = 0;
    if (routeHwLibsSymbolOrPattern(patcher, id, "_execute_register_golden_settings", kSigExecuteRegisterGolden,
                                   reinterpret_cast<mach_vm_address_t>(wrapExecuteGolden), gOrgExecuteGolden, slide,
                                   size, true)) {
        ++routed;
    }
    if (PatchUtils::routeSymbolSafe(patcher, id, "_gc_10_3_1_initialize_registers",
                                    reinterpret_cast<mach_vm_address_t>(wrapGc1031InitRegs), gOrgGc1031InitRegs,
                                    slide, size, true)) {
        ++routed;
    }
    SYSLOG("TurboAPU", "Rdna2Gfx: routed %zu/2 HWLibs hooks", routed);
}

} // namespace TurboAPU::Rdna2Gfx103
#endif
