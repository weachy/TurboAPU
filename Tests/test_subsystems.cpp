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
        assert(flags.enableMetalSeFix && flags.enableGlDualSource && flags.enableVp9 && flags.enableApfsVerifyRestore);

        cfg.disableVp9 = true;
        assert(!computeUserPatchFlags(cfg).enableVp9);
        // The APFS verify-restore hook only covers the standalone GLDriver, which
        // is the sole on-disk patch target, so it must follow the GLDriver rule set.
        assert(computeUserPatchFlags(cfg).enableApfsVerifyRestore);

        Config noGl {};
        noGl.disableGlFix = true;
        const auto noGlFlags = computeUserPatchFlags(noGl);
        assert(!noGlFlags.enableGlDualSource);
        // dyld_shared_cache on macOS 26 Cryptex OS DMG also requires APFS
        // verify-restore even when GLDriver patching is disabled.
        assert(noGlFlags.enableApfsVerifyRestore);
        assert(noGlFlags.enableMetalSeFix && noGlFlags.enableVp9);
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
        assert(selectCodecMask(renoir, cfg, false) == (CodecAvc | CodecHevc | CodecVp9));
        cfg.disableVp9 = true;
        assert(selectCodecMask(renoir, cfg, false) == (CodecAvc | CodecHevc));

        auto raven = lookupApuProfile(0x15DD, 0x81);
        assert(selectCodecMask(raven, Config {}, false) == CodecNone);
        Config forceCfg {};
        forceCfg.forceVda = true;
        assert(selectCodecMask(raven, forceCfg, false) == (CodecAvc | CodecHevc));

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
        assert(computeTargetMinGfxclk(200, 2000, GpuPerfMode::Eco) == 800);
        assert(computeTargetMinGfxclk(200, 2000, GpuPerfMode::Balanced) == 1000);
        assert(computeTargetMinGfxclk(200, 2000, GpuPerfMode::Extreme) == 1500);
        assert(computeTargetMinGfxclk(400, 1600, GpuPerfMode::Balanced) == 800);
        assert(computeTargetMinGfxclk(900, 1200, GpuPerfMode::Eco) == 900); // clamped to minFreq
        assert(computeTargetMinGfxclk(200, 0, GpuPerfMode::Balanced) == 0);
        assert(computeTargetMinGfxclk(1000, 800, GpuPerfMode::Balanced) == 0);
    }

    std::printf("All TurboAPU Phase 3 Subsystems tests passed.\n");
    return 0;
}
