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

    // Rule 15: 2x Vcn2/Vcn3 getFeedbackSize (VCN1 feedback entry stride 0xA4 -> 0x30).
    // Both Vcn2EncCommand::getFeedbackSize and Vcn3EncCommand::getFeedbackSize must be hit.
    for (uint64_t i = 0; i < 2; ++i) {
        uint8_t p[4096] {};
        const uint8_t fbSeq[] = {0x55, 0x48, 0x89, 0xE5, 0xB8, 0xA4, 0x00, 0x00, 0x00, 0x5D, 0xC3};
        std::memcpy(p + 0x100, fbSeq, sizeof(fbSeq));
        const uint64_t tag = PagePatchCache::makePageTag(0x8400, i * 4096);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, tag, p, sizeof(p), cache) == 1);
        assert(p[0x100 + 5] == 0x30);
    }

    // Rule 16: 2x ProcessEncodeStatusStride. First page models a Vcn3/AVC site already patched by a
    // previous boot (post-patch idempotent hit), second page is a still-VCN2-stride HEVC site.
    const uint8_t st13[] = {0x8B, 0x40, 0x08, 0x4C, 0x69, 0xE8, 0xA4, 0x00, 0x00, 0x00,
                            0x42, 0x8B, 0x44, 0x2A, 0x0C, 0x3D, 0x01, 0x00, 0x00, 0x10};
    const uint8_t st14[] = {0x8B, 0x40, 0x08, 0x48, 0x69, 0xC0, 0xA4, 0x00, 0x00, 0x00, 0x4C, 0x8D,
                            0x3C, 0x02, 0x8B, 0x44, 0x02, 0x0C, 0x3D, 0x01, 0x00, 0x00, 0x10};
    const uint8_t* stSeq = (darwin == 22u) ? st13 : st14;
    const size_t stLen   = (darwin == 22u) ? sizeof(st13) : sizeof(st14);
    for (uint64_t i = 0; i < 2; ++i) {
        uint8_t p[4096] {};
        std::memcpy(p + 0x100, stSeq, stLen);
        if (i == 0) {
            p[0x100 + 6] = 0x30; // pre-patched form
        }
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

void testVdaMac26ExtraPages(DisplayPatches& patches, PagePatchCache& cache) {
    // 6x AvdCapability::checkCapabilityList max-dimension / capability patches (macOS 26 only)
    {
        static const uint8_t vda_cap_max_dim_0[18] = {0x45, 0x8B, 0x72, 0x24, 0x44, 0x8B, 0xBB, 0x14, 0xB3, 0x00, 0x00, 0x45, 0x39, 0xFE, 0x41, 0x0F, 0x97, 0xC4};
        static const uint8_t vda_cap_max_dim_1[14] = {0x44, 0x8B, 0x9B, 0x54, 0xB3, 0x00, 0x00, 0x45, 0x39, 0x5A, 0x24, 0x41, 0x0F, 0x97};
        static const uint8_t vda_cap_max_dim_2[14] = {0x44, 0x8B, 0x9B, 0x5C, 0xB3, 0x00, 0x00, 0x45, 0x39, 0x5A, 0x24, 0x41, 0x0F, 0x97};
        static const uint8_t vda_cap_level_field[13] = {0x8B, 0x83, 0x20, 0xB3, 0x00, 0x00, 0x41, 0x39, 0xC3, 0x41, 0x0F, 0x97, 0xC6};
        static const uint8_t vda_cap_max_dim_3[17] = {0x45, 0x8B, 0x72, 0x24, 0x8B, 0x83, 0x28, 0xB3, 0x00, 0x00, 0x41, 0x39, 0xC6, 0x41, 0x0F, 0x97, 0xC7};
        static const uint8_t vda_cap_hevc_8k[18] = {0x45, 0x0F, 0xAF, 0xFE, 0x44, 0x8B, 0xA3, 0x04, 0xB3, 0x00, 0x00, 0x45, 0x39, 0xE7, 0x41, 0x0F, 0x97, 0xC7};
        uint8_t capPage[4096] {};
        std::memcpy(capPage + 0x100, vda_cap_max_dim_0, sizeof(vda_cap_max_dim_0));
        std::memcpy(capPage + 0x160, vda_cap_max_dim_1, sizeof(vda_cap_max_dim_1));
        std::memcpy(capPage + 0x1C0, vda_cap_max_dim_2, sizeof(vda_cap_max_dim_2));
        std::memcpy(capPage + 0x220, vda_cap_level_field, sizeof(vda_cap_level_field));
        std::memcpy(capPage + 0x280, vda_cap_max_dim_3, sizeof(vda_cap_max_dim_3));
        std::memcpy(capPage + 0x2E0, vda_cap_hevc_8k, sizeof(vda_cap_hevc_8k));
        const uint64_t capTag = PagePatchCache::makePageTag(0x7200, 0);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, capTag, capPage, sizeof(capPage), cache) == 6);
        assert(capPage[0x104] == 0x41 && capPage[0x105] == 0xBF && capPage[0x106] == 0x00 && capPage[0x107] == 0x10 && capPage[0x108] == 0x00 && capPage[0x109] == 0x00 && capPage[0x10A] == 0x90);
        assert(capPage[0x160] == 0x41 && capPage[0x161] == 0xBB && capPage[0x162] == 0x00 && capPage[0x163] == 0x10 && capPage[0x164] == 0x00 && capPage[0x165] == 0x00 && capPage[0x166] == 0x90);
        assert(capPage[0x1C0] == 0x41 && capPage[0x1C1] == 0xBB && capPage[0x1C2] == 0x00 && capPage[0x1C3] == 0x10 && capPage[0x1C4] == 0x00 && capPage[0x1C5] == 0x00 && capPage[0x1C6] == 0x90);
        assert(capPage[0x220] == 0x8B && capPage[0x221] == 0x83 && capPage[0x222] == 0x24 && capPage[0x223] == 0xB3 && capPage[0x224] == 0x00 && capPage[0x225] == 0x00);
        assert(capPage[0x284] == 0xB8 && capPage[0x285] == 0x00 && capPage[0x286] == 0x11 && capPage[0x287] == 0x00 && capPage[0x288] == 0x00 && capPage[0x289] == 0x90);
        assert(capPage[0x2E4] == 0x41 && capPage[0x2E5] == 0xBC && capPage[0x2E6] == 0x00 && capPage[0x2E7] == 0x00 && capPage[0x2E8] == 0x20 && capPage[0x2E9] == 0x02 && capPage[0x2EA] == 0x90);
    }

    // 6x Cb / 6x Cr HEVC slice delta -> 0 (Cr rule caps at max_hits=5)
    {
        static const uint8_t hevcSliceCb[13] = {0x80, 0x78, 0x30, 0x00, 0x74, 0x21, 0x41, 0x8B, 0xB7, 0x84, 0x07, 0x00, 0x00};
        static const uint8_t hevcSliceCr[7] = {0x41, 0x8B, 0xB7, 0x88, 0x07, 0x00, 0x00};
        uint8_t slicePage[4096] {};
        for (size_t i = 0; i < 6; ++i) {
            std::memcpy(slicePage + 0x100 + i * 0x20, hevcSliceCb, sizeof(hevcSliceCb));
            std::memcpy(slicePage + 0x400 + i * 0x20, hevcSliceCr, sizeof(hevcSliceCr));
        }
        const uint64_t sliceTag = PagePatchCache::makePageTag(0x7300, 0);
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, sliceTag, slicePage, sizeof(slicePage), cache) == 11);
        for (size_t i = 0; i < 6; ++i) {
            assert(slicePage[0x100 + i * 0x20 + 6] == 0x31 && slicePage[0x100 + i * 0x20 + 7] == 0xF6);
        }
        for (size_t i = 0; i < 5; ++i) {
            assert(slicePage[0x400 + i * 0x20] == 0x31 && slicePage[0x400 + i * 0x20 + 1] == 0xF6);
        }
        assert(slicePage[0x400 + 5 * 0x20] == 0x41 && slicePage[0x400 + 5 * 0x20 + 1] == 0x8B);
    }
}

void testVcn1CapabilityAndGvaRules() {
    PagePatchCache cache;
    cache.clear();
    DisplayPatches patches;
    Config cfg {};
    Vcn1PatchParams vcn1Params {};
    vcn1Params.decodeEnabled     = true;
    vcn1Params.encodeEnabled     = true;
    vcn1Params.avcEncodeEnabled  = true;
    vcn1Params.hevcEncodeEnabled = true;
    patches.reset(computeUserPatchFlags(cfg), 25u, {}, {}, vcn1Params);
    testVdaMac26ExtraPages(patches, cache);

    const uint8_t gvaFlow13[] = {
        0x41, 0x83, 0xFF, 0x0B, 0x40, 0x0F, 0x94, 0xC6, 0x41, 0x83, 0xFF, 0x02,
    };
    const uint8_t gvaGate[] = {
        0x41, 0x83, 0xFF, 0x0E, 0x0F, 0x94, 0xC1, 0x44, 0x84, 0xEE, 0x0F, 0x85,
        0xA2, 0x00, 0x00, 0x00, 0x84, 0xC0, 0x0F, 0x85, 0x9A, 0x00, 0x00, 0x00,
        0x22, 0x95, 0xCF, 0xFE, 0xFF, 0xFF, 0x0F, 0x85, 0x8E, 0x00, 0x00, 0x00,
    };
    uint8_t p[4096] {};
    std::memcpy(p + 0x100, gvaFlow13, sizeof(gvaFlow13));
    std::memcpy(p + 0x120, gvaGate, sizeof(gvaGate));
    assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x8650, 0), p,
                                    sizeof(p), cache) == 2);
    assert(p[0x100 + 3] == 0x0D);
    assert(p[0x120 + 7] == 0x40 && p[0x120 + 8] == 0x84 && p[0x120 + 9] == 0xF6);
    assert(p[0x120 + 16] == 0x84 && p[0x120 + 17] == 0xC0);
    assert((patches.debugRuleState("vda-cap-max-dim-0") & 0xFFU) == 1U);
    assert((patches.debugRuleState("vda-cap-max-dim-0") & 0x100U) != 0U);
    assert((patches.debugRuleState("vda-enc-hevc-slice-delta-cb") & 0xFFU) > 0U);
    assert((patches.debugRuleState("gva-flow13-compare") & 0xFFU) == 1U);
    assert((patches.debugRuleState("gva-force-flow13-accel") & 0xFFU) == 1U);
}

void testVcn1DecodeAndEncodeGates() {
    static const uint8_t gpcomData0[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x56, 0x53, 0x89, 0xF3, 0x49, 0x89, 0xFE,
                                       0x48, 0x8B, 0x07, 0xBE, 0x04, 0x05, 0x00, 0x00, 0xFF, 0x50, 0x20};
    static const uint8_t engineStart[] = {0x55, 0x48, 0x89, 0xE5, 0x53, 0x50, 0x48, 0x89, 0xFB, 0x48,
                                         0x8B, 0x07, 0xBE, 0x06, 0x05, 0x00, 0x00, 0xFF, 0x50, 0x20};
    static const uint8_t enc_pkt_noop_input_format[28] = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x8D, 0x8F, 0x88, 0x05, 0x00, 0x00, 0xBE, 0x0C, 0x00, 0x00, 0x00, 0xBA, 0x1C, 0x00, 0x00, 0x00, 0x5D, 0xE9, 0x89, 0x59, 0xFF, 0xFF, 0x90};
    static const uint8_t enc_pkt_noop_output_format[28] = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x8D, 0x8F, 0xA4, 0x05, 0x00, 0x00, 0xBE, 0x0D, 0x00, 0x00, 0x00, 0xBA, 0x10, 0x00, 0x00, 0x00, 0x5D, 0xE9, 0x6D, 0x59, 0xFF, 0xFF, 0x90};
    static const uint8_t enc_pkt_noop_efc[76] = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x83, 0xEC, 0x30, 0xC5, 0xF8, 0x57, 0xC0, 0x4C, 0x8D, 0x45, 0xD8, 0xC4, 0xC1, 0x7C, 0x11, 0x40, 0x08, 0x48, 0x8D, 0x8F, 0xB4, 0x05, 0x00, 0x00, 0x49, 0xC7, 0x00, 0x01, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x46, 0x58, 0x49, 0x89, 0x40, 0x18, 0x41, 0xC7, 0x40, 0x14, 0x01, 0x00, 0x00, 0x00, 0xBE, 0x0E, 0x00, 0x00, 0x00, 0xBA, 0x10, 0x00, 0x00, 0x00, 0xC5, 0xF8, 0x77, 0xE8, 0x84, 0x59, 0xFF, 0xFF, 0x48, 0x83, 0xC4, 0x30, 0x5D, 0xC3};
    static const uint8_t enc_pkt_slice_header[27] = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x8D, 0x8F, 0xDC, 0x00, 0x00, 0x00, 0xBE, 0x0B, 0x00, 0x00, 0x00, 0xBA, 0xC0, 0x00, 0x00, 0x00, 0x5D, 0xE9, 0xA5, 0x59, 0xFF, 0xFF};
    static const uint8_t enc_pkt_intra_refresh[27] = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x8D, 0x8F, 0xC8, 0x01, 0x00, 0x00, 0xBE, 0x10, 0x00, 0x00, 0x00, 0xBA, 0x0C, 0x00, 0x00, 0x00, 0x5D, 0xE9, 0x05, 0x59, 0xFF, 0xFF};
    static const uint8_t enc_pkt_context_buffer[40] = {0x48, 0x8D, 0x8F, 0xD4, 0x01, 0x00, 0x00, 0x49, 0xC7, 0x00, 0x01, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x46, 0x28, 0x49, 0x89, 0x40, 0x18, 0x41, 0xC7, 0x40, 0x14, 0x01, 0x00, 0x00, 0x00, 0xBE, 0x11, 0x00, 0x00, 0x00, 0xBA, 0x58, 0x02, 0x00, 0x00};
    static const uint8_t enc_pkt_feedback_buffer[70] = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x83, 0xEC, 0x30, 0xC5, 0xF8, 0x57, 0xC0, 0x4C, 0x8D, 0x45, 0xD8, 0xC4, 0xC1, 0x7C, 0x11, 0x40, 0x08, 0x48, 0x8D, 0x8F, 0x40, 0x04, 0x00, 0x00, 0x48, 0xB8, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x49, 0x89, 0x00, 0x48, 0x8B, 0x46, 0x40, 0x49, 0x89, 0x40, 0x18, 0xBE, 0x15, 0x00, 0x00, 0x00, 0xBA, 0x14, 0x00, 0x00, 0x00, 0xC5, 0xF8, 0x77, 0xE8, 0x62, 0x58, 0xFF, 0xFF, 0x48, 0x83};
    static const uint8_t enc_pkt_bitstream_buffer[70] = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x83, 0xEC, 0x30, 0xC5, 0xF8, 0x57, 0xC0, 0x4C, 0x8D, 0x45, 0xD8, 0xC4, 0xC1, 0x7C, 0x11, 0x40, 0x08, 0x48, 0x8D, 0x8F, 0x2C, 0x04, 0x00, 0x00, 0x48, 0xB8, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x49, 0x89, 0x00, 0x48, 0x8B, 0x46, 0x38, 0x49, 0x89, 0x40, 0x18, 0xBE, 0x12, 0x00, 0x00, 0x00, 0xBA, 0x14, 0x00, 0x00, 0x00, 0xC5, 0xF8, 0x77, 0xE8, 0xFC, 0x57, 0xFF, 0xFF, 0x48, 0x83};
    static const uint8_t enc_pkt_encode[29] = {0x48, 0x8D, 0x8F, 0x9C, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x46, 0x30, 0x4C, 0x8D, 0x45, 0xD8, 0x49, 0x89, 0x40, 0x18, 0xBE, 0x0F, 0x00, 0x00, 0x00, 0xBA, 0x2C, 0x00, 0x00, 0x00};
    static const uint8_t enc_hevc_skip_hw_inst[24] = {0x41, 0x80, 0x7E, 0x1A, 0x01, 0x75, 0x1C, 0x48, 0x8D, 0x8B, 0xD4, 0x08, 0x00, 0x00, 0x48, 0x89, 0xDF, 0xBE, 0x01, 0x00, 0x10, 0x10, 0xBA, 0x88};
    static const uint8_t enc_hevc_buildgen_misc_size[32] = {0x41, 0x80, 0x7E, 0x10, 0x01, 0x75, 0x1C, 0x48, 0x8D, 0x8B, 0xB8, 0x08, 0x00, 0x00, 0x48, 0x89, 0xDF, 0xBE, 0x03, 0x00, 0x10, 0x00, 0xBA, 0x1C, 0x00, 0x00, 0x00, 0xE8, 0x57, 0x4F, 0xFF, 0xFF};
    static const uint8_t enc_hevc_deblock_size[28] = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x8D, 0x8F, 0xB8, 0x08, 0x00, 0x00, 0xBE, 0x03, 0x00, 0x10, 0x00, 0xBA, 0x1C, 0x00, 0x00, 0x00, 0x5D, 0xE9, 0x49, 0x4D, 0xFF, 0xFF, 0x90};
    static const uint8_t enc_hevc_noop_hw_inst[28] = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x8D, 0x8F, 0xD4, 0x08, 0x00, 0x00, 0xBE, 0x01, 0x00, 0x10, 0x10, 0xBA, 0x88, 0x00, 0x00, 0x00, 0x5D, 0xE9, 0x65, 0x4D, 0xFF, 0xFF, 0x90};
    static const uint8_t enc_avc_skip_hw_inst[27] = {0x41,0x80,0x7E,0x19,0x01,0x75,0x1C,0x48,0x8D,0x8B,0x48,0x08,0x00,0x00,0x48,0x89,0xDF,0xBE,0x01,0x00,0x20,0x10,0xBA,0x48,0x00,0x00,0x00};
    static const uint8_t enc_avc_noop_hw_inst[23] = {0x55,0x48,0x89,0xE5,0x48,0x8D,0x8F,0x48,0x08,0x00,0x00,0xBE,0x01,0x00,0x20,0x10,0xBA,0x48,0x00,0x00,0x00,0x5D,0xE9};
    static const uint8_t enc_pkt_qp_map[79] = {0x55,0x48,0x89,0xE5,0x48,0x83,0xEC,0x40,0x48,0x8D,0x4D,0xF4,0x48,0xC7,0x41,0x04,0x00,0x00,0x00,0x00,0xC5,0xF8,0x57,0xC0,0x4C,0x8D,0x45,0xC8,0xC4,0xC1,0x7C,0x11,0x40,0x08,0xC7,0x01,0x02,0x00,0x00,0x00,0x48,0xB8,0x02,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x49,0x89,0x00,0x48,0x8B,0x46,0x60,0x49,0x89,0x40,0x18,0x41,0xC7,0x40,0x14,0x01,0x00,0x00,0x00,0xBE,0x14,0x00,0x00,0x00,0xBA,0x0C,0x00,0x00,0x00};
    static const uint8_t enc_qp_map_delta[32] = {0x31,0xC0,0x41,0x0F,0xB6,0x0C,0x04,0x41,0x89,0x0C,0x86,0x48,0xFF,0xC0,0x49,0x39,0xC5,0x75,0xEF,0x48,0x8B,0x3B,0x4C,0x89,0xF6,0x4C,0x89,0xFA,0xE8,0x9F,0xFD,0x03};
    static const uint8_t enc_qp_sliceqp_hook[16] = {0x48,0x8B,0x46,0x20,0x48,0x8B,0x80,0x28,0x03,0x00,0x00,0x48,0x85,0xC9,0x0F,0x84};
    Config cfg {};
    const auto flags = computeUserPatchFlags(cfg);
    auto buildEncPage = [&](uint8_t* page) {
        size_t cursor = 0x20;
        std::memcpy(page + cursor, enc_pkt_noop_input_format, sizeof(enc_pkt_noop_input_format));
        cursor += sizeof(enc_pkt_noop_input_format) + 0x10;
        std::memcpy(page + cursor, enc_pkt_noop_output_format, sizeof(enc_pkt_noop_output_format));
        cursor += sizeof(enc_pkt_noop_output_format) + 0x10;
        std::memcpy(page + cursor, enc_pkt_noop_efc, sizeof(enc_pkt_noop_efc));
        cursor += sizeof(enc_pkt_noop_efc) + 0x10;
        std::memcpy(page + cursor, enc_pkt_slice_header, sizeof(enc_pkt_slice_header));
        cursor += sizeof(enc_pkt_slice_header) + 0x10;
        std::memcpy(page + cursor, enc_pkt_intra_refresh, sizeof(enc_pkt_intra_refresh));
        cursor += sizeof(enc_pkt_intra_refresh) + 0x10;
        std::memcpy(page + cursor, enc_pkt_context_buffer, sizeof(enc_pkt_context_buffer));
        cursor += sizeof(enc_pkt_context_buffer) + 0x10;
        std::memcpy(page + cursor, enc_pkt_feedback_buffer, sizeof(enc_pkt_feedback_buffer));
        cursor += sizeof(enc_pkt_feedback_buffer) + 0x10;
        std::memcpy(page + cursor, enc_pkt_bitstream_buffer, sizeof(enc_pkt_bitstream_buffer));
        cursor += sizeof(enc_pkt_bitstream_buffer) + 0x10;
        std::memcpy(page + cursor, enc_pkt_encode, sizeof(enc_pkt_encode));
        cursor += sizeof(enc_pkt_encode) + 0x10;
        std::memcpy(page + cursor, enc_hevc_skip_hw_inst, sizeof(enc_hevc_skip_hw_inst));
        cursor += sizeof(enc_hevc_skip_hw_inst) + 0x10;
        std::memcpy(page + cursor, enc_hevc_buildgen_misc_size, sizeof(enc_hevc_buildgen_misc_size));
        cursor += sizeof(enc_hevc_buildgen_misc_size) + 0x10;
        std::memcpy(page + cursor, enc_hevc_deblock_size, sizeof(enc_hevc_deblock_size));
        cursor += sizeof(enc_hevc_deblock_size) + 0x10;
        std::memcpy(page + cursor, enc_hevc_noop_hw_inst, sizeof(enc_hevc_noop_hw_inst));
        cursor += sizeof(enc_hevc_noop_hw_inst) + 0x10;
        std::memcpy(page + cursor, enc_avc_skip_hw_inst, sizeof(enc_avc_skip_hw_inst));
        cursor += sizeof(enc_avc_skip_hw_inst) + 0x10;
        std::memcpy(page + cursor, enc_avc_noop_hw_inst, sizeof(enc_avc_noop_hw_inst));
        cursor += sizeof(enc_avc_noop_hw_inst) + 0x10;
        std::memcpy(page + cursor, enc_pkt_qp_map, sizeof(enc_pkt_qp_map));
        cursor += sizeof(enc_pkt_qp_map) + 0x10;
    };

    auto buildEncExtraPages = [&](uint8_t* p470, uint8_t* p960) {
        memset(p470, 0, 4096);
        memset(p960, 0, 8192);
        std::memcpy(p470 + 0x40, enc_qp_map_delta, sizeof(enc_qp_map_delta));
        std::memcpy(p470 + 0x120, enc_qp_sliceqp_hook, sizeof(enc_qp_sliceqp_hook));
        const uint8_t caveSig[64] = {0x00,0x00,0x39,0x7D,0x3A,0x7C,0x6C,0x7B,0x40,0x01,0xE6,0x00,0x97,0x00,0x68,0x00};
        std::memcpy(p960 + 3000, caveSig, sizeof(caveSig));
    };
    auto scanEncExtraPages = [&](DisplayPatches& dp, PagePatchCache& c, uint64_t seed) -> uint32_t {
        uint8_t p470[4096], p960[8192];
        buildEncExtraPages(p470, p960);
        uint32_t n = 0;
        n += dp.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(seed, 0x10B47000),
                                 p470, sizeof(p470), c, 0, 0x10B47000);
        n += dp.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(seed, 0x10B96000),
                                 p960, sizeof(p960), c, 0, 0x10B96000);
        return n;
    };

    // Default (no -tavcn1): VCN1 decode and encode rules stay disabled and leave code untouched.
    {
        PagePatchCache cacheOff;
        cacheOff.clear();
        DisplayPatches off;
        off.reset(flags, 25u);
        uint8_t page[4096] {};
        std::memcpy(page + 0x480, gpcomData0, sizeof(gpcomData0));
        std::memcpy(page + 0x500, engineStart, sizeof(engineStart));
        buildEncPage(page);
        const uint64_t tag = PagePatchCache::makePageTag(0x9500, 0);
        assert(off.scanAndPatchPage(PatchTargetKind::SharedCache, tag, page, sizeof(page), cacheOff, 0, 0x10B4B000) == 0);
        assert(page[0x480 + 16] == 0x04 && page[0x500 + 13] == 0x06);
        assert(!off.vcn1EncoderPatchesReady(false));
    }

    // -tavcn1 only: decode remap rules fire; encoder rules stay disabled.
    {
        PagePatchCache cacheDec;
        cacheDec.clear();
        DisplayPatches dec;
        Vcn1PatchParams vcn1Params {};
        vcn1Params.decodeEnabled = true;
        dec.reset(flags, 25u, {}, {}, vcn1Params);
        uint8_t page[4096] {};
        std::memcpy(page + 0x480, gpcomData0, sizeof(gpcomData0));
        std::memcpy(page + 0x500, engineStart, sizeof(engineStart));
        std::memcpy(page + 0x600, gpcomData0, sizeof(gpcomData0));
        buildEncPage(page);
        const uint64_t tag = PagePatchCache::makePageTag(0x9501, 0);
        assert(dec.scanAndPatchPage(PatchTargetKind::SharedCache, tag, page, sizeof(page), cacheDec, 0, 0x10B4B000) == 3);
        assert(page[0x480 + 16] == 0xC4 && page[0x480 + 17] == 0x81 && page[0x500 + 13] == 0xC6 && page[0x600 + 16] == 0xC4);
        assert(page[0x20] == 0x55); // encoder rules disabled

        // Already-patched page (persisted dyld shared cache): idempotent re-apply still counts
        // the 3 decode remap sites without touching memory.
        PagePatchCache cacheDecRe;
        cacheDecRe.clear();
        DisplayPatches decRe;
        decRe.reset(flags, 25u, {}, {}, vcn1Params);
        assert(decRe.scanAndPatchPage(PatchTargetKind::SharedCache, tag, page, sizeof(page), cacheDecRe, 0,
                                      0x10B4B000) == 3);
        assert(page[0x480 + 16] == 0xC4 && page[0x500 + 13] == 0xC6 && page[0x600 + 16] == 0xC4);
    }

    // -tavcn1 + encoder flags: encoder rules require the exact AMDRadeonVADriver2 page offset.
    {
        PagePatchCache cacheEnc;
        cacheEnc.clear();
        DisplayPatches enc;
        Vcn1PatchParams encParams {};
        encParams.decodeEnabled = true;
        encParams.encodeEnabled = true;
        encParams.hevcEncodeEnabled = true;
        enc.reset(flags, 25u, {}, {}, encParams);
        uint8_t wrongPage[4096] {};
        uint8_t encPage[4096] {};
        buildEncPage(wrongPage);
        buildEncPage(encPage);
        // Wrong file page offset: no encoder rule may fire.
        const uint64_t wrongTag = PagePatchCache::makePageTag(0x9600, 0x10B4A000);
        assert(enc.scanAndPatchPage(PatchTargetKind::SharedCache, wrongTag, wrongPage, sizeof(wrongPage), cacheEnc, 0, 0x10B4A000) == 0);
        assert(!enc.vcn1EncoderPatchesReady(false));
        // Exact page offset: all 13 encoder rules fire (9 shared + 4 HEVC).
        const uint64_t encTag = PagePatchCache::makePageTag(0x9601, 0x10B4B000);
        assert(enc.scanAndPatchPage(PatchTargetKind::SharedCache, encTag, encPage, sizeof(encPage), cacheEnc, 0, 0x10B4B000) == 16);
        assert(scanEncExtraPages(enc, cacheEnc, 0x9610) >= 4);
        uint32_t applied = 0, total = 0;
        enc.vcn1EncoderRuleStats(false, applied, total);
        assert(total == 16 && applied == 16);
        enc.vcn1EncoderRuleStats(true, applied, total);
        assert(total == 22 && applied == 20); // 20 cmd-page rules + 2 HEVC PPS rules (page 0x10B27000)
        assert(enc.vcn1EncoderPatchesReady(false) && !enc.vcn1EncoderPatchesReady(true));
        // HEVC PPS page (0x10B27000): both PPS rules fire -> 15/15, gate ready.
        static const uint8_t ppsNoFlag[15]   = {0x49, 0x8B, 0x7F, 0x10, 0x41, 0x0F, 0xB6, 0x74, 0x24, 0x22, 0xBA, 0x01, 0x00, 0x00, 0x00};
        static const uint8_t ppsSkipDepth[18] = {0x41, 0x80, 0x7C, 0x24, 0x22, 0x00, 0x74, 0x0E, 0x49, 0x8B, 0x7F, 0x10, 0x41, 0x8B, 0x74, 0x24, 0x24};
        uint8_t ppsPage[4096] {};
        std::memcpy(ppsPage + 0x100, ppsNoFlag, sizeof(ppsNoFlag));
        std::memcpy(ppsPage + 0x200, ppsSkipDepth, sizeof(ppsSkipDepth));
        const uint64_t ppsTag = PagePatchCache::makePageTag(0x9602, 0x10B27000);
        assert(enc.scanAndPatchPage(PatchTargetKind::SharedCache, ppsTag, ppsPage, sizeof(ppsPage), cacheEnc, 0, 0x10B27000) == 2);
        assert(ppsPage[0x100 + 4] == 0x31 && ppsPage[0x100 + 5] == 0xF6 && ppsPage[0x100 + 9] == 0x90);
        assert(ppsPage[0x200 + 6] == 0xEB && ppsPage[0x200 + 7] == 0x0E);
        enc.vcn1EncoderRuleStats(true, applied, total);
        assert(total == 22 && applied == 22);
        assert(enc.vcn1EncoderPatchesReady(true));
        // Noop input-format -> ret 0; packet sizes rewritten for VCN1.
        assert(encPage[0x20] == 0x31 && encPage[0x20 + 1] == 0xC0 && encPage[0x20 + 2] == 0xC3);

        // Already-patched encoder page (previous boot persisted the patches into the dyld shared
        // cache): the original signatures are gone, so the post-patch form must count as applied
        // and satisfy the encoder gate again without re-writing any bytes.
        PagePatchCache cacheEncRe;
        cacheEncRe.clear();
        DisplayPatches encRe;
        encRe.reset(flags, 25u, {}, {}, encParams);
        assert(!encRe.vcn1EncoderPatchesReady(false));
        assert(encRe.scanAndPatchPage(PatchTargetKind::SharedCache, wrongTag, encPage, sizeof(encPage), cacheEncRe, 0,
                                      0x10B4A000) == 0);
        assert(!encRe.vcn1EncoderPatchesReady(false) && !encRe.vcn1EncoderPatchesReady(true));
        assert(encRe.scanAndPatchPage(PatchTargetKind::SharedCache, encTag, encPage, sizeof(encPage), cacheEncRe, 0,
                                      0x10B4B000) == 16);
        assert(scanEncExtraPages(encRe, cacheEncRe, 0x9611) >= 4);
        encRe.vcn1EncoderRuleStats(false, applied, total);
        assert(total == 16 && applied == 16);
        encRe.vcn1EncoderRuleStats(true, applied, total);
        assert(total == 22 && applied == 20);
        assert(encRe.vcn1EncoderPatchesReady(false) && !encRe.vcn1EncoderPatchesReady(true));
        // Pre-patched PPS page (idempotent replay form): counted as applied, gate ready.
        static const uint8_t ppsNoFlagPatched[15]    = {0x49, 0x8B, 0x7F, 0x10, 0x31, 0xF6, 0x90, 0x90, 0x90, 0x90, 0xBA, 0x01, 0x00, 0x00, 0x00};
        static const uint8_t ppsSkipDepthPatched[18] = {0x41, 0x80, 0x7C, 0x24, 0x22, 0x00, 0xEB, 0x0E, 0x49, 0x8B, 0x7F, 0x10, 0x41, 0x8B, 0x74, 0x24, 0x24};
        uint8_t ppsPageRe[4096] {};
        std::memcpy(ppsPageRe + 0x100, ppsNoFlagPatched, sizeof(ppsNoFlagPatched));
        std::memcpy(ppsPageRe + 0x200, ppsSkipDepthPatched, sizeof(ppsSkipDepthPatched));
        const uint64_t ppsTagRe = PagePatchCache::makePageTag(0x9603, 0x10B27000);
        assert(encRe.scanAndPatchPage(PatchTargetKind::SharedCache, ppsTagRe, ppsPageRe, sizeof(ppsPageRe), cacheEncRe, 0, 0x10B27000) == 2);
        encRe.vcn1EncoderRuleStats(true, applied, total);
        assert(total == 22 && applied == 22);
        assert(encRe.vcn1EncoderPatchesReady(false) && encRe.vcn1EncoderPatchesReady(true));
        assert(encPage[0x20] == 0x31 && encPage[0x20 + 1] == 0xC0 && encPage[0x20 + 2] == 0xC3);
        // Re-scanning the same patched page must not double count (maxHits already reached).
        assert(encRe.scanAndPatchPage(PatchTargetKind::SharedCache, encTag, encPage, sizeof(encPage), cacheEncRe, 0,
                                      0x10B4B000) == 0);
    }

    // -tavcn1 + -tavcn1avcenc only: HEVC-specific rules stay disabled (AVC encoder needs 9 rules).
    {
        PagePatchCache cacheAvc;
        cacheAvc.clear();
        DisplayPatches avc;
        Vcn1PatchParams avcParams {};
        avcParams.decodeEnabled = true;
        avcParams.encodeEnabled = true;
        avc.reset(flags, 25u, {}, {}, avcParams);
        uint8_t avcPage[4096] {};
        buildEncPage(avcPage);
        const uint64_t avcTag = PagePatchCache::makePageTag(0x9700, 0x10B4B000);
        assert(avc.scanAndPatchPage(PatchTargetKind::SharedCache, avcTag, avcPage, sizeof(avcPage), cacheAvc, 0, 0x10B4B000) == 12);
        assert(scanEncExtraPages(avc, cacheAvc, 0x9612) >= 4);
        uint32_t applied = 0, total = 0;
        avc.vcn1EncoderRuleStats(false, applied, total);
        assert(total == 16 && applied == 16 && avc.vcn1EncoderPatchesReady(false));
        avc.vcn1EncoderRuleStats(true, applied, total);
        // HEVC-gated rules are not enabled for AVC-only opt-in.
        assert(total == 16 && applied == 16);
    }

    // VCN1 rate-control stub (addPacket hook + RC cave) isolation matrix:
    //   VCN 2.x machine / VCN1 decode only / VCN1 HEVC encode only  -> all 11 rules disabled
    //   VCN1 AVC encode (-tavcn1 + -tavcn1avcenc)                   -> all 11 rules enabled, never
    //                                                                  counted by vcn1EncoderRuleStats
    {
        const char* rcLabels[] = {"vda-probe-pkt-hook", "vda-probe-pkt-stub-1", "vda-probe-pkt-stub-4",
                                  "vda-rc-probe-logger", "vda-rc-probe-path", "vda-rc24-code-1", "vda-rc24-code-4"};
        const uint8_t hookPat[] = {0x55,0x48,0x89,0xE5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x50,0x49,0x89};
        auto assertRcInert = [&](const Vcn1PatchParams& p, uint64_t seed, bool checkCave) {
            PagePatchCache c;
            c.clear();
            DisplayPatches dp;
            dp.reset(flags, 25u, {}, {}, p);
            for (const char* lbl : rcLabels) {
                assert(dp.debugRuleState(lbl) == 0);
            }
            uint8_t hp[4096] {};
            std::memcpy(hp + 0x100, hookPat, sizeof(hookPat));
            assert(dp.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(seed, 0), hp,
                                       sizeof(hp), c, 0, 280231936) == 0);
            assert(hp[0x100] == 0x55 && hp[0x106] == 0x41);
            if (checkCave) {
                const uint8_t caveSig[64] = {0x00,0x00,0x39,0x7D,0x3A,0x7C,0x6C,0x7B,0x40,0x01,0xE6,0x00,0x97,0x00,0x68,0x00};
                uint8_t cave[8192] {};
                std::memcpy(cave + 3000, caveSig, sizeof(caveSig));
                assert(dp.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(seed, 280584192),
                                           cave, sizeof(cave), c, 0, 280584192) == 0);
                assert(cave[3000 + 22] == 0x00);
            }
            uint32_t a = 0, tot = 0;
            dp.vcn1EncoderRuleStats(false, a, tot);
            assert(tot <= 16);
        };
        Vcn1PatchParams vcn2 {};                                  // VCN 2.x APU, default
        assertRcInert(vcn2, 0x9720, true);
        Vcn1PatchParams decOnly {}; decOnly.decodeEnabled = true; // -tavcn1 decode only
        assertRcInert(decOnly, 0x9721, true);
        Vcn1PatchParams hevcEnc {};                               // -tavcn1 -tavcn1hevcenc
        hevcEnc.decodeEnabled = true;
        hevcEnc.encodeEnabled = true;
        hevcEnc.hevcEncodeEnabled = true;
        assertRcInert(hevcEnc, 0x9722, false); // cave page may hit non-RC VCN1 encoder rules

        Vcn1PatchParams avcEnc {};                                // -tavcn1 -tavcn1avcenc
        avcEnc.decodeEnabled = true;
        avcEnc.encodeEnabled = true;
        avcEnc.avcEncodeEnabled = true;
        PagePatchCache c;
        c.clear();
        DisplayPatches dp;
        dp.reset(flags, 25u, {}, {}, avcEnc);
        for (const char* lbl : rcLabels) {
            const uint32_t st = dp.debugRuleState(lbl);
            assert(st != 0xFFFFu && (st & 0x100u) != 0u && (st & 0xFFu) == 0u);
        }
        uint8_t hp[4096] {};
        std::memcpy(hp + 0x100, hookPat, sizeof(hookPat));
        assert(dp.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x9723, 0), hp,
                                   sizeof(hp), c, 0, 280231936) == 1);
        assert(hp[0x100] == 0xE9 && hp[0x101] == 0xDF && hp[0x102] == 0x62 && hp[0x103] == 0x05);
        const uint8_t caveSig[64] = {0x00,0x00,0x39,0x7D,0x3A,0x7C,0x6C,0x7B,0x40,0x01,0xE6,0x00,0x97,0x00,0x68,0x00};
        uint8_t cave[8192] {};
        std::memcpy(cave + 3000, caveSig, sizeof(caveSig));
        uint8_t caveBefore[8192] {};
        std::memcpy(caveBefore, cave, sizeof(cave));
        assert(dp.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x9723, 280584192),
                                   cave, sizeof(cave), c, 0, 280584192) >= 1);
        assert(std::memcmp(cave, caveBefore, sizeof(cave)) != 0);
        assert((dp.debugRuleState("vda-probe-pkt-hook") & 0xFFu) == 1u);
        assert((dp.debugRuleState("vda-probe-pkt-stub-1") & 0xFFu) == 1u);
        assert((dp.debugRuleState("vda-rc24-code-1") & 0xFFu) == 1u);
        uint32_t a = 0, tot = 0;
        dp.vcn1EncoderRuleStats(false, a, tot);
        assert(tot == 16); // RC stub rules are excluded from the required encoder rule gate (16, not 27)
        dp.vcn1EncoderRuleStats(true, a, tot);
        assert(tot == 16);

        // Regression (0.7.6): shared-cache page eviction must re-apply the 5 long
        // cave patches (>112 bytes: vda-rc-probe-logger 142B + vda-rc24-code-1..4 255B).
        PagePatchCache caveCache;
        caveCache.clear();
        DisplayPatches caveDp;
        caveDp.reset(flags, 25u, {}, {}, avcEnc);
        uint8_t cave4k[4096] {};
        std::memcpy(cave4k + 0x740, caveSig, sizeof(caveSig));
        const uint64_t cave4kTag = PagePatchCache::makePageTag(0x9724, 280584192);
        assert(caveDp.scanAndPatchPage(PatchTargetKind::SharedCache, cave4kTag, cave4k, sizeof(cave4k),
                                       caveCache, 0, 280584192) == 12);
        uint8_t cavePatched[4096];
        std::memcpy(cavePatched, cave4k, sizeof(cavePatched));
        assert(cavePatched[0x780] == 0x48); // vda-rc-probe-logger
        assert(cavePatched[0x900] == 0x50); // vda-rc24-code-1
        uint8_t caveRefault[4096] {};
        std::memcpy(caveRefault + 0x740, caveSig, sizeof(caveSig));
        assert(caveCache.reapplyCachedSite(cave4kTag, caveRefault, sizeof(caveRefault), 0, 280584192));
        assert(std::memcmp(caveRefault, cavePatched, sizeof(cavePatched)) == 0);
    }

    testVcn1CapabilityAndGvaRules();
}


void testVdaRcCavePages(DisplayPatches& patches, PagePatchCache& cache) {
    {
        const uint8_t hookPat[] = {0x55,0x48,0x89,0xE5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x50,0x49,0x89};
        uint8_t p[4096] {};
        std::memcpy(p + 0x100, hookPat, sizeof(hookPat));
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x9700, 0), p,
                                        sizeof(p), cache, 0x9700, 280231936) >= 1);
    }
    {
        const uint8_t caveSig[64] = {
            0x00,0x00,0x39,0x7D,0x3A,0x7C,0x6C,0x7B,0x40,0x01,0xE6,0x00,0x97,0x00,0x68,0x00
        };
        uint8_t cave[8192] {};
        std::memcpy(cave + 3000, caveSig, sizeof(caveSig));
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x9700, 280584192), cave,
                                        sizeof(cave), cache, 0x9700, 280584192) >= 1);
    }
}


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
        assert(patches.totalHits() == (darwin >= 23u ? 44 : 38));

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
        // VCN1 AVC rate-control stub rules must stay inert without -tavcn1 + -tavcn1avcenc:
        // on a VCN 2.x APU (default configuration) the addPacket hook page and the cave page
        // must not be touched at all.
        {
            const uint8_t hookPat[] = {0x55,0x48,0x89,0xE5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x50,0x49,0x89};
            uint8_t hp[4096] {};
            std::memcpy(hp + 0x100, hookPat, sizeof(hookPat));
            assert(patches.debugRuleState("vda-probe-pkt-hook") == 0);
            assert(patches.debugRuleState("vda-probe-pkt-stub-1") == 0);
            assert(patches.debugRuleState("vda-probe-pkt-stub-4") == 0);
            assert(patches.debugRuleState("vda-rc-probe-logger") == 0);
            assert(patches.debugRuleState("vda-rc-probe-path") == 0);
            assert(patches.debugRuleState("vda-rc24-code-1") == 0);
            assert(patches.debugRuleState("vda-rc24-code-4") == 0);
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x9710, 0), hp,
                                            sizeof(hp), cache, 0, 280231936) == 0);
            assert(hp[0x100] == 0x55 && hp[0x101] == 0x48 && hp[0x106] == 0x41);
            const uint8_t caveSig[64] = {0x00,0x00,0x39,0x7D,0x3A,0x7C,0x6C,0x7B,0x40,0x01,0xE6,0x00,0x97,0x00,0x68,0x00};
            uint8_t cave[8192] {};
            std::memcpy(cave + 3000, caveSig, sizeof(caveSig));
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x9710, 280584192),
                                            cave, sizeof(cave), cache, 0, 280584192) == 0);
            assert(cave[3000 + 22] == 0x00);
        }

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
        // VCN1-only capability / slice-delta / GVA flow rules must stay inert on a VCN 2.x APU.
        {
            static const uint8_t capProbe[18] = {0x45, 0x8B, 0x72, 0x24, 0x44, 0x8B, 0xBB, 0x14, 0xB3, 0x00, 0x00, 0x45, 0x39, 0xFE, 0x41, 0x0F, 0x97, 0xC4};
            uint8_t capPage[4096] {};
            std::memcpy(capPage + 0x100, capProbe, sizeof(capProbe));
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x7200, 0), capPage,
                                            sizeof(capPage), cache) == 0);
            assert(capPage[0x104] == 0x44 && capPage[0x105] == 0x8B);
        }
        {
            const uint8_t gvaFlow13[] = {
                0x41, 0x83, 0xFF, 0x0B, 0x40, 0x0F, 0x94, 0xC6, 0x41, 0x83, 0xFF, 0x02,
            };
            const uint8_t gvaGate[] = {
                0x41, 0x83, 0xFF, 0x0E, 0x0F, 0x94, 0xC1, 0x44, 0x84, 0xEE, 0x0F, 0x85,
                0xA2, 0x00, 0x00, 0x00, 0x84, 0xC0, 0x0F, 0x85, 0x9A, 0x00, 0x00, 0x00,
                0x22, 0x95, 0xCF, 0xFE, 0xFF, 0xFF, 0x0F, 0x85, 0x8E, 0x00, 0x00, 0x00,
            };
            uint8_t p[4096] {};
            std::memcpy(p + 0x100, gvaFlow13, sizeof(gvaFlow13));
            std::memcpy(p + 0x120, gvaGate, sizeof(gvaGate));
            assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache, PagePatchCache::makePageTag(0x8650, 0), p,
                                            sizeof(p), cache) == 0);
            assert(p[0x100 + 3] == 0x0B);
            assert(p[0x120 + 7] == 0x44 && p[0x120 + 8] == 0x84 && p[0x120 + 9] == 0xEE);
        }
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


    // 8. Persisted partial encoder state (real machine state after 0.7.5/0.7.6):
    //    Vcn3 getFeedbackSize + AVC ProcessEncodeStatus already carry the 0x30 patch while
    //    Vcn2 getFeedbackSize + HEVC ProcessEncodeStatus are still unpatched. A fresh boot must
    //    count the post-patch sites AND patch the remaining ones so the feedback rule reaches 2/2.
    {
        PagePatchCache cache;
        cache.clear();
        DisplayPatches patches;
        Config cfg {};
        patches.reset(computeUserPatchFlags(cfg), 25u);

        const uint8_t fbOrig[]    = {0x55, 0x48, 0x89, 0xE5, 0xB8, 0xA4, 0x00, 0x00, 0x00, 0x5D, 0xC3};
        const uint8_t fbPatched[] = {0x55, 0x48, 0x89, 0xE5, 0xB8, 0x30, 0x00, 0x00, 0x00, 0x5D, 0xC3};
        uint8_t vcn3Page[4096] {};
        std::memcpy(vcn3Page + 0x100, fbPatched, sizeof(fbPatched));
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache,
                                        PagePatchCache::makePageTag(0xA100, 0x10B50000), vcn3Page,
                                        sizeof(vcn3Page), cache) == 1);
        assert(vcn3Page[0x105] == 0x30);
        uint8_t vcn2Page[4096] {};
        std::memcpy(vcn2Page + 0x100, fbOrig, sizeof(fbOrig));
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache,
                                        PagePatchCache::makePageTag(0xA200, 0x10B4B000), vcn2Page,
                                        sizeof(vcn2Page), cache) == 1);
        assert(vcn2Page[0x105] == 0x30);

        const uint8_t st14[] = {0x8B, 0x40, 0x08, 0x48, 0x69, 0xC0, 0xA4, 0x00, 0x00, 0x00, 0x4C, 0x8D,
                                0x3C, 0x02, 0x8B, 0x44, 0x02, 0x0C, 0x3D, 0x01, 0x00, 0x00, 0x10};
        uint8_t avcPage[4096] {};
        std::memcpy(avcPage + 0x100, st14, sizeof(st14));
        avcPage[0x100 + 6] = 0x30; // already patched
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache,
                                        PagePatchCache::makePageTag(0xA300, 0x10B4C000), avcPage,
                                        sizeof(avcPage), cache) == 1);
        uint8_t hevcPage[4096] {};
        std::memcpy(hevcPage + 0x100, st14, sizeof(st14));
        assert(patches.scanAndPatchPage(PatchTargetKind::SharedCache,
                                        PagePatchCache::makePageTag(0xA400, 0x10B4D000), hevcPage,
                                        sizeof(hevcPage), cache) == 1);
        assert(hevcPage[0x100 + 6] == 0x30);
    }

    testVcn1DecodeAndEncodeGates();

    // Dynamic Specs/*.json parameter injection (readiness for future arch specs)
    {
        static const uint8_t kSePat[] = {0xC7, 0x07, 0xA0, 0x00, 0x00, 0x00, 0xC7, 0x47, 0x78, 0x04};
        static const uint8_t kSePch[] = {0x01};
        static const uint8_t kCs2Pat[] = {0xB8, 0xAA, 0xBB, 0xCC, 0xDD, 0xC3};
        static const uint8_t kCs2Pch[] = {0x03};
        static const PatchVariantSpec kSeVars[] = {
            {23U, 25U, kSePat, nullptr, sizeof(kSePat), 0U, 9U, kSePch, sizeof(kSePch)},
        };
        static const PatchVariantSpec kCs2Vars[] = {
            {22U, 25U, kCs2Pat, nullptr, sizeof(kCs2Pat), 0U, 1U, kCs2Pch, sizeof(kCs2Pch)},
        };
        static const PatchRuleSpec kDynSpecs[] = {
            {"dyn-se", PatchGroupKind::Metal, PatchTargetKind::SharedCache, PatchParamKind::ShaderEngines, 1U, 1U,
             kSeVars, 1U},
            {"dyn-cs2", PatchGroupKind::Metal, PatchTargetKind::SharedCache, PatchParamKind::AddrLibCs2, 1U, 1U,
             kCs2Vars, 1U},
        };

        Config cfg {};
        MetalTopologyParams customMetal {};
        customMetal.shaderEngines = 2U;
        customMetal.addrLibCs2    = 0x05U;

        // macOS 13 (Darwin 22): dyn-se gated out (min 23), dyn-cs2 receives injected 0x05
        {
            DisplayPatches dp;
            PagePatchCache cache;
            cache.clear();
            dp.resetFromSpecs(kDynSpecs, 2U, computeUserPatchFlags(cfg), 22U, customMetal);
            uint8_t page[4096] {};
            std::memcpy(page + 0x100, kSePat, sizeof(kSePat));
            std::memcpy(page + 0x200, kCs2Pat, sizeof(kCs2Pat));
            const uint64_t tag = PagePatchCache::makePageTag(0xD001, 0x1000);
            assert(dp.scanAndPatchPage(PatchTargetKind::SharedCache, tag, page, sizeof(page), cache) == 1U);
            assert(page[0x109] == 0x04U); // unchanged because Darwin 22 < 23
            assert(page[0x201] == 0x05U); // injected addrLibCs2 value
            assert(dp.allCompleted());
        }

        // macOS 15 (Darwin 24): both rules active and receive injected values
        {
            DisplayPatches dp;
            PagePatchCache cache;
            cache.clear();
            dp.resetFromSpecs(kDynSpecs, 2U, computeUserPatchFlags(cfg), 24U, customMetal);
            uint8_t page[4096] {};
            std::memcpy(page + 0x100, kSePat, sizeof(kSePat));
            std::memcpy(page + 0x200, kCs2Pat, sizeof(kCs2Pat));
            const uint64_t tag = PagePatchCache::makePageTag(0xD002, 0x2000);
            assert(dp.scanAndPatchPage(PatchTargetKind::SharedCache, tag, page, sizeof(page), cache) == 2U);
            assert(page[0x109] == 0x02U); // injected shaderEngines value
            assert(page[0x201] == 0x05U); // injected addrLibCs2 value
            assert(dp.allCompleted());
        }
    }

    std::printf("All TurboAPU DisplayPatches (macOS 13-26 Metal & GL Dual-Source) tests passed.\n");
    return 0;
}
