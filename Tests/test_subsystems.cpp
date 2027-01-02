//
//  test_subsystems.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/AudioDcn.hpp>
#include <Subsystems/Media/VcnMediaController.hpp>
#include <Subsystems/UserSpace/UserPatchEngine.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace TurboAPU;
using namespace TurboAPU::Subsystems::UserSpace;
using namespace TurboAPU::Subsystems::Media;
using namespace TurboAPU::VegaGfx9;

int main() {
    // 1. PagePatchCache eviction recovery + strict dyld_shared_cache filter + UserPatchFlags
    {
        PagePatchCache cache;
        cache.clear();
        const uint64_t tag = PagePatchCache::makePageTag(0xABCDEF00ULL, 0x3000ULL);
        assert(cache.findCachedSite(tag) == nullptr);

        const uint8_t patchBytes[] = {0x39, 0xC0, 0x90};
        assert(cache.recordCachedSite(tag, 0x40, patchBytes, sizeof(patchBytes)));
        cache.setDiscoveryCompleted(true);
        assert(cache.isDiscoveryCompleted());

        // Simulate XNU evicting the 4KB page and re-faulting clean zeros from disk:
        // reapplyCachedSite must still restore the patch in O(1) even after discoveryCompleted!
        uint8_t refaultedPage[4096] {};
        assert(cache.reapplyCachedSite(tag, refaultedPage, sizeof(refaultedPage)));
        assert(refaultedPage[0x40] == 0x39 && refaultedPage[0x41] == 0xC0 && refaultedPage[0x42] == 0x90);
        assert(cache.reappliedCount() == 1);

        // Adjacent even/odd pages (e.g. 0x10C54000 vs 0x10C55000) must never collide!
        constexpr uint64_t kAdjVnode = 0xDEADBEEFULL;
        constexpr uint64_t kPageEven = 0x10C54000ULL;
        constexpr uint64_t kPageOdd  = 0x10C55000ULL;
        const uint64_t evenTag       = PagePatchCache::makePageTag(kAdjVnode, kPageEven);
        const uint64_t oddTag        = PagePatchCache::makePageTag(kAdjVnode, kPageOdd);
        assert(evenTag != oddTag);
        const uint8_t origByte[1] = {0x04};
        const uint8_t newByte[1]  = {0x01};
        assert(cache.recordCachedSite(evenTag, 0x124, newByte, 1, origByte, kAdjVnode, kPageEven));
        uint8_t oddPage[4096] {};
        oddPage[0x124] = 0x45;
        assert(!cache.reapplyCachedSite(oddTag, oddPage, sizeof(oddPage), kAdjVnode, kPageOdd));
        assert(oddPage[0x124] == 0x45);

        // Strict dyld_shared_cache path matching
        assert(isDyldSharedCachePath("/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h"));
        assert(!isDyldSharedCachePath("/usr/lib/dyld"));
        assert(!isDyldSharedCachePath("/usr/lib/system/libdyld.dylib"));

        // SubsystemStatus & SharedCacheIdentity
        SubsystemStatus st {"UserSpace", SubsystemHealth::Uninitialized, "none", 0, 0};
        st.markDegraded("missing-symbol", 0, 0);
        assert(st.health == SubsystemHealth::Degraded);
        assert(st.patchesApplied == 0 && st.patchesRolledBack == 0);

        // applied and rolledBack are independent counters: a mid-transaction
        // failure must not be reported as a rollback of the applied patches.
        st.markDegraded("route-failed", 3, 0);
        assert(st.patchesApplied == 3 && st.patchesRolledBack == 0);

        SharedCacheIdentity scId {};
        scId.baseAddress = 0x7FF800000000ULL;
        scId.resolved    = true;
        scId.reset();
        assert(!scId.resolved && scId.baseAddress == 0);

        Config cfg {};
        auto flags = computeUserPatchFlags(cfg);
        assert(flags.enableMetalSeFix && flags.enableGlDualSource && flags.enableVda && flags.enableApfsVerifyRestore);

        cfg.disableVda = true;
        assert(!computeUserPatchFlags(cfg).enableVda);
        // The APFS verify-restore hook covers both GLDriver and dyld_shared_cache.
        assert(computeUserPatchFlags(cfg).enableApfsVerifyRestore);

        Config noGl {};
        noGl.disableGlFix = true;
        const auto noGlFlags = computeUserPatchFlags(noGl);
        assert(!noGlFlags.enableGlDualSource);
        // dyld_shared_cache on macOS 26 Cryptex OS DMG also requires APFS
        // verify-restore even when GLDriver patching is disabled.
        assert(noGlFlags.enableApfsVerifyRestore);
        assert(noGlFlags.enableMetalSeFix && noGlFlags.enableVda);
    }

    // 1a. APFS vnop_verify clean-shadow restore: only the recorded GLDriver site
    // is put back to its on-disk bytes, and only when the caller's buffer still
    // carries our replacement. Every other vnode/range is left untouched.
    {
        PagePatchCache cache;
        cache.clear();
        constexpr uint64_t kVnode  = 0x12345000ULL;
        constexpr uint64_t kPage   = 0xE000ULL;
        const uint8_t original[]   = {0x04, 0x00, 0x00, 0x00};
        const uint8_t patched[]    = {0x01, 0x00, 0x00, 0x00};
        assert(cache.recordCachedSite(PagePatchCache::makePageTag(kVnode, kPage), 0x40, patched, sizeof(patched),
                                      original, kVnode, kPage));

        uint8_t verifyBuffer[8192] {};
        memcpy(verifyBuffer + 0x40, patched, sizeof(patched));
        uint8_t scratch[8192] {};

        // Wrong vnode, wrong range and non-matching bytes must all restore nothing.
        assert(cache.copyOriginalsForRange(kVnode + 1, kPage, verifyBuffer, sizeof(verifyBuffer), scratch,
                                           sizeof(scratch)) == 0);
        assert(cache.copyOriginalsForRange(kVnode, kPage + 4096, verifyBuffer, sizeof(verifyBuffer), scratch,
                                           sizeof(scratch)) == 0);
        verifyBuffer[0x40] = 0x7F;
        assert(cache.copyOriginalsForRange(kVnode, kPage, verifyBuffer, sizeof(verifyBuffer), scratch,
                                           sizeof(scratch)) == 0);
        verifyBuffer[0x40] = patched[0];

        assert(cache.copyOriginalsForRange(kVnode, kPage, verifyBuffer, sizeof(verifyBuffer), scratch,
                                           sizeof(scratch)) == 1);
        assert(memcmp(scratch + 0x40, original, sizeof(original)) == 0);
        // The caller's buffer is never modified by the cache itself.
        assert(verifyBuffer[0x40] == patched[0]);
    }

    // 1b. TransactionCore: one missing symbol must mean zero applied patches
    {
        struct FakePolicy {
            int failAt {1}; // index that fails to resolve; -1 disables
            int resolveCalls {0};
            int applyCalls {0};

            size_t stageCount() const { return 2; }

            bool resolveAt(size_t i) {
                ++resolveCalls;
                return static_cast<int>(i) != failAt;
            }

            bool applyAt(size_t i, uint32_t appliedSoFar) {
                (void)i;
                (void)appliedSoFar;
                ++applyCalls;
                return true;
            }
        };

        // "symbol 0 resolves, symbol 1 is missing": nothing may be applied.
        FakePolicy partial {};
        TransactionCore<FakePolicy> core {partial};
        assert(!core.run());
        assert(partial.resolveCalls == 2); // stopped at the first failure
        assert(partial.applyCalls == 0);   // target 0 left untouched
        assert(core.applied() == 0);

        FakePolicy full {};
        full.failAt = -1;
        TransactionCore<FakePolicy> fullCore {full};
        assert(fullCore.run());
        assert(full.applyCalls == 2 && fullCore.applied() == 2);
    }

    // 2. VcnMediaController codec mask & quota tracker
    {
        Config cfg {};
        auto renoir = lookupApuProfile(0x1636, 0x00);
        assert(selectCodecMask(renoir, cfg, false) == (CodecAvc | CodecHevc));
        cfg.disableHevc = true;
        assert(selectCodecMask(renoir, cfg, false) == CodecAvc);

        auto raven = lookupApuProfile(0x15DD, 0x81);
        assert(raven.vcn == VcnVersion::Vcn10);
        // VCN 1.0 is opt-in: no codecs and no capabilities unless -tavcn1 is set.
        assert(selectCodecMask(raven, Config {}, false) == CodecNone);
        assert(!isVcn1DecodeRequested(raven, Config {}, false));
        const auto noneCaps = selectVcnCodecCapabilities(raven, Config {}, false);
        assert(!noneCaps.h264Decode && !noneCaps.h264Encode && !noneCaps.hevcDecode && !noneCaps.hevcEncode);

        Config forceCfg {};
        forceCfg.forceVda = true;
        assert(selectCodecMask(raven, forceCfg, false) == CodecNone);

        // -tavcn1: AVC decode only, decode-only capability set (no encode, no HEVC).
        Config vcn1Cfg {};
        vcn1Cfg.vcn1Decode = true;
        assert(isVcn1DecodeRequested(raven, vcn1Cfg, false));
        assert(selectCodecMask(raven, vcn1Cfg, false) == CodecAvc);
        assert(!isVcn1HevcDecodeEnabled(raven, vcn1Cfg, false));
        assert(!isVcn1Hevc10DecodeEnabled(raven, vcn1Cfg, false));
        const auto avcCaps = selectVcnCodecCapabilities(raven, vcn1Cfg, false);
        assert(avcCaps.h264Decode && !avcCaps.h264Encode);
        assert(!avcCaps.hevcDecode && !avcCaps.hevcDecodeMain10 && !avcCaps.hevcDecodeMainStillPicture && !avcCaps.hevcEncode);

        // External AMD dGPU owns decode unless -taforcevda overrides arbitration.
        assert(!isVcn1DecodeRequested(raven, vcn1Cfg, true));
        assert(selectCodecMask(raven, vcn1Cfg, true) == CodecNone);
        vcn1Cfg.forceVda = true;
        assert(isVcn1DecodeRequested(raven, vcn1Cfg, true));

        // -tanovda always wins.
        Config noVdaCfg {};
        noVdaCfg.vcn1Decode = true;
        noVdaCfg.vcn1Hevc = true;
        noVdaCfg.disableVda = true;
        assert(selectCodecMask(raven, noVdaCfg, false) == CodecNone);

        // -tavcn1 + -tavcn1hevc: HEVC Main decode, no Main 10, no Main Still Picture.
        Config vcn1HevcCfg {};
        vcn1HevcCfg.vcn1Decode = true;
        vcn1HevcCfg.vcn1Hevc = true;
        assert(isVcn1HevcDecodeEnabled(raven, vcn1HevcCfg, false));
        assert(!isVcn1Hevc10DecodeEnabled(raven, vcn1HevcCfg, false));
        assert(selectCodecMask(raven, vcn1HevcCfg, false) == (CodecAvc | CodecHevc));
        const auto hevcCaps = selectVcnCodecCapabilities(raven, vcn1HevcCfg, false);
        assert(hevcCaps.h264Decode && !hevcCaps.h264Encode);
        assert(hevcCaps.hevcDecode && !hevcCaps.hevcDecodeMain10 && !hevcCaps.hevcDecodeMainStillPicture && !hevcCaps.hevcEncode);

        // -tavcn1hevc10 implies HEVC Main + Main 10 decode.
        Config vcn1Hevc10Cfg {};
        vcn1Hevc10Cfg.vcn1Decode = true;
        vcn1Hevc10Cfg.vcn1Hevc10 = true;
        assert(isVcn1HevcDecodeEnabled(raven, vcn1Hevc10Cfg, false));
        assert(isVcn1Hevc10DecodeEnabled(raven, vcn1Hevc10Cfg, false));
        assert(selectCodecMask(raven, vcn1Hevc10Cfg, false) == (CodecAvc | CodecHevc));
        const auto hevc10Caps = selectVcnCodecCapabilities(raven, vcn1Hevc10Cfg, false);
        assert(hevc10Caps.hevcDecode && hevc10Caps.hevcDecodeMain10 && !hevc10Caps.hevcDecodeMainStillPicture);
        assert(!hevc10Caps.h264Encode && !hevc10Caps.hevcEncode);

        // -tanohevc suppresses VCN1 HEVC even when -tavcn1hevc was passed.
        Config vcn1NoHevc {};
        vcn1NoHevc.vcn1Decode = true;
        vcn1NoHevc.vcn1Hevc = true;
        vcn1NoHevc.disableHevc = true;
        assert(selectCodecMask(raven, vcn1NoHevc, false) == CodecAvc);
        assert(!isVcn1HevcDecodeEnabled(raven, vcn1NoHevc, false));

        // VCN1 encode opt-ins: AVC / HEVC Main 8-bit only, gated by -tavcn1.
        Config vcn1EncCfg {};
        vcn1EncCfg.vcn1Decode = true;
        vcn1EncCfg.vcn1AvcEncode = true;
        assert(!isVcn1EncodeEnabled(raven, Config {}, false));
        assert(!isVcn1AvcEncodeEnabled(raven, Config {}, false));
        assert(isVcn1EncodeEnabled(raven, vcn1EncCfg, false));
        assert(isVcn1AvcEncodeEnabled(raven, vcn1EncCfg, false));
        assert(!isVcn1HevcEncodeEnabled(raven, vcn1EncCfg, false));
        auto encCaps = selectVcnCodecCapabilities(raven, vcn1EncCfg, false);
        assert(encCaps.h264Decode && encCaps.h264Encode);
        assert(!encCaps.hevcDecode && !encCaps.hevcEncode);

        Config vcn1HevcEncCfg {};
        vcn1HevcEncCfg.vcn1Decode = true;
        vcn1HevcEncCfg.vcn1HevcEncode = true;
        assert(isVcn1HevcEncodeEnabled(raven, vcn1HevcEncCfg, false));
        encCaps = selectVcnCodecCapabilities(raven, vcn1HevcEncCfg, false);
        assert(encCaps.h264Decode && !encCaps.h264Encode && !encCaps.hevcDecode && encCaps.hevcEncode);

        Config vcn1HevcEncDisabled {};
        vcn1HevcEncDisabled.vcn1Decode = true;
        vcn1HevcEncDisabled.vcn1HevcEncode = true;
        vcn1HevcEncDisabled.disableHevc = true;
        assert(!isVcn1HevcEncodeEnabled(raven, vcn1HevcEncDisabled, false));

        // VCN 2.x keeps full decode + encode capabilities.
        const auto renoirCaps = selectVcnCodecCapabilities(renoir, Config {}, false);
        assert(renoirCaps.h264Decode && renoirCaps.h264Encode);
        assert(renoirCaps.hevcDecode && renoirCaps.hevcDecodeMain10 && renoirCaps.hevcDecodeMainStillPicture && renoirCaps.hevcEncode);

        VcnQuotaTracker tracker;
        for (int i = 0; i < 4; ++i) {
            assert(tracker.tryAcquire(1000));
        }
        assert(!tracker.tryAcquire(1000)); // Quota cap
        tracker.release();
        assert(tracker.tryAcquire(1010));
        assert(VcnQuotaTracker::shouldDelayHardwareRelease(1020, 1010, 50));
        tracker.recordFault(2000);
        assert(tracker.isInCooldown(2500));
        assert(!tracker.isInCooldown(4500));
    }

    // The VCN2 bridge borrows the X6000 shared client, not its hardware ABI.
    {
        constexpr StableClockFn gfx9 = [](void* self, const void* input, void* output) -> int32_t {
            ++*static_cast<int*>(self);
            *static_cast<int*>(output) = *static_cast<const int*>(input);
            return -19;
        };
        constexpr StableClockFn gfx10 = [](void*, const void*, void*) -> int32_t { return 10; };
        constexpr auto bridged = selectStableClockHandler(true, true, false, 400, 400, gfx9, gfx10);
        static_assert(bridged == gfx9);
        int calls = 0, value = 7, output = 0;
        assert(bridged(&calls, &value, &output) == -19);
        assert(calls == 1 && output == value);
        // Native X6000 and inactive bridge never use the X5000 route.
        static_assert(selectStableClockHandler(true, false, true, 0, 0, gfx9, gfx10) == gfx10);
        static_assert(selectStableClockHandler(false, false, false, 0, 0, gfx9, gfx10) == gfx10);
        // Detached or ambiguous providers, mismatched layouts, missing targets.
        static_assert(!selectStableClockHandler(true, false, false, 400, 400, gfx9, gfx10));
        static_assert(!selectStableClockHandler(true, true, true, 400, 400, gfx9, gfx10));
        static_assert(!selectStableClockHandler(true, true, false, 0, 0, gfx9, gfx10));
        static_assert(!selectStableClockHandler(true, true, false, 400, 392, gfx9, gfx10));
        static_assert(!selectStableClockHandler(true, true, false, 400, 408, gfx9, gfx10));
        static_assert(!selectStableClockHandler(true, true, false, 400, 400, nullptr, gfx10));
        static_assert(!selectStableClockHandler(true, false, true, 400, 400, gfx9, nullptr));
    }

    // Renoir reports scheduler channel 12 for decode, but the engine's
    // channel table is indexed by ring. Reject a foreign engine's channel.
    {
        int dec = 12, enc = 13, llq = 14, foreign = 12;
        const void* rings[] = {&dec, &enc, &llq};
        assert(ownsVcnRing(&dec, rings, 0));
        assert(ownsVcnRing(&enc, rings, 1));
        assert(ownsVcnRing(&llq, rings, 2));
        assert(!ownsVcnRing(&dec, rings, 12));
        assert(!ownsVcnRing(&foreign, rings, 0));
        assert(!ownsVcnRing(&llq, rings, 1));
        assert(!ownsVcnRing(nullptr, rings, 0));
        constexpr VcnQueues decoder {1, 0}, encoder {0, 1}, shared {2, 1}, mixed {1, 3};
        static_assert(decoder.activeRings() == 1 && decoder.sharedRings() == 0);
        static_assert(encoder.activeRings() == 6 && encoder.sharedRings() == 0);
        static_assert(shared.activeRings() == 7 && shared.sharedRings() == 1);
        static_assert(mixed.activeRings() == 7 && mixed.sharedRings() == 6);
        static_assert(vcnDecodeFence.ibWords() == 14 && vcnDecodeFence.fenceSlot == 2);
        static_assert(vcnEncodeFence.ibWords() == 5 && vcnEncodeFence.fenceSlot == 0x15);
    }

    // VCN 2.2 decode ring eligibility and queue bounds.
    {
        // Decode ring clearing checks the queue's kernel pointer and geometry
        // before handing it to memset.
        assert(canClearVcnRing(0xffffffee3a3c0000ULL, 0x100U, 0x100U, 0x10000U));
        assert(!canClearVcnRing(0xffffffee3a3c0000ULL, 0x100U, 0x100U, 0x8000U));
        assert(canClearVcnRing(0xffffff8000000000ULL, 1U, 0x20U, 0x20U));
        assert(!canClearVcnRing(UINT64_MAX - 7U, 0x100U, 0x100U, 0x10000U));
        assert(!canClearVcnRing(0ULL, 0x100U, 0x100U, 0x10000U));
        assert(!canClearVcnRing(0xffffff7f80000000ULL, 0x100U, 0x100U, 0x10000U));
        assert(!canClearVcnRing(0xffffffee3a3c0001ULL, 0x100U, 0x100U, 0x10000U));
        assert(!canClearVcnRing(0xffffffee3a3c0000ULL, 0U, 0x100U, 0U));
        assert(!canClearVcnRing(0xffffffee3a3c0000ULL, 0x1001U, 0x20U, 0x20020U));
        assert(!canClearVcnRing(0xffffffee3a3c0000ULL, 0x100U, 0x1fU, 0x1f00U));
        assert(!canClearVcnRing(0xffffffee3a3c0000ULL, 0x100U, 0x1001U, 0x100100U));
        assert(!canClearVcnRing(0xffffffee3a3c0000ULL, 0x1000U, 0x1000U, 0x1000000U));
        // The 25G450 unit reports 0x1636/0xD1, which the profile classifies as
        // Lucienne. The ring clear must cover all VCN 2.2 Renoir-family APUs,
        // not only the Renoir enum, and stay gated to supported kernels (Sequoia/Tahoe) with codecs on.
        const auto renoir = lookupApuProfile(0x1636, 0x00);
        const auto lucienne = lookupApuProfile(0x1636, 0xD1);
        const auto cezanne = lookupApuProfile(0x1638, 0x00);
        const auto barcelo = lookupApuProfile(0x1638, 0xD0);
        const auto raven = lookupApuProfile(0x15DD, 0x01);
        const auto picasso = lookupApuProfile(0x15DD, 0xC0);
        assert(renoir.family == ApuFamily::Renoir && lucienne.family == ApuFamily::Lucienne);
        assert(cezanne.family == ApuFamily::Cezanne && barcelo.family == ApuFamily::Barcelo);
        assert(shouldClearDecodeRingOnInit(renoir, Config {}, false, true));
        assert(shouldClearDecodeRingOnInit(lucienne, Config {}, false, true));
        assert(shouldClearDecodeRingOnInit(cezanne, Config {}, false, true));
        assert(shouldClearDecodeRingOnInit(barcelo, Config {}, false, true));
        assert(!shouldClearDecodeRingOnInit(renoir, Config {}, false, false));
        assert(!shouldClearDecodeRingOnInit(raven, Config {}, false, true));
        assert(!shouldClearDecodeRingOnInit(picasso, Config {}, false, true));
        Config noVda {};
        noVda.disableVda = true;
        assert(!shouldClearDecodeRingOnInit(lucienne, noVda, false, true));
        assert(!shouldClearDecodeRingOnInit(lucienne, Config {}, true, true));
        // Both clears run only on a drained decode channel and never
        // while engine or group recovery owns the queue.
        assert(shouldClearDecodeRing(true, false, 0U, 0U));
        assert(!shouldClearDecodeRing(true, false, 0U, UINT32_MAX));
        assert(shouldClearDecodeRing(true, false, UINT32_MAX, UINT32_MAX));
        assert(shouldClearDecodeRing(true, false, 5U, 5U));
        assert(!shouldClearDecodeRing(true, false, 5U, 4U));
        assert(!shouldClearDecodeRing(false, false, 5U, 5U));
        assert(!shouldClearDecodeRing(true, true, 5U, 5U));
    }

    // 3. AudioDcn (DCN 1.0 & DCN 2.1)
    {
        assert(getDcnAudioConfig(DcnVersion::Dcn10).supported);
        assert(getDcnAudioConfig(DcnVersion::Dcn21).supported);
        assert(!getDcnAudioConfig(DcnVersion::None).supported);
    }

    // 5. ScratchSlotAllocator (lock-free UBC scratch slot pool)
    {
        ScratchSlotAllocator<4> pool;
        const int s0 = pool.acquireSlot();
        const int s1 = pool.acquireSlot();
        const int s2 = pool.acquireSlot();
        const int s3 = pool.acquireSlot();
        assert(s0 == 0 && s1 == 1 && s2 == 2 && s3 == 3);
        assert(pool.acquireSlot() == -1);
        pool.releaseSlot(1);
        assert(pool.acquireSlot() == 1);
        assert(pool.acquireSlot() == -1);
        pool.releaseSlot(0);
        pool.releaseSlot(1);
        pool.releaseSlot(2);
        pool.releaseSlot(3);
    }

    // 6. computeTargetMinGfxclk (dynamic SMU12 GFXCLK floor across APU SKUs)
    {
        assert(gpuPerfModeForValue(0) == GpuPerfMode::Eco);
        assert(gpuPerfModeForValue(1) == GpuPerfMode::Balanced);
        assert(gpuPerfModeForValue(2) == GpuPerfMode::Extreme);
        assert(gpuPerfModeForValue(3) == GpuPerfMode::Balanced);
        assert(gpuPerfModeForValue(UINT32_MAX) == GpuPerfMode::Balanced);
        auto legacy = [](const char* args) { return legacyGpuPerfMode(args, std::strlen(args)); };
        assert(legacy("-tauma -taperf=2\t-v") == GpuPerfMode::Extreme);
        assert(legacy("\t-taperf=0") == GpuPerfMode::Eco);
        assert(legacy("-taperf=1") == GpuPerfMode::Balanced);
        assert(legacy("-taperf=2 -taperf=0") == GpuPerfMode::Eco);
        assert(legacy("x-taperf=2 -taperf -taperf=20 -taperf=-1 -taperf=z") == GpuPerfMode::Balanced);
        assert(legacyGpuPerfMode("-taperf=2", 8) == GpuPerfMode::Balanced);
        assert(legacyGpuPerfMode("\0-taperf=2", 10) == GpuPerfMode::Balanced);
        assert(legacyGpuPerfMode(nullptr, 20) == GpuPerfMode::Balanced);
        assert(computeTargetMinGfxclk(200, 2000, GpuPerfMode::Eco) == 800);
        assert(computeTargetMinGfxclk(200, 2000, GpuPerfMode::Balanced) == 1000);
        assert(computeTargetMinGfxclk(200, 2000, GpuPerfMode::Extreme) == 1500);
        assert(computeTargetMinGfxclk(400, 1600, GpuPerfMode::Balanced) == 800);
        assert(computeTargetMinGfxclk(400, 1600, GpuPerfMode::Extreme) == 1200);
        assert(computeTargetMinGfxclk(0, 1600, GpuPerfMode::Extreme) == 0);
        assert(computeTargetMinGfxclk(400, UINT32_MAX, GpuPerfMode::Extreme) == 0);
        assert(computeTargetMinGfxclk(900, 1200, GpuPerfMode::Eco) == 900); // clamped to minFreq
        assert(computeTargetMinGfxclk(200, 0, GpuPerfMode::Balanced) == 0);
        assert(computeTargetMinGfxclk(1000, 800, GpuPerfMode::Balanced) == 0);
    }

    std::printf("All TurboAPU Phase 3 Subsystems tests passed.\n");
    return 0;
}
