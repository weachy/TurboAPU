//
//  test_hardware_profile.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Core/HardwareProfile.hpp>
#include <cassert>
#include <cstdio>

using namespace TurboAPU;

int main() {
    // Vega DCN 1.0
    {
        auto raven = lookupApuProfile(0x15DD, 0x81);
        assert(raven.family == ApuFamily::Raven);
        assert(raven.dcn == DcnVersion::Dcn10);
        assert(raven.vcn == VcnVersion::Vcn10);
        assert(raven.supported);
        assert(!raven.supportsUnifiedMemory);

        auto picasso = lookupApuProfile(0x15DD, 0xC1);
        assert(picasso.family == ApuFamily::Picasso);
        assert(picasso.dcn == DcnVersion::Dcn10);
        assert(picasso.supported);

        auto raven2 = lookupApuProfile(0x15D8, 0x00);
        assert(raven2.family == ApuFamily::Raven2);
        assert(raven2.dcn == DcnVersion::Dcn10);
        assert(raven2.supported);
        assert(raven2.enumeratedRevision == 0x79);

        auto picasso15d8 = lookupApuProfile(0x15D8, 0xC2);
        assert(picasso15d8.family == ApuFamily::Picasso);
        assert(picasso15d8.dcn == DcnVersion::Dcn10);
        assert(picasso15d8.vcn == VcnVersion::Vcn10);
        assert(picasso15d8.supported);
        assert(picasso15d8.enumeratedRevision == 0x41);

        auto refinedPicasso = refineApuProfileWithDevRevision(picasso15d8, 0x00);
        assert(refinedPicasso.family == ApuFamily::Picasso);
        assert(refinedPicasso.enumeratedRevision == 0x41);

        auto refinedRaven2 = refineApuProfileWithDevRevision(picasso15d8, 0x08);
        assert(refinedRaven2.family == ApuFamily::Raven2);
        assert(refinedRaven2.enumeratedRevision == 0x79);

        auto refinedRaven2From15dd = refineApuProfileWithDevRevision(picasso, 0x08);
        assert(refinedRaven2From15dd.family == ApuFamily::Raven2);
        assert(refinedRaven2From15dd.enumeratedRevision == 0x79);

        auto barcelo7730u = lookupApuProfile(0x15E7, 0xC1);
        assert(barcelo7730u.family == ApuFamily::Barcelo);
        assert(barcelo7730u.dcn == DcnVersion::Dcn21);
        assert(barcelo7730u.vcn == VcnVersion::Vcn22);
        assert(barcelo7730u.supported);
        assert(barcelo7730u.supportsUnifiedMemory);
    }

    // Vega DCN 2.1
    {
        auto renoir = lookupApuProfile(0x1636, 0x00);
        assert(renoir.family == ApuFamily::Renoir);
        assert(renoir.dcn == DcnVersion::Dcn21);
        assert(renoir.vcn == VcnVersion::Vcn22);
        assert(renoir.supported);
        assert(renoir.supportsUnifiedMemory);

        auto lucienne = lookupApuProfile(0x1636, 0xC1);
        assert(lucienne.family == ApuFamily::Lucienne);
        assert(lucienne.supported);

        auto cezanne = lookupApuProfile(0x1638, 0x00);
        assert(cezanne.family == ApuFamily::Cezanne);
        assert(cezanne.supported);

        auto barcelo = lookupApuProfile(0x1638, 0xD1);
        assert(barcelo.family == ApuFamily::Barcelo);
        assert(barcelo.supported);

        auto lucienneAlt = lookupApuProfile(0x164C, 0x00);
        assert(lucienneAlt.family == ApuFamily::Lucienne);
        assert(lucienneAlt.dcn == DcnVersion::Dcn21);
        assert(lucienneAlt.supported);
    }

    // Reserved RDNA 2 & Unknown
    {
        auto rembrandt = lookupApuProfile(0x1681, 0x00);
        assert(rembrandt.family == ApuFamily::Rembrandt);
        assert(rembrandt.architecture == ApuArchitecture::Rdna2Gfx103);
        assert(!rembrandt.supported);

        auto rembrandtAlt = lookupApuProfile(0x164D, 0x00);
        assert(rembrandtAlt.family == ApuFamily::Rembrandt);
        assert(rembrandtAlt.architecture == ApuArchitecture::Rdna2Gfx103);
        assert(!rembrandtAlt.supported);

        auto mendocino = lookupApuProfile(0x1506, 0x00);
        assert(mendocino.family == ApuFamily::Mendocino);
        assert(mendocino.architecture == ApuArchitecture::Rdna2Gfx103);
        assert(!mendocino.supported);

        auto raphael = lookupApuProfile(0x164E, 0x00);
        assert(raphael.family == ApuFamily::Raphael);
        assert(raphael.architecture == ApuArchitecture::Rdna2Gfx103);
        assert(!raphael.supported);

        auto graniteRidge = lookupApuProfile(0x13C0, 0x00);
        assert(graniteRidge.family == ApuFamily::GraniteRidge);
        assert(graniteRidge.architecture == ApuArchitecture::Rdna2Gfx103);
        assert(!graniteRidge.supported);

        auto vangogh = lookupApuProfile(0x163F, 0x00);
        assert(vangogh.family == ApuFamily::VanGogh);
        assert(!vangogh.supported);

        auto unknown = lookupApuProfile(0x9999, 0x00);
        assert(unknown.family == ApuFamily::Unknown);
        assert(!unknown.supported);
    }

    // Dual-GPU Apple AMDRadeonX6000 dGPU detection & yield policy
    {
        assert(isAppleX6000AmdDgpu(0x1002, 0x731F)); // Navi 10
        assert(isAppleX6000AmdDgpu(0x1002, 0x7340)); // Navi 14
        assert(isAppleX6000AmdDgpu(0x1002, 0x7360)); // Navi 12
        assert(isAppleX6000AmdDgpu(0x1002, 0x73BF)); // Navi 21
        assert(isAppleX6000AmdDgpu(0x1002, 0x73DF)); // Navi 22
        assert(isAppleX6000AmdDgpu(0x1002, 0x73FF)); // Navi 23
        assert(!isAppleX6000AmdDgpu(0x10DE, 0x73BF)); // Non-AMD
        assert(!isAppleX6000AmdDgpu(0x1002, 0x1636)); // APU is not dGPU

        assert(shouldYieldToExternalDgpu(true, false));
        assert(!shouldYieldToExternalDgpu(true, true));
        assert(!shouldYieldToExternalDgpu(false, false));
    }

    std::printf("All TurboAPU HardwareProfile tests passed.\n");
    return 0;
}
