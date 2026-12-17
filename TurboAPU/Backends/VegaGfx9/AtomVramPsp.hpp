//
//  AtomVramPsp.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <Core/ISubsystem.hpp>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_patcher.hpp>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/pci/IOPCIDevice.h>
#endif

namespace TurboAPU::VegaGfx9 {

struct IgpVramDescriptor {
    bool umaSupported {false};
    uint32_t minCarveoutMb {0};
    uint8_t vramInfoVersion {0};
    bool skipPspDirectory {true};
};

/**
 * Builds the IGP VRAM/PSP descriptor for the active Vega APU generation.
 * Note: vramInfoVersion (0x24 for DCN 1.0, 0x25 for DCN 2.1) and skipPspDirectory
 * reflect macOS AMDRadeonX6000Framebuffer expectations for APU UMA topologies.
 */
inline constexpr IgpVramDescriptor buildIgpVramDescriptor(const HardwareProfile& profile) {
    if (profile.dcn == DcnVersion::Dcn10) {
        return {true, 512, 0x24, true};
    }
    if (profile.dcn == DcnVersion::Dcn21) {
        return {true, 512, 0x25, true};
    }
    return {};
}

struct ApuClockFallbacks {
    uint32_t engineClockKhz {0};
    uint32_t memoryClockKhz {0};
};

/**
 * Returns safe APU engine/memory clock fallbacks (in kHz) when AtiBiosParser2
 * reports 0 on integrated Vega topologies without a discrete VBIOS table.
 */
inline constexpr ApuClockFallbacks getApuClockFallbacks(const HardwareProfile& profile) {
    if (profile.dcn == DcnVersion::Dcn10) {
        return {1100000u, 1200000u};
    }
    if (profile.dcn == DcnVersion::Dcn21) {
        return {1600000u, 1600000u};
    }
    return {};
}

struct __attribute__((packed)) AtomCommonTableHeader {
    uint16_t structureSize {0};
    uint8_t formatRevision {0};
    uint8_t contentRevision {0};
};

struct __attribute__((packed)) SynthesizedAtomVramTable {
    AtomCommonTableHeader header {};
    uint16_t vramModuleOffset {0};
    uint16_t memAdjustTblOffset {0};
    uint16_t memClkPatchTblOffset {0};
    uint16_t mcAdjustPerTileTblOffset {0};
    uint16_t mcPhyInitTblOffset {0};
    uint16_t dramDataRemapTblOffset {0};
    uint16_t reserved[2] {};
    uint8_t vramModuleNum {0};
    uint8_t vramType {0};
    uint8_t channelNum {0};
    uint8_t channelWidth {0};
    uint32_t padding[8] {};
};

/**
 * Synthesizes an ATOMBIOS vram_info v2.4 (DCN 1.0) or v2.5 (DCN 2.1) table
 * for integrated Vega APUs when the discrete VBIOS VRAM table is absent.
 */
inline constexpr SynthesizedAtomVramTable buildSynthesizedVramTable(const HardwareProfile& profile) {
    SynthesizedAtomVramTable tbl {};
    const uint8_t contentRev = (profile.dcn == DcnVersion::Dcn21) ? 5 : 4;
    tbl.header.structureSize   = static_cast<uint16_t>(sizeof(SynthesizedAtomVramTable));
    tbl.header.formatRevision  = 2;
    tbl.header.contentRevision = contentRev;
    tbl.vramModuleNum          = 1;
    tbl.vramType               = 0x16; // DDR4
    tbl.channelNum             = 2;
    tbl.channelWidth           = 64;
    return tbl;
}

/**
 * Builds a minimal 64KB ATOMBIOS ROM image containing the
 * 0x55AA Option ROM signature, atom_rom_header_v2_2 ("ATOM"),
 * atom_master_data_table_v2_1, and synthesized vram_info v2.4/v2.5 table.
 * Used as a fallback when ACPI _ROM is unavailable (e.g. desktop/mini-PC APUs).
 */
inline bool buildMinimalAtomBiosImage(const HardwareProfile& profile, uint8_t* outBuf, size_t outSize) {
    if (outBuf == nullptr || outSize < 1024) {
        return false;
    }
    for (size_t i = 0; i < outSize; ++i) {
        outBuf[i] = 0;
    }

    auto writeU16 = [&](size_t off, uint16_t v) {
        outBuf[off + 0] = static_cast<uint8_t>(v & 0xFF);
        outBuf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    };

    // Standard PCI Option ROM header
    outBuf[0x00] = 0x55;
    outBuf[0x01] = 0xAA;
    outBuf[0x02] = 0x80; // 128 * 512 = 64 KB
    writeU16(0x48, 0x0100); // Offset to atom_rom_header_v2_2

    // atom_rom_header_v2_2 at 0x0100 (100 bytes)
    writeU16(0x0100, 100);
    outBuf[0x0102] = 2; // formatRevision
    outBuf[0x0103] = 2; // contentRevision
    outBuf[0x0104] = 'A';
    outBuf[0x0105] = 'T';
    outBuf[0x0106] = 'O';
    outBuf[0x0107] = 'M';
    writeU16(0x0122, 0x0200); // mastercmd_table_offset
    writeU16(0x0124, 0x0180); // masterdata_table_offset

    // atom_master_data_table_v2_1 at 0x0180
    writeU16(0x0180, 128);
    outBuf[0x0182] = 2;
    outBuf[0x0183] = 1;
    // listOfDataTables[18] (vram_info) -> 0x0280
    writeU16(0x0184 + 18 * 2, 0x0280);

    // SynthesizedAtomVramTable at 0x0280
    const auto vram = buildSynthesizedVramTable(profile);
    const auto* raw = reinterpret_cast<const uint8_t*>(&vram);
    for (size_t i = 0; i < sizeof(vram); ++i) {
        outBuf[0x0280 + i] = raw[i];
    }
    return true;
}

#ifdef KERNEL
class AtomVramPsp {
public:
    static bool publishVfctAtomBios(IOPCIDevice* pciDev);
    static void processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile);
    static void publishDiagnostics(IORegistryEntry* target);
    static const SubsystemStatus& status();
};
#endif

} // namespace TurboAPU::VegaGfx9
