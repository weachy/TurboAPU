//
//  Rdna2Firmware.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/Rdna2Gfx103/Rdna2Firmware.hpp>
#include <Firmware/FirmwareStore.hpp>

#ifdef KERNEL
#include <Backends/Rdna2Gfx103/Rdna2HwLibsSignatures.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <string.h>
#endif

namespace TurboAPU::Rdna2Gfx103 {

namespace {

inline uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8U);
}

inline uint32_t readLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U) |
           (static_cast<uint32_t>(p[2]) << 16U) | (static_cast<uint32_t>(p[3]) << 24U);
}

inline bool rangeValid(size_t total, size_t offset, size_t length) {
    return length > 0 && offset <= total && length <= (total - offset);
}

} // namespace

FirmwareSlice sliceCommonFirmware(const uint8_t* blob, size_t blobSize) {
    if (blob == nullptr || blobSize < 32U) {
        return {};
    }
    const uint32_t ucodeSize = readLe32(blob + 20U);
    const uint32_t ucodeOff  = readLe32(blob + 24U);
    if (!rangeValid(blobSize, ucodeOff, ucodeSize)) {
        return {};
    }
    return {blob + ucodeOff, ucodeSize};
}

bool sliceGfxFirmware(const uint8_t* blob, size_t blobSize, FirmwareSlice& outUcode, FirmwareSlice& outJt) {
    outUcode = {};
    outJt    = {};
    if (blob == nullptr || blobSize < 44U) {
        return false;
    }
    outUcode = sliceCommonFirmware(blob, blobSize);
    if (!outUcode.valid()) {
        return false;
    }
    const uint32_t ucodeOff = readLe32(blob + 24U);
    const uint32_t jtOffDw  = readLe32(blob + 36U);
    const uint32_t jtSzDw   = readLe32(blob + 40U);
    if (jtSzDw > 0U) {
        const size_t jtOff  = static_cast<size_t>(ucodeOff) + static_cast<size_t>(jtOffDw) * 4U;
        const size_t jtSize = static_cast<size_t>(jtSzDw) * 4U;
        if (!rangeValid(blobSize, jtOff, jtSize)) {
            return false;
        }
        outJt = {blob + jtOff, jtSize};
    }
    return true;
}

bool sliceRlcV22Firmware(const uint8_t* blob, size_t blobSize, RlcSlices& out) {
    out = {};
    if (blob == nullptr || blobSize < 0xACU) {
        return false;
    }
    const uint16_t hdrMaj = readLe16(blob + 0x08U);
    const uint16_t hdrMin = readLe16(blob + 0x0AU);
    if (hdrMaj != 2U || hdrMin < 2U) {
        return false;
    }

    const uint32_t ucodeSize = readLe32(blob + 0x14U);
    const uint32_t ucodeOff  = readLe32(blob + 0x18U);
    const uint32_t cntlSize  = readLe32(blob + 0x74U);
    const uint32_t cntlOff   = readLe32(blob + 0x78U);
    const uint32_t gpmSize   = readLe32(blob + 0x84U);
    const uint32_t gpmOff    = readLe32(blob + 0x88U);
    const uint32_t srmSize   = readLe32(blob + 0x94U);
    const uint32_t srmOff    = readLe32(blob + 0x98U);
    const uint32_t iramSize  = readLe32(blob + 0x9CU);
    const uint32_t iramOff   = readLe32(blob + 0xA0U);
    const uint32_t dramSize  = readLe32(blob + 0xA4U);
    const uint32_t dramOff   = readLe32(blob + 0xA8U);

    if (!rangeValid(blobSize, ucodeOff, ucodeSize) || !rangeValid(blobSize, cntlOff, cntlSize) ||
        !rangeValid(blobSize, gpmOff, gpmSize) || !rangeValid(blobSize, srmOff, srmSize) ||
        !rangeValid(blobSize, iramOff, iramSize) || !rangeValid(blobSize, dramOff, dramSize)) {
        return false;
    }

    out.ucode      = {blob + ucodeOff, ucodeSize};
    out.srlistCntl = {blob + cntlOff, cntlSize};
    out.srlistGpm  = {blob + gpmOff, gpmSize};
    out.srlistSrm  = {blob + srmOff, srmSize};
    out.rlcIram    = {blob + iramOff, iramSize};
    out.rlcDram    = {blob + dramOff, dramSize};
    return true;
}

FirmwareSlice sliceDmcubFirmware(const uint8_t* blob, size_t blobSize) {
    if (blob == nullptr || blobSize < 40U) {
        return {};
    }
    const uint32_t ucodeOff       = readLe32(blob + 24U);
    const uint32_t instConstBytes = readLe32(blob + 32U);
    if (!rangeValid(blobSize, ucodeOff, instConstBytes)) {
        return {};
    }
    return {blob + ucodeOff, instConstBytes};
}

bool sliceRembrandtFirmware(const HardwareProfile& profile, RembrandtFirmwareBundle& out) {
    out = {};
    if (profile.family != ApuFamily::Rembrandt) {
        return false;
    }

    using Firmware::FirmwareRole;
    using Firmware::FirmwareStore;

    size_t sz = 0;
    const uint8_t* raw = nullptr;

    raw    = FirmwareStore::getFirmwareForRole(profile, FirmwareRole::Ce, sz);
    out.ce = sliceCommonFirmware(raw, sz);

    raw    = FirmwareStore::getFirmwareForRole(profile, FirmwareRole::Me, sz);
    out.me = sliceCommonFirmware(raw, sz);

    raw     = FirmwareStore::getFirmwareForRole(profile, FirmwareRole::Pfp, sz);
    out.pfp = sliceCommonFirmware(raw, sz);

    raw = FirmwareStore::getFirmwareForRole(profile, FirmwareRole::Mec, sz);
    if (!sliceGfxFirmware(raw, sz, out.mec, out.mecJt)) {
        return false;
    }

    raw = FirmwareStore::getFirmwareForRole(profile, FirmwareRole::Rlc, sz);
    if (!sliceRlcV22Firmware(raw, sz, out.rlc)) {
        return false;
    }

    raw      = FirmwareStore::getFirmwareForRole(profile, FirmwareRole::Sdma, sz);
    out.sdma = sliceCommonFirmware(raw, sz);

    raw     = FirmwareStore::getFirmwareForRole(profile, FirmwareRole::Toc, sz);
    out.toc = sliceCommonFirmware(raw, sz);

    raw       = FirmwareStore::getFirmwareForRole(profile, FirmwareRole::Dmcu, sz);
    out.dmcub = sliceDmcubFirmware(raw, sz);

    raw     = FirmwareStore::getFirmwareForRole(profile, FirmwareRole::Vcn, sz);
    out.vcn = sliceCommonFirmware(raw, sz);

    return out.valid();
}

#ifdef KERNEL
namespace {

size_t gTocSize {0};
mach_vm_address_t gOrgGcGetHwVersion {0};
mach_vm_address_t gOrgPspAsicTypeInit {0};
mach_vm_address_t gOrgPspNpFwCapCheck {0};
mach_vm_address_t gOrgPspTmrInit {0};
mach_vm_address_t gOrgPcieIpSwInit {0};
mach_vm_address_t gOrgVmGetUmaOffset {0};
mach_vm_address_t gOrgDmcubGetFwConst {0};

uint32_t wrapGcGetHwVersion(const uint32_t* ver) {
    uint32_t ret = 0U;
    if (gOrgGcGetHwVersion != 0) {
        ret = reinterpret_cast<uint32_t (*)(const uint32_t*)>(gOrgGcGetHwVersion)(ver);
    }
    return remapGcHwVersion(ret);
}

uint32_t wrapPspAsicTypeInit(void* psp, uint32_t* ipInfo) {
    uint32_t saved[3] {};
    bool patched = false;
    if (ipInfo != nullptr && ipInfo[2] == 13U) {
        saved[0]  = ipInfo[2];
        saved[1]  = ipInfo[3];
        saved[2]  = ipInfo[4];
        ipInfo[2] = 11U;
        ipInfo[3] = 0U;
        ipInfo[4] = 11U;
        patched   = true;
    }
    uint32_t ret = 0U;
    if (gOrgPspAsicTypeInit != 0) {
        ret = reinterpret_cast<uint32_t (*)(void*, uint32_t*)>(gOrgPspAsicTypeInit)(psp, ipInfo);
    }
    if (patched) {
        ipInfo[2] = saved[0];
        ipInfo[3] = saved[1];
        ipInfo[4] = saved[2];
    }
    return ret;
}

bool wrapPspNpFwCapCheck(void* psp, uint32_t fwType) {
    if (shouldSkipPspFwType(fwType)) {
        return false;
    }
    if (gOrgPspNpFwCapCheck != 0) {
        return reinterpret_cast<bool (*)(void*, uint32_t)>(gOrgPspNpFwCapCheck)(psp, fwType);
    }
    return false;
}

uint32_t wrapPspTmrInit(void* psp) {
    uint32_t ret = 0U;
    if (gOrgPspTmrInit != 0) {
        ret = reinterpret_cast<uint32_t (*)(void*)>(gOrgPspTmrInit)(psp);
    }
    SYSLOG("TurboAPU", "Rdna2Firmware: psp_tmr_init ret=0x%X (tocSize=%zu)", ret, gTocSize);
    return ret;
}

uint32_t wrapPcieIpSwInit(void* ctx) {
    (void)ctx;
    return 0U;
}

uint64_t wrapVmGetUmaPhysicalFbOffset(void* vm) {
    if (vm != nullptr) {
        *(reinterpret_cast<uint8_t*>(vm) + 0x0CU) |= 0x08U;
    }
    if (gOrgVmGetUmaOffset != 0) {
        return reinterpret_cast<uint64_t (*)(void*)>(gOrgVmGetUmaOffset)(vm);
    }
    return 0U;
}

bool wrapDmcubGetFwConstraint(void* a, void* b) {
    bool ret = true;
    if (gOrgDmcubGetFwConst != 0) {
        ret = reinterpret_cast<bool (*)(void*, void*)>(gOrgDmcubGetFwConst)(a, b);
    }
    DBGLOG("TurboAPU", "Rdna2Firmware: dmcub_dcn31_get_fw_constrant ret=%d", ret ? 1 : 0);
    return ret;
}

bool writeFwDescriptor(uint8_t* desc, const FirmwareSlice& slice) {
    if (desc == nullptr || !slice.valid()) {
        return false;
    }
    const uint32_t u32Size = static_cast<uint32_t>(slice.size);
    const uintptr_t ptrVal = reinterpret_cast<uintptr_t>(slice.data);
    if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS) {
        return false;
    }
    memcpy(desc + 0x0CU, &u32Size, sizeof(u32Size));
    memcpy(desc + 0x20U, &ptrVal, sizeof(ptrVal));
    MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
    return true;
}

bool patchFwDescriptor(KernelPatcher& patcher, size_t id, const char* symbol, const FirmwareSlice& slice,
                       mach_vm_address_t slide, size_t size) {
    if (!slice.valid()) {
        return false;
    }
    const mach_vm_address_t addr = patcher.solveSymbol(id, symbol, slide, size);
    if (addr == 0) {
        patcher.clearError();
        return false;
    }
    return writeFwDescriptor(reinterpret_cast<uint8_t*>(addr), slice);
}

} // namespace

void Rdna2Firmware::processHwLibs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                  const RembrandtFirmwareBundle& fw) {
    if (!fw.valid()) {
        SYSLOG("TurboAPU", "Rdna2Firmware: incomplete yellow_carp firmware bundle, skipping HWLibs routing");
        return;
    }
    gTocSize = fw.toc.size;

    struct DescriptorEntry {
        const char* symbol;
        size_t slotIndex;
        FirmwareSlice slice;
    };
    const DescriptorEntry entries[] = {
        {"_gc_10_3_4_ce_ucode", kGc1034SlotCe, fw.ce},
        {"_gc_10_3_4_me_ucode", kGc1034SlotMe, fw.me},
        {"_gc_10_3_4_pfp_ucode", kGc1034SlotPfp, fw.pfp},
        {"_gc_10_3_4_mec_ucode", kGc1034SlotMec, fw.mec},
        {"_gc_10_3_4_mec_jt_ucode", kGc1034SlotMecJt, fw.mecJt},
        {"_gc_10_3_4_rlc_ucode", kGc1034SlotRlc, fw.rlc.ucode},
        {"_gc_10_3_4_rlc_srlist_cntl", kGc1034SlotRlcCntl, fw.rlc.srlistCntl},
        {"_gc_10_3_4_rlc_srlist_gpm_mem", kGc1034SlotRlcGpm, fw.rlc.srlistGpm},
        {"_gc_10_3_4_rlc_srlist_srm_mem", kGc1034SlotRlcSrm, fw.rlc.srlistSrm},
        {"_gc_10_3_4_rlc_lx6_iram_ucode", kGc1034SlotRlcIram, fw.rlc.rlcIram},
        {"_gc_10_3_4_rlc_lx6_dram_ucode", kGc1034SlotRlcDram, fw.rlc.rlcDram},
    };

    size_t patched = 0;
    for (const auto& entry : entries) {
        if (patchFwDescriptor(patcher, id, entry.symbol, entry.slice, slide, size)) {
            ++patched;
        }
    }
    bool usedBlockFallback = false;
    if (patched == 0 && slide != 0 && size > 0U) {
        const uint8_t* block = findGc1034DescriptorBlock(reinterpret_cast<const uint8_t*>(slide), size);
        if (block != nullptr) {
            auto* mutableBlock = const_cast<uint8_t*>(block);
            for (const auto& entry : entries) {
                if (writeFwDescriptor(mutableBlock + entry.slotIndex * kGc1034DescStride, entry.slice)) {
                    ++patched;
                }
            }
            usedBlockFallback = (patched > 0);
        }
    }

    size_t routed = 0;
    if (PatchUtils::routeSymbolSafe(patcher, id, "_gc_get_hw_version",
                                    reinterpret_cast<mach_vm_address_t>(wrapGcGetHwVersion), gOrgGcGetHwVersion,
                                    slide, size, true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_psp_asic_type_init", kSigPspAsicTypeInit,
                                   reinterpret_cast<mach_vm_address_t>(wrapPspAsicTypeInit), gOrgPspAsicTypeInit,
                                   slide, size, true) ||
        patchInlinedPspAsicTypeInitLegacy13(slide, size)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_psp_np_fw_load_capability_check", kSigPspNpFwCapCheck,
                                   reinterpret_cast<mach_vm_address_t>(wrapPspNpFwCapCheck), gOrgPspNpFwCapCheck,
                                   slide, size, true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_psp_tmr_init", kSigPspTmrInit,
                                   reinterpret_cast<mach_vm_address_t>(wrapPspTmrInit), gOrgPspTmrInit, slide, size,
                                   true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_pcie_ip_sw_init", kSigPcieIpSwInit,
                                   reinterpret_cast<mach_vm_address_t>(wrapPcieIpSwInit), gOrgPcieIpSwInit, slide,
                                   size, true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_vm_10_1_get_uma_physical_fb_offset", kSigVmGetUmaOffset,
                                   reinterpret_cast<mach_vm_address_t>(wrapVmGetUmaPhysicalFbOffset),
                                   gOrgVmGetUmaOffset, slide, size, true)) {
        ++routed;
    }
    if (routeHwLibsSymbolOrPattern(patcher, id, "_dmcub_dcn31_get_fw_constrant", kSigDmcubGetFwConstraint,
                                   reinterpret_cast<mach_vm_address_t>(wrapDmcubGetFwConstraint),
                                   gOrgDmcubGetFwConst, slide, size, true)) {
        ++routed;
    }

    if (patched == 0 && routed == 0) {
        SYSLOG("TurboAPU", "Rdna2Firmware: HWLibs symbols and patterns not matched");
    } else {
        SYSLOG("TurboAPU",
               "Rdna2Firmware: patched %zu/%zu _gc_10_3_4_* descriptors (blockFallback=%d), routed %zu/7 HWLibs hooks",
               patched, sizeof(entries) / sizeof(entries[0]), usedBlockFallback ? 1 : 0, routed);
    }
}
#endif

} // namespace TurboAPU::Rdna2Gfx103
