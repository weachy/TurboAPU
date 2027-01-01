//
//  test_rdna2_core.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/Rdna2Gfx103/Rdna2Accel.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Display.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Firmware.hpp>
#include <Backends/Rdna2Gfx103/Rdna2HwLibsSignatures.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Regs.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Smu.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Vbios.hpp>
#include <Backends/Rdna2Gfx103/Rdna2Vcn31.hpp>
#include <Backends/VegaGfx9/AudioDcn.hpp>
#include <Core/HardwareProfile.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace TurboAPU;
using namespace TurboAPU::Rdna2Gfx103;

namespace {

void writeLe16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
}

void writeLe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    p[2] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
    p[3] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
}

uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8U);
}

void testFirmwareSlicing() {
    const auto prof = lookupApuProfile(0x1681, 0x02);
    assert(prof.supported);
    assert(prof.architecture == ApuArchitecture::Rdna2Gfx103);

    RembrandtFirmwareBundle bundle {};
    assert(sliceRembrandtFirmware(prof, bundle));
    assert(bundle.valid());
    assert(bundle.ce.size == 0x40380U);
    assert(bundle.me.size == 0x40400U);
    assert(bundle.pfp.size == 0x40400U);
    assert(bundle.mec.size == 0x41680U);
    assert(bundle.mecJt.size == 224U * 4U);
    assert(bundle.rlc.ucode.size == 0x6200U);
    assert(bundle.rlc.srlistCntl.size == 0x250U);
    assert(bundle.rlc.srlistGpm.size == 0x600U);
    assert(bundle.rlc.srlistSrm.size == 0x4880U);
    assert(bundle.rlc.rlcIram.size == 0x10200U);
    assert(bundle.rlc.rlcDram.size == 0x10200U);
    assert(bundle.sdma.size == 0x8400U);
    assert(bundle.toc.size == 0x600U);
    assert(bundle.dmcub.size == 235792U);
    assert(bundle.vcn.size == 0x8C550U);
}

void testVfctAndVbiosAugmentation() {
    for (uint16_t devId : {uint16_t(0x1681), uint16_t(0x164D)}) {
        // Minimal synthetic AtomBIOS ROM with PCIR header and MDT.
        uint8_t rom[0x200] {};
        rom[0] = 0x55U;
        rom[1] = 0xAAU;
        rom[2] = 0x01U;
        writeLe16(rom + 0x18U, 0x80U); // PCIR offset
        std::memcpy(rom + 0x80U, "PCIR", 4);
        writeLe16(rom + 0x84U, 0x1002U);
        writeLe16(rom + 0x86U, devId);
        writeLe16(rom + 0x48U, 0x100U); // AtomBIOS ROM header offset
        writeLe16(rom + 0x120U, 0x140U); // MDT offset

        // Wrap in a synthetic ACPI VFCT table.
        uint8_t vfct[0x34 + 0x18 + sizeof(rom)] {};
        std::memcpy(vfct, "VFCT", 4);
        writeLe32(vfct + 0x04U, static_cast<uint32_t>(sizeof(vfct)));
        writeLe16(vfct + 0x34U + 0x04U, 0x1002U);
        writeLe16(vfct + 0x34U + 0x06U, devId);
        writeLe32(vfct + 0x34U + 0x14U, static_cast<uint32_t>(sizeof(rom)));
        std::memcpy(vfct + 0x34U + 0x18U, rom, sizeof(rom));

        const uint8_t* extracted = nullptr;
        size_t extractedLen      = 0;
        assert(extractVfctRom(vfct, sizeof(vfct), 0x1002U, devId, extracted, extractedLen));
        assert(extractedLen == sizeof(rom));

        // Verify LPDDR5, DDR5, and LPDDR4X widths all succeed without rejecting DDR5.
        for (UmaMemoryType memType : {UmaMemoryType::Lpddr5, UmaMemoryType::Ddr5, UmaMemoryType::Lpddr4x}) {
            const uint32_t width = resolveUmaMemoryWidth(memType, memType == UmaMemoryType::Ddr5 ? 2U : 4U);
            assert(width == 128U);
            uint8_t out[4096] {};
            size_t outLen = 0;
            assert(augmentRembrandtVbios(extracted, extractedLen, 2048U, width, out, sizeof(out), outLen));
            assert((outLen % 512U) == 0U);
            assert(out[2] == static_cast<uint8_t>(outLen / 512U));
            assert(readLe16(out + 0x86U) == kSpoofNavi23DeviceId);

            const uint16_t pspOff  = readLe16(out + 0x140U + 0x16U);
            const uint16_t vramOff = readLe16(out + 0x140U + 0x3CU);
            assert(pspOff >= sizeof(rom));
            assert(std::memcmp(out + pspOff + 4U, "$PSP", 4) == 0);
            assert(vramOff > pspOff);
            assert(std::memcmp(out + vramOff + 0x10U, "RMB-UMA", 7) == 0);

            uint8_t sum = 0U;
            for (size_t i = 0; i < outLen; ++i) {
                sum = static_cast<uint8_t>(sum + out[i]);
            }
            assert(sum == 0U);
        }
    }
}

void testCoreHelpers() {
    assert(normalizeRembrandtPciRev(0x02U) == 0xC7U);
    assert(normalizeRembrandtPciRev(0x03U) == 0xC7U);
    assert(normalizeRembrandtPciRev(0x0BU) == 0xC7U);
    assert(normalizeRembrandtPciRev(0xC8U) == 0xC7U);

    assert(isAllowedSmu1301Msg(Smu1301Msg::GetSmuVersion));
    assert(isAllowedSmu1301Msg(Smu1301Msg::DisallowGfxOff));
    assert(isAllowedSmu1301Msg(Smu1301Msg::GfxDeviceDriverReset));
    assert(isAllowedSmu1301Msg(Smu1301Msg::PowerUpVcn));
    assert(!isAllowedSmu1301Msg(static_cast<Smu1301Msg>(0xFFU)));

    assert(kGoldenGc1033Count == 18U);

    // M1b pure helper checks
    assert(adjustUmaVramAddress(0x8001000000ULL, 0x8000000000ULL, 0x20000000ULL, 0x100000000ULL) == 0x101000000ULL);
    assert(adjustUmaVramAddress(0x7000000000ULL, 0x8000000000ULL, 0x20000000ULL, 0x100000000ULL) == 0x7000000000ULL);
    assert(adjustUmaVramAddress(0x8020000000ULL, 0x8000000000ULL, 0x20000000ULL, 0x100000000ULL) == 0x8020000000ULL);
    assert(adjustUmaVramAddress(0x8000000000ULL, 0x8000000000ULL, 0ULL, 0x100000000ULL) == 0x8000000000ULL);

    assert(clampMinFbStubCount(0U) == 2U);
    assert(clampMinFbStubCount(1U) == 2U);
    assert(clampMinFbStubCount(2U) == 2U);
    assert(clampMinFbStubCount(4U) == 4U);

    assert(clampSdmaRingType(2U, 0U) == 0U);
    assert(clampSdmaRingType(2U, 1U) == 0U);
    assert(clampSdmaRingType(0U, 1U) == 1U);

    assert(shouldSkipPspFwType(30U));
    assert(shouldSkipPspFwType(31U));
    assert(shouldSkipPspFwType(32U));
    assert(!shouldSkipPspFwType(29U));
    assert(!shouldSkipPspFwType(33U));

    assert(remapGcHwVersion(0x000A0303U) == 0x000A0304U);
    assert(remapGcHwVersion(0x000A0304U) == 0x000A0304U);
    assert(remapGcHwVersion(0x000A0300U) == 0x000A0300U);
}

void testDisplayHelpers() {
    // Complete DCN 3.0.2 -> 3.1.2 table (299 entries, strictly sorted ascending, all remapped).
    assert(kDcn302To312RemapCount == 299U);
    for (size_t i = 0U; i < kDcn302To312RemapCount; ++i) {
        assert(kDcn302To312RemapTable[i].dcn302 != kDcn302To312RemapTable[i].dcn312);
        if (i > 0U) {
            assert(kDcn302To312RemapTable[i - 1U].dcn302 < kDcn302To312RemapTable[i].dcn302);
        }
    }

    // Spot-check real AMD Linux MIT offset remaps (DCFCLK_CNTL, AFMT5_AFMT_AUDIO_INFO0, AFMT5_AFMT_VBI_PACKET_CONTROL).
    assert(remapDcn302To312Reg(0x039F0U) == 0x039F3U);
    assert(remapDcn302To312Reg(0x05A34U) == 0x0991CU);
    assert(remapDcn302To312Reg(0x05A36U) == 0x0991EU);
    assert(remapDcn302To312Reg(0x12345U) == 0x12345U);

    assert(isDalSmuMailboxReg(kDalSmuMailboxReg));
    assert(!isDalSmuMailboxReg(kDalSmuMailboxReg + 1U));

    assert(maskDcnPipeDisable(0x00U) == 0x10U);
    assert(maskDcnPipeDisable(0x03U) == 0x13U);
    assert(maskDcnPipeDisable(0x10U) == 0x10U);

    assert(rescaleDpDtoPhase(0U) == 0U);
    assert(rescaleDpDtoPhase(730U) == 600U);
    assert(rescaleDpDtoPhase(1460U, 600U, 730U) == 1200U);

    assert(evaluateRdna2HybridPolicy(ExternalDgpuKind::None, 0U, false, false) == HybridPolicy::SingleIgpu);
    assert(evaluateRdna2HybridPolicy(ExternalDgpuKind::None, 0U, false, true) == HybridPolicy::SingleIgpu);
    assert(evaluateRdna2HybridPolicy(ExternalDgpuKind::NvidiaInactive, 0U, false, false) == HybridPolicy::SingleIgpu);
    assert(evaluateRdna2HybridPolicy(ExternalDgpuKind::AmdX6000, 0x73BFU, false, false) ==
           HybridPolicy::YieldToDgpu);
    assert(evaluateRdna2HybridPolicy(ExternalDgpuKind::AmdX6000, 0x73BFU, true, false) ==
           HybridPolicy::SingleIgpu);
    assert(evaluateRdna2HybridPolicy(ExternalDgpuKind::AmdX6000, 0x73BFU, false, true) ==
           HybridPolicy::HybridActive);
    assert(evaluateRdna2HybridPolicy(ExternalDgpuKind::NvidiaActive, 0U, false, true) == HybridPolicy::HybridActive);
    assert(evaluateRdna2HybridPolicy(ExternalDgpuKind::AmdX6000, 0x73FFU, false, true) ==
           HybridPolicy::ConflictNavi23Refused);
}

void testVcn31AndAudioHelpers() {
    assert(remapMmhub211To230Reg(0x18000U) == 0x1A000U);
    assert(remapMmhub211To230Reg(0x18FFCU) == 0x1AFFCU);
    assert(remapMmhub211To230Reg(0x19000U) == 0x19000U);
    assert(remapMmhub211To230Reg(0x1260U) == 0x1260U);

    uint32_t regs[kMmhubVmRegEntryCount] {};
    for (size_t i = 0U; i < kMmhubVmRegEntryCount; ++i) {
        regs[i] = (i % 2U == 0U) ? static_cast<uint32_t>(0x18000U + i) : static_cast<uint32_t>(0x1000U + i);
    }
    const size_t changed = remapMmhubVmRegisterBlock(regs, kMmhubVmRegEntryCount);
    assert(changed == kMmhubVmRegEntryCount / 2U);
    assert(regs[0] == 0x1A000U);
    assert(regs[1] == 0x1001U);

    assert(isVcn31FirmwareRequest("ativvaxy_vcn3_1.dat"));
    assert(isVcn31FirmwareRequest("yellow_carp_vcn_3_1.bin"));
    assert(!isVcn31FirmwareRequest("ativvaxy_vcn2.dat"));
    assert(!isVcn31FirmwareRequest(nullptr));

    assert(decodeThmTconCurTmpMilliC(0xFFFFFFFFU) == 0U);
    assert(decodeThmTconCurTmpMilliC(400U << 21U) == 50000U);

    const auto audioCfg = VegaGfx9::getDcnAudioConfig(DcnVersion::Dcn31);
    assert(audioCfg.supported);
    assert(audioCfg.azaliaBase == 0x5B00U);
    assert(audioCfg.maxEndpoints == 4U);

    const auto audioIp = VegaGfx9::resolveDcnAudioIpBlock(DcnVersion::Dcn31);
    assert(audioIp.dcn == DcnVersion::Dcn31);
    assert(audioIp.maxDig == 4U);
    assert(audioIp.maxAzEp == 4U);

    // Stripped HWLibs _gc_10_3_4_* descriptor block localization: 0-hit, 1-hit, and ambiguous 2-hit rejection.
    uint8_t buf[0x800] {};
    assert(findGc1034DescriptorBlock(buf, sizeof(buf)) == nullptr);

    const uint8_t meMid[24]  = {0x28, 0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00,
                                0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    const uint8_t ceMid[24]  = {0x28, 0x00, 0x00, 0x00, 0x80, 0x03, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00,
                                0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    const uint8_t rlcMid[24] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x62, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00,
                                0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    const uint8_t srmMid[24] = {0x00, 0x00, 0x00, 0x00, 0xC0, 0x5E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    auto stamp = [&](size_t base) {
        std::memcpy(buf + base + 0x08U, meMid, sizeof(meMid));
        std::memcpy(buf + base + 1U * kGc1034DescStride + 0x08U, ceMid, sizeof(ceMid));
        std::memcpy(buf + base + 2U * kGc1034DescStride + 0x08U, meMid, sizeof(meMid));
        std::memcpy(buf + base + 3U * kGc1034DescStride + 0x08U, rlcMid, sizeof(rlcMid));
        std::memcpy(buf + base + 12U * kGc1034DescStride + 0x08U, srmMid, sizeof(srmMid));
    };
    stamp(0x40U);
    assert(findGc1034DescriptorBlock(buf, sizeof(buf)) == buf + 0x40U);
    stamp(0x400U);
    assert(findGc1034DescriptorBlock(buf, sizeof(buf)) == nullptr);

    // Verify all 9 dual-variant HWLibs signatures carry non-empty primary and legacy13 patterns.
    for (const HwLibsPattern* sig : {
             &kSigPspTmrInit,
             &kSigPcieIpSwInit,
             &kSigSmuHwInit,
             &kSigSmuSwExit,
             &kSigApplyClocksAdjustRules,
             &kSigPemExecuteEventChain,
             &kSigTtlGetFirmware,
             &kSigPowerGateJpeg,
             &kSigVbsPost,
         }) {
        assert(sig->bytes != nullptr && sig->mask != nullptr && sig->length >= 38U);
        assert(sig->altBytes != nullptr && sig->altMask != nullptr && sig->altLength >= 38U);
    }
    assert(kSigPspAsicTypeInit.altBytes == nullptr);

    // Inline _psp_asic_type_init locator (macOS 13.6.7/14.3): 0-hit, 1-hit, and ambiguous 2-hit rejection.
    uint8_t inlBuf[0x500] {};
    assert(findInlinedPspAsicTypeInitLegacy13(inlBuf, sizeof(inlBuf)) == nullptr);
    const uint8_t head[31] = {
        0x8B, 0x43, 0x0C, 0x83, 0xC0, 0xF7, 0x83, 0xF8, 0x04, 0x0F, 0x87, 0xE3, 0x00, 0x00, 0x00, 0x48,
        0x8D, 0x0D, 0x12, 0x05, 0x00, 0x00, 0x48, 0x63, 0x04, 0x81, 0x48, 0x01, 0xC8, 0xFF, 0xE0,
    };
    const uint8_t movPfx[8] = {0x41, 0xC7, 0x84, 0x24, 0x94, 0x7D, 0x00, 0x00};
    auto stampInline = [&](size_t base) {
        std::memcpy(inlBuf + base, head, sizeof(head));
        std::memcpy(inlBuf + base + 0x0DBU, movPfx, 8U);
        inlBuf[base + 0x0DBU + 8U] = 0x13U;
        std::memcpy(inlBuf + base + 0x153U, movPfx, 8U);
        inlBuf[base + 0x153U + 8U] = 0x14U;
        std::memcpy(inlBuf + base + 0x164U, movPfx, 8U);
        inlBuf[base + 0x164U + 8U] = 0x12U;
    };
    stampInline(0x20U);
    assert(findInlinedPspAsicTypeInitLegacy13(inlBuf, sizeof(inlBuf)) == inlBuf + 0x20U);
    stampInline(0x280U);
    assert(findInlinedPspAsicTypeInitLegacy13(inlBuf, sizeof(inlBuf)) == nullptr);
}

} // namespace

int main() {
    testFirmwareSlicing();
    testVfctAndVbiosAugmentation();
    testCoreHelpers();
    testDisplayHelpers();
    testVcn31AndAudioHelpers();
    std::printf("All TurboAPU RDNA2 Core (Rembrandt M1a+M1b+M2+M3) tests passed.\n");
    return 0;
}
