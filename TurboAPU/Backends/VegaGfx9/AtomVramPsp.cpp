//
//  AtomVramPsp.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AtomVramPsp.hpp>
#include <Backends/VegaGfx9/FirmwareStore.hpp>
#include <Core/Controller.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_iokit.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/acpi/IOACPIPlatformExpert.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <string.h>

namespace TurboAPU::VegaGfx9 {

namespace {

// Standard ACPI VFCT (Video Firmware Configuration Table) structures.
#pragma pack(push, 1)
struct AcpiVfctHeader {
    char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oemId[6];
    char oemTableId[8];
    uint32_t oemRevision;
    uint32_t creatorId;
    uint32_t creatorRevision;
    uint8_t tableUuid[16];
    uint32_t vbiosImageOffset;
};

struct AcpiVfctImageHeader {
    uint32_t pciBus;
    uint32_t pciDevice;
    uint32_t pciFunction;
    uint16_t vendorId;
    uint16_t deviceId;
    uint16_t subsystemVendorId;
    uint16_t subsystemId;
    uint32_t revision;
    uint32_t imageLength;
};
#pragma pack(pop)

// Exposes IOACPIPlatformExpert::getACPITableData from IOKit ACPI.
class AcpiPlatformAccessor : public IOACPIPlatformExpert {
public:
    using IOACPIPlatformExpert::getACPITableData;
};

constexpr size_t kAtomBiosBufferSize = 0x10000;
constexpr uint32_t kSmuioRomIndexDword = 0x168A8U; // SMUIO_BASE_0 + ROM_INDEX
constexpr uint32_t kSmuioRomDataDword  = 0x168A9U; // SMUIO_BASE_0 + ROM_DATA

enum ReservedMemorySelector : uint32_t {
    kMemReserveVram   = 0,
    kMemCursor1_32bpp = 1,
    kMemCursor1_2bpp  = 2,
    kMemCursor2_32bpp = 3,
    kMemCursor2_2bpp  = 4,
    kMemCursor3_32bpp = 5,
    kMemCursor3_2bpp  = 6,
    kMemCursor4_32bpp = 7,
    kMemCursor4_2bpp  = 8,
    kMemPplibReserved = 13,
    kMemDmcuBReserved = 14,
};

template <typename T>
inline T& memberAt(void* base, size_t offset) {
    return *reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(base) + offset);
}

using ReadBiosImageFn    = size_t (*)(const void* self, uint8_t* buffer, size_t bufferSize);
using ValidateBiosImageFn = bool (*)(const void* self, uint8_t* buffer, size_t bufferSize);
using MapMemorySubRangeFn = IOReturn (*)(void* self, uint32_t selector, uint64_t offset, uint64_t length,
                                         IOOptionBits options);

mach_vm_address_t gOrgGetVramInfo          = 0;
mach_vm_address_t gOrgMapMemorySpace       = 0;
mach_vm_address_t gOrgReadPspFirmwareInfo  = 0;
mach_vm_address_t gOrgInitializeDmcuB      = 0;
mach_vm_address_t gOrgCreateRegisterAccess = 0;
mach_vm_address_t gOrgCreatePspDirectory   = 0;
mach_vm_address_t gOrgCreateObjectInfo     = 0;
mach_vm_address_t gOrgCreateVramInfo       = 0;
mach_vm_address_t gOrgPopulateVramInfo     = 0;

uint32_t gIgpSysInfoMajor = 1;
uint32_t gIgpSysInfoMinor = 12;
uint8_t gIgpChannels      = 2;
uint8_t gIgpDmiMemType    = 0x1AU; // DDR4 fallback

struct IgpVramInfoVtable {
    void (*dtor0)(void*);
    void (*dtor1)(void*);
    uint32_t (*getMajorRevision)(const void*);
    uint32_t (*getMinorRevision)(const void*);
    IOReturn (*getVramInfo)(const void*, void* outVramInfo);
};

struct IgpVramInfoObj {
    const IgpVramInfoVtable* vptr;
};

void igpVramDtor(void*) {}

uint32_t igpVramGetMajor(const void*) {
    return gIgpSysInfoMajor;
}

uint32_t igpVramGetMinor(const void*) {
    return gIgpSysInfoMinor;
}

uint32_t translateDmiToVideoMemType(uint8_t dmiType) {
    // 0x18=DDR3, 0x1A=DDR4, 0x1E=LPDDR4, 0x22=DDR5, 0x23=LPDDR5
    switch (dmiType) {
        case 0x18:
            return 3U; // DDR3
        case 0x1A:
        case 0x1E:
        case 0x22:
        case 0x23:
        default:
            return 4U; // DDR4 (Apple X6000FB maps DDR4/DDR5/LPDDR4/5 to video_memory_type_ddr4)
    }
}

uint32_t translateDmiBitWidthPerChannel(uint8_t dmiType) {
    return (dmiType == 0x23U) ? 32U : 64U;
}

IOReturn igpVramGetVramInfo(const void*, void* outVramInfo) {
    if (outVramInfo == nullptr) {
        return kIOReturnBadArgument;
    }
    auto* base       = reinterpret_cast<uint8_t*>(outVramInfo);
    base[0x07]       = 1U; // vramModuleCount
    const uint32_t w = static_cast<uint32_t>(gIgpChannels == 0 ? 2 : gIgpChannels) *
                       translateDmiBitWidthPerChannel(gIgpDmiMemType);
    *reinterpret_cast<uint32_t*>(base + 0x08 + 0x04) = w;
    base[0x08 + 0x10]                                = gIgpChannels == 0 ? 2U : gIgpChannels;
    return kIOReturnSuccess;
}

const IgpVramInfoVtable kIgpVramVtable {igpVramDtor, igpVramDtor, igpVramGetMajor, igpVramGetMinor, igpVramGetVramInfo};
IgpVramInfoObj gIgpVramInfoObj {&kIgpVramVtable};

void* wrapCreateVramInfo(void* helper, uint32_t tableOffset) {
    if (helper == nullptr || tableOffset == 0) {
        return &gIgpVramInfoObj;
    }
    if (gOrgCreateVramInfo != 0) {
        if (void* ret = reinterpret_cast<void* (*)(void*, uint32_t)>(gOrgCreateVramInfo)(helper, tableOffset)) {
            return ret;
        }
    }
    DBGLOG("TurboAPU", "AtomVramPsp: createVramInfo(off=0x%X) falling back to IGP descriptor", tableOffset);
    return &gIgpVramInfoObj;
}

IOReturn wrapPopulateVramInfo(void* self, void* fwInfo) {
    if (self == &gIgpVramInfoObj) {
        if (fwInfo == nullptr) {
            return kIOReturnBadArgument;
        }
        auto* out = reinterpret_cast<uint8_t*>(fwInfo);
        *reinterpret_cast<uint32_t*>(out + 0x1C) = translateDmiToVideoMemType(gIgpDmiMemType);
        *reinterpret_cast<uint32_t*>(out + 0x20) = static_cast<uint32_t>(gIgpChannels == 0 ? 2 : gIgpChannels) *
                                                   translateDmiBitWidthPerChannel(gIgpDmiMemType);
        return kIOReturnSuccess;
    }
    if (gOrgPopulateVramInfo != 0) {
        return reinterpret_cast<IOReturn (*)(void*, void*)>(gOrgPopulateVramInfo)(self, fwInfo);
    }
    return kIOReturnUnsupported;
}

void cacheIgpSystemInfo(const uint8_t* biosBuf, size_t biosSize) {
    if (biosBuf == nullptr || biosSize < 0x200) {
        return;
    }
    const uint16_t romTblOff = *reinterpret_cast<const uint16_t*>(biosBuf + 0x48);
    if (romTblOff == 0 || static_cast<size_t>(romTblOff) + 0x22 > biosSize) {
        return;
    }
    const uint16_t masterDataOff = *reinterpret_cast<const uint16_t*>(biosBuf + romTblOff + 0x20);
    if (masterDataOff == 0 || static_cast<size_t>(masterDataOff) + 0x42 > biosSize) {
        return;
    }
    const uint16_t igpOff = *reinterpret_cast<const uint16_t*>(biosBuf + masterDataOff + 0x40);
    if (igpOff != 0 && static_cast<size_t>(igpOff) + 0x10 <= biosSize) {
        gIgpSysInfoMajor   = biosBuf[igpOff + 2];
        gIgpSysInfoMinor   = biosBuf[igpOff + 3];
        const uint8_t ch   = biosBuf[igpOff + 0x0C];
        const uint8_t mtyp = biosBuf[igpOff + 0x0D];
        if (ch != 0) {
            gIgpChannels = ch;
        }
        if (mtyp != 0) {
            gIgpDmiMemType = mtyp;
        }
    }
}

struct DummyPspDirectoryVtable {
    void (*dtor0)(void*);
    void (*dtor1)(void*);
    IOReturn (*getFirmwareInfo)(const void*, void* outInfo);
};

struct DummyPspDirectoryObj {
    const DummyPspDirectoryVtable* vptr;
};

void dummyPspDtor(void*) {}

IOReturn dummyPspGetFirmwareInfo(const void*, void* outInfo) {
    if (outInfo != nullptr) {
        memset(outInfo, 0, 64);
    }
    return kIOReturnSuccess;
}

const DummyPspDirectoryVtable kDummyPspVtable {dummyPspDtor, dummyPspDtor, dummyPspGetFirmwareInfo};
DummyPspDirectoryObj gDummyPspDirectory {&kDummyPspVtable};

void* wrapCreatePspDirectory(void* helper, uint32_t tableOffset) {
    if (helper == nullptr || tableOffset == 0) {
        return &gDummyPspDirectory;
    }
    if (gOrgCreatePspDirectory != 0) {
        if (void* ret = reinterpret_cast<void* (*)(void*, uint32_t)>(gOrgCreatePspDirectory)(helper, tableOffset)) {
            return ret;
        }
    }
    DBGLOG("TurboAPU", "AtomVramPsp: createPspDirectory(off=0x%X) falling back to dummy PSP directory", tableOffset);
    return &gDummyPspDirectory;
}

void* wrapCreateObjectInfo(void* helper, uint32_t tableOffset) {
    if (gOrgCreateObjectInfo == 0) {
        return nullptr;
    }
    void* ret = reinterpret_cast<void* (*)(void*, uint32_t)>(gOrgCreateObjectInfo)(helper, tableOffset);
    if (ret == nullptr) {
        return nullptr;
    }
    auto* infoTable = memberAt<uint8_t*>(ret, 0x28);
    if (infoTable != nullptr) {
        uint8_t& pathCount = infoTable[6];
        auto* paths        = infoTable + 8;
        uint8_t outIdx     = 0;
        for (uint8_t i = 0; i < pathCount; ++i) {
            const uint16_t devTag = *reinterpret_cast<const uint16_t*>(paths + i * 16 + 12);
            if (devTag != 0) {
                if (outIdx != i) {
                    memcpy(paths + outIdx * 16, paths + i * 16, 16);
                }
                ++outIdx;
            }
        }
        pathCount = outIdx;
    }
    return ret;
}

void patchMissingAtomVramTable_unused(uint8_t* biosBuf, size_t& biosSize, const HardwareProfile& profile) {
    (void)biosBuf;
    (void)biosSize;
    (void)profile;
}

ReadBiosImageFn gReadEfiAtomBiosImage    = nullptr;
ReadBiosImageFn gReadPciAtomBiosImage    = nullptr;
ValidateBiosImageFn gValidateAtomBios    = nullptr;
MapMemorySubRangeFn gMapMemorySubRange   = nullptr;

const HardwareProfile& activeProfile() { return Controller::singleton().profile(); }

IgpVramDescriptor gVramDesc {};
SynthesizedAtomVramTable gSynthVramTable {};
SubsystemStatus gAtomVramStatus {"AtomVramPsp", SubsystemHealth::Uninitialized, "none", 0, 0};

size_t readVfctAtomBios(void* helper, uint8_t* buffer, size_t bufferSize, bool strictBdf) {
    if (helper == nullptr || gValidateAtomBios == nullptr) {
        return 0;
    }
    auto* pciDev = memberAt<IOPCIDevice*>(helper, 0x28);
    if (pciDev == nullptr) {
        return 0;
    }
    auto* expert = static_cast<AcpiPlatformAccessor*>(pciDev->getPlatform());
    if (expert == nullptr) {
        return 0;
    }
    const OSData* vfctData = expert->getACPITableData("VFCT", 0);
    if (vfctData == nullptr || vfctData->getLength() < sizeof(AcpiVfctHeader)) {
        return 0;
    }
    const auto* vfct = static_cast<const AcpiVfctHeader*>(vfctData->getBytesNoCopy());
    if (vfct == nullptr) {
        return 0;
    }

    const uint16_t devId  = static_cast<uint16_t>(WIOKit::readPCIConfigValue(pciDev, WIOKit::kIOPCIConfigDeviceID));
    const uint16_t venId  = static_cast<uint16_t>(WIOKit::readPCIConfigValue(pciDev, WIOKit::kIOPCIConfigVendorID));
    const uint32_t bus    = pciDev->getBusNumber();
    const uint32_t dev    = pciDev->getDeviceNumber();
    const uint32_t func   = pciDev->getFunctionNumber();

    size_t offset = vfct->vbiosImageOffset;
    while (offset + sizeof(AcpiVfctImageHeader) <= vfctData->getLength()) {
        const auto* imgHdr = static_cast<const AcpiVfctImageHeader*>(
            vfctData->getBytesNoCopy(static_cast<unsigned int>(offset), sizeof(AcpiVfctImageHeader)));
        if (imgHdr == nullptr) {
            break;
        }
        const size_t imgOff = offset + sizeof(AcpiVfctImageHeader);
        if (imgHdr->imageLength == 0 || imgOff + imgHdr->imageLength > vfctData->getLength()) {
            break;
        }
        const auto* imgBytes = static_cast<const uint8_t*>(
            vfctData->getBytesNoCopy(static_cast<unsigned int>(imgOff), imgHdr->imageLength));
        offset = imgOff + imgHdr->imageLength;

        if (imgBytes == nullptr || imgHdr->imageLength > bufferSize) {
            continue;
        }
        const bool bdfMatch = !strictBdf ||
                              (imgHdr->pciBus == bus && imgHdr->pciDevice == dev && imgHdr->pciFunction == func);
        if (bdfMatch && imgHdr->vendorId == venId && imgHdr->deviceId == devId) {
            if (gValidateAtomBios(helper, const_cast<uint8_t*>(imgBytes), imgHdr->imageLength)) {
                memcpy(buffer, imgBytes, imgHdr->imageLength);
                return imgHdr->imageLength;
            }
        }
    }
    return 0;
}

size_t readVramBar0AtomBios(void* helper, uint8_t* buffer, size_t bufferSize) {
    if (helper == nullptr || gValidateAtomBios == nullptr) {
        return 0;
    }
    auto* pciDev = memberAt<IOPCIDevice*>(helper, 0x28);
    if (pciDev == nullptr) {
        return 0;
    }
    IOMemoryMap* bar0 =
        pciDev->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapWriteCombineCache | kIOMapAnywhere);
    if (bar0 == nullptr) {
        return 0;
    }
    size_t copied = 0;
    if (bar0->getLength() >= bufferSize) {
        auto* vram = reinterpret_cast<uint8_t*>(bar0->getVirtualAddress());
        if (vram != nullptr && gValidateAtomBios(helper, vram, bufferSize)) {
            memcpy(buffer, vram, bufferSize);
            copied = bufferSize;
        }
    }
    bar0->release();
    return copied;
}

IOReturn wrapReadAtomBios(void* self) {
    if (self == nullptr) {
        return kIOReturnBadArgument;
    }
    auto* biosBuffer = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(self) + 0x48);
    auto* pciDev     = memberAt<IOPCIDevice*>(self, 0x28);
    const char* src  = "failed";

    size_t biosSize = gReadEfiAtomBiosImage != nullptr ? gReadEfiAtomBiosImage(self, biosBuffer, kAtomBiosBufferSize) : 0;
    if (biosSize != 0) {
        src = "efi";
    } else if ((biosSize = readVfctAtomBios(self, biosBuffer, kAtomBiosBufferSize, true)) != 0) {
        src = "acpi-vfct";
    } else if ((biosSize = readVramBar0AtomBios(self, biosBuffer, kAtomBiosBufferSize)) != 0) {
        src = "vram-bar0";
    } else if (gReadPciAtomBiosImage != nullptr &&
               (biosSize = gReadPciAtomBiosImage(self, biosBuffer, kAtomBiosBufferSize)) != 0 &&
               gValidateAtomBios != nullptr && gValidateAtomBios(self, biosBuffer, biosSize)) {
        src = "pci-rom";
    } else if ((biosSize = readVfctAtomBios(self, biosBuffer, kAtomBiosBufferSize, false)) != 0) {
        src = "acpi-vfct-relaxed";
    } else {
        biosSize = 0;
    }

    if (pciDev != nullptr) {
        pciDev->setProperty("turboapu-bios-source", src);
    }
    if (biosSize == 0) {
        SYSLOG("TurboAPU", "AtomVramPsp: failed to acquire hardware ATOMBIOS");
        return kIOReturnInternalError;
    }

    cacheIgpSystemInfo(biosBuffer, biosSize);
    memberAt<size_t>(self, 0x10048) = biosSize;
    if (pciDev != nullptr && pciDev->getProperty("ATY,bin_image") == nullptr) {
        if (auto* romData = OSData::withBytes(biosBuffer, static_cast<unsigned int>(biosSize))) {
            pciDev->setProperty("ATY,bin_image", romData);
            romData->release();
        }
    }
    SYSLOG("TurboAPU", "AtomVramPsp: acquired ATOMBIOS from %s (%zu bytes)", src, biosSize);
    return kIOReturnSuccess;
}

void* wrapCreateRegisterAccess(void* initData) {
    if (initData != nullptr) {
        memberAt<uint32_t>(initData, 0x24) = kSmuioRomIndexDword;
        memberAt<uint32_t>(initData, 0x28) = kSmuioRomDataDword;
    }
    if (gOrgCreateRegisterAccess != 0) {
        return reinterpret_cast<void* (*)(void*)>(gOrgCreateRegisterAccess)(initData);
    }
    return nullptr;
}

IOReturn wrapInitReservedVram(void* self) {
    if (gMapMemorySubRange == nullptr) {
        return kIOReturnUnsupported;
    }
    constexpr IOOptionBits kMapOpts = kIOMapWriteCombineCache | kIOMapAnywhere;
    const uint32_t cursors[]        = {
        kMemCursor1_32bpp, kMemCursor1_2bpp, kMemCursor2_32bpp, kMemCursor2_2bpp,
        kMemCursor3_32bpp, kMemCursor3_2bpp, kMemCursor4_32bpp, kMemCursor4_2bpp,
    };
    uint64_t offset = 0;
    for (uint32_t sel : cursors) {
        const IOReturn ret = gMapMemorySubRange(self, sel, offset, 0x40000, kMapOpts);
        if (ret != kIOReturnSuccess) {
            return ret;
        }
        offset += 0x40000;
    }
    IOReturn ret = gMapMemorySubRange(self, kMemPplibReserved, 0x200000, 0x100000, kMapOpts);
    if (ret != kIOReturnSuccess) {
        return ret;
    }
    if (activeProfile().dcn == DcnVersion::Dcn21) {
        ret = gMapMemorySubRange(self, kMemDmcuBReserved, 0x300000, 0x100000, kMapOpts);
        if (ret != kIOReturnSuccess) {
            return ret;
        }
        return gMapMemorySubRange(self, kMemReserveVram, 0, 0x400000, kMapOpts);
    }
    return gMapMemorySubRange(self, kMemReserveVram, 0, 0x300000, kMapOpts);
}

void* wrapGetVramInfo(const void* self) {
    void* info = nullptr;
    if (gOrgGetVramInfo != 0) {
        info = reinterpret_cast<void* (*)(const void*)>(gOrgGetVramInfo)(self);
    }
    if (info == nullptr && gVramDesc.umaSupported) {
        info = &gSynthVramTable;
        DBGLOG("TurboAPU", "AtomVramPsp: supplied synthesized ATOMBIOS VRAM table (rev=%u.%u)",
               gSynthVramTable.header.formatRevision, gSynthVramTable.header.contentRevision);
    }
    return info;
}

uint32_t wrapMapMemorySpace(void* self, uint32_t selector, uint32_t flags) {
    if (gOrgMapMemorySpace != 0) {
        return reinterpret_cast<uint32_t (*)(void*, uint32_t, uint32_t)>(gOrgMapMemorySpace)(self, selector, flags);
    }
    return 0;
}

uint32_t wrapReadPspFirmwareInfo(void* self) {
    if (gVramDesc.skipPspDirectory) {
        DBGLOG("TurboAPU", "AtomVramPsp: skipping discrete PSP directory parse for Vega APU");
        return 0;
    }
    if (gOrgReadPspFirmwareInfo != 0) {
        return reinterpret_cast<uint32_t (*)(void*)>(gOrgReadPspFirmwareInfo)(self);
    }
    return 0;
}

uint32_t wrapInitializeDmcuB(void* self, uint64_t timeout) {
    if (activeProfile().dcn == DcnVersion::Dcn10) {
        DBGLOG("TurboAPU", "AtomVramPsp: skipping DMCUB init on DCN 1.0 APU");
        return 0;
    }
    size_t dmcuSize = 0;
    const auto* dmcuFw = FirmwareStore::getFirmwareForRole(activeProfile(), FirmwareRole::Dmcu, dmcuSize);
    DBGLOG("TurboAPU", "AtomVramPsp: initializeDmcuB (dcn=%s, fw=%zu bytes)",
           dcnVersionName(activeProfile().dcn), dmcuFw != nullptr ? dmcuSize : 0);
    if (gOrgInitializeDmcuB != 0) {
        return reinterpret_cast<uint32_t (*)(void*, uint64_t)>(gOrgInitializeDmcuB)(self, timeout);
    }
    return 0;
}

} // namespace

void AtomVramPsp::processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                     const HardwareProfile& profile) {
    gVramDesc       = buildIgpVramDescriptor(profile);
    gSynthVramTable = buildSynthesizedVramTable(profile);

    PatchTransaction tx(patcher, gAtomVramStatus);

    gReadEfiAtomBiosImage = reinterpret_cast<ReadBiosImageFn>(
        patcher.solveSymbol(id, "__ZNK34AMDRadeonX6000_AmdBiosParserHelper20readEfiAtomBiosImageEPhm", slide, size));
    gReadPciAtomBiosImage = reinterpret_cast<ReadBiosImageFn>(
        patcher.solveSymbol(id, "__ZNK34AMDRadeonX6000_AmdBiosParserHelper20readPciAtomBiosImageEPhm", slide, size));
    gValidateAtomBios = reinterpret_cast<ValidateBiosImageFn>(
        patcher.solveSymbol(id, "__ZNK34AMDRadeonX6000_AmdBiosParserHelper21validateAtomBiosImageEPhm", slide, size));
    gMapMemorySubRange = reinterpret_cast<MapMemorySubRangeFn>(
        patcher.solveSymbol(id, "__ZN37AMDRadeonX6000_AmdDeviceMemoryManager17mapMemorySubRangeE25AmdReservedMemorySelectoryyj",
                            slide, size));

    mach_vm_address_t unusedOrig = 0;
    tx.routeRequired(id, "__ZN34AMDRadeonX6000_AmdBiosParserHelper12readAtomBiosEv",
                     reinterpret_cast<mach_vm_address_t>(wrapReadAtomBios), unusedOrig, slide, size);
    tx.routeRequired(id, "__ZN32AMDRadeonX6000_AmdRegisterAccess20createRegisterAccessERNS_8InitDataE",
                     reinterpret_cast<mach_vm_address_t>(wrapCreateRegisterAccess), gOrgCreateRegisterAccess, slide,
                     size, false);
    tx.routeRequired(id, "__ZN41AMDRadeonX6000_AmdDeviceMemoryManagerNavi21intializeReservedVramEv",
                     reinterpret_cast<mach_vm_address_t>(wrapInitReservedVram), unusedOrig, slide, size);
    tx.routeRequired(id, "__ZNK34AMDRadeonX6000_AmdRadeonController11getVramInfoEv",
                     reinterpret_cast<mach_vm_address_t>(wrapGetVramInfo), gOrgGetVramInfo, slide, size);
    tx.routeRequired(id, "__ZN37AMDRadeonX6000_AmdDeviceMemoryManager14mapMemorySpaceE25AmdReservedMemorySelectorj",
                     reinterpret_cast<mach_vm_address_t>(wrapMapMemorySpace), gOrgMapMemorySpace, slide, size);
    tx.routeRequired(id, "__ZN34AMDRadeonX6000_AmdBiosParserHelper19readPspFirmwareInfoEv",
                     reinterpret_cast<mach_vm_address_t>(wrapReadPspFirmwareInfo), gOrgReadPspFirmwareInfo, slide,
                     size);
    tx.routeRequired(id, "__ZN34AMDRadeonX6000_AmdBiosParserHelper15initializeDmcuBEy",
                     reinterpret_cast<mach_vm_address_t>(wrapInitializeDmcuB), gOrgInitializeDmcuB, slide, size);
    tx.commit();

    // Route internal AmdAtomPspDirectory::createPspDirectory & AmdAtomObjectInfo::createObjectInfo via call sites
    static constexpr uint8_t kCreatePspPat[] = {0x48, 0x8B, 0x7B, 0x18, 0x48, 0x8B, 0x43, 0x20,
                                                0x0F, 0xB7, 0x70, 0x16, 0xE8};
    if (const auto target =
            PatchUtils::solveCallTarget(slide, size, kCreatePspPat, nullptr, sizeof(kCreatePspPat), 12);
        target != 0) {
        gOrgCreatePspDirectory =
            patcher.routeFunction(target, reinterpret_cast<mach_vm_address_t>(wrapCreatePspDirectory), true, true);
        patcher.clearError();
    }

    static constexpr uint8_t kCreateObjPat[] = {0x48, 0x8B, 0x7B, 0x18, 0x48, 0x8B, 0x43, 0x20,
                                                0x0F, 0xB7, 0x70, 0x30, 0xE8};
    if (const auto target =
            PatchUtils::solveCallTarget(slide, size, kCreateObjPat, nullptr, sizeof(kCreateObjPat), 12);
        target != 0) {
        gOrgCreateObjectInfo =
            patcher.routeFunction(target, reinterpret_cast<mach_vm_address_t>(wrapCreateObjectInfo), true, true);
        patcher.clearError();
    }

    static constexpr uint8_t kCreateVramPat[] = {0x48, 0x8B, 0x7B, 0x18, 0x48, 0x8B, 0x43, 0x20,
                                                 0x0F, 0xB7, 0x70, 0x3C, 0xE8};
    if (const auto target =
            PatchUtils::solveCallTarget(slide, size, kCreateVramPat, nullptr, sizeof(kCreateVramPat), 12);
        target != 0) {
        gOrgCreateVramInfo =
            patcher.routeFunction(target, reinterpret_cast<mach_vm_address_t>(wrapCreateVramInfo), true, true);
        patcher.clearError();
    }

    static constexpr uint8_t kPopVramPat[] = {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x81, 0xEC, 0x08, 0x01, 0x00,
        0x00, 0x40, 0x89, 0xF0, 0x40, 0x89, 0xF0, 0x4C, 0x8D, 0xBD, 0xE0, 0xFE, 0xFF, 0xFF};
    static constexpr uint8_t kPopVramMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xF0, 0xFF, 0xF0, 0xF0, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (const auto target = PatchUtils::solveSymbolOrPattern(
            patcher, id, "__ZNK15AmdAtomVramInfo16populateVramInfoER16AtomFirmwareInfo", slide, size, kPopVramPat,
            kPopVramMask, sizeof(kPopVramPat));
        target != 0) {
        gOrgPopulateVramInfo =
            patcher.routeFunction(target, reinterpret_cast<mach_vm_address_t>(wrapPopulateVramInfo), true, true);
        patcher.clearError();
    }
    SYSLOG("TurboAPU", "AtomVramPsp: routed psp=%d obj=%d vram=%d pop=%d",
           gOrgCreatePspDirectory != 0 ? 1 : 0, gOrgCreateObjectInfo != 0 ? 1 : 0,
           gOrgCreateVramInfo != 0 ? 1 : 0, gOrgPopulateVramInfo != 0 ? 1 : 0);
}

bool AtomVramPsp::publishVfctAtomBios(IOPCIDevice* pciDev) {
    if (pciDev == nullptr) {
        return false;
    }
    if (pciDev->getProperty("ATY,bin_image") != nullptr) {
        return true;
    }
    auto* expert = static_cast<AcpiPlatformAccessor*>(pciDev->getPlatform());
    if (expert == nullptr) {
        return false;
    }
    const OSData* vfctData = expert->getACPITableData("VFCT", 0);
    if (vfctData == nullptr || vfctData->getLength() < sizeof(AcpiVfctHeader)) {
        return false;
    }
    const auto* vfct = static_cast<const AcpiVfctHeader*>(vfctData->getBytesNoCopy());
    if (vfct == nullptr) {
        return false;
    }

    const uint16_t devId = static_cast<uint16_t>(WIOKit::readPCIConfigValue(pciDev, WIOKit::kIOPCIConfigDeviceID));
    const uint16_t venId = static_cast<uint16_t>(WIOKit::readPCIConfigValue(pciDev, WIOKit::kIOPCIConfigVendorID));
    const uint32_t bus   = pciDev->getBusNumber();
    const uint32_t dev   = pciDev->getDeviceNumber();
    const uint32_t func  = pciDev->getFunctionNumber();

    auto tryScan = [&](bool strictBdf, const char* tag) -> bool {
        size_t offset = vfct->vbiosImageOffset;
        while (offset + sizeof(AcpiVfctImageHeader) <= vfctData->getLength()) {
            const auto* imgHdr = static_cast<const AcpiVfctImageHeader*>(
                vfctData->getBytesNoCopy(static_cast<unsigned int>(offset), sizeof(AcpiVfctImageHeader)));
            if (imgHdr == nullptr) {
                break;
            }
            const size_t imgOff = offset + sizeof(AcpiVfctImageHeader);
            if (imgHdr->imageLength == 0 || imgOff + imgHdr->imageLength > vfctData->getLength()) {
                break;
            }
            const auto* imgBytes = static_cast<const uint8_t*>(
                vfctData->getBytesNoCopy(static_cast<unsigned int>(imgOff), imgHdr->imageLength));
            offset = imgOff + imgHdr->imageLength;

            if (imgBytes == nullptr || imgHdr->imageLength < 512U || imgBytes[0] != 0x55U || imgBytes[1] != 0xAAU) {
                continue;
            }
            const bool bdfMatch = !strictBdf ||
                                  (imgHdr->pciBus == bus && imgHdr->pciDevice == dev && imgHdr->pciFunction == func);
            if (bdfMatch && imgHdr->vendorId == venId && imgHdr->deviceId == devId) {
                if (auto* romData = OSData::withBytes(imgBytes, imgHdr->imageLength)) {
                    pciDev->setProperty("ATY,bin_image", romData);
                    romData->release();
                    pciDev->setProperty("turboapu-rom-source", tag);
                    SYSLOG("TurboAPU", "AtomVramPsp: published ATY,bin_image from %s (%u bytes)", tag,
                           imgHdr->imageLength);
                    return true;
                }
            }
        }
        return false;
    };

    return tryScan(true, "acpi-vfct") || tryScan(false, "acpi-vfct-relaxed");
}

void AtomVramPsp::publishDiagnostics(IORegistryEntry* target) {
    publishSubsystemDiagnostic(target, "turboapu-sub-atomvram", gAtomVramStatus);
}

const SubsystemStatus& AtomVramPsp::status() {
    return gAtomVramStatus;
}

} // namespace TurboAPU::VegaGfx9
