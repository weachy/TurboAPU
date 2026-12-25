//
//  test_display_patches.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Subsystems/UserSpace/DisplayPatches.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace TurboAPU;
using namespace TurboAPU::Subsystems::UserSpace;

namespace {

void testAddrLibPages(DisplayPatches& patches, PagePatchCache& cache, uint32_t darwin) {
    // False-positive guard: libBLAS-style 8B prefix without AMD AddrLib tail must NOT match
    {
        uint8_t blasPage[4096] {};
        const uint8_t blasSeq[] = {0x81, 0xFE, 0x8D, 0x00, 0x00, 0x00, 0x0F, 0x85,
                                   0xD1, 0x00, 0x00, 0x00, 0x39, 0xD9, 0x7C, 0x0D};
        std::memcpy(blasPage + 0x200, blasSeq, sizeof(blasSeq));
        const uint64_t blasTag = PagePatchCache::makePageTag(0x3000, 0xF000);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, blasTag, blasPage, sizeof(blasPage), cache) == 0);
        assert(blasPage[0x200] == 0x81);
    }

    const uint8_t seq13[] = {0x81, 0xFE, 0x8D, 0x00, 0x00, 0x00, 0x0F, 0x85, 0x00, 0x01,
                             0x00, 0x00, 0x4C, 0x8D, 0x8F, 0x10, 0x5B, 0x00, 0x00};
    const uint8_t seq14[] = {0x81, 0xFE, 0x8D, 0x00, 0x00, 0x00, 0x0F, 0x85,
                             0x88, 0x00, 0x00, 0x00, 0x55, 0x48, 0x89, 0xE5};
    const uint8_t* seq    = (darwin == 22u) ? seq13 : seq14;
    const size_t seqLen   = (darwin == 22u) ? sizeof(seq13) : sizeof(seq14);

    for (uint64_t i = 0; i < 5; ++i) {
        uint8_t page[4096] {};
        std::memcpy(page + 0x300, seq, seqLen);
        const uint64_t tag = PagePatchCache::makePageTag(0x3000, i * 4096);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, tag, page, sizeof(page), cache) == 1);
        assert(page[0x300] == 0x39 && page[0x301] == 0xF6);
    }
}

void testGlDriverPages(DisplayPatches& patches, PagePatchCache& cache) {
    // 3x GL_HwInfo_numShaderEngines on a SINGLE 4KB page (matching real GLDriver.bin)
    uint8_t sePage[4096] {};
    const uint8_t seSeq[] = {0xC7, 0x07, 0x8D, 0x00, 0x00, 0x00, 0xC7, 0x47, 0x78, 0x04, 0x00, 0x00, 0x00};
    std::memcpy(sePage + 0x080, seSeq, sizeof(seSeq));
    std::memcpy(sePage + 0x0CC, seSeq, sizeof(seSeq));
    std::memcpy(sePage + 0x108, seSeq, sizeof(seSeq));

    const uint64_t seTag = PagePatchCache::makePageTag(0x4000, 0xE000);
    assert(patches.scanAndPatchPage(PatchTargetKind::GlDriver, seTag, sePage, sizeof(sePage), cache) == 3);
    assert(sePage[0x080 + 9] == 0x01);
    assert(sePage[0x0CC + 9] == 0x01);
    assert(sePage[0x108 + 9] == 0x01);

    // Eviction + re-fault on seTag must restore ALL 3 sites on the same page!
    uint8_t refaultSe[4096] {};
    std::memcpy(refaultSe + 0x080, seSeq, sizeof(seSeq));
    std::memcpy(refaultSe + 0x0CC, seSeq, sizeof(seSeq));
    std::memcpy(refaultSe + 0x108, seSeq, sizeof(seSeq));
    assert(cache.reapplyCachedSite(seTag, refaultSe, sizeof(refaultSe)));
    assert(refaultSe[0x080 + 9] == 0x01);
    assert(refaultSe[0x0CC + 9] == 0x01);
    assert(refaultSe[0x108 + 9] == 0x01);

    // 1x GL_dualQuad
    uint8_t dqPage[4096] {};
    const uint8_t dqSeq[] = {0xD1, 0xE9, 0x83, 0xE1, 0x01, 0x8B, 0x83, 0x98, 0x13, 0x00, 0x00,
                             0x83, 0xE0, 0xFE, 0x09, 0xC8, 0x89, 0x83, 0x98, 0x13, 0x00, 0x00};
    std::memcpy(dqPage + 0x155, dqSeq, sizeof(dqSeq));
    const uint64_t dqTag = PagePatchCache::makePageTag(0x4000, 0x8000);
    assert(patches.scanAndPatchPage(PatchTargetKind::GlDriver, dqTag, dqPage, sizeof(dqPage), cache) == 1);
    assert(dqPage[0x155 + 11] == 0x83 && dqPage[0x155 + 12] == 0xC8 && dqPage[0x155 + 13] == 0x01);
}

void testMtlHwInfoPage(DisplayPatches& patches, PagePatchCache& cache) {
    uint8_t sePage[4096] {};
    const uint8_t seSeq[] = {0xC7, 0x07, 0x8D, 0x00, 0x00, 0x00, 0xC7, 0x47, 0x78, 0x04, 0x00, 0x00, 0x00};
    std::memcpy(sePage + 0x080, seSeq, sizeof(seSeq));
    std::memcpy(sePage + 0x0CC, seSeq, sizeof(seSeq));
    std::memcpy(sePage + 0x108, seSeq, sizeof(seSeq));
    const uint64_t tag = PagePatchCache::makePageTag(0x3000, 0x90000);
    assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, tag, sePage, sizeof(sePage), cache) == 3);
    assert(sePage[0x080 + 9] == 0x01 && sePage[0x0CC + 9] == 0x01 && sePage[0x108 + 9] == 0x01);
}

void testVdaPages(DisplayPatches& patches, PagePatchCache& cache, uint32_t darwin) {
    // 2x VAAcceleratorInfo::identify fallback + 2x VAAddrLibInterface::init (VADriver + VADriver2)
    const uint8_t idSeq[] = {0xE9, 0x9B, 0xFE, 0xFF, 0xFF, 0xBB, 0x0B, 0x00,
                             0x00, 0x00, 0xE9, 0x91, 0xFE, 0xFF, 0xFF};
    const uint8_t initSeq[] = {0x41, 0x81, 0xFC, 0x8D, 0x00, 0x00, 0x00,
                               0x75, 0x0B, 0xB8, 0x0D, 0x00, 0x00, 0x00};
    for (uint64_t i = 0; i < 2; ++i) {
        uint8_t vaPage[4096] {};
        std::memcpy(vaPage + 0x100, idSeq, sizeof(idSeq));
        std::memcpy(vaPage + 0x400, initSeq, sizeof(initSeq));
        const uint64_t tag = PagePatchCache::makePageTag(0x8000, i * 4096);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, tag, vaPage, sizeof(vaPage), cache) == 3);
        assert(vaPage[0x100 + 6] == 0x05);
        assert(vaPage[0x400 + 3] == 0x8E);
        assert(vaPage[0x400 + 10] == 0x0A);
    }

    if (darwin >= 23u) {
        const uint8_t createSeq[] = {0x74, 0x21, 0x3D, 0x8D, 0x00, 0x00, 0x00,
                                     0x0F, 0x85, 0xB4, 0x01, 0x00, 0x00};
        for (uint64_t i = 0; i < 5; ++i) {
            uint8_t cPage[4096] {};
            std::memcpy(cPage + 0x200, createSeq, sizeof(createSeq));
            const uint64_t tag = PagePatchCache::makePageTag(0x8100, i * 4096);
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, tag, cPage, sizeof(cPage), cache) == 1);
            assert(cPage[0x200 + 2] == 0x39 && cPage[0x200 + 3] == 0xC0 && cPage[0x200 + 4] == 0x90);
        }
    }

    // Rule 13: 2x ForceGfx9EngineAndBlt
    const uint8_t ebSeq[] = {0x48, 0x8B, 0x86, 0x60, 0x04, 0x00, 0x00, 0x8B, 0x40, 0x0C, 0x8D, 0x48, 0xFF, 0x83};
    for (uint64_t i = 0; i < 2; ++i) {
        uint8_t p[4096] {};
        std::memcpy(p + 0x100, ebSeq, sizeof(ebSeq));
        const uint64_t tag = PagePatchCache::makePageTag(0x8200, i * 4096);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, tag, p, sizeof(p), cache) == 1);
        assert(p[0x100] == 0xB8 && p[0x101] == 0x02 && p[0x105] == 0x90);
    }

    // Rule 14: 3x ForceGfx9VideoProcessors
    const uint8_t vpSeq[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x56, 0x53, 0x8D, 0x46, 0xFF, 0x83, 0xF8,
                             0x02, 0x72, 0x1F, 0x8D, 0x46, 0xFD, 0x83, 0xF8, 0x02, 0x73, 0x2E};
    for (uint64_t i = 0; i < 3; ++i) {
        uint8_t p[4096] {};
        std::memcpy(p + 0x100, vpSeq, sizeof(vpSeq));
        const uint64_t tag = PagePatchCache::makePageTag(0x8300, i * 4096);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, tag, p, sizeof(p), cache) == 1);
        assert(p[0x100 + 13] == 0xEB);
    }

    // Rule 15: 1x Vcn2EncCommandFeedbackStride
    {
        uint8_t p[4096] {};
        const uint8_t fbSeq[] = {0x55, 0x48, 0x89, 0xE5, 0xB8, 0xA4, 0x00, 0x00, 0x00, 0x5D, 0xC3};
        std::memcpy(p + 0x100, fbSeq, sizeof(fbSeq));
        const uint64_t tag = PagePatchCache::makePageTag(0x8400, 0);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, tag, p, sizeof(p), cache) == 1);
        assert(p[0x100 + 5] == 0x30);
    }

    // Rule 16: 2x ProcessEncodeStatusStride
    const uint8_t st13[] = {0x8B, 0x40, 0x08, 0x4C, 0x69, 0xE8, 0xA4, 0x00, 0x00, 0x00,
                            0x42, 0x8B, 0x44, 0x2A, 0x0C, 0x3D, 0x01, 0x00, 0x00, 0x10};
    const uint8_t st14[] = {0x8B, 0x40, 0x08, 0x48, 0x69, 0xC0, 0xA4, 0x00, 0x00, 0x00, 0x4C, 0x8D,
                            0x3C, 0x02, 0x8B, 0x44, 0x02, 0x0C, 0x3D, 0x01, 0x00, 0x00, 0x10};
    const uint8_t* stSeq = (darwin == 22u) ? st13 : st14;
    const size_t stLen   = (darwin == 22u) ? sizeof(st13) : sizeof(st14);
    for (uint64_t i = 0; i < 2; ++i) {
        uint8_t p[4096] {};
        std::memcpy(p + 0x100, stSeq, stLen);
        const uint64_t tag = PagePatchCache::makePageTag(0x8500, i * 4096);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, tag, p, sizeof(p), cache) == 1);
        assert(p[0x100 + 6] == 0x30);
    }

    // Rule 17: 1x AppleGVA::AVDGetGPUAccelerators
    {
        uint8_t p[4096] {};
        if (darwin == 22u) {
            const uint8_t g[] = {0x48, 0x8B, 0x1B, 0x48, 0x85, 0xDB, 0x0F, 0x84, 0xA0, 0x00, 0x00, 0x00, 0x48, 0x8D};
            std::memcpy(p + 0x100, g, sizeof(g));
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x8600, 0), p,
                                            sizeof(p), cache) == 1);
            assert(p[0x108] == 0x70);
        } else if (darwin == 23u) {
            const uint8_t g[] = {0x4D, 0x8B, 0x3F, 0x4D, 0x85, 0xFF, 0x0F, 0x84, 0x99, 0x00, 0x00, 0x00, 0x48, 0x8D};
            std::memcpy(p + 0x100, g, sizeof(g));
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x8600, 0), p,
                                            sizeof(p), cache) == 1);
            assert(p[0x108] == 0x70);
        } else if (darwin == 24u) {
            const uint8_t g[] = {0x4D, 0x85, 0xFF, 0x0F, 0x84, 0xD6, 0x03, 0x00, 0x00, 0x48,
                                 0x8D, 0xB5, 0xA8, 0xFE, 0xFF, 0xFF, 0x48, 0x89, 0xDF};
            std::memcpy(p + 0x100, g, sizeof(g));
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x8600, 0), p,
                                            sizeof(p), cache) == 1);
            assert(p[0x105] == 0x2A && p[0x106] == 0x00);
        } else {
            const uint8_t g[] = {0x4C, 0x8B, 0xA5, 0xA8, 0xFE, 0xFF, 0xFF, 0x4D, 0x85, 0xE4,
                                 0x0F, 0x84, 0x8C, 0x00, 0x00, 0x00, 0x48, 0x8D};
            std::memcpy(p + 0x100, g, sizeof(g));
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x8600, 0), p,
                                            sizeof(p), cache) == 1);
            assert(p[0x10C] == 0x78);
        }
    }

    // Rule 18: 1x VideoToolbox::_VTIsMetalDeviceSlotted
    {
        uint8_t p[4096] {};
        const uint8_t vtSeq[] = {
            0x0F, 0xB6, 0x45, 0xEF, 0x48, 0x83, 0xC4, 0x10, 0x5B, 0x41, 0x5E, 0x5D, 0xC3,
            0x55, 0x48, 0x89, 0xE5, 0x41, 0x56, 0x53, 0x48, 0x83, 0xEC, 0x10, 0x48, 0x89, 0xFB,
            0x4C, 0x8D, 0x75, 0xEF, 0x41, 0xC6, 0x06, 0x00,
        };
        std::memcpy(p + 0x1A6, vtSeq, sizeof(vtSeq));
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x8700, 0), p,
                                        sizeof(p), cache) == 1);
        assert(p[0x1A6 + 13] == 0x31 && p[0x1A6 + 14] == 0xC0 && p[0x1A6 + 17] == 0xC3);
    }

    // Rule 19: 2x Gfx9ConvertChipFamilyVegaToRV
    const uint8_t cf13[] = {0x81, 0xFE, 0x8D, 0x00, 0x00, 0x00, 0x0F, 0x85, 0x00, 0x01, 0x00, 0x00,
                            0x4C, 0x8D, 0x8F, 0x10, 0x5B, 0x00, 0x00, 0x44, 0x8B, 0x97, 0x18, 0x5B, 0x00, 0x00};
    const uint8_t cf14[] = {0x81, 0xFE, 0x8D, 0x00, 0x00, 0x00, 0x0F, 0x85, 0x88, 0x00, 0x00, 0x00,
                            0x55, 0x48, 0x89, 0xE5, 0x8B, 0x87, 0x18, 0x5B, 0x00, 0x00};
    const uint8_t* cfSeq = (darwin == 22u) ? cf13 : cf14;
    const size_t cfLen   = (darwin == 22u) ? sizeof(cf13) : sizeof(cf14);
    for (uint64_t i = 0; i < 2; ++i) {
        uint8_t p[4096] {};
        std::memcpy(p + 0x200, cfSeq, cfLen);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x8800, i * 4096), p,
                                        sizeof(p), cache) == 1);
        assert(p[0x200] == 0x39 && p[0x201] == 0xF6 && p[0x202] == 0x90);
    }

    // Rule 20: 2x Vcn2Encoder::setEncodeParams source texture pitch
    const uint8_t sp13[] = {0x8B, 0x8A, 0x84, 0x00, 0x00, 0x00, 0x8B, 0x97, 0x24, 0x04, 0x00, 0x00, 0x0F, 0xAF, 0xD1, 0x0F,
                            0xB6, 0xFA, 0xB8, 0x00, 0x01, 0x00, 0x00, 0x29, 0xF8, 0x85, 0xFF, 0x0F, 0x44, 0xC7, 0x01, 0xD0};
    const uint8_t sp15[] = {0x8B, 0x8A, 0x84, 0x00, 0x00, 0x00, 0x8B, 0x87, 0x24, 0x04, 0x00, 0x00, 0x0F, 0xAF, 0xC1, 0x05,
                            0xFF, 0x00, 0x00, 0x00, 0x25, 0x00, 0xFF, 0xFF, 0xFF};
    const uint8_t* spSeq = (darwin <= 23u) ? sp13 : sp15;
    const size_t spLen   = (darwin <= 23u) ? sizeof(sp13) : sizeof(sp15);
    for (uint64_t i = 0; i < 2; ++i) {
        uint8_t p[4096] {};
        std::memcpy(p + 0x200, spSeq, spLen);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x8900, i * 4096), p,
                                        sizeof(p), cache) == 1);
        assert(p[0x200] == 0x8B && p[0x202] == 0x80 && p[0x20C] == 0x90);
    }

    // Rule 21: 1x OpenCL _gldExecuteKernel workgroup clamp (verify full original capture + reapply)
    {
        const uint8_t cl13[] = {
            0x4D, 0x85, 0xF6, 0x48, 0x89, 0xBD, 0x88, 0xFE, 0xFF, 0xFF, 0x74, 0x2F, 0x4C, 0x8B, 0xBD, 0xD0,
            0xFE, 0xFF, 0xFF, 0x4C, 0x8B, 0xB5, 0xD8, 0xFE, 0xFF, 0xFF, 0x48, 0x8B, 0xB5, 0x18, 0xFF, 0xFF,
            0xFF, 0x4C, 0x8B, 0x95, 0x20, 0xFF, 0xFF, 0xFF, 0x48, 0x8B, 0x9D, 0xE0, 0xFE, 0xFF, 0xFF, 0x44,
            0x8B, 0x9D, 0xAC, 0xFE, 0xFF, 0xFF, 0xE9, 0xFB, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0x95, 0x18, 0xFF,
            0xFF, 0xFF, 0x48, 0x8B, 0x85, 0x20, 0xFF, 0xFF, 0xFF, 0x48, 0x89, 0x85, 0x98, 0xFE, 0xFF, 0xFF,
            0x8B, 0x9C, 0x39, 0xAC, 0x06, 0x00, 0x00, 0xBF, 0x01, 0x00, 0x00, 0x00, 0x44, 0x8B, 0x9D, 0xAC,
            0xFE, 0xFF, 0xFF, 0x45, 0x85, 0xDB, 0x74, 0x66,
        };
        const uint8_t cl14[] = {
            0x48, 0x85, 0xDB, 0x4C, 0x89, 0x95, 0x70, 0xFE, 0xFF, 0xFF, 0x48, 0x89, 0x95, 0x78, 0xFE, 0xFF,
            0xFF, 0x74, 0x28, 0x4C, 0x8B, 0xBD, 0xD0, 0xFE, 0xFF, 0xFF, 0x4C, 0x8B, 0x85, 0xD8, 0xFE, 0xFF,
            0xFF, 0x48, 0x8B, 0x85, 0x20, 0xFF, 0xFF, 0xFF, 0x48, 0x89, 0x85, 0xA0, 0xFE, 0xFF, 0xFF, 0x4C,
            0x8B, 0xB5, 0xE0, 0xFE, 0xFF, 0xFF, 0xE9, 0xFF, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x85, 0x20, 0xFF,
            0xFF, 0xFF, 0x48, 0x89, 0x85, 0xA0, 0xFE, 0xFF, 0xFF, 0x8B, 0x8C, 0x11, 0xAC, 0x06, 0x00, 0x00,
            0xBF, 0x01, 0x00, 0x00, 0x00, 0x44, 0x8B, 0x8D, 0xAC, 0xFE, 0xFF, 0xFF, 0x45, 0x85, 0xC9, 0x74,
            0x70,
        };
        const uint8_t cl15[] = {
            0x48, 0x85, 0xDB, 0x4C, 0x89, 0xBD, 0x58, 0xFE, 0xFF, 0xFF, 0x74, 0x2F, 0x4C, 0x89, 0xB5, 0x78,
            0xFE, 0xFF, 0xFF, 0x4C, 0x8B, 0xBD, 0xD0, 0xFE, 0xFF, 0xFF, 0x4C, 0x8B, 0xB5, 0xD8, 0xFE, 0xFF,
            0xFF, 0x4C, 0x8B, 0xA5, 0xE0, 0xFE, 0xFF, 0xFF, 0x44, 0x8B, 0x8D, 0xA0, 0xFE, 0xFF, 0xFF, 0x48,
            0x8B, 0x9D, 0x68, 0xFE, 0xFF, 0xFF, 0xE9, 0x2D, 0x01, 0x00, 0x00, 0x8B, 0x8C, 0x31, 0xAC, 0x06,
            0x00, 0x00, 0x41, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x44, 0x8B, 0x95, 0xA0, 0xFE, 0xFF, 0xFF, 0x45,
            0x85, 0xD2, 0x48, 0x89, 0xBD, 0xA8, 0xFE, 0xFF, 0xFF, 0x74, 0x39,
        };
        const uint8_t cl26[] = {
            0x48, 0x85, 0xDB, 0x48, 0x89, 0x95, 0xA0, 0xFE, 0xFF, 0xFF, 0x74, 0x21, 0x4C, 0x89, 0xB5, 0x78,
            0xFE, 0xFF, 0xFF, 0x4C, 0x8B, 0xA5, 0xD0, 0xFE, 0xFF, 0xFF, 0x4C, 0x8B, 0xB5, 0xD8, 0xFE, 0xFF,
            0xFF, 0x4C, 0x8B, 0xBD, 0xE0, 0xFE, 0xFF, 0xFF, 0xE9, 0x04, 0x01, 0x00, 0x00, 0x42, 0x8B, 0x8C,
            0x19, 0xAC, 0x06, 0x00, 0x00, 0x41, 0xBF, 0x01, 0x00, 0x00, 0x00, 0x41, 0xB8, 0x01, 0x00, 0x00,
            0x00, 0x83, 0xBD, 0x80, 0xFE, 0xFF, 0xFF, 0x00, 0x0F, 0x84, 0x86, 0x00, 0x00, 0x00,
        };
        const uint8_t* clSeq = (darwin == 22u) ? cl13 : (darwin == 23u) ? cl14 : (darwin == 24u) ? cl15 : cl26;
        const size_t clLen   = (darwin == 22u) ? sizeof(cl13) : (darwin == 23u) ? sizeof(cl14) : (darwin == 24u) ? sizeof(cl15) : sizeof(cl26);
        uint8_t p[4096] {};
        std::memcpy(p + 0x12D, clSeq, clLen);
        const uint64_t tag = PagePatchCache::makePageTag(0x4000, 0x54000);
        assert(patches.scanAndPatchPage(PatchTargetKind::GlDriver, tag, p, sizeof(p), cache, 0x4000, 0x54000) == 1);
        assert(p[0x12D + clLen - 1] == 0x90);
        uint8_t refault[4096] {};
        std::memcpy(refault + 0x12D, clSeq, clLen);
        assert(cache.reapplyCachedSite(tag, refault, sizeof(refault)));
        assert(refault[0x12D + clLen - 1] == 0x90);
    }

    // Rules 22-23: Vcn2EncCommand::C2Ev split across 4KB page boundary (like macOS 14.6.0 +0xFF8/+0x08)
    {
        uint8_t p1[4096] {}, p2[4096] {};
        const uint8_t ptrSeq[]  = {0x48, 0x8D, 0xBB, 0xDC, 0x00, 0x00, 0x00, 0xC5};
        const uint8_t sizeSeq[] = {0xC5, 0xFC, 0x11, 0x43, 0x58, 0x48, 0xC7, 0x43, 0x78,
                                   0x00, 0x00, 0x00, 0x00, 0xBE, 0xE8, 0x04, 0x00, 0x00};
        std::memcpy(p1 + 0xFF8, ptrSeq, sizeof(ptrSeq));
        std::memcpy(p2 + 0x008, sizeSeq, sizeof(sizeSeq));
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x8A00, 0x0000), p1,
                                        sizeof(p1), cache) == 1);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x8A00, 0x1000), p2,
                                        sizeof(p2), cache) == 1);
        assert(p1[0xFF8 + 3] == 0x80);
        assert(p2[0x008 + 14] == 0x44 && p2[0x008 + 15] == 0x05);
    }
}

} // namespace

int main() {
    // 1. Path matching (architecture-aware)
    assert(isGlDriverPath("/System/Library/Extensions/AMDRadeonX5000GLDriver.bundle/Contents/MacOS/AMDRadeonX5000GLDriver"));
    assert(!isGlDriverPath("/System/Library/Extensions/AMDRadeonX6000GLDriver.bundle/Contents/MacOS/AMDRadeonX6000GLDriver",
                           ApuArchitecture::VegaGfx9));
    assert(isGlDriverPath("/System/Library/Extensions/AMDRadeonX6000GLDriver.bundle/Contents/MacOS/AMDRadeonX6000GLDriver",
                          ApuArchitecture::Rdna2Gfx103));
    assert(!isGlDriverPath("/System/Library/Extensions/AMDRadeonX5000GLDriver.bundle/Contents/MacOS/AMDRadeonX5000GLDriver",
                           ApuArchitecture::Rdna2Gfx103));
    assert(!isGlDriverPath("/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h"));

    // 2. macOS 13 (Darwin 22) & macOS 14 (Darwin 23)
    for (uint32_t darwin : {22u, 23u}) {
        PagePatchCache cache;
        cache.clear();
        DisplayPatches patches;
        Config cfg {};
        patches.reset(computeUserPatchFlags(cfg), darwin, {1, true}, {true, true});
        assert(!patches.allCompleted());

        testAddrLibPages(patches, cache, darwin);
        testGlDriverPages(patches, cache);
        testMtlHwInfoPage(patches, cache);
        testVdaPages(patches, cache, darwin);

        if (darwin >= 23u) {
            uint8_t ubmPage[4096] {};
            const uint8_t ubm[] = {0x48, 0x89, 0x46, 0x10, 0xC7, 0x46, 0x18, 0x8D,
                                   0x00, 0x00, 0x00, 0x8B, 0x82, 0xA0, 0x00, 0x00};
            std::memcpy(ubmPage + 0x442, ubm, sizeof(ubm));
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, 0x5100, ubmPage, sizeof(ubmPage), cache) == 1);
            assert(ubmPage[0x442 + 7] == 0x8E);
        }

        // Both MTL_gate_13_15 and MTL_allow_13_14 on the SAME 4KB page
        uint8_t mtlPage[4096] {};
        const uint8_t gate[]  = {0xF6, 0x80, 0xA0, 0x00, 0x00, 0x00, 0x02, 0x75, 0x0B, 0x31, 0xC0};
        const uint8_t allow[] = {0x49, 0x0F, 0xBA, 0x64, 0x04, 0x08, 0x22, 0x0F, 0x93, 0xC0, 0x08, 0xC8};
        std::memcpy(mtlPage + 0x15D, gate, sizeof(gate));
        std::memcpy(mtlPage + 0x189, allow, sizeof(allow));
        const uint64_t mtlTag = PagePatchCache::makePageTag(0x5000, 0x5C000);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, mtlTag, mtlPage, sizeof(mtlPage), cache) == 2);
        assert(mtlPage[0x15D + 7] == 0xEB && mtlPage[0x15D + 8] == 0x0B);
        assert(mtlPage[0x189 + 7] == 0xB0 && mtlPage[0x189 + 8] == 0x01 && mtlPage[0x189 + 9] == 0x90);
        assert(patches.allCompleted());
        assert(patches.targetCompleted(PatchTargetKind::GlDriver));
        assert(patches.targetCompleted(PatchTargetKind::SharedCache));
        assert(patches.totalHits() == (darwin >= 23u ? 43 : 37));

        // Eviction re-apply restores BOTH MTL sites on the same page
        uint8_t refaultMtl[4096] {};
        std::memcpy(refaultMtl + 0x15D, gate, sizeof(gate));
        std::memcpy(refaultMtl + 0x189, allow, sizeof(allow));
        assert(cache.reapplyCachedSite(mtlTag, refaultMtl, sizeof(refaultMtl)));
        assert(refaultMtl[0x15D + 7] == 0xEB && refaultMtl[0x189 + 7] == 0xB0);
    }

    // 3. macOS 15 (Darwin 24)
    {
        PagePatchCache cache;
        cache.clear();
        DisplayPatches patches;
        Config cfg {};
        patches.reset(computeUserPatchFlags(cfg), 24u);
        testAddrLibPages(patches, cache, 24u);
        testGlDriverPages(patches, cache);
        testMtlHwInfoPage(patches, cache);
        testVdaPages(patches, cache, 24u);

        {
            uint8_t ubmPage[4096] {};
            const uint8_t ubm[] = {0x48, 0x89, 0x46, 0x10, 0xC7, 0x46, 0x18, 0x8D,
                                   0x00, 0x00, 0x00, 0x8B, 0x82, 0xA0, 0x00, 0x00};
            std::memcpy(ubmPage + 0x442, ubm, sizeof(ubm));
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, 0x6100, ubmPage, sizeof(ubmPage), cache) == 1);
            assert(ubmPage[0x442 + 7] == 0x8E);
        }

        uint8_t mtlPage[4096] {};
        const uint8_t gate[]  = {0xF6, 0x80, 0xA0, 0x00, 0x00, 0x00, 0x02, 0x75, 0x0B, 0x31, 0xC0};
        const uint8_t allow[] = {0x48, 0xBA, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
                                 0x49, 0x85, 0x54, 0x03, 0x08, 0x0F, 0x94, 0xC0, 0x08, 0xC8};
        std::memcpy(mtlPage + 0x15D, gate, sizeof(gate));
        std::memcpy(mtlPage + 0x189, allow, sizeof(allow));
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, 0x6001, mtlPage, sizeof(mtlPage), cache) == 2);
        assert(mtlPage[0x15D + 7] == 0xEB && mtlPage[0x189 + 15] == 0xB0 && mtlPage[0x189 + 16] == 0x01);
        assert(patches.allCompleted());
    }

    // 4. macOS 26 (Darwin 25)
    {
        PagePatchCache cache;
        cache.clear();
        DisplayPatches patches;
        Config cfg {};
        patches.reset(computeUserPatchFlags(cfg), 25u);
        testAddrLibPages(patches, cache, 25u);
        testGlDriverPages(patches, cache);
        testMtlHwInfoPage(patches, cache);
        testVdaPages(patches, cache, 25u);

        {
            uint8_t ubmPage[4096] {};
            const uint8_t ubm[] = {0x48, 0x89, 0x46, 0x10, 0xC7, 0x46, 0x18, 0x8D,
                                   0x00, 0x00, 0x00, 0x8B, 0x82, 0xA0, 0x00, 0x00};
            std::memcpy(ubmPage + 0x442, ubm, sizeof(ubm));
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, 0x7100, ubmPage, sizeof(ubmPage), cache) == 1);
            assert(ubmPage[0x442 + 7] == 0x8E);
        }

        uint8_t mtlPage[4096] {};
        const uint8_t gate[]  = {0xF6, 0x81, 0xA0, 0x00, 0x00, 0x00, 0x02, 0x48,
                                 0x8B, 0x9D, 0x70, 0xFE, 0xFF, 0xFF, 0x74, 0x28};
        const uint8_t allow[] = {0x48, 0xBA, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
                                 0x48, 0x85, 0x54, 0x0B, 0x08, 0x0F, 0x94, 0xC1, 0x08, 0xC1};
        std::memcpy(mtlPage + 0x6FA, gate, sizeof(gate));
        std::memcpy(mtlPage + 0x71B, allow, sizeof(allow));
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, 0x7001, mtlPage, sizeof(mtlPage), cache) == 2);
        assert(mtlPage[0x6FA + 14] == 0x90 && mtlPage[0x6FA + 15] == 0x90);
        assert(mtlPage[0x71B + 15] == 0xB1 && mtlPage[0x71B + 16] == 0x01 && mtlPage[0x71B + 17] == 0x90);
        assert(patches.allCompleted());
    }

    // 5. -tanoglfix disables OpenGL rules while keeping target isolation intact
    {
        PagePatchCache cache;
        cache.clear();
        DisplayPatches patches;
        Config cfg {};
        cfg.disableGlFix = true;
        patches.reset(computeUserPatchFlags(cfg), 24u);

        uint8_t glPage[4096] {};
        const uint8_t dqSeq[] = {0xD1, 0xE9, 0x83, 0xE1, 0x01, 0x8B, 0x83, 0x98, 0x13, 0x00, 0x00,
                                 0x83, 0xE0, 0xFE, 0x09, 0xC8, 0x89, 0x83, 0x98, 0x13, 0x00, 0x00};
        std::memcpy(glPage + 0x200, dqSeq, sizeof(dqSeq));
        assert(patches.scanAndPatchPage(PatchTargetKind::GlDriver, 0x99, glPage, sizeof(glPage), cache) == 0);
        assert(glPage[0x200 + 11] == 0x83 && glPage[0x200 + 12] == 0xE0); // Untouched
    }

    // 7. Rules 25-26: Metal UBM family (0x8D -> 0x8E) & AddrLib cs[2] (0x03 -> 0x0D) on macOS 14-26 only
    {
        const uint8_t mtlUbm[] = {0x48, 0x89, 0x46, 0x10, 0xC7, 0x46, 0x18, 0x8D,
                                  0x00, 0x00, 0x00, 0x8B, 0x82, 0xA0, 0x00, 0x00};
        const uint8_t mtlCs2[] = {0x83, 0xFE, 0x13, 0xBE, 0x03, 0x00, 0x00,
                                  0x00, 0x41, 0xBA, 0x0F, 0x00, 0x00, 0x00};

        // Disabled on macOS 13 (darwinMajor=22)
        PagePatchCache cache13;
        cache13.clear();
        DisplayPatches patches13;
        MetalTopologyParams mtlParams {};
        mtlParams.addrLibCs2 = 0x0DU;
        Config cfg {};
        const auto mtlFlags = computeUserPatchFlags(cfg);
        patches13.reset(mtlFlags, 22u, mtlParams);
        uint8_t page13[4096] {};
        std::memcpy(page13 + 0x100, mtlUbm, sizeof(mtlUbm));
        std::memcpy(page13 + 0x200, mtlCs2, sizeof(mtlCs2));
        assert(patches13.scanAndPatchPage(PatchTargetKind::SharedCache, 0x9C, page13, sizeof(page13), cache13) == 0);
        assert(page13[0x107] == 0x8D && page13[0x204] == 0x03);

        // Enabled on macOS 15 (darwinMajor=24)
        PagePatchCache cache15;
        cache15.clear();
        DisplayPatches patches15;
        patches15.reset(mtlFlags, 24u, mtlParams);
        uint8_t page15[4096] {};
        std::memcpy(page15 + 0x100, mtlUbm, sizeof(mtlUbm));
        std::memcpy(page15 + 0x200, mtlCs2, sizeof(mtlCs2));
        assert(patches15.scanAndPatchPage(PatchTargetKind::SharedCache, 0x9D, page15, sizeof(page15), cache15) == 2);
        assert(page15[0x107] == 0x8E && page15[0x204] == 0x0D);
    }

    // 8. Multi-architecture reset safety & 4KB cross-page matching / eviction reapply / APFS restore
    {
        DisplayPatches rdna2Patches;
        Config cfg {};
        rdna2Patches.resetForArchitecture(ApuArchitecture::Rdna2Gfx103, computeUserPatchFlags(cfg), 24u);
        assert(!rdna2Patches.hasEnabledTarget(PatchTargetKind::SharedCache));
        assert(!rdna2Patches.hasEnabledTarget(PatchTargetKind::GlDriver));
        assert(rdna2Patches.allCompleted());

        // Case A: pattern straddles 4096 boundary; patch bytes lie on page 1.
        static const uint8_t kCrossPat[] = {0xDE, 0xAD, 0xBE, 0xEF, 0x11, 0x22, 0x33, 0x44};
        static const uint8_t kCrossPch[] = {0x90, 0x90};
        static const PatchVariantSpec kCrossVarsA[] = {
            {22U, 25U, kCrossPat, nullptr, sizeof(kCrossPat), 0U, 5U, kCrossPch, sizeof(kCrossPch)},
        };
        static const PatchRuleSpec kCrossRulesA[] = {
            {"cross-pat", PatchGroupKind::Metal, PatchTargetKind::SharedCache, PatchParamKind::None, 1U, 1U,
             kCrossVarsA, 1U},
        };
        uint8_t spanA[8192] {};
        std::memcpy(spanA + 4092, kCrossPat, sizeof(kCrossPat));
        PagePatchCache cacheA;
        cacheA.clear();
        DisplayPatches dpA;
        dpA.resetFromSpecs(kCrossRulesA, 1U, computeUserPatchFlags(cfg), 24u);
        assert(dpA.scanAndPatchSpan(PatchTargetKind::SharedCache, spanA, sizeof(spanA), cacheA, 0xA1, 0x10000) == 1);
        assert(spanA[4097] == 0x90 && spanA[4098] == 0x90);
        // Reapply page 1 after simulated eviction
        uint8_t refaultP1[4096] {};
        std::memcpy(refaultP1, kCrossPat + 4, 4);
        assert(cacheA.reapplyCachedSite(PagePatchCache::makePageTag(0xA1, 0x11000), refaultP1, sizeof(refaultP1),
                                        0xA1, 0x11000));
        assert(refaultP1[1] == 0x90 && refaultP1[2] == 0x90);

        // Case B: patch bytes themselves straddle 4095..4096 boundary.
        static const PatchVariantSpec kCrossVarsB[] = {
            {22U, 25U, kCrossPat, nullptr, sizeof(kCrossPat), 0U, 3U, kCrossPch, sizeof(kCrossPch)},
        };
        static const PatchRuleSpec kCrossRulesB[] = {
            {"cross-patch-bytes", PatchGroupKind::Metal, PatchTargetKind::SharedCache, PatchParamKind::None, 1U, 1U,
             kCrossVarsB, 1U},
        };
        uint8_t spanB[8192] {};
        std::memcpy(spanB + 4092, kCrossPat, sizeof(kCrossPat));
        PagePatchCache cacheB;
        cacheB.clear();
        DisplayPatches dpB;
        dpB.resetFromSpecs(kCrossRulesB, 1U, computeUserPatchFlags(cfg), 24u);
        assert(dpB.scanAndPatchSpan(PatchTargetKind::SharedCache, spanB, sizeof(spanB), cacheB, 0xB2, 0x20000) == 1);
        assert(spanB[4095] == 0x90 && spanB[4096] == 0x90);
        assert(cacheB.recordedSites() == 2U);

        // APFS verify-restore across the full 8192-byte range restores exact original bytes on both pages.
        uint8_t scratch[8192] {};
        std::memcpy(scratch, spanB, sizeof(spanB));
        assert(cacheB.copyOriginalsForRange(0xB2, 0x20000, spanB, sizeof(spanB), scratch, sizeof(scratch)) == 2U);
        assert(std::memcmp(scratch + 4092, kCrossPat, sizeof(kCrossPat)) == 0);

        // Independent per-page eviction re-apply works on both halves.
        uint8_t evict0[4096] {}, evict1[4096] {};
        std::memcpy(evict0 + 4092, kCrossPat, 4);
        std::memcpy(evict1, kCrossPat + 4, 4);
        assert(cacheB.reapplyCachedSite(PagePatchCache::makePageTag(0xB2, 0x20000), evict0, sizeof(evict0),
                                        0xB2, 0x20000));
        assert(cacheB.reapplyCachedSite(PagePatchCache::makePageTag(0xB2, 0x21000), evict1, sizeof(evict1),
                                        0xB2, 0x21000));
        assert(evict0[4095] == 0x90 && evict1[0] == 0x90);
    }

    std::printf("All TurboAPU DisplayPatches (macOS 13-26 Metal & GL Dual-Source) tests passed.\n");
    return 0;
}
