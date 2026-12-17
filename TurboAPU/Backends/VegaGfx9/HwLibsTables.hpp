//
//  HwLibsTables.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace TurboAPU::VegaGfx9 {

// Public CAIL / HWLibs ABI structures (macOS 13-26)
struct CailAsicCapsEntry {
    uint32_t familyId;
    uint32_t deviceId;
    uint32_t revision;
    uint32_t extRevision;
    uint32_t pciRevision;
    uint32_t pad;
    const void* ddiCaps;
    const void* skeleton;
};
static_assert(sizeof(CailAsicCapsEntry) == 40U, "CailAsicCapsEntry ABI drift");
static_assert(offsetof(CailAsicCapsEntry, ddiCaps) == 0x18U, "CailAsicCapsEntry::ddiCaps offset drift");

struct CailAsicCapsInitEntry {
    uint64_t familyId;
    uint64_t deviceId;
    uint64_t revision;
    uint64_t extRevision;
    uint64_t pciRevision;
    const void* ddiCaps;
    const void* skeleton;
};
static_assert(sizeof(CailAsicCapsInitEntry) == 56U, "CailAsicCapsInitEntry ABI drift");

struct AmdGoldenSetting {
    uint32_t reg;
    uint32_t andMask;
    uint32_t orMask;
};

inline constexpr uint64_t kDeviceCapRevDontCare = 0xDEADCAFEULL;

struct AmdDeviceCapabilities {
    uint64_t familyId;       // +0x00
    uint64_t extRevision;    // +0x08
    uint64_t deviceId;       // +0x10
    uint64_t revision;       // +0x18 (0xDEADCAFE = don't care)
    uint64_t enumRevision;   // +0x20 (0xDEADCAFE = don't care)
    const void* reserved[5]; // +0x28..+0x4F
};
static_assert(sizeof(AmdDeviceCapabilities) == 80U, "AmdDeviceCapabilities ABI drift");
static_assert(offsetof(AmdDeviceCapabilities, deviceId) == 0x10U, "AmdDeviceCapabilities::deviceId offset drift");
static_assert(offsetof(AmdDeviceCapabilities, revision) == 0x18U, "AmdDeviceCapabilities::revision offset drift");

struct AmdDeviceTypeEntry {
    uint32_t deviceId;
    uint32_t deviceType;
};

struct SwIpVersion {
    uint32_t major;
    uint32_t minor;
    uint32_t patch;
};

inline constexpr size_t kGcFwTypeCount        = 21U;
inline constexpr uint32_t kPspStagingBufferBytes = 0x100000U; // 1 MB PSP DMA staging buffer

struct GcFirmwareConstant {
    const char* version;
    uint32_t field8;
    uint32_t romSize;
    uint32_t actualPayloadOffDWords;
    uint32_t payloadSizeDWords;
    uint32_t field18;
    uint32_t field1C;
    const void* rom;
    uint32_t checksum;
    uint16_t field2C;
    uint16_t field2E;
    uint32_t payloadOffDWords;
};

struct GcFirmwareInfo {
    uint32_t count;
    const GcFirmwareConstant* entry[kGcFwTypeCount];
    void* handle[kGcFwTypeCount];
};

struct GcFirmwareEntry {
    bool valid;
    uint32_t id;
    const void* rom;
    uint32_t romSize;
    uint32_t payloadOff;
    void* handle;
    uint32_t version;
    uint32_t field24;
    uint32_t field28;
    uint32_t field2C;
};

struct SdmaFirmwareConstant {
    const char* version;
    uint32_t romSize;
    const void* rom;
    uint32_t field18;
    uint32_t payloadOffDWords;
    uint32_t checksum;
};
static_assert(sizeof(GcFirmwareConstant) == 56U, "GcFirmwareConstant ABI drift");
static_assert(offsetof(GcFirmwareConstant, romSize) == 0x0CU, "GcFirmwareConstant::romSize offset drift");
static_assert(offsetof(GcFirmwareConstant, rom) == 0x20U, "GcFirmwareConstant::rom offset drift");
static_assert(offsetof(GcFirmwareInfo, entry) == 0x08U, "GcFirmwareInfo::entry offset drift");
static_assert(offsetof(GcFirmwareInfo, handle) == 0xB0U, "GcFirmwareInfo::handle offset drift");
static_assert(sizeof(SdmaFirmwareConstant) == 40U, "SdmaFirmwareConstant ABI drift");
static_assert(offsetof(SdmaFirmwareConstant, romSize) == 0x08U, "SdmaFirmwareConstant::romSize offset drift");
static_assert(offsetof(SdmaFirmwareConstant, rom) == 0x10U, "SdmaFirmwareConstant::rom offset drift");

// DMCU (DCN 1.0 / 2.1) firmware descriptor ABI.
//
// Verified against AMDRadeonX5000HWLibs in SystemKernelExtensions.kc on macOS
// 15.6 / 15.8.1 / 15.8.3 / 26.7.1. The prologue of both
// _dmcu_get_dcn21_fw_constants and _dmcu_get_dcn1_fw_constants is byte-identical:
//
//   c7 06 00 00 00 00      mov  dword [rsi], 0        ; fwData->count  at +0x00
//   4c 8d 6e 20            lea  r13, [rsi+0x20]       ; &entry[0].handle ⇒ entry[0] at +0x08
//   41 8b 87 9c 02 00 00   mov  eax, [r15+0x29C]      ; dmcuABMLevel
//
// and the only caller (_dmcu_backdoor_load_fw) memsets 0x90 bytes, pinning
// sizeof(DmcuFirmwareInfo) at 144 with field88 at +0x88. loadAddress is a
// 64-bit DMA address in both structures.
inline constexpr uint32_t kDmcuFwTypeCount = 4U;

struct DmcuFirmwareConstant {
    uint64_t loadAddress;
    uint32_t romSize;
    const void* rom;
};

struct DmcuFirmwareEntry {
    uint64_t loadAddress;
    uint32_t romSize;
    const void* rom;
    void* handle;
};

struct DmcuFirmwareInfo {
    uint32_t count;
    DmcuFirmwareEntry entry[kDmcuFwTypeCount];
    uint64_t field88;
};

static_assert(sizeof(DmcuFirmwareConstant) == 24U, "DmcuFirmwareConstant ABI drift");
static_assert(sizeof(DmcuFirmwareEntry) == 32U, "DmcuFirmwareEntry ABI drift");
static_assert(sizeof(DmcuFirmwareInfo) == 144U, "DmcuFirmwareInfo ABI drift");
static_assert(offsetof(DmcuFirmwareInfo, entry) == 0x08U, "DmcuFirmwareInfo::entry offset drift");
static_assert(offsetof(DmcuFirmwareInfo, field88) == 0x88U, "DmcuFirmwareInfo::field88 offset drift");

// Linux-firmware common header (256-byte padded in amdgpu)
struct LinuxFwCommonHeader {
    uint32_t sizeBytes;
    uint32_t headerSizeBytes;
    uint16_t headerVersionMajor;
    uint16_t headerVersionMinor;
    uint16_t ipVersionMajor;
    uint16_t ipVersionMinor;
    uint32_t ucodeVersion;
    uint32_t ucodeSizeBytes;
    uint32_t ucodeArrayOffsetBytes;
    uint32_t crc32;
};

// Linux-firmware TA header v1.0 (starts at offset 32)
struct LinuxTaFwHeaderV1 {
    uint32_t xgmiVersion;
    uint32_t xgmiOffsetBytes;
    uint32_t xgmiSizeBytes;
    uint32_t rasVersion;
    uint32_t rasOffsetBytes;
    uint32_t rasSizeBytes;
    uint32_t hdcpVersion;
    uint32_t hdcpOffsetBytes;
    uint32_t hdcpSizeBytes;
    uint32_t dtmVersion;
    uint32_t dtmOffsetBytes;
    uint32_t dtmSizeBytes;
    uint32_t securedisplayVersion;
    uint32_t securedisplayOffsetBytes;
    uint32_t securedisplaySizeBytes;
};

// Public AMD APU MMIO & SMU/PSP register indices (dword offsets)
inline constexpr uint32_t kMp0Base0           = 0x16000U;
inline constexpr uint32_t kMp0SmnC2pMsg58     = 0x007AU; // MP0_SMN_C2PMSG_58
inline constexpr uint32_t kMp0SmnC2pMsg91     = 0x009BU; // MP0_SMN_C2PMSG_91
inline constexpr uint32_t kMp0SmnC2pMsg100    = 0x00A4U; // MP0_SMN_C2PMSG_100

inline constexpr uint32_t kCailHwBlockMp1     = 4U;
inline constexpr uint32_t kCailHwBlockSdma0   = 35U;
inline constexpr uint32_t kMp1Public          = 0x03B00000U;
inline constexpr uint32_t kMp1FwFlags         = 0x03010024U;
inline constexpr uint32_t kMp1FwFlagsIrqEn    = 0x00000001U;
inline constexpr uint32_t kMp1SmnC2pMsg82     = 0x0292U;
inline constexpr uint32_t kMp1SmnFpsCnt       = 0x02C4U;

inline constexpr uint32_t kSdma0F32Cntl       = 0x002AU;
inline constexpr uint32_t kSdma0F32CntlHalt   = 0x00000001U;

// CAIL result codes shared by the HWLibs entry points.
inline constexpr uint32_t kCailResultOK                 = 0x00U;
inline constexpr uint32_t kCailResultInvalidParameters  = 0x01U;
inline constexpr uint32_t kCailResultUnsupported        = 0x0BU;

// SMU12 software-init event ids (TTLEventInput.arg) and their upper bound.
inline constexpr uint32_t kSmuEventPowerUp        = 0U;
inline constexpr uint32_t kSmuEventPowerDown      = 1U;
inline constexpr uint32_t kSmuEventReset          = 9U;
inline constexpr uint32_t kSmuEventReinitialise   = 10U;
inline constexpr uint32_t kSmuEventCount          = 12U;

// TTL full-screen (display-count) events handled by the SMU client.
inline constexpr uint32_t kFullscreenEventIncrease = 1U;
inline constexpr uint32_t kFullscreenEventReset    = 2U;

// Default MP1_FIRMWARE_FLAGS poll budget, in microseconds.
inline constexpr uint32_t kSmuWaitOnRegisterTimeout = 2000U;

// Public SMU10/SMU12 PPSMC mailbox messages
inline constexpr uint32_t kSmuMsgGetSmuVersion      = 0x02U;
inline constexpr uint32_t kSmuMsgPowerUpGfx         = 0x06U;
inline constexpr uint32_t kSmuMsgDisableGfxOff      = 0x08U; // SMU12
inline constexpr uint32_t kSmuMsgPowerUpSdma        = 0x0EU;
inline constexpr uint32_t kSmuMsgDeviceDriverReset  = 0x1EU;
inline constexpr uint32_t kSmuMsgGetGfxclkFreq      = 0x2AU; // SMU12
inline constexpr uint32_t kSmuMsgGetFclkFreq        = 0x2BU; // SMU12
inline constexpr uint32_t kSmuMsgGetMinGfxclkFreq   = 0x2CU; // SMU12
inline constexpr uint32_t kSmuMsgGetMaxGfxclkFreq   = 0x2DU; // SMU12
inline constexpr uint32_t kSmuMsgSetSoftMaxGfxClk   = 0x30U; // SMU12
inline constexpr uint32_t kSmuMsgSetHardMinGfxClk   = 0x31U; // SMU12
inline constexpr uint32_t kSmuMsgPowerGateMmHub     = 0x35U;
inline constexpr uint32_t kSmuMsgForceGfxSave       = 0x39U;
inline constexpr uint32_t kSmuMsgPowerGateAtHub     = 0x3DU;

// DDI capability tables (Raven/Picasso/Raven2 vs Renoir/Barcelo vs Renoir-E)
inline constexpr uint32_t kDdiCapsRaven[16] = {
    0x00800005U, 0x500011FEU, 0x00080000U, 0x11001000U,
    0x00000200U, 0x68000001U, 0x20000000U, 0x00004002U,
    0x22420001U, 0x09E20E10U, 0x02000120U, 0x00000000U,
    0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
};

inline constexpr uint32_t kDdiCapsRenoir[16] = {
    0x00800005U, 0x500011FEU, 0x00080000U, 0x11001000U,
    0x00000200U, 0x68000001U, 0x20000000U, 0x00004002U,
    0x22420001U, 0x09E20E18U, 0x02000120U, 0x00000000U,
    0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
};

inline constexpr uint32_t kDdiCapsRenoirE[16] = {
    0x00800005U, 0x500011FEU, 0x00080000U, 0x11001000U,
    0x00000200U, 0x68000001U, 0x20000000U, 0x00004002U,
    0x22420001U, 0x09E60E18U, 0x02000120U, 0x00000000U,
    0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
};

// GFX9 APU golden settings (read-modify-write safe)
inline constexpr AmdGoldenSetting kGoldenSettingsApu[] = {
    {0x2198U, 0x00000001U, 0x00000000U},
    {0x219CU, 0x00000001U, 0x00000000U},
};

} // namespace TurboAPU::VegaGfx9
