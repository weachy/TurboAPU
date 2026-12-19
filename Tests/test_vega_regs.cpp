//
//  test_vega_regs.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AccelX5000.hpp>
#include <Backends/VegaGfx9/DisplayX6000.hpp>
#include <Backends/VegaGfx9/FirmwareStore.hpp>
#include <Backends/VegaGfx9/VegaRegs.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace TurboAPU;
using namespace TurboAPU::VegaGfx9;

int main() {
    // DCN 1.0 vs DCN 2.1 display offsets
    {
        constexpr auto dcn10 = getDcnDisplayOffsets(DcnVersion::Dcn10);
        assert(dcn10.dcn == DcnVersion::Dcn10);
        assert(dcn10.maxPipes == 4);
        assert(dcn10.supportsDmcu);
        assert(!dcn10.supportsDmcub);

        constexpr auto dcn21 = getDcnDisplayOffsets(DcnVersion::Dcn21);
        assert(dcn21.dcn == DcnVersion::Dcn21);
        assert(dcn21.maxPipes == 4);
        assert(!dcn21.supportsDmcu);
        assert(dcn21.supportsDmcub);

        constexpr auto none = getDcnDisplayOffsets(DcnVersion::None);
        assert(none.maxPipes == 0);
    }

    // FirmwareStore mapping
    {
        auto ravenFw = FirmwareStore::requiredFirmware(lookupApuProfile(0x15DD, 0x81));
        assert(std::strcmp(ravenFw.gpuInfoName, "raven_gpu_info.bin") == 0);
        assert(std::strcmp(ravenFw.dmcuName, "raven_dmcu.bin") == 0);

        auto renoirFw = FirmwareStore::requiredFirmware(lookupApuProfile(0x1636, 0x00));
        assert(std::strcmp(renoirFw.gpuInfoName, "renoir_gpu_info.bin") == 0);
        assert(std::strcmp(renoirFw.dmcuName, "renoir_dmcub.bin") == 0);

        auto cezanneFw = FirmwareStore::requiredFirmware(lookupApuProfile(0x1638, 0x00));
        assert(std::strcmp(cezanneFw.dmcuName, "green_sardine_dmcub.bin") == 0);

        assert(FirmwareStore::embeddedCount() == 57);
        size_t fwSize = 0;
        const auto* fwData = FirmwareStore::findEmbedded("renoir_gpu_info.bin", fwSize);
        assert(fwData != nullptr && fwSize > 0);

        // Verify role lookup across Raven, Picasso, Raven2, Renoir, Lucienne, Cezanne, Barcelo
        const uint16_t ids[][2] = {
            {0x15DD, 0x81}, {0x15DD, 0xC1}, {0x15D8, 0x00}, {0x1636, 0x00},
            {0x1636, 0xC1}, {0x1638, 0x00}, {0x1638, 0xD1},
        };
        for (const auto& pair : ids) {
            const auto prof = lookupApuProfile(pair[0], static_cast<uint8_t>(pair[1]));
            assert(resolveGfx9ChipRev(prof) == 0x8Du);
            assert(FirmwareStore::preloadForProfile(prof) == 12U);
            assert(verifyRequiredFirmwareSet(prof).allPresent());
            assert(queryEmbeddedUcodeVersion(prof, FirmwareRole::Ce) > 0);
            assert(queryEmbeddedUcodeVersion(prof, FirmwareRole::Pfp) > 0);
            assert(queryEmbeddedUcodeVersion(prof, FirmwareRole::Me) > 0);
            assert(queryEmbeddedUcodeVersion(prof, FirmwareRole::Mec) > 0);
            assert(queryEmbeddedUcodeVersion(prof, FirmwareRole::Rlc) > 0);
            assert(queryEmbeddedUcodeVersion(prof, FirmwareRole::Sdma) > 0);
            assert(extractEmbeddedUcodeSlice(prof, FirmwareRole::Ce).valid);
            assert(extractEmbeddedUcodeSlice(prof, FirmwareRole::Pfp).valid);
            assert(extractEmbeddedUcodeSlice(prof, FirmwareRole::Me).valid);
            assert(extractEmbeddedUcodeSlice(prof, FirmwareRole::Mec).valid);
            assert(extractEmbeddedUcodeSlice(prof, FirmwareRole::Rlc).valid);
            assert(extractEmbeddedUcodeSlice(prof, FirmwareRole::Sdma).valid);

            // Versioned RLC/MEC/TA header parsing on embedded blobs
            {
                size_t sz = 0;
                const uint8_t* rlc = FirmwareStore::getFirmwareForRole(prof, FirmwareRole::Rlc, sz);
                RlcV21Slices rlcSlices {};
                assert(parseRlcV21Slices(rlc, sz, rlcSlices));

                const uint8_t* mec = FirmwareStore::getFirmwareForRole(prof, FirmwareRole::Mec, sz);
                MecV1JumpTable mecJt {};
                assert(parseMecV1JumpTable(mec, sz, mecJt));
                assert(mecJt.jtSizeBytes > 0U);

                const uint8_t* ta = FirmwareStore::getFirmwareForRole(prof, FirmwareRole::Ta, sz);
                TaV1Slice taSlice {};
                assert(parseTaV1Slice(ta, sz, true, false, taSlice));
            }

        constexpr auto link10 = getDcnLinkPolicy(DcnVersion::Dcn10);
        assert(link10.maxLanes == 4 && link10.maxLinkRateKhz == 540000 && !link10.supportsDsc);
        constexpr auto link21 = getDcnLinkPolicy(DcnVersion::Dcn21);
        assert(link21.maxLanes == 4 && link21.maxLinkRateKhz == 810000 && link21.supportsDsc);

        FirmwareRole mappedRole {};
        assert(mapFirmwareNameToRole("mec2", mappedRole) && mappedRole == FirmwareRole::Mec2);
        assert(mapFirmwareNameToRole("sdma0", mappedRole) && mappedRole == FirmwareRole::Sdma);
        assert(mapFirmwareNameToRole("gpu_info", mappedRole) && mappedRole == FirmwareRole::GpuInfo);
        assert(mapFirmwareNameToRole("dmcub", mappedRole) && mappedRole == FirmwareRole::Dmcu);

        const auto ip10 = buildApuIpDiscoveryProfile(lookupApuProfile(0x15DD, 0x81));
        assert(ip10.gcMajor == 9 && ip10.dcnMajor == 1 && ip10.dcnMinor == 0);
        const auto ip21 = buildApuIpDiscoveryProfile(lookupApuProfile(0x1638, 0xD1));
        assert(ip21.gcMajor == 9 && ip21.dcnMajor == 2 && ip21.dcnMinor == 1);
            size_t sz = 0;
            assert(FirmwareStore::getFirmwareForRole(prof, FirmwareRole::Ce, sz) != nullptr && sz > 0);
            assert(FirmwareStore::getFirmwareForRole(prof, FirmwareRole::Vcn, sz) != nullptr && sz > 0);
            assert(FirmwareStore::getFirmwareForRole(prof, FirmwareRole::Dmcu, sz) != nullptr && sz > 0);
        }
        assert(kGfx9GoldenSettingsCount == 2);

        // Negative tests for malformed / future-version firmware headers
        {
            uint8_t badRlc[256] {};
            // headerSizeBytes = 156, headerVersionMajor = 3 (unsupported)
            badRlc[4] = 156;
            badRlc[8] = 3;
            badRlc[24] = 0;
            badRlc[25] = 1; // ucodeArrayOffsetBytes = 256
            RlcV21Slices rlcSlices {};
            assert(!parseRlcV21Slices(badRlc, sizeof(badRlc), rlcSlices));

            uint8_t badMec[64] {};
            badMec[4] = 44;
            badMec[8] = 2; // unsupported major version
            badMec[24] = 44;
            MecV1JumpTable mecJt {};
            assert(!parseMecV1JumpTable(badMec, sizeof(badMec), mecJt));

            TaV1Slice taSlice {};
            assert(!parseTaV1Slice(badMec, sizeof(badMec), true, false, taSlice));
        }
    }

    std::printf("All TurboAPU VegaRegs & FirmwareStore tests passed.\n");
    return 0;
}
