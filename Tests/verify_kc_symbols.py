#!/usr/bin/env python3
"""
Verify presence of target Apple kext bundle identifiers and cross-version C++ symbols
across macOS 13-26 SystemKernelExtensions.kc samples in macos-samples/.

Also re-checks every instruction signature the driver relies on for dynamic
location. Symbol presence alone does not prove a patch still lands: a pattern can
survive as a symbol while its surrounding bytes change, and the driver would then
silently find zero hits. Each signature group below asserts that at least one
variant still matches inside the target kext, in the segment kind that signature
belongs to (code signatures in the executable segments, const lookup tables in
__DATA / __DATA_CONST).

Masks are evaluated with the same bitmask rule as the driver
(`(byte & mask) == (pattern & mask)`), so `0x00` is "don't care", `0xFF` is
"exact", and partial masks such as `0xF0` wildcard a single nibble. If this file
and `TurboAPU/Core/PatternMatch.hpp` ever disagree, the check is worthless — the
driver would report success while matching nothing.
"""

import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

KC_SAMPLES = {
    "macOS 13.6.7": "13.6.7-kc/SystemKernelExtensions.kc",
    "macOS 14.3": "14.3-kc/SystemKernelExtensions.kc",
    "macOS 14.8.9": "14.8.9-kc/SystemKernelExtensions.kc",
    "macOS 15.8.1": "15.8.1-kc/SystemKernelExtensions.kc",
    "macOS 26.7.1": "26.7.1-kc/SystemKernelExtensions.kc",
    "macOS 26.7.4": "26.7.4-kc/SystemKernelExtensions.kc",
    "macOS 26.7.5": "26.7.5-kc/SystemKernelExtensions.kc",
}

TARGET_BUNDLES = [
    b"com.apple.kext.AMDRadeonX5000",
    b"com.apple.kext.AMDRadeonX5000HWLibs",
    b"com.apple.kext.AMDRadeonX6000Framebuffer",
    b"com.apple.driver.AppleGraphicsDevicePolicy",
    b"com.apple.iokit.IOAcceleratorFamily2",
    b"com.apple.kext.AMDRadeonX6000",
    b"com.apple.kext.AMDRadeonX6000HWServices",
    b"com.apple.kext.AMDRadeonX6000HWLibs",
    b"com.apple.driver.AppleGFXHDA",
]

TARGET_SYMBOLS = [
    b"__ZN38AMDRadeonX6000_AmdRadeonControllerNavi11isPoweredUpEv",
    b"__ZN38AMDRadeonX6000_AmdRadeonControllerNavi12isSMURunningEv",
    b"__ZN38AMDRadeonX6000_AmdRadeonControllerNavi17longTrainingGDDR6Ev",
    b"__ZN41AMDRadeonX5000_AMDGFX9GraphicsAccelerator20setDriverBundleNamesEv",
    b"__ZN29AMDRadeonX5000_AMDGFX9Display27initDisplayRegistersOffsetsEv",
    b"__ZN29AMDRadeonX5000_AMDGFX9Display14getDisplayInfoEjbbPvP17_FRAMEBUFFER_INFO",
    b"__ZNK34AMDRadeonX6000_AmdRadeonController11getVramInfoEv",
    b"__ZN14AtiBiosParser215getFirmwareInfoEP12FirmwareInfo",
    b"__ZN14AMDFramebuffer19getStartupBacklightEPm",
    b"__ZN14AMDFramebuffer19setStartupBacklightEv",
    b"__ZN35AMDRadeonX6000_AmdRadeonFramebuffer11probeActionEj",
    b"__ZN35AMDRadeonX6000_AmdRadeonFramebuffer12connectFlagsEiiPj",
    b"__ZN38AMDRadeonX6000_AmdRadeonControllerNavi12getDrrStatusEiP10_DrrStatus",
    b"__ZN38AMDRadeonX6000_AmdRadeonControllerNavi24getVUpdateVBlankIntervalEiP22_VUpdateVBlankInterval",
    b"__ZN18IOAccelDisplayPipe20displayModeDidChangeEv",
    b"__ZN18IOAccelDisplayPipe21isTransactionCompleteEP30IOAccelDisplayPipeTransaction2",
    b"__ZN15AppleGFXHDANode13setPowerStateEjb",
    b"__ZN30AMDRadeonX5000_AMDGFX9Hardware10initHWInfoEv",
    b"__ZN30AMDRadeonX5000_AMDGFX9Hardware14setVMRegistersEv",
    b"__ZN37AMDRadeonX6000_AmdDeviceMemoryManager14mapMemorySpaceE25AmdReservedMemorySelectorj",
    b"__ZN17AtiAtomBiosParser20createAtomBiosParserEP18BiosParserServicesPh",
    b"__ZN38AMDRadeonX6000_AmdRadeonControllerNavi19setupBootWatermarksEv",
    b"__ZN34AMDRadeonX6000_AmdBiosParserHelper19readPspFirmwareInfoEv",
    b"__ZN34AMDRadeonX6000_AmdBiosParserHelper15initializeDmcuBEy",
    b"__ZN30AMDRadeonX5000_AMDGFX9Hardware18readHWChipRevValueEv",
    b"__ZN30AMDRadeonX5000_AMDGFX9Hardware16setupUBMChipInfoEP13_UBM_CHIPINFO",
    b"__ZN30AMDRadeonX5000_AMDGFX9Hardware20queryBootLoaderReadyEv",
    b"__ZN31AMDRadeonX5000_AMDGFX9PM4Engine32MicroEngineQueryMicrocodeVersionE18_eAMD_HW_RING_TYPE",
    b"__ZN35AMDRadeonX5000_AMDRadeonHWLibsX500025populateFirmwareDirectoryEv",
    b"__ZN22AMDRadeonX6000_AmdLink14initializeLinkEv",
    b"__ZN22AMDRadeonX6000_AmdLink12trainAttemptEPK15AmdDpLinkConfigR20AmdDpTrainingResults",
    b"__ZN22AMDRadeonX6000_AmdLink10detectLinkE17AmdFbDetectReasonP18DetectedLinkStatus",
    b"__ZN30AMDRadeonX5000_AMDGFX9Hardware20initializeFamilyTypeEv",
    b"__ZN30AMDRadeonX5000_AMDGFX9Hardware19initializeGFXEngineEv",
    b"__ZN30AMDRadeonX5000_AMDGFX9Hardware20initializeVmHardwareEv",
    b"__ZN31AMDRadeonX5000_AMDGFX9PM4Engine21initializeMicroEngineEv",
    b"__ZN31AMDRadeonX5000_AMDGFX9PM4Engine7startMEEv",
    b"__ZN32AMDRadeonX5000_AMDVega10Hardware23initializeHWWorkaroundsEv",
    b"__ZN14AtiBiosParser223initializeAtomDataTableEv",
    b"__ZN14AtiBiosParser219getEngineClockInKHzEv",
    b"__ZN14AtiBiosParser219getMemoryClockInKHzEv",
    b"__ZN34AMDRadeonX6000_AmdRadeonController20establishBootDisplayEv",
    b"__ZN34AMDRadeonX6000_AmdRadeonController17detectAllDisplaysEv",
    # AMDRadeonX5000 VRAM fallback & Unified Memory VMPT symbols (macOS 13-26)
    b"__ZN26AMDRadeonX5000_AMDHWMemory19allocateLargeBlocksEP16AMDMemoryElementyyy15_eOP_ORIGINATOR9_eOP_TYPEb",
    b"__ZN26AMDRadeonX5000_AMDHWMemory8allocateEP16AMDMemoryElementyy28_eAMD_MEMORY_ALLOCATION_TYPEb15_eOP_ORIGINATOR9_eOP_TYPE",
    b"__ZN26AMDRadeonX5000_AMDHWMemory21allocateNonContiguousEP16AMDMemoryElementyyyybby15_eOP_ORIGINATOR9_eOP_TYPE",
    b"__ZN26AMDRadeonX5000_AMDHWMemory15totalFreeMemoryEv",
    b"__ZN29AMDRadeonX5000_AMDHWVMContext36updateContiguousPTEsWithDMAUsingAddrEyyyyy",
    b"__ZN29AMDRadeonX5000_AMDHWVMContext7mapVMPTEP12AMD_VMPT_CTL15eAMD_VMPT_LEVELjyyy",
    b"__ZN32AMDRadeonX5000_AMDAccelMemoryMap22commitIntoGPUPageTableEv",
    b"__ZN32AMDRadeonX5000_AMDAccelMemoryMap23releaseFromGPUPageTableEv",
    b"__ZN29AMDRadeonX5000_AMDHWVMContext7unmapVAEyy",
    # IOAcceleratorFamily2 Unified Memory symbols (macOS 13-26)
    b"__ZN16IOAccelResource211allocMemoryEP14IOAccelShared2",
    b"__ZN16IOAccelResource221allocDataBufferMemoryEP14IOAccelShared2bj",
    b"__ZNK16IOAccelResource210getGPUTaskEv",
    b"__ZN14IOAccelDevice210get_configEP23IOAccelDeviceConfigData",
    b"__ZN22IOGraphicsAccelerator212sysmem_wiredEP16IOAccelSysMemory",
    b"__ZN22IOGraphicsAccelerator214sysmem_unwiredEP16IOAccelSysMemory",
    # VCNRecovery MMHUB fault & engine reset symbols (macOS 13-26)
    b"__ZN25AMDRadeonX5000_AMDGFX9VMM14getVMFaultInfoE16eAMD_VM_HUB_TYPEPN23AMDRadeonX5000_AMDHWVMM13VM_FAULT_INFOE",
    b"__ZN25AMDRadeonX5000_AMDGFX9VMM12clearVMFaultE16eAMD_VM_HUB_TYPE",
    b"__ZN26AMDRadeonX6000_AMDHWEngine5resetE18_eAMD_HW_RING_TYPEPj",
    b"__ZN29AMDRadeonX6000_AMDVCNHWEngine24enableTimestampInterruptEv",
    b"__ZN29AMDRadeonX6000_AMDVCNHWEngine9stopQueueE21eAMDAccelVideoChannel",
    b"__ZN29AMDRadeonX6000_AMDVCNHWEngine10startQueueE21eAMDAccelVideoChannel",
    b"__ZN30AMDRadeonX6000_AMDVCN2HWEngine12initHardwareE21eAMDAccelVideoChannel",
]

TARGET_SYMBOLS_15_PLUS = [
    b"__ZN11AMDFirmware14createFirmwareEPhjjPKc",
    b"__ZN20AMDFirmwareDirectory11getFirmwareE16_AMD_DEVICE_TYPEPKc",
    b"__ZN20AMDFirmwareDirectory11putFirmwareE16_AMD_DEVICE_TYPEP11AMDFirmware",
    b"__ZN14AmdTtlServices11getFirmwareEPKcP10_TtlFwInfo",
    b"_ttlDevIsVega10Device",
    b"_DevGetHwIpDiscoveryInfoWorkaroundVega10",
]


X6000FB_DEFINED_SYMBOLS = [
    "__ZN34AMDRadeonX6000_AmdBiosParserHelper12readAtomBiosEv",
    "__ZNK34AMDRadeonX6000_AmdBiosParserHelper20readEfiAtomBiosImageEPhm",
    "__ZNK34AMDRadeonX6000_AmdBiosParserHelper20readPciAtomBiosImageEPhm",
    "__ZNK34AMDRadeonX6000_AmdBiosParserHelper21validateAtomBiosImageEPhm",
    "__ZN32AMDRadeonX6000_AmdRegisterAccess20createRegisterAccessERNS_8InitDataE",
    "__ZN41AMDRadeonX6000_AmdDeviceMemoryManagerNavi21intializeReservedVramEv",
    "__ZN37AMDRadeonX6000_AmdDeviceMemoryManager17mapMemorySubRangeE25AmdReservedMemorySelectoryyj",
    "__ZNK34AMDRadeonX6000_AmdRadeonController11getVramInfoEv",
    "__ZN37AMDRadeonX6000_AmdDeviceMemoryManager14mapMemorySpaceE25AmdReservedMemorySelectorj",
    "__ZN34AMDRadeonX6000_AmdBiosParserHelper19readPspFirmwareInfoEv",
    "__ZN34AMDRadeonX6000_AmdBiosParserHelper15initializeDmcuBEy",
    "__ZNK32AMDRadeonX6000_AmdAsicInfoNavi1027getEnumeratedRevisionNumberEv",
    "__ZN38AMDRadeonX6000_AmdRadeonControllerNavi11isPoweredUpEv",
    "__ZN38AMDRadeonX6000_AmdRadeonControllerNavi19setupBootWatermarksEv",
    "__ZN34AMDRadeonX6000_AmdRadeonController7powerUpEv",
    "__ZN34AMDRadeonX6000_AmdRadeonController6notifyE19_AmdControllerEventPv",
    "__ZN34AMDRadeonX6000_AmdRadeonController10doGPUPanicEPKcz",
    "__ZNK34AMDRadeonX6000_AmdRadeonController18messageAcceleratorE25_eAMDAccelIOFBRequestTypePvS1_S1_",
    "__ZNK30AMDRadeonX6000_AmdAgdcServices13getVendorInfoEP16AGDCVendorInfo_tm",
    "__ZN30AMDRadeonX6000_AmdAgdcServices17auxStreamTransferEP21AGDCStreamAccessAUX_tm",
    "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer21getCurrentDisplayModeEPiS0_",
    "__ZN35AMDRadeonX6000_AmdRadeonFramebuffer27getTimingInfoForDisplayModeEiP19IOTimingInformation",
]

X5000_DEFINED_SYMBOLS = [
    "__ZN43AMDRadeonX5000_AMDVega10GraphicsAccelerator13setDeviceTypeEP11IOPCIDevice",
    "__ZN32AMDRadeonX5000_AMDVega10Hardware17allocateHWEnginesEv",
    "__ZN32AMDRadeonX5000_AMDVega10Hardware32setupAndInitializeHWCapabilitiesEv",
    "__ZN30AMDRadeonX5000_AMDGFX9Hardware32setupAndInitializeHWCapabilitiesEv",
    "__ZN26AMDRadeonX5000_AMDHardware12getHWChannelE20_eAMD_HW_ENGINE_TYPE18_eAMD_HW_RING_TYPE",
    "__ZN26AMDRadeonX5000_AMDHardware14startHWEnginesEv",
    "__ZN26AMDRadeonX5000_AMDHWMemory17adjustVRAMAddressEy",
    "__ZN30AMDRadeonX5000_AMDGFX9Hardware20writeASICHangLogInfoEPPv",
    "__ZN28AMDRadeonX5000_AMDRTHardware17isGfxOffSupportedEv",
    # GFXOFF suppression target (AMDRTHardware::hardwareDidStart). Presence in
    # every sample is what proves the void-ABI wrapper keeps its route; it must
    # stay here even if a future OS changes the body, so a miss fails the gate.
    "__ZN28AMDRadeonX5000_AMDRTHardware16hardwareDidStartEv",
    "__ZN28AMDRadeonX5000_AMDRTHardware12enableGfxOffEv",
    "__ZN30AMDRadeonX5000_AMDGFX9Hardware19gfxOffTimerCallbackEv",
    # GFX9-side GFXOFF validation added 2026-12-10: the wrapper that proves the
    # capability byte aliases the GFX9 view, and the real capability query it logs.
    "__ZN30AMDRadeonX5000_AMDGFX9Hardware16hardwareDidStartEv",
    "__ZN28AMDRadeonX5000_AMDRTHardware15isGfxOffEnabledEv",
    "__ZN31AMDRadeonX5000_AMDGFX9PM4Engine10gMetaClassE",
    "__ZN32AMDRadeonX5000_AMDGFX9SDMAEngine10gMetaClassE",
    "__ZN29AMDRadeonX5000_AMDSWScheduler7advanceERNS_12HwChannelCtxE",
]

APPLE_BACKLIGHT_DEFINED_SYMBOLS = [
    "__ZN15AppleIntelPanel10setDisplayEP9IODisplay",
    "__ZN16AppleIntelPanelA12doIntegerSetEP12OSDictionaryPK8OSSymbolj",
]


def find_fileset_offset(data: bytes, bundle_id: str):
    """Returns the Mach-O header offset of the kext inside the kernel collection."""
    ncmds = struct.unpack_from("<I", data, 16)[0]
    off = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x80000035:  # LC_FILESET_ENTRY
            _, fileoff, str_off = struct.unpack_from("<QQI", data, off + 8)
            end = data.index(b"\x00", off + str_off)
            if data[off + str_off : end].decode("ascii", "ignore") == bundle_id:
                return fileoff
        off += cmdsize
    return None


def get_defined_kext_symbols(data: bytes, bundle_id: str) -> set[str]:
    koff = find_fileset_offset(data, bundle_id)
    if koff is None:
        return set()
    ncmds = struct.unpack_from("<I", data, koff + 16)[0]
    off = koff + 32
    defined: set[str] = set()
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x2:
            symoff, nsyms, stroff, _ = struct.unpack_from("<IIII", data, off + 8)
            for i in range(nsyms):
                n_strx, n_type, _, _, n_value = struct.unpack_from("<IBBHQ", data, symoff + i * 16)
                if (n_type & 0x0E) == 0x0E and n_value != 0:
                    end = data.index(b"\x00", stroff + n_strx)
                    defined.add(data[stroff + n_strx : end].decode("ascii", "ignore"))
        off += cmdsize
    return defined


# AMDRTHardware::isGfxOffSupported is a three-instruction field reader:
#   push rbp; mov rbp,rsp; mov al,[rdi+disp32]; [and al,1 on macOS 26]; pop rbp; ret
# The driver takes the GFXOFF capability byte offset from this body at runtime
# (AccelX5000::processX5000), so the displacement per OS is the contract that keeps the
# void-ABI hardwareDidStart wrapper pointing at the right byte. 13.x uses a different
# value from 14.3 and later; a future OS that changes it must fail this gate instead of
# silently suppressing the wrong field.
GFXOFF_OFFSET_BY_OS = {
    "macOS 13.6.7": 0x206A0,
    "macOS 14.3": 0x206B8,
    "macOS 14.8.9": 0x206B8,
    "macOS 15.8.1": 0x206B8,
    "macOS 26.7.1": 0x206B8,
    "macOS 26.7.4": 0x206B8,
    "macOS 26.7.5": 0x206B8,
}


def get_defined_kext_symbol_addresses(data: bytes, bundle_id: str) -> dict[str, int]:
    """Maps defined N_SECT symbol names of a fileset kext to their virtual addresses."""
    koff = find_fileset_offset(data, bundle_id)
    if koff is None:
        return {}
    ncmds = struct.unpack_from("<I", data, koff + 16)[0]
    off = koff + 32
    defined: dict[str, int] = {}
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x2:
            symoff, nsyms, stroff, _ = struct.unpack_from("<IIII", data, off + 8)
            for i in range(nsyms):
                n_strx, n_type, _, _, n_value = struct.unpack_from("<IBBHQ", data, symoff + i * 16)
                if (n_type & 0x0E) == 0x0E and n_value != 0:
                    end = data.index(b"\x00", stroff + n_strx)
                    defined[data[stroff + n_strx : end].decode("ascii", "ignore")] = n_value
        off += cmdsize
    return defined


def read_gfxoff_offset(data: bytes, bundle_id: str):
    """
    Applies the same rule as the driver to the sample and returns the displacement
    it would resolve, or None when the prologue does not match.
    """
    syms = get_defined_kext_symbol_addresses(data, bundle_id)
    addr = syms.get("__ZN28AMDRadeonX5000_AMDRTHardware17isGfxOffSupportedEv")
    if addr is None:
        return None
    code = data[addr : addr + 64]
    if len(code) >= 6 and code[0] == 0x8A and code[1] == 0x87:
        return struct.unpack_from("<I", code, 2)[0]
    if len(code) >= 6 and code[0:4] == b"\x55\x48\x89\xe5":
        for i in range(4, 60):
            if i + 5 >= len(code):
                return None
            if code[i] == 0x8A and code[i + 1] == 0x87:
                return struct.unpack_from("<I", code, i + 2)[0]
            if code[i] == 0xC3:
                return None
    return None


# Patterns come in two flavours and must not be searched in each other's space:
#   CODE signatures locate instructions, so they belong to the executable
#        segments. Kexts inside a kernel collection keep their code in __TEXT
#        (Apple merges __TEXT_EXEC away).
#   DATA signatures locate const lookup tables, which land in __DATA /
#        __DATA_CONST. Scanning __DATA for a code signature would produce
#        meaningless hits, and vice versa.
CODE = "code"
DATA = "data"

SEGMENTS_BY_KIND = {
    CODE: (b"__TEXT", b"__TEXT_EXEC"),
    DATA: (b"__DATA", b"__DATA_CONST"),
}


def get_kext_search_spans(data: bytes, bundle_id: str, segments):
    """
    Returns [(offset, size), ...] for the requested segments of a kext.

    __LINKEDIT is always excluded: it holds symbol-name strings that could
    produce meaningless hits.

    Segment file offsets are recorded as absolute offsets into the collection
    rather than offsets relative to the kext header, so the convention is
    detected once per kext from the __TEXT magic instead of being assumed.
    """
    koff = find_fileset_offset(data, bundle_id)
    if koff is None:
        return []
    wanted = set(segments)
    ncmds = struct.unpack_from("<I", data, koff + 16)[0]
    off = koff + 32
    all_segments = []
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x19:  # LC_SEGMENT_64
            segname = data[off + 8 : off + 24].rstrip(b"\x00")
            _, _, fileoff, filesize = struct.unpack_from("<QQQQ", data, off + 24)
            all_segments.append((segname, fileoff, filesize))
        off += cmdsize

    # The offset convention must be probed from __TEXT even when the caller only
    # asked for __DATA, otherwise the base silently falls back to the kext header
    # offset and every data-section read lands on the wrong bytes.
    mach_magic = b"\xcf\xfa\xed\xfe"  # MH_MAGIC_64, little endian
    absolute = any(
        name == b"__TEXT" and data[fileoff : fileoff + 4] == mach_magic
        for name, fileoff, _ in all_segments
    )
    base = 0 if absolute else koff
    return [(base + fileoff, filesize) for name, fileoff, filesize in all_segments if name in wanted and filesize]


_PATTERN_DEF = re.compile(rb"static\s+constexpr\s+uint8_t\s+(k\w+)\s*\[\s*\]\s*=\s*\{(.*?)\}\s*;", re.DOTALL)
_PATTERN_INT = re.compile(rb"0[xX][0-9A-Fa-f]+|\d+")


def parse_patterns(source: pathlib.Path) -> dict[str, bytes]:
    """Extracts every `static constexpr uint8_t kX[] = {...}` array from a source file."""
    text = source.read_bytes()
    found: dict[str, bytes] = {}
    for match in _PATTERN_DEF.finditer(text):
        name = match.group(1).decode("ascii")
        body = re.sub(rb"//[^\n]*", b"", match.group(2))
        values = [int(token, 0) for token in _PATTERN_INT.findall(body)]
        if values and all(0 <= v <= 0xFF for v in values):
            found[name] = bytes(values)
    return found


def _masked_regex(pattern: bytes, mask: bytes):
    """Builds a regex for a mask made only of 0x00 (don't care) and 0xFF (exact)."""
    parts = []
    for value, m in zip(pattern, mask):
        parts.append(b"." if m == 0 else re.escape(bytes([value])))
    return re.compile(b"".join(parts), re.DOTALL)


def _longest_exact_run(mask: bytes):
    """Returns (start, length) of the longest run of fully-masked (0xFF) bytes."""
    best = (0, 0)
    run_start = 0
    run_len = 0
    for index, m in enumerate(mask):
        if m == 0xFF:
            if run_len == 0:
                run_start = index
            run_len += 1
            if run_len > best[1]:
                best = (run_start, run_len)
        else:
            run_len = 0
    return best


def _matches_at(haystack: bytes, start: int, pattern: bytes, mask: bytes) -> bool:
    for j, (value, m) in enumerate(zip(pattern, mask)):
        if (haystack[start + j] ^ value) & m:
            return False
    return True


def count_matches(haystack: bytes, pattern: bytes, mask, limit: int = 8):
    """
    Returns (hits, first_offset); hits is capped at `limit` to stay cheap.

    Mask semantics mirror TurboAPU::PatternMatch::findPattern and
    PatchUtils::patchBytesSafe: `mask` is a per-byte bitmask, so a byte matches
    when `(haystack & mask) == (pattern & mask)`. `0x00` is "don't care" and
    `0xFF` is "exact", but partial masks such as `0xF0` are also honoured.
    """
    if mask is None:
        hits = haystack.count(pattern)
        if hits == 0:
            return 0, -1
        return min(hits, limit), haystack.find(pattern)

    if all(m in (0x00, 0xFF) for m in mask):
        rx = _masked_regex(pattern, mask)
        first = rx.search(haystack)
        if first is None:
            return 0, -1
        hits = 1
        for _ in rx.finditer(haystack, first.end()):
            hits += 1
            if hits >= limit:
                break
        return hits, first.start()

    # Partial (e.g. nibble) mask: anchor on the longest fully-masked run, then
    # verify the whole pattern with the bitmask rule.
    anchor_start, anchor_len = _longest_exact_run(mask)
    if anchor_len == 0:
        return 0, -1
    needle = pattern[anchor_start : anchor_start + anchor_len]
    pattern_len = len(pattern)
    hits = 0
    first_offset = -1
    pos = 0
    while True:
        found = haystack.find(needle, pos)
        if found < 0:
            break
        start = found - anchor_start
        if start >= 0 and start + pattern_len <= len(haystack) and _matches_at(haystack, start, pattern, mask):
            hits += 1
            if first_offset < 0:
                first_offset = start
            if hits >= limit:
                break
        pos = found + 1
    return hits, first_offset


HWLIBS = "com.apple.kext.AMDRadeonX5000HWLibs"
X5000 = "com.apple.kext.AMDRadeonX5000"
X6000FB = "com.apple.kext.AMDRadeonX6000Framebuffer"

PATTERN_SOURCES = {
    "AccelX5000.cpp": "TurboAPU/Backends/VegaGfx9/AccelX5000.cpp",
    "HwLibsPatcher.cpp": "TurboAPU/Backends/VegaGfx9/HwLibsPatcher.cpp",
    "DisplayX6000.cpp": "TurboAPU/Backends/VegaGfx9/DisplayX6000.cpp",
    "Backlight.cpp": "TurboAPU/Subsystems/Display/Backlight.cpp",
    "DisplayProtocol.cpp": "TurboAPU/Subsystems/Display/DisplayProtocol.cpp",
}

# Each group is (name, source, bundle_id, kind, variants, min_version).
#
# `variants` lists alternatives: the driver tries them in order and uses whichever
# still matches, so a version only has to satisfy one variant.
#
# `min_version` is (major, minor) or None. It is only ever set where the code
# path itself is version-gated, never to paper over a missing signature.
PATTERN_GROUPS = [
    # --- AMDRadeonX5000 (graphics accelerator) ---
    ("x5000.sdma_single_engine", "AccelX5000.cpp", X5000, CODE, [("kSdmaOrig", "kSdmaMask")], None),
    (
        "x5000.addrlib_family",
        "AccelX5000.cpp",
        X5000,
        CODE,
        [("kAddr144Orig", "kAddr144Mask"), ("kAddrOldOrig", None)],
        None,
    ),
    ("x5000.hwl_family", "AccelX5000.cpp", X5000, CODE, [("kHwlFamPat", None)], None),
    # --- AMDRadeonX5000HWLibs (firmware / PSP / SMU) ---
    ("hwlibs.create_firmware", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kCreateFwPat", "kCreateFwMask")], None),
    ("hwlibs.put_firmware", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kPutFwPat", None)], None),
    # deviceTypeTable is const but Apple places it in __TEXT (n_sect 3), unlike
    # the two caps tables below which land in __DATA.
    ("hwlibs.device_type_table", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kDevTypePat", None)], None),
    ("hwlibs.caps_init_table", "HwLibsPatcher.cpp", HWLIBS, DATA, [("kCapsInitPat", None)], None),
    ("hwlibs.device_caps_table", "HwLibsPatcher.cpp", HWLIBS, DATA, [("kDevCapPat", None)], None),
    ("hwlibs.query_adapter_info", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kQaiOrig", None)], None),
    (
        "hwlibs.psp_3_1_version",
        "HwLibsPatcher.cpp",
        HWLIBS,
        CODE,
        [("kPt144Orig", None), ("kPt12Orig", None), ("kPt2_144Orig", "kPt2_144Mask"), ("kPt2_OldOrig", "kPt2_OldMask")],
        None,
    ),
    ("hwlibs.gc_sw_init", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kGcSwOrig", "kGcSwMask")], None),
    (
        "hwlibs.psp_sw_init_1",
        "HwLibsPatcher.cpp",
        HWLIBS,
        CODE,
        [("kPspSw1_144Orig", None), ("kPspSw1_OldOrig", None)],
        None,
    ),
    (
        "hwlibs.psp_sw_init_2",
        "HwLibsPatcher.cpp",
        HWLIBS,
        CODE,
        [("kPspSw2_144Orig", "kPspSw2_144Mask"), ("kPspSw2_OldOrig", "kPspSw2_OldMask")],
        None,
    ),
    ("hwlibs.is_sos_running", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kIsSosPat", None)], None),
    ("hwlibs.security_caps", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kSecCaps13Pat", None)], None),
    ("hwlibs.smu_send_message", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kSmuSendPat", None)], None),
    ("hwlibs.smu_init_fnptr_list", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kSmuInitPat", "kSmuInitMask")], None),
    ("hwlibs.gc_set_fw_entry", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kGcSetFwPat", "kGcSetFwMask")], None),
    ("hwlibs.sdma_init_fnptr_list", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kSdmaInitPat", "kSdmaInitMask")], None),
    # PSP 3.1 only. These five entry points do not exist on macOS 13.x / 14.0-14.3;
    # they are absent in the 13.6.7 and 14.3 collections and present in 14.8.9,
    # 15.8.1 and 26.7.1. The driver guards them behind the same PSP-3.1 check.
    ("hwlibs.load_sos", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kLoadSos144Pat", None)], (14, 4)),
    ("hwlibs.load_sysdrv", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kLoadSys144Pat", None)], (14, 4)),
    ("hwlibs.set_ecc_mode", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kSetEcc144Pat", None)], (14, 4)),
    ("hwlibs.psp_reset", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kReset144Pat", None)], (14, 4)),
    ("hwlibs.psp_cmd_km_submit", "HwLibsPatcher.cpp", HWLIBS, CODE, [("kCmdKm144Pat", None)], (14, 4)),
    # --- AMDRadeonX6000Framebuffer (display) ---
    ("x6000fb.cail_asic_caps", "DisplayX6000.cpp", X6000FB, DATA, [("kCailPat", None)], None),
    ("x6000fb.populate_device_info", "DisplayX6000.cpp", X6000FB, CODE, [("kPopDevOrig", "kPopDevMask")], None),
    ("x6000fb.dmcub_family", "DisplayX6000.cpp", X6000FB, CODE, [("kDmcubFamOrig", None)], None),
    (
        "x6000fb.dmcub_asic_constant",
        "DisplayX6000.cpp",
        X6000FB,
        CODE,
        [("kDmcubAsic144Orig", None), ("kDmcubAsicOldOrig", None)],
        None,
    ),
    ("x6000fb.pipe_limit", "DisplayX6000.cpp", X6000FB, CODE, [("kPipeOrig", "kPipeMask")], None),
    ("x6000fb.cursor_limit", "DisplayX6000.cpp", X6000FB, CODE, [("kCurOrig", "kCurMask")], None),
    ("x6000fb.link_limit", "DisplayX6000.cpp", X6000FB, CODE, [("kLnkOrig", "kLnkMask")], None),
    ("x6000fb.timing_compare", "DisplayX6000.cpp", X6000FB, CODE, [("kTimingOrig", None)], None),
    ("x6000fb.power_gate", "DisplayX6000.cpp", X6000FB, CODE, [("kPwrOrig", "kPwrMask")], None),
    ("x6000fb.irq_read", "DisplayX6000.cpp", X6000FB, CODE, [("kIrqRPat", None)], None),
    ("x6000fb.irq_write", "DisplayX6000.cpp", X6000FB, CODE, [("kIrqWPat", None)], None),
    (
        "x6000fb.dp_receiver_power_ctrl",
        "DisplayX6000.cpp",
        X6000FB,
        CODE,
        [("kDpReceiverPowerCtrl1404Pat", None), ("kDpReceiverPowerCtrl13Pat", None)],
        None,
    ),
    (
        "x6000fb.dal_ddc_service_edid_query",
        "DisplayProtocol.cpp",
        X6000FB,
        CODE,
        [("kEdidQueryPat", "kEdidQueryMsk")],
        None,
    ),
    (
        "x6000fb.dpcd_read_callsite",
        "DisplayProtocol.cpp",
        X6000FB,
        CODE,
        [("kGetNitsReadCallPat", None)],
        None,
    ),
    (
        "x6000fb.dpcd_write_callsite",
        "DisplayProtocol.cpp",
        X6000FB,
        CODE,
        [("kSetNitsWriteCallPat", None), ("kAuxEnableWriteCallPat", None)],
        None,
    ),
    (
        "x6000fb.dc_link_set_backlight_level",
        "Backlight.cpp",
        X6000FB,
        CODE,
        [("kPwmPat144", None), ("kPwmPatPre144", None)],
        None,
    ),
    (
        "x6000fb.dc_link_set_backlight_level_nits",
        "Backlight.cpp",
        X6000FB,
        CODE,
        [("kNitsPat", "kNitsMsk")],
        None,
    ),
    (
        "x6000fb.link_create",
        "Backlight.cpp",
        X6000FB,
        CODE,
        [("kLinkPat", "kLinkMsk")],
        None,
    ),
]


_ROUTE_CALL = re.compile(r"PatchUtils::routeSymbolSafe\s*\(([^;]+)\);", re.DOTALL)
_TX_ROUTE_CALL = re.compile(r"\brouteRequired\s*\(([^;]+)\);", re.DOTALL)
_RING_ROUTE = re.compile(
    r'KernelPatcher::RouteRequest\s+\w+\s*\{\s*"(_queue_decode_2_0_hw_(?:init|reset)_ring)"'
    r'\s*,\s*\w+\s*,\s*(\w+)\s*\}'
)
_RING_SYMBOLS = ("_queue_decode_2_0_hw_init_ring", "_queue_decode_2_0_hw_reset_ring")
_ROUTE_KEXTS = (
    "com.apple.kext.AMDRadeonX5000",
    HWLIBS,
    "com.apple.kext.AMDRadeonX6000",
    "com.apple.kext.AMDRadeonX6000HWServices",
    "com.apple.kext.AMDRadeonX6000HWLibs",
    "com.apple.kext.AMDRadeonX6000Framebuffer",
    "com.apple.iokit.IOAcceleratorFamily2",
    "com.apple.driver.AppleGFXHDA",
    "com.apple.driver.AppleBacklight",
    "com.apple.driver.AppleMCCSControl",
    "com.apple.filesystems.apfs",
)


def parse_route_calls(source_root: pathlib.Path) -> list[tuple[str, str, str, bool]]:
    """Extract helper routes and the decoder ring RouteRequests for trampoline checks."""
    routes: list[tuple[str, str, str, bool]] = []
    for path in sorted(list(source_root.rglob("*.cpp")) + list(source_root.rglob("*.hpp"))):
        text = path.read_text(encoding="utf-8", errors="ignore")
        # Lilu routeMultiple can use a 14-byte jump. Check the longest case.
        for symbol, original in _RING_ROUTE.findall(text):
            routes.append((path.name, symbol, original, True))
        for match in _ROUTE_CALL.finditer(text):
            call = match.group(1)
            sym_match = re.search(r'"([^"]+)"', call)
            if not sym_match:
                continue
            args = [arg.strip() for arg in call.split(",")]
            # routeSymbolSafe(patcher, id, symbol, replacement, org, slide, size [, longRoute])
            org_var = args[4] if len(args) > 4 else ""
            last_arg = re.sub(r"/\*.*?\*/", "", args[-1]).strip() if args else ""
            long_route = not (len(args) >= 8 and last_arg == "false")
            routes.append((path.name, sym_match.group(1), org_var, long_route))
        for match in _TX_ROUTE_CALL.finditer(text):
            call = match.group(1)
            sym_match = re.search(r'"([^"]+)"', call)
            if not sym_match:
                continue
            args = [arg.strip() for arg in call.split(",")]
            # routeRequired(id, symbol, replacement, org, slide, size [, longRoute])
            org_var = args[3] if len(args) > 3 else ""
            last_arg = re.sub(r"/\*.*?\*/", "", args[-1]).strip() if args else ""
            long_route = not (len(args) >= 7 and last_arg == "false")
            routes.append((path.name, sym_match.group(1), org_var, long_route))
    return routes


def get_kext_symbol_bounds(data: bytes, bundle_id: str) -> dict[str, tuple[int, int]]:
    """Maps each N_SECT symbol of a fileset kext to (addr, body_size_upper_bound)."""
    koff = find_fileset_offset(data, bundle_id)
    if koff is None:
        return {}
    ncmds = struct.unpack_from("<I", data, koff + 16)[0]
    off = koff + 32
    text_end = 0
    symoff = nsyms = stroff = 0
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x19:
            segname = data[off + 8 : off + 24].rstrip(b"\x00")
            if segname == b"__TEXT":
                vma, vmsz = struct.unpack_from("<QQ", data, off + 24)
                text_end = vma + vmsz
        elif cmd == 0x2:
            symoff, nsyms, stroff, _ = struct.unpack_from("<IIII", data, off + 8)
        off += cmdsize
    if not nsyms:
        return {}
    syms: list[tuple[int, str]] = []
    for i in range(nsyms):
        n_strx, n_type, _, _, n_value = struct.unpack_from("<IBBHQ", data, symoff + i * 16)
        if (n_type & 0x0E) == 0x0E and n_value != 0:
            end = data.index(b"\x00", stroff + n_strx)
            syms.append((n_value, data[stroff + n_strx : end].decode("ascii", "ignore")))
    syms.sort()
    bounds: dict[str, tuple[int, int]] = {}
    for idx, (addr, name) in enumerate(syms):
        j = idx + 1
        while j < len(syms) and syms[j][0] == addr:
            j += 1
        nxt = syms[j][0] if j < len(syms) else text_end
        if nxt > addr:
            bounds[name] = (addr, nxt - addr)
    return bounds


def _disassemble_chunk(code: bytes, base: int) -> list[tuple[int, str]]:
    """Disassembles an x86-64 slice via a minimal Mach-O object and objdump."""
    nsects = 1
    seg_cmd_size = 72 + 80 * nsects
    sizeofcmds = seg_cmd_size
    header = struct.pack("<IIIIIIII", 0xFEEDFACF, 0x01000007, 3, 1, 1, sizeofcmds, 0, 0)
    seg = struct.pack(
        "<II16sQQQQIIII", 0x19, seg_cmd_size, b"__TEXT", base, len(code), 32 + sizeofcmds, len(code), 7, 5, 1, 0
    )
    sect = struct.pack(
        "<16s16sQQIIIIIIII", b"__text", b"__TEXT", base, len(code), 32 + sizeofcmds, 0, 0, 0, 0x80000400, 0, 0, 0
    )
    fd, tmp_name = tempfile.mkstemp(suffix=".o")
    try:
        with os.fdopen(fd, "wb") as tmp:
            tmp.write(header + seg + sect + code)
        out = subprocess.check_output(["objdump", "-d", "--no-show-raw-insn", tmp_name], text=True)
    finally:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
    insns: list[tuple[int, str]] = []
    for line in out.splitlines():
        m = re.match(r"\s*([0-9a-fA-F]+):\s+(.*)", line)
        if m:
            insns.append((int(m.group(1), 16), m.group(2).strip()))
    return insns


def verify_unmap_submission(data: bytes, bounds: dict[str, tuple[int, int]]) -> list[str]:
    """Confirm that unmapVA reaches endDMAUpdates after unmapVMPT across macOS 13-26."""
    context = "__ZN29AMDRadeonX5000_AMDHWVMContext"
    unmap, size = bounds.get(context + "7unmapVAEyy", (0, 0))
    clear = bounds.get(context + "9unmapVMPTEP12AMD_VMPT_CTL15eAMD_VMPT_LEVELjyyy", (-1, 0))[0]
    submit = bounds.get(context + "13endDMAUpdatesEb", (-1, 0))[0]
    if not size or clear < 0 or submit < 0:
        return ["UMA unmap submission symbols missing in X5000"]
    calls = []
    for offset, insn in _disassemble_chunk(data[unmap:unmap + size], unmap):
        if insn.startswith("call") and data[offset] == 0xE8 and offset + 5 <= unmap + size:
            calls.append(offset + 5 + struct.unpack_from("<i", data, offset + 1)[0])
    if clear not in calls or submit not in calls or calls.index(clear) >= calls.index(submit):
        return ["UMA unmapVA must call unmapVMPT before endDMAUpdates"]
    return []


def verify_clock_bridge(data: bytes, routes: list[tuple[str, str, str, bool]], os_name: str = "") -> list[str]:
    """Check the two real client implementations and hardware slots across macOS 13-26."""
    ventura = os_name.startswith("macOS 13.")
    expected_size = "0x188" if ventura else "0x190"
    bodies = []
    for family, hardware, query, request in (
        ("5000", "32AMDRadeonX5000_AMDVega10Hardware", 0x408, 0x400),
        ("6000", "31AMDRadeonX6000_AMDGFX10Hardware", 0x400, 0x3F8),
    ):
        bundle = "com.apple.kext.AMDRadeonX" + family
        bounds = get_kext_symbol_bounds(data, bundle)
        client = f"__ZN39AMDRadeonX{family}_AMDAccelSharedUserClient"
        entry = client + "18SetStableClockModeEPK31AMDSetStableClockModeCtrlPacketP25AMDSetProfilingModeResult"
        ctor = client + "9MetaClassC1Ev"
        table = "__ZTV" + hardware
        if ventura:
            methods = {
                query: f"__ZN26AMDRadeonX{family}_AMDHardware18enableStablePStateEj22AMDMtlProfileClockModeRjS1_b",
                request: f"__ZN26AMDRadeonX{family}_AMDHardware19disableStablePStateEj",
            }
        else:
            methods = {
                query: f"__ZNK26AMDRadeonX{family}_AMDHardware18getStableClockModeEPbPj",
                request: f"__ZN26AMDRadeonX{family}_AMDHardware19requestStablePStateEj22AMDMtlProfileClockModeRjS1_b",
            }
        for symbol in (entry, ctor, table, client + "10gMetaClassE", *methods.values()):
            if symbol not in bounds:
                return [f"clock bridge missing definition {symbol}"]
        if family == "6000" and not any(sym == entry and org == "gOrgX6000StableClock" for _, sym, org, _ in routes):
            return ["clock bridge X6000 route or saved original missing"]

        # This x86_64 fileset stores KC fixup targets in the low 30 bits.
        # Offsets are relative to the address point after the Itanium prefix.
        base, size = bounds[table]
        for slot, symbol in methods.items():
            if size < 16 + slot + 8:
                return [f"clock bridge truncated {table}"]
            target = struct.unpack_from("<Q", data, base + 16 + slot)[0] & 0x3FFFFFFF
            if target != bounds[symbol][0]:
                return [f"clock bridge {table} {slot:#x} does not dispatch to {symbol}"]

        start, length = bounds[ctor]
        ctor_code = _disassemble_chunk(data[start:start+length], start)
        if not any(re.search(rf"movl\s+\${expected_size},\s*%ecx", op) for _, op in ctor_code):
            return [f"clock bridge X{family} client size changed (expected {expected_size})"]
        if ventura:
            continue
        start, length = bounds[entry]
        body, roles = [], []
        for _, op in _disassemble_chunk(data[start:start+length], start):
            # Compare both bodies after resolving the role of the virtual
            # calls. Ignore relocation distances, preserve data-field offsets.
            op = op.split("##")[0].strip()
            op = re.sub(r"-?0x[0-9a-f]+\(%rip\)", "(%rip)", op)
            branch = re.match(r"^(j\w+)\s+0x([0-9a-f]+)", op)
            if branch:
                op = f"{branch[1]} {int(branch[2], 16) - start}"
            op = op.split(" <")[0]
            for slot, role in ((query, "query"), (request, "request")):
                if op.startswith("call") and f"*{slot:#x}(" in op:
                    roles.append(role)
                    op = op.replace(f"*{slot:#x}(", f"*{role}(")
            body.append(op)
        if roles != ["query", "request", "query", "request", "query"]:
            return [f"clock bridge unexpected X{family} call sequence {roles}"]
        bodies.append(body)
    if ventura:
        return []
    return [] if bodies[0] == bodies[1] else ["clock bridge shared-client implementation mismatch"]


def verify_vcn_code(data: bytes, source: str) -> list[str]:
    """Compare the driver's exact runtime guards against their KC symbols."""
    prefix = r'matchesVcnCode\s*\(\s*patcher\s*,'
    calls = re.findall(
        prefix + r'\s*id\s*,\s*slide\s*,\s*size\s*,\s*'
        r'"([^"]+)"\s*,\s*(0x[0-9a-fA-F]+|0)\s*,\s*"((?:\\x[0-9a-fA-F]{2})+)"\s*\)',
        source,
    )
    if not calls or len(calls) != len(re.findall(prefix, source)):
        return ["Incomplete VCN runtime checks parsed from VcnMediaController.cpp"]
    failures = []
    hwlibs = get_kext_symbol_bounds(data, HWLIBS)
    x6000 = get_kext_symbol_bounds(data, "com.apple.kext.AMDRadeonX6000")
    for symbol, offset, literal in calls:
        bounds = x6000 if "AMDRadeonX6000_" in symbol else hwlibs
        start, size = bounds.get(symbol, (0, 0))
        delta = int(offset, 0)
        pattern = bytes.fromhex(literal.replace("\\x", ""))
        if size < delta + len(pattern) or not data.startswith(pattern, start + delta):
            failures.append(f"VCN runtime check mismatch: {symbol}+{delta:#x}")
    return failures


def verify_vcn_commands(data: bytes, bounds: dict[str, tuple[int, int]]) -> list[str]:
    """Follow the 25G450 TTL selector, size and builder tables for VCN2 replay."""
    failures = []

    def table(symbol, before, after, count, *, jumps=False):
        # Both data lookups and switch dispatch use lea disp32(%rip), %rcx.
        # Resolve the reference in the function so a matching but unused table
        # elsewhere in the KC cannot satisfy this check.
        base, size = bounds.get(symbol, (0, 0))
        body = data[base:base + size]
        prefix = bytes.fromhex(before + " 48 8d 0d")
        start = body.find(prefix)
        end = start + len(prefix) + 4
        if start < 0 or not body.startswith(bytes.fromhex(after), end):
            failures.append(f"VCN command table lookup missing in {symbol}")
            return ()
        addr = base + end + struct.unpack_from("<i", body, end - 4)[0]
        if addr < 0 or addr + 4 * count > len(data):
            failures.append(f"VCN command table out of range in {symbol}")
            return ()
        if not jumps:
            return struct.unpack_from(f"<{count}I", data, addr)
        # Jump entries are signed byte offsets relative to the table itself.
        targets = tuple(addr + delta for delta in struct.unpack_from(f"<{count}i", data, addr))
        if not all(base <= target < base + size for target in targets):
            failures.append(f"VCN command jump outside {symbol}")
            return ()
        return targets

    ids = table("__ZN14AmdTtlServices16queryCommandInfoE19AMD_SWIP_QUEUE_TYPEj"
                "20AMD_TTL_COMMAND_TYPEP21_TtlCommandInfoOutput",
                "83 f9 1c 73 79 49 63 c5", "8b 14 81", 0x1C)
    for codec, nop, fence, stamp_offset in (
        # Each command is (TTL selector, native ID, byte size).
        ("decode", (0, 0x10001, 8), (2, 0x10003, 32), 4),
        ("encode", (0x12, 0x30001, 4), (0x15, 0x30004, 16), 12),
    ):
        decode = codec == "decode"
        prefix = f"_queue_{codec}_2_0_"
        # Both native routines subtract the first command ID and bound the
        # resulting index before using it to load a size or a branch target.
        first_id = nop[1]
        bias = struct.pack("<i", -first_id).hex()
        count = 11 if decode else 13
        limit = f"{count - 1:02x}"
        sizes = table(prefix + "get_command_size",
                      f"81 c7 {bias} 31 c0 83 ff {limit} 77 12 55 48 89 e5 48 63 c7",
                      "8b 04 81", count)
        branch = "22 04 00 00" if decode else "7f 02 00 00"
        cases = table(prefix + "build_command",
                      f"b8 {bias} 03 06 83 f8 {limit} 0f 87 {branch} 48 89 d3 49 89 f6",
                      "48 63 04 81 48 01 c8 ff e0", count, jumps=True)
        for slot, command, width in (nop, fence):
            if ids and ids[slot] != command:
                failures.append(f"VCN {codec} selector {slot:#x} expected ID {command:#x}")
            if sizes and sizes[command - first_id] != width:
                failures.append(f"VCN {codec} ID {command:#x} expected {width} bytes")
        if not cases:
            continue

        # The NOP builder scales descriptor[2] by 8 or 4 before clearing the
        # output, then writes 0x053f per decode pair or zero per encode word.
        scale = "03" if decode else "02"
        store = "66 c7 04 c3 3f 05" if decode else "c7 04 83 00 00 00 00"
        clear = bytes.fromhex(f"41 8b 76 08 48 c1 e6 {scale} 48 89 df e8")
        loop_back = "ee" if decode else "ed"
        fill = bytes.fromhex(f"31 c0 {store} 48 ff c0 41 8b 4e 08 48 39 c8 72 {loop_back}")
        if not (data.startswith(clear, cases[0]) and
                data.startswith(bytes.fromhex("41 83 7e 08 00 0f 84"), cases[0] + 0x10) and
                data.startswith(fill, cases[0] + 0x1B)):
            failures.append(f"VCN {codec} NOP fill changed")

        # Flag 4 copies descriptor[4] to the stamp field in the fence packet.
        stamp = bytes.fromhex(f"41 8b 46 08 a8 04 74 0b 41 8b 46 10 89 43 {stamp_offset:02x}")
        fence_case = cases[fence[1] - first_id]
        if not data.startswith(stamp, fence_case + (0x55 if decode else 0x25)):
            failures.append(f"VCN {codec} fence stamp write at +{stamp_offset} changed")
    return failures


def verify_vcn_recovery(data: bytes) -> list[str]:
    """Check VCN2 ownership and native recovery on 25G450."""
    bounds = get_kext_symbol_bounds(data, "com.apple.kext.AMDRadeonX6000")
    failures = []

    def check(symbol, *patterns):
        if symbol not in bounds:
            failures.append(f"VCN recovery missing {symbol}")
            return
        base, size = bounds[symbol]
        body = data[base:base + size]
        for pattern in patterns:
            if bytes.fromhex(pattern) not in body:
                failures.append(f"VCN recovery {symbol} missing {pattern}")

    check("__ZN30AMDRadeonX6000_AMDVCN2HWEngine18allocateHWChannelsEv",
          "4c 89 bb c0 00 00 00", "4c 89 bb c8 00 00 00", "4c 89 bb d0 00 00 00")
    check("__ZN27AMDRadeonX6000_AMDHWChannel4initEiP30AMDRadeonX6000_IAMDHWInterface"
          "P27AMDRadeonX6000_IAMDHWEngineP25AMDRadeonX6000_IAMDHWRingPKc",
          "44 89 7b 0c", "89 43 18")
    for method in ("9stopQueue", "10startQueue"):
        check(f"__ZN29AMDRadeonX6000_AMDVCNHWEngine{method}E21eAMDAccelVideoChannel",
              "41 8d 46 f7 83 f8 01", "bc 02 00 00", "be 09 00 00 00", "be 0a 00 00 00")
    # The base engine knows JPEG (12), but VCN2 init/release accept only 8-10.
    queue = "__ZN29AMDRadeonX6000_AMDVCNHWEngine"
    check(queue + "10startQueueE21eAMDAccelVideoChannel",
          "41 83 fe 0c 75 5a 8b 83 c0 02 00 00", "be 0c 00 00 00 ff 90 d0 02 00 00")
    check(queue + "9stopQueueE21eAMDAccelVideoChannel", "41 83 fe 0c 75 0f ff 8b c0 02 00 00")
    for codec, frame, slot, target in (("Dec", "00 01", "02", "f0 fe"),
                                       ("Enc", "80 00", "15", "3c ff")):
        prefix = f"__ZN32AMDRadeonX6000_AMDVCN2{codec}Channel"
        # The channel caches the TTL byte width in words at +0x14c.
        init = ("4initEiP30AMDRadeonX6000_IAMDHWInterfaceP27AMDRadeonX6000_IAMDHWEngine"
                "P25AMDRadeonX6000_IAMDHWRingPKc" if codec == "Dec" else "21initQueueCommandFrameEv")
        check(prefix + init, "c1 e8 02 89 83 4c 01 00 00")
        # Native NOP generation queries TTL at +0x90, then calls the builder
        # at +0x98 and returns the requested count regardless of its status.
        selector = "31 c9" if codec == "Dec" else "b9 12 00 00 00"
        check(prefix + "12generateNOPsEjPv", f"{selector} ff 90 90 00 00 00",
              "ff 90 98 00 00 00 89 d8")
        check(prefix + "27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
              f"ba {frame} 00 00", f"b9 {slot} 00 00 00", f"4c 8d 85 {target} ff ff",
              "41 f6 45 00 02", "41 83 7d 4c 00")

    # Submit stores the hardware stamp before entering the channel. A reset
    # copies 'sent' to both the writeback page and last-read field.
    hw = "__ZN27AMDRadeonX6000_AMDHWChannel"
    check(hw + "19submitCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
          "41 8b 46 18 89 83 80 00 00 00 48 8b 03 48 89 df 4c 89 f6 ff 90 f8 02 00 00")
    check(hw + "27getCommandLastReadTimestampEv", "8b 87 84 00 00 00")
    check(hw + "5resetEv", "8b 8b 80 00 00 00 89 08 89 8b 84 00 00 00")
    check("__ZN32AMDRadeonX6000_AMDVCN2DecChannel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
          "49 8b be 40 01 00 00 41 8b b6 50 01 00 00 41 8b 96 38 01 00 00")
    check("__ZN30AMDRadeonX6000_AMDVCN2HWEngine12initHardwareE21eAMDAccelVideoChannel",
          "83 c6 f8 83 fe 02 77 27", "31 c9 41 ff 90 18 01 00 00")
    check("__ZN30AMDRadeonX6000_AMDVCN2HWEngine15releaseHardwareE21eAMDAccelVideoChannel",
          "83 c6 f8 83 fe 02 77 2a", "b9 01 00 00 00 41 ff 90 18 01 00 00")

    bounds = get_kext_symbol_bounds(data, X5000)
    check("__ZN25AMDRadeonX5000_AMDGFX9VMM14getVMFaultInfoE16eAMD_VM_HUB_TYPEPN23AMDRadeonX5000_AMDHWVMM13VM_FAULT_INFOE",
          "c1 e9 14 83 e1 0f 89 4a 08", "c1 e9 12 80 e1 01 88 4a 0c", "41 c1 ee 09 41 81 e6 ff 01 00 00 44 89 72 10")
    bounds = get_kext_symbol_bounds(data, HWLIBS)
    failures.extend(verify_vcn_commands(data, bounds))
    # verify_vcn_code checks the layout and entry bytes at exact offsets.
    # Keep the native success and error paths and the reset sequence covered here.
    check("_queue_decode_2_0_init_ring", "b8 03 00 00 00 0f 45 c1")
    check("_queue_decode_2_0_hw_init_ring", "41 89 5e 50", "bb 03 00 00 00 89 d8")
    check("_queue_decode_2_0_hw_reset_ring",
          "0d 00 00 01 00",
          "ba 04 00 00 00",
          "ba 64 02 00 00",
          "ba 16 00 00 00",
          "ba 65 02 00 00",
          "25 ff ff ff 7f",
          "31 c0 5b 41 5e 5d c3")
    return failures


def verify_stripped_vcn2_ring_pair(data: bytes) -> list[str]:
    """Verify the stripped macOS 13/14 VCN2 decode ring fallback signatures."""
    failures: list[str] = []
    # Extract X5000HWLibs __TEXT segment
    _, _, _, _, ncmds, _, _, _ = struct.unpack_from("<IIIIIIII", data, 0)
    off = 32
    hwlibs_fo = None
    x6_fo = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x80000035:
            _, foff, no, _ = struct.unpack_from("<QQII", data, off + 8)
            end = data.find(b"\x00", off + no)
            name = data[off + no:end].decode("ascii", "ignore")
            if name == HWLIBS:
                hwlibs_fo = foff
            elif name == "com.apple.kext.AMDRadeonX6000":
                x6_fo = foff
        off += cmdsize
    if hwlibs_fo is None or x6_fo is None:
        return ["stripped-vcn2: missing HWLibs or X6000 fileset"]

    _, _, _, _, nc, _, _, _ = struct.unpack_from("<IIIIIIII", data, hwlibs_fo)
    co = hwlibs_fo + 32
    text = b""
    for _ in range(nc):
        c, cs = struct.unpack_from("<II", data, co)
        if c == 0x19:
            sn = data[co + 8:co + 24].rstrip(b"\x00").decode("ascii", "ignore")
            _, _, sf, ssz = struct.unpack_from("<QQQQ", data, co + 24)
            if sn == "__TEXT":
                text = data[sf:sf + ssz]
                break
        co += cs
    if not text:
        return ["stripped-vcn2: missing HWLibs __TEXT"]

    init_prol = bytes.fromhex("554889e541574156415453488b4708")
    rst_prol = bytes.fromhex("554889e54156534889fb488b7f08")
    rst_tag = bytes.fromhex("be01000000ba69020000")
    init_size = bytes.fromhex("8b77540faf775848897718")
    init_ptr = bytes.fromhex("48894338")
    pair_delta = 0x196
    rst_tag_off = 0x19

    pairs: list[int] = []
    pos = 0
    while True:
        idx = text.find(init_prol, pos)
        if idx == -1:
            break
        pos = idx + 1
        rst = idx + pair_delta
        if idx < 0x100 or rst + rst_tag_off + len(rst_tag) > len(text):
            continue
        if text[rst:rst + len(rst_prol)] != rst_prol:
            continue
        if text[rst + rst_tag_off:rst + rst_tag_off + len(rst_tag)] != rst_tag:
            continue
        win = text[idx - 0x100:idx]
        if win.count(init_size) == 1 and win.count(init_ptr) == 1 and win.find(init_ptr) > win.find(init_size):
            pairs.append(idx)
    if len(pairs) != 1:
        failures.append(f"stripped-vcn2: expected 1 hw_init/hw_reset pair, got {len(pairs)} ({[hex(p) for p in pairs]})")

    ttl_notify = bytes.fromhex("4189d64189f789f24489f648c1e2054801da488bb4f278090000")
    ttl_sub_13 = bytes.fromhex("89f689d248c1e6054801de488bb4d678090000")
    ttl_sub_14 = bytes.fromhex("89f689d248c1e6054c01f6488bb4d678090000")
    ipi_crt_13 = bytes.fromhex("c70109000000418b5704895104488b55d048890a")
    ipi_crt_14 = bytes.fromhex("4889741a08c70109000000418b560489510449890f")
    for label, pat in [
        ("notifyEngine", ttl_notify),
        ("ipiVcnStartQueue", bytes.fromhex("488b7608ff540848")),
        ("ipiVcnStopQueue", bytes.fromhex("488b7608ff540850")),
        ("ipi_vcn_submit_frame", bytes.fromhex("488b7608ff540838")),
    ]:
        if text.count(pat) != 1:
            failures.append(f"stripped-vcn2: {label} expected 1 hit, got {text.count(pat)}")
    if (text.count(ttl_sub_13) == 1) == (text.count(ttl_sub_14) == 1):
        failures.append("stripped-vcn2: submitFrame encoding not uniquely matched")
    if (text.count(ipi_crt_13) == 1) == (text.count(ipi_crt_14) == 1):
        failures.append("stripped-vcn2: ipi_vcn_create_queue encoding not uniquely matched")

    # Verify allocateHWChannels REX-independent +0xC0/+0x130 stores in X6000
    x6_segs: list[tuple[int, int, int]] = []
    _, _, _, _, x6_nc, _, _, _ = struct.unpack_from("<IIIIIIII", data, x6_fo)
    x6_co = x6_fo + 32
    for _ in range(x6_nc):
        c, cs = struct.unpack_from("<II", data, x6_co)
        if c == 0x19:
            sv, ss, sf, _ = struct.unpack_from("<QQQQ", data, x6_co + 24)
            x6_segs.append((sv, ss, sf))
        x6_co += cs
    x6_bounds = get_kext_symbol_bounds(data, "com.apple.kext.AMDRadeonX6000")
    alloc_sym = "__ZN30AMDRadeonX6000_AMDVCN2HWEngine18allocateHWChannelsEv"
    if alloc_sym not in x6_bounds:
        failures.append(f"stripped-vcn2: missing {alloc_sym}")
    else:
        va_start, sym_size = x6_bounds[alloc_sym]
        fstart = next((sf + (va_start - sv) for sv, ss, sf in x6_segs if sv <= va_start < sv + ss), None)
        if fstart is None:
            failures.append(f"stripped-vcn2: unmapped {alloc_sym}")
        else:
            fn = data[fstart:fstart + min(sym_size, 0x80)]
            has_c0 = any(
                fn[i] in (0x4C, 0x4D) and fn[i + 1] == 0x89 and fn[i + 3:i + 7] == b"\xc0\x00\x00\x00"
                for i in range(max(0, len(fn) - 6))
            )
            has_130 = any(
                fn[i] in (0x48, 0x49) and fn[i + 1] == 0x89 and fn[i + 3:i + 7] == b"\x30\x01\x00\x00"
                for i in range(max(0, len(fn) - 6))
            )
            if not (has_c0 and has_130):
                failures.append(f"stripped-vcn2: allocateHWChannels missing +0xC0={has_c0}/+0x130={has_130}")
    return failures


def verify_routes(data: bytes, routes: list[tuple[str, str, str, bool]], os_name: str) -> tuple[list[str], int]:
    """Verifies that routed symbols fit their trampoline jump and do not relocate RIP-relative ops."""
    by_bundle = {bundle: get_kext_symbol_bounds(data, bundle) for bundle in _ROUTE_KEXTS}
    bounds = {symbol: span for symbols in by_bundle.values() for symbol, span in symbols.items()}
    hwlibs = by_bundle[HWLIBS]

    failures: list[str] = []
    # X5000Memory installs this route directly through Image::install.
    end_dma = "__ZN29AMDRadeonX5000_AMDHWVMContext13endDMAUpdatesEb"
    if end_dma in bounds:
        routes = routes + [("X5000Memory.cpp", end_dma, "originalEndDMAUpdate", True)]

    # The ring hooks are Tahoe-only and must resolve in X5000HWLibs.
    tahoe = parse_version(os_name)[0] == 26
    if tahoe:
        for symbol in _RING_SYMBOLS:
            if not any(sym == symbol for _, sym, _, _ in routes):
                failures.append(f"missing decoder ring route declaration: {symbol}")
            if symbol not in hwlibs:
                failures.append(f"missing decoder ring symbol in {HWLIBS}: {symbol}")
    checked = 0
    rip_candidates: list[tuple[str, str, str, int, int]] = []
    for source_file, sym, org_var, long_route in routes:
        if sym in _RING_SYMBOLS and not tahoe:
            continue
        symbols = hwlibs if sym in _RING_SYMBOLS else bounds
        if sym not in symbols:
            continue
        checked += 1
        addr, body_size = symbols[sym]
        req = 14 if long_route else 5
        if body_size < req:
            failures.append(
                f"route-overflow {source_file}: {sym} body={body_size}B < jump={req}B (longRoute={long_route})"
            )
            continue
        if not org_var.startswith("unused"):
            rip_candidates.append((source_file, sym, org_var, addr, req))

    if rip_candidates:
        stride = 32
        blob = b"".join(data[addr : addr + stride].ljust(stride, b"\x90") for _, _, _, addr, _ in rip_candidates)
        insns = _disassemble_chunk(blob, 0)
        for idx, (source_file, sym, org_var, _, req) in enumerate(rip_candidates):
            start = idx * stride
            for ia, text in insns:
                if ia < start:
                    continue
                if ia >= start + req:
                    break
                if "(%rip)" in text:
                    failures.append(
                        f"route-rip-rel {source_file}: {sym} +{ia - start} (<{req}B) has '{text}' while saving {org_var}"
                    )
                    break

    return failures, checked


def parse_version(os_name: str):
    """'macOS 14.8.9' -> (14, 8, 9)."""
    match = re.search(r"(\d+)\.(\d+)(?:\.(\d+))?", os_name)
    return tuple(int(part) for part in match.groups(default="0"))


def verify_display_protocol_hooks(blob: bytes, patterns: dict[str, dict[str, bytes]]) -> list[str]:
    """Verify DisplayProtocol/Backlight decoded call targets, dc_link offsets, and 14-byte route prologues."""
    spans = get_kext_search_spans(blob, X6000FB, SEGMENTS_BY_KIND[CODE])
    if not spans:
        return ["display-hooks: missing AMDRadeonX6000Framebuffer __TEXT"]
    start, size = spans[0]
    text = blob[start : start + size]
    dp = patterns["DisplayProtocol.cpp"]
    bl = patterns["Backlight.cpp"]
    failures: list[str] = []

    def check_prologue_safe(label: str, offset: int) -> None:
        if offset < 0 or offset + 32 > len(text):
            failures.append(f"display-hooks: {label} offset {offset:#x} out of bounds")
            return
        if text[offset : offset + 4] != b"\x55\x48\x89\xe5":
            failures.append(f"display-hooks: {label} at {offset:#x} missing push rbp; mov rbp, rsp prologue")
            return
        insns = _disassemble_chunk(text[offset : offset + 32], offset)
        for ia, insn in insns:
            if ia >= offset + 14:
                break
            if "(%rip)" in insn:
                failures.append(f"display-hooks: {label} +{ia - offset} (<14B) has RIP-relative '{insn}'")
                break

    def decode_call(label: str, pat_name: str):
        pat = dp[pat_name]
        hits, off = count_matches(text, pat, None)
        if hits != 1:
            failures.append(f"display-hooks: {label} ({pat_name}) expected 1 hit, got {hits}")
            return None
        call_off = off + len(pat) - 1
        if call_off + 5 > len(text) or text[call_off] != 0xE8:
            failures.append(f"display-hooks: {label} missing CALL opcode at {call_off:#x}")
            return None
        rel = struct.unpack_from("<i", text, call_off + 1)[0]
        tgt = call_off + 5 + rel
        if tgt < 0 or tgt + 4 > len(text):
            failures.append(f"display-hooks: {label} decoded target {tgt:#x} out of __TEXT")
            return None
        return tgt

    edid_hits, edid_off = count_matches(text, dp["kEdidQueryPat"], dp["kEdidQueryMsk"])
    if edid_hits == 1:
        check_prologue_safe("dal_ddc_service_edid_query", edid_off)

    read_tgt = decode_call("core_link_read_dpcd", "kGetNitsReadCallPat")
    if read_tgt is not None:
        check_prologue_safe("core_link_read_dpcd", read_tgt)

    write_tgt_1 = decode_call("core_link_write_dpcd(0x32E)", "kSetNitsWriteCallPat")
    write_tgt_2 = decode_call("core_link_write_dpcd(0x32F)", "kAuxEnableWriteCallPat")
    if write_tgt_1 is not None and write_tgt_2 is not None and write_tgt_1 != write_tgt_2:
        failures.append(
            f"display-hooks: core_link_write_dpcd mismatch 0x32E->{write_tgt_1:#x} vs 0x32F->{write_tgt_2:#x}"
        )
    if write_tgt_1 is not None:
        if text[write_tgt_1 : write_tgt_1 + 4] != b"\x55\x48\x89\xe5":
            failures.append(f"display-hooks: core_link_write_dpcd at {write_tgt_1:#x} missing frame prologue")

    link_hits, link_off = count_matches(text, bl["kLinkPat"], bl["kLinkMsk"])
    if link_hits == 1:
        check_prologue_safe("link_create", link_off)

    nits_hits, nits_off = count_matches(text, bl["kNitsPat"], bl["kNitsMsk"])
    if nits_hits == 1 and nits_off + 0x58 <= len(text):
        win = text[nits_off : nits_off + 0x58]
        for field_name, pat_name, msk_name in (
            ("skipAuxOffset", "kCmpRbxDisp32ZeroPat", "kCmpRbxDisp32ZeroMsk"),
            ("extCapsOffset", "kTestRbxDisp32OledPat", "kTestRbxDisp32OledMsk"),
        ):
            fhits, foff = count_matches(win, bl[pat_name], bl[msk_name])
            if fhits != 1:
                failures.append(f"display-hooks: {field_name} expected 1 hit in nits prologue, got {fhits}")
            else:
                disp = struct.unpack_from("<I", win, foff + 2)[0]
                if not (0x100 <= disp <= 0x800):
                    failures.append(f"display-hooks: {field_name} decoded offset {disp:#x} outside [0x100, 0x800]")
    elif nits_hits == 1:
        failures.append(f"display-hooks: kNitsPat at {nits_off:#x} too close to end of __TEXT for 0x58 scan")

    return failures


def verify_patterns(blob: bytes, patterns: dict[str, dict[str, bytes]], os_name: str):
    """Returns (failures, checks, skipped) for one kernel collection."""
    version = parse_version(os_name)
    span_cache: dict[tuple[str, str], list[tuple[int, int]]] = {}
    failures = []
    skipped = 0
    checks = 0
    for group, source, bundle_id, kind, variants, min_version in PATTERN_GROUPS:
        if min_version is not None and version < min_version:
            skipped += 1
            continue
        checks += 1
        key = (bundle_id, kind)
        if key not in span_cache:
            span_cache[key] = get_kext_search_spans(blob, bundle_id, SEGMENTS_BY_KIND[kind])
        spans = span_cache[key]
        if not spans:
            failures.append(f"{group}: no scannable {kind} segment for {bundle_id}")
            continue
        segments = [blob[start : start + size] for start, size in spans]
        matched = None
        broken = False
        for name, mask_name in variants:
            pattern = patterns[source].get(name)
            if pattern is None:
                failures.append(f"{group}: {name} missing from {source}")
                broken = True
                break
            mask = patterns[source].get(mask_name) if mask_name else None
            if mask_name and mask is None:
                failures.append(f"{group}: mask {mask_name} missing from {source}")
                broken = True
                break
            for segment in segments:
                hits, offset = count_matches(segment, pattern, mask)
                if group in (
                    "x6000fb.dal_ddc_service_edid_query",
                    "x6000fb.dpcd_read_callsite",
                    "x6000fb.dpcd_write_callsite",
                    "x6000fb.dc_link_set_backlight_level_nits",
                    "x6000fb.link_create",
                ):
                    if hits == 1:
                        matched = f"{name}@{offset:#x}"
                        break
                    if hits > 1:
                        failures.append(f"{group}: {name} matched {hits} times (driver requires unique match)")
                        broken = True
                        break
                elif hits > 0:
                    matched = f"{name}@{offset:#x}"
                    break
            if matched:
                break
        if broken or matched:
            continue
        tried = "/".join(name for name, _ in variants)
        failures.append(f"{group}: no variant of [{tried}] matched in {bundle_id} ({kind})")
    return failures, checks, skipped


def main() -> int:
    require_all = "--require-all" in sys.argv
    env_root = os.environ.get("TURBOAPU_SAMPLES_DIR")
    project_root = pathlib.Path(__file__).resolve().parents[1]
    data_root = pathlib.Path(env_root) if env_root else project_root / "macos-samples"
    if not data_root.exists():
        msg = f"[SKIP] macOS KC samples directory not found: {data_root} (run Tests/collect_macos_samples.py to populate)"
        print(msg, file=sys.stderr if require_all else sys.stdout)
        return 1 if require_all else 0

    patterns = {}
    for key, rel in PATTERN_SOURCES.items():
        source = project_root / rel
        if not source.exists():
            print(f"Pattern source not found: {source}", file=sys.stderr)
            return 1
        patterns[key] = parse_patterns(source)
    routes = parse_route_calls(project_root / "TurboAPU")

    all_ok = True
    for os_name, rel_path in KC_SAMPLES.items():
        kc_path = data_root / rel_path
        if not kc_path.exists():
            if require_all:
                print(f"[MISS] {os_name}: {kc_path} not found")
                all_ok = False
            else:
                print(f"[SKIP] {os_name}: {kc_path} not present")
            continue

        blob = kc_path.read_bytes()
        missing_bundles = [b.decode("ascii") for b in TARGET_BUNDLES if b not in blob]
        expected_syms = list(TARGET_SYMBOLS)
        if parse_version(os_name) >= (15, 0):
            expected_syms.extend(TARGET_SYMBOLS_15_PLUS)
        missing_syms = [s.decode("ascii") for s in expected_syms if s not in blob]
        fb_defined = get_defined_kext_symbols(blob, "com.apple.kext.AMDRadeonX6000Framebuffer")
        missing_fb_nsect = [s for s in X6000FB_DEFINED_SYMBOLS if s not in fb_defined]
        x5_defined = get_defined_kext_symbols(blob, "com.apple.kext.AMDRadeonX5000")
        missing_x5_nsect = [s for s in X5000_DEFINED_SYMBOLS if s not in x5_defined]
        bl_defined = get_defined_kext_symbols(blob, "com.apple.driver.AppleBacklight")
        missing_bl_nsect = [s for s in APPLE_BACKLIGHT_DEFINED_SYMBOLS if s not in bl_defined]
        pattern_failures, pattern_checks, pattern_skipped = verify_patterns(blob, patterns, os_name)
        route_failures, route_checks = verify_routes(blob, routes, os_name)
        pattern_failures = list(pattern_failures) + route_failures
        pattern_failures.extend(verify_unmap_submission(blob, get_kext_symbol_bounds(blob, X5000)))
        pattern_failures.extend(verify_clock_bridge(blob, routes, os_name))
        pattern_failures.extend(verify_display_protocol_hooks(blob, patterns))
        if os_name == "macOS 26.7.5":
            pattern_failures.extend(verify_vcn_recovery(blob))
            source = project_root / "TurboAPU/Subsystems/Media/VcnMediaController.cpp"
            pattern_failures.extend(verify_vcn_code(blob, source.read_text()))
        if os_name.startswith(("macOS 13.", "macOS 14.")):
            pattern_failures.extend(verify_stripped_vcn2_ring_pair(blob))
        gfxoff_offset = read_gfxoff_offset(blob, "com.apple.kext.AMDRadeonX5000")
        expected_gfxoff = GFXOFF_OFFSET_BY_OS.get(os_name)
        gfxoff_ok = gfxoff_offset is not None and gfxoff_offset == expected_gfxoff
        if not gfxoff_ok:
            pattern_failures = list(pattern_failures) + [
                f"gfxoff-offset resolved={gfxoff_offset if gfxoff_offset is None else hex(gfxoff_offset)} "
                f"expected={hex(expected_gfxoff) if expected_gfxoff is not None else 'unlisted'}"
            ]

        if (
            missing_bundles
            or missing_syms
            or missing_fb_nsect
            or missing_x5_nsect
            or missing_bl_nsect
            or pattern_failures
        ):
            print(
                f"[FAIL] {os_name}: missing bundles={missing_bundles} "
                f"symbols={missing_syms} fb_nsect={missing_fb_nsect} x5_nsect={missing_x5_nsect} "
                f"bl_nsect={missing_bl_nsect}"
            )
            for failure in pattern_failures:
                print(f"       pattern {failure}")
            all_ok = False
        else:
            skipped_note = f" ({pattern_skipped} version-gated skipped)" if pattern_skipped else ""
            skipped_note += " + UMA unmap + VCN stable clock ABI"
            if os_name == "macOS 26.7.5":
                skipped_note += " + VCN recovery ABI, fence commands and runtime guards"
            print(
                f"[PASS] {os_name}: {len(TARGET_BUNDLES)} bundles + {len(expected_syms)} symbols + "
                f"{len(X6000FB_DEFINED_SYMBOLS)} X6000FB + {len(X5000_DEFINED_SYMBOLS)} X5000 N_SECT + "
                f"GFXOFF field {hex(gfxoff_offset)} + {pattern_checks} pattern groups + "
                f"{route_checks} routes verified{skipped_note} "
                f"({kc_path.stat().st_size // (1024 * 1024)} MB)"
            )

    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
