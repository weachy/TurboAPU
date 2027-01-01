//
//  Rdna2Vcn31.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/Rdna2Gfx103/Rdna2Vcn31.hpp>

#ifdef KERNEL
#include <Backends/Rdna2Gfx103/Rdna2Display.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Gfx.hpp>
#include <Backends/Rdna2Gfx103/Rdna2HwLibsSignatures.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Regs.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Smu.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_util.hpp>

namespace TurboAPU::Rdna2Gfx103 {

namespace {

const PciDevice* gVcnPci {nullptr};
FirmwareSlice gVcnSlice {};

// AMDRadeonX6000 originals
mach_vm_address_t gOrgMmhubFillVMRegs {0};
mach_vm_address_t gOrgVcn3InitHardware {0};
mach_vm_address_t gOrgVcnEnableTsIrq {0};

// AMDRadeonX6000HWLibs originals
mach_vm_address_t gOrgTtlGetFirmware {0};
mach_vm_address_t gOrgPowerGateVcn {0};
mach_vm_address_t gOrgPowerGateJpeg {0};
mach_vm_address_t gOrgVbsPost {0};

uint32_t wrapMmhubFillVMRegisters(void* self, void* outRegs) {
    uint32_t ret = 0U;
    if (gOrgMmhubFillVMRegs != 0) {
        ret = reinterpret_cast<uint32_t (*)(void*, void*)>(gOrgMmhubFillVMRegs)(self, outRegs);
    }
    if (outRegs != nullptr) {
        const size_t changed = remapMmhubVmRegisterBlock(reinterpret_cast<uint32_t*>(outRegs), kMmhubVmRegEntryCount);
        SYSLOG("TurboAPU", "Rdna2Vcn31: remapped %zu/%zu MMHUB 2.1.1 -> 2.3.0 VM registers", changed,
               kMmhubVmRegEntryCount);
    }
    return ret;
}

uint32_t wrapVcn3InitHardware(void* self, uint32_t channel) {
    uint32_t ret = 0U;
    if (gOrgVcn3InitHardware != 0) {
        ret = reinterpret_cast<uint32_t (*)(void*, uint32_t)>(gOrgVcn3InitHardware)(self, channel);
    }
    DBGLOG("TurboAPU", "Rdna2Vcn31: VCN3 initHardware(ch=%u) ret=0x%X", channel, ret);
    return ret;
}

uint32_t wrapVcnEnableTimestampIrq(void* self) {
    uint32_t ret = 0U;
    if (gOrgVcnEnableTsIrq != 0) {
        ret = reinterpret_cast<uint32_t (*)(void*)>(gOrgVcnEnableTsIrq)(self);
    }
    DBGLOG("TurboAPU", "Rdna2Vcn31: VCN enableTimestampInterrupt ret=0x%X", ret);
    return ret;
}

uint32_t wrapTtlGetFirmware(void* self, const char* name, void* fwInfo) {
    if (isVcn31FirmwareRequest(name) && gVcnSlice.valid() && fwInfo != nullptr) {
        auto* info                                    = reinterpret_cast<uint8_t*>(fwInfo);
        *reinterpret_cast<const void**>(info + 0x00U) = gVcnSlice.data;
        *reinterpret_cast<uint32_t*>(info + 0x08U)    = static_cast<uint32_t>(gVcnSlice.size);
        SYSLOG("TurboAPU", "Rdna2Vcn31: served %s (size=%zu)", name, gVcnSlice.size);
        return 0U;
    }
    if (gOrgTtlGetFirmware != 0) {
        return reinterpret_cast<uint32_t (*)(void*, const char*, void*)>(gOrgTtlGetFirmware)(self, name, fwInfo);
    }
    return 1U;
}

uint32_t wrapPowerGateVcn(void* hwmgr, bool gate) {
    (void)hwmgr;
    if (gVcnPci != nullptr) {
        const Smu1301Msg msg = gate ? Smu1301Msg::PowerDownVcn : Smu1301Msg::PowerUpVcn;
        Rdna2Smu::sendMessage(*gVcnPci, msg, 0U);
    }
    return 0U;
}

uint32_t wrapPowerGateJpeg(void* hwmgr, bool gate) {
    (void)hwmgr;
    if (gVcnPci != nullptr) {
        const Smu1301Msg msg = gate ? Smu1301Msg::PowerDownJpeg : Smu1301Msg::PowerUpJpeg;
        Rdna2Smu::sendMessage(*gVcnPci, msg, 0U);
    }
    return 0U;
}

uint32_t wrapVbsPost(void* a, void* b, void* c) {
    uint32_t ret = 0U;
    if (gOrgVbsPost != 0) {
        ret = reinterpret_cast<uint32_t (*)(void*, void*, void*)>(gOrgVbsPost)(a, b, c);
    }
    if (gVcnPci != nullptr) {
        Rdna2Smu::disallowGfxOff(*gVcnPci);
        Rdna2Gfx::applyGoldenSettings(*gVcnPci);
        Rdna2Gfx::mirrorShaderArrayConfig(*gVcnPci);
        Rdna2Gfx::syncSdmaAddrConfig(*gVcnPci);
        Rdna2Display::prepareDmub(*gVcnPci);
        SYSLOG("TurboAPU", "Rdna2Vcn31: restored Rembrandt GFX/SMU/DMUB state after _vbs_post (ret=0x%X)", ret);
    }
    return ret;
}

} // namespace

void Rdna2Vcn31::processX6000(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
    size_t routed = 0U;
    if (PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN29AMDRadeonX6000_AMDMMHub_2_1_115fillVMRegistersEP25AMD_GFX10_VM_REGS_PER_HUB",
            reinterpret_cast<mach_vm_address_t>(wrapMmhubFillVMRegisters), gOrgMmhubFillVMRegs, slide, size, true)) {
        ++routed;
    }
    if (PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN30AMDRadeonX6000_AMDVCN3HWEngine12initHardwareE21eAMDAccelVideoChannel",
            reinterpret_cast<mach_vm_address_t>(wrapVcn3InitHardware), gOrgVcn3InitHardware, slide, size, true)) {
        ++routed;
    }
    if (PatchUtils::routeSymbolSafe(patcher, id, "__ZN29AMDRadeonX6000_AMDVCNHWEngine24enableTimestampInterruptEv",
                                    reinterpret_cast<mach_vm_address_t>(wrapVcnEnableTimestampIrq), gOrgVcnEnableTsIrq,
                                    slide, size, true)) {
        ++routed;
    }
    SYSLOG("TurboAPU", "Rdna2Vcn31: routed %zu/3 AMDRadeonX6000 hooks", routed);
}

void Rdna2Vcn31::processHwLibs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                               const PciDevice& pci, const RembrandtFirmwareBundle& fw) {
    gVcnPci   = &pci;
    gVcnSlice = fw.vcn;

    size_t routed = 0U;
    if (routeHwLibsSymbolOrPattern(patcher, id, "__ZN14AmdTtlServices11getFirmwareEPKcP10_TtlFwInfo",
                                   kSigTtlGetFirmware, reinterpret_cast<mach_vm_address_t>(wrapTtlGetFirmware),
                                   gOrgTtlGetFirmware, slide, size, true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_Phw_SwSmu_PowerGateVcn", kSigPowerGateVcn,
                                   reinterpret_cast<mach_vm_address_t>(wrapPowerGateVcn), gOrgPowerGateVcn, slide,
                                   size, true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_Phw_SwSmu_PowerGateJpeg", kSigPowerGateJpeg,
                                   reinterpret_cast<mach_vm_address_t>(wrapPowerGateJpeg), gOrgPowerGateJpeg, slide,
                                   size, true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_vbs_post", kSigVbsPost,
                                   reinterpret_cast<mach_vm_address_t>(wrapVbsPost), gOrgVbsPost, slide, size,
                                   true)) {
        ++routed;
    }
    SYSLOG("TurboAPU", "Rdna2Vcn31: routed %zu/4 HWLibs hooks (vcnSize=%zu)", routed, gVcnSlice.size);
}

} // namespace TurboAPU::Rdna2Gfx103
#endif
