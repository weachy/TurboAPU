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
    "__ZN34AMDRadeonX6000_AmdRadeonController10doGPUPanicEPKcz",
    "__ZNK34AMDRadeonX6000_AmdRadeonController18messageAcceleratorE25_eAMDAccelIOFBRequestTypePvS1_S1_",
    "__ZNK30AMDRadeonX6000_AmdAgdcServices13getVendorInfoEP16AGDCVendorInfo_tm",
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
]


_ROUTE_CALL = re.compile(r"PatchUtils::routeSymbolSafe\s*\(([^;]+)\);", re.DOTALL)
_TX_ROUTE_CALL = re.compile(r"\brouteRequired\s*\(([^;]+)\);", re.DOTALL)
_ROUTE_KEXTS = (
    "com.apple.kext.AMDRadeonX5000",
    "com.apple.kext.AMDRadeonX5000HWLibs",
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
    """Extracts (filename, symbol, org_var, long_route) from every PatchUtils::routeSymbolSafe call."""
    routes: list[tuple[str, str, str, bool]] = []
    for path in sorted(list(source_root.rglob("*.cpp")) + list(source_root.rglob("*.hpp"))):
        text = path.read_text(encoding="utf-8", errors="ignore")
        for match in _ROUTE_CALL.finditer(text):
            call = match.group(1)
            sym_match = re.search(r'"([^"]+)"', call)
            if not sym_match:
                continue
            args = [arg.strip() for arg in call.split(",")]
            # routeSymbolSafe(patcher, id, symbol, replacement, org, slide, size [, longRoute])
            org_var = args[4] if len(args) > 4 else ""
            long_route = not (len(args) >= 8 and args[-1] == "false")
            routes.append((path.name, sym_match.group(1), org_var, long_route))
        for match in _TX_ROUTE_CALL.finditer(text):
            call = match.group(1)
            sym_match = re.search(r'"([^"]+)"', call)
            if not sym_match:
                continue
            args = [arg.strip() for arg in call.split(",")]
            # routeRequired(id, symbol, replacement, org, slide, size [, longRoute])
            org_var = args[3] if len(args) > 3 else ""
            long_route = not (len(args) >= 7 and args[-1] == "false")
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
    with tempfile.NamedTemporaryFile(suffix=".o") as tmp:
        tmp.write(header + seg + sect + code)
        tmp.flush()
        out = subprocess.check_output(["objdump", "-d", "--no-show-raw-insn", tmp.name], text=True)
    insns: list[tuple[int, str]] = []
    for line in out.splitlines():
        m = re.match(r"\s*([0-9a-fA-F]+):\s+(.*)", line)
        if m:
            insns.append((int(m.group(1), 16), m.group(2).strip()))
    return insns


def verify_routes(data: bytes, routes: list[tuple[str, str, str, bool]]) -> tuple[list[str], int]:
    """Verifies that routed symbols fit their trampoline jump and do not relocate RIP-relative ops."""
    bounds: dict[str, tuple[int, int]] = {}
    for bundle_id in _ROUTE_KEXTS:
        bounds.update(get_kext_symbol_bounds(data, bundle_id))

    failures: list[str] = []
    checked = 0
    rip_candidates: list[tuple[str, str, str, int, int]] = []
    for source_file, sym, org_var, long_route in routes:
        if sym not in bounds:
            continue
        checked += 1
        addr, body_size = bounds[sym]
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
                if hits > 0:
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
        pattern_failures, pattern_checks, pattern_skipped = verify_patterns(blob, patterns, os_name)
        route_failures, route_checks = verify_routes(blob, routes)
        pattern_failures = list(pattern_failures) + route_failures
        gfxoff_offset = read_gfxoff_offset(blob, "com.apple.kext.AMDRadeonX5000")
        expected_gfxoff = GFXOFF_OFFSET_BY_OS.get(os_name)
        gfxoff_ok = gfxoff_offset is not None and gfxoff_offset == expected_gfxoff
        if not gfxoff_ok:
            pattern_failures = list(pattern_failures) + [
                f"gfxoff-offset resolved={gfxoff_offset if gfxoff_offset is None else hex(gfxoff_offset)} "
                f"expected={hex(expected_gfxoff) if expected_gfxoff is not None else 'unlisted'}"
            ]

        if missing_bundles or missing_syms or missing_fb_nsect or missing_x5_nsect or pattern_failures:
            print(
                f"[FAIL] {os_name}: missing bundles={missing_bundles} "
                f"symbols={missing_syms} fb_nsect={missing_fb_nsect} x5_nsect={missing_x5_nsect}"
            )
            for failure in pattern_failures:
                print(f"       pattern {failure}")
            all_ok = False
        else:
            skipped_note = f" ({pattern_skipped} version-gated skipped)" if pattern_skipped else ""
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
