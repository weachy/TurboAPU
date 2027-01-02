//
//  UserPatchEngine.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Core/Controller.hpp>
#include <Core/PatternMatch.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <Subsystems/Media/VcnMediaController.hpp>
#include <Subsystems/Memory/X5000Memory.hpp>
#include <Subsystems/UserSpace/DisplayPatches.hpp>
#include <Subsystems/UserSpace/UserPatchEngine.hpp>
#include <string.h>
#include <sys/vnode.h>
#ifdef KERNEL
#include <IOKit/IOLib.h>
#endif

namespace TurboAPU::Subsystems::UserSpace {

namespace {

namespace X5000Memory = TurboAPU::VegaGfx9::X5000Memory;

mach_vm_address_t gOrgCsValidatePage  = 0;
mach_vm_address_t gOrgCsValidateRange = 0;
mach_vm_address_t gOrgApfsVnopVerify  = 0;
PagePatchCache gPageCache {};
VnodeClassifier gVnodeClassifier {};
DisplayPatches gDisplayPatches {};
SharedCacheIdentity gSharedCacheId {};
SubsystemStatus gStatus {"UserSpace", SubsystemHealth::Uninitialized, "none", 0, 0};
uint32_t gUmaAppliedSiteCounts[64] {};

/// Shared-cache file pages that host the VCN1 encoder rules: the command-packet rules
/// (VADriver2 __TEXT page 0x4B000) and the HEVC PPS writer rules that force
/// cu_qp_delta_enabled_flag=0 and skip diff_cu_qp_delta_depth (VADriver2 __TEXT page 0x27000).
///
/// The "page scanned" state must be tracked PER VNODE. Every dyld subcache file has pages
/// at the very same file offsets, so a global offset flag is flipped by an unrelated
/// subcache's page 0x10B27000 long before AMDRadeonVADriver2's own encodePPS page ever
/// faults in. That turned 0.7.12's strict gate into a deadlock: the gate became strict
/// (ps page "seen") while the PPS rules still had zero hits because the PPS page is only
/// executed after a HEVC encode context is accepted, so every HEVC encode context was
/// rejected (allowed=1 rulesReady=0) and VideoToolbox silently fell back to software.
/// Only the vnode that produced real encoder rule hits (the AMDRadeonVADriver2 image
/// vnode) is treated as the encoder host; both encoder pages must be validated on that
/// same vnode before the gate turns strict.
constexpr uint64_t kVcn1EncoderRulesPageOffset = 0x10B4B000ULL;
constexpr uint64_t kVcn1EncoderPpsPageOffset   = 0x10B27000ULL;
constexpr size_t   kVcn1EncoderVnodeSlots      = 8;
uint64_t gVcn1EncoderVnodeKey[kVcn1EncoderVnodeSlots] {0};
uint8_t  gVcn1EncoderVnodeMask[kVcn1EncoderVnodeSlots] {0};
uint64_t gVcn1EncoderHostVnode {0};
bool gVcn1EncoderPageScanned {false};
bool gVcn1AvcEncodeGate {false};

static void noteVcn1EncoderPageVnode(uint64_t vnodeKey, uint8_t pageBit) {
    if (vnodeKey == 0) {
        return;
    }
    size_t freeSlot = kVcn1EncoderVnodeSlots;
    for (size_t i = 0; i < kVcn1EncoderVnodeSlots; ++i) {
        const uint64_t k = __atomic_load_n(&gVcn1EncoderVnodeKey[i], __ATOMIC_ACQUIRE);
        if (k == vnodeKey) {
            __atomic_fetch_or(&gVcn1EncoderVnodeMask[i], pageBit, __ATOMIC_RELEASE);
            return;
        }
        if (k == 0 && freeSlot == kVcn1EncoderVnodeSlots) {
            freeSlot = i;
        }
    }
    if (freeSlot < kVcn1EncoderVnodeSlots) {
        __atomic_store_n(&gVcn1EncoderVnodeKey[freeSlot], vnodeKey, __ATOMIC_RELEASE);
        __atomic_store_n(&gVcn1EncoderVnodeMask[freeSlot], pageBit, __ATOMIC_RELEASE);
    }
}

static void refreshVcn1EncoderPageScanned() {
    const uint64_t host = __atomic_load_n(&gVcn1EncoderHostVnode, __ATOMIC_ACQUIRE);
    if (host == 0) {
        return;
    }
    for (size_t i = 0; i < kVcn1EncoderVnodeSlots; ++i) {
        if (__atomic_load_n(&gVcn1EncoderVnodeKey[i], __ATOMIC_ACQUIRE) == host &&
            __atomic_load_n(&gVcn1EncoderVnodeMask[i], __ATOMIC_ACQUIRE) == 3U) {
            __atomic_store_n(&gVcn1EncoderPageScanned, true, __ATOMIC_RELEASE);
            return;
        }
    }
}

static void markVcn1EncoderHostVnode(uint64_t vnodeKey) {
    if (vnodeKey == 0) {
        return;
    }
    const uint64_t cur = __atomic_load_n(&gVcn1EncoderHostVnode, __ATOMIC_ACQUIRE);
    if (cur != vnodeKey) {
        __atomic_store_n(&gVcn1EncoderHostVnode, vnodeKey, __ATOMIC_RELEASE);
    }
    refreshVcn1EncoderPageScanned();
}

#ifdef KERNEL
/// APFS vnop_verify presents a file range with a data buffer, so the restore
/// path needs a scratch copy of that buffer with our patched bytes put back.
/// It is allocated once at hook installation: never inside the verify path.
constexpr size_t kVerifyScratchBytes = 256U * 1024U;

template <size_t SlotBytes, uint32_t NumSlots>
struct ScratchBufferPool {
    uint8_t* slots[NumSlots] {};
    uint8_t* fallbackBuf {nullptr};
    IOLock* fallbackLock {nullptr};
    ScratchSlotAllocator<NumSlots> allocator {};
    bool initialized {false};

    bool init() {
        if (initialized) {
            return fallbackBuf != nullptr && fallbackLock != nullptr;
        }
        for (uint32_t i = 0; i < NumSlots; ++i) {
            if (slots[i] == nullptr) {
                slots[i] = static_cast<uint8_t*>(IOMalloc(SlotBytes));
            }
        }
        if (fallbackBuf == nullptr) {
            fallbackBuf = static_cast<uint8_t*>(IOMalloc(SlotBytes));
        }
        if (fallbackLock == nullptr) {
            fallbackLock = IOLockAlloc();
        }
        initialized = (fallbackBuf != nullptr && fallbackLock != nullptr);
        return initialized;
    }

    uint8_t* acquire(int& outSlot) {
        outSlot = allocator.acquireSlot();
        if (outSlot >= 0 && slots[outSlot] != nullptr) {
            return slots[outSlot];
        }
        if (outSlot >= 0) {
            allocator.releaseSlot(outSlot);
            outSlot = -1;
        }
        if (fallbackBuf != nullptr && fallbackLock != nullptr) {
            IOLockLock(fallbackLock);
            return fallbackBuf;
        }
        return nullptr;
    }

    void release(int slot) {
        if (slot >= 0) {
            allocator.releaseSlot(slot);
        } else if (fallbackLock != nullptr) {
            IOLockUnlock(fallbackLock);
        }
    }
};

ScratchBufferPool<4096U, 16U> gCsPagePool {};
ScratchBufferPool<kVerifyScratchBytes, 4U> gCsRangePool {};
ScratchBufferPool<kVerifyScratchBytes, 4U> gVerifyPool {};
uint32_t gVerifyShapeLogs {0};
uint32_t gVerifyRestores {0};
uint32_t gVerifyFallbacks {0};
uint32_t gVerifyOversize {0};

template <size_t SlotBytes, uint32_t NumSlots, typename Fn>
bool withShadowOriginals(ScratchBufferPool<SlotBytes, NumSlots>& pool, void* vp, uint64_t rangeStart,
                         const uint8_t* data, size_t size, uint32_t* restoredOut, Fn&& fn) {
    if (!pool.initialized || vp == nullptr || data == nullptr || size == 0 || size > SlotBytes) {
        return false;
    }
    int slot = -1;
    uint8_t* scratch = pool.acquire(slot);
    if (scratch == nullptr) {
        return false;
    }
    memcpy(scratch, data, size);
    const uint32_t restored = gPageCache.copyOriginalsForRange(
        reinterpret_cast<uint64_t>(vp), rangeStart, data, size, scratch, SlotBytes);
    bool handled = false;
    if (restored > 0) {
        fn(scratch);
        if (restoredOut != nullptr) {
            *restoredOut = restored;
        }
        handled = true;
    }
    pool.release(slot);
    return handled;
}
#endif

void handleValidatedPage(void* vp, uint64_t pageOffset, uint8_t* pageData) {
    if (vp == nullptr || pageData == nullptr) {
        return;
    }
    const uint64_t tag = PagePatchCache::makePageTag(reinterpret_cast<uint64_t>(vp), pageOffset);

    // CRITICAL: Always check recorded UBC sites first so evicted pages re-faulted
    // from disk are re-patched in O(1) even after discoveryCompleted is true.
    if (gPageCache.reapplyCachedSite(tag, pageData, 4096, reinterpret_cast<uint64_t>(vp), pageOffset)) {
        return;
    }
    // NOTE: discoveryCompleted must NOT stop page scanning. It only means every *core* rule has been
    // satisfied. Rules living on lazily validated pages (VADriver2 encoder/decoder code) otherwise
    // never get their hits counted or their bytes applied on pages first executed after boot-time
    // Metal setup, and gated features (VCN1 encoder contexts) stay disabled forever. Already
    // patched pages still take the O(1) reapplyCachedSite fast path above.

    auto umaSitesComplete = []() {
        if (!X5000Memory::requested()) {
            return true;
        }
        if (X5000Memory::userBudgetPending()) {
            return false;
        }
        size_t count = 0;
        const auto* sites = X5000Memory::userBudgetSites(count);
        if (count == 0) {
            return true;
        }
        if (count > 64) {
            return false;
        }
        for (size_t index = 0; index < count; ++index) {
            if (sites[index].patch.required &&
                __atomic_load_n(&gUmaAppliedSiteCounts[index], __ATOMIC_ACQUIRE) == 0U) {
                return false;
            }
        }
        return true;
    };
    auto updateDiscoveryCompletion = [&]() {
        if (!gPageCache.isDiscoveryCompleted() && gDisplayPatches.allCoreCompleted() && umaSitesComplete()) {
            gPageCache.setDiscoveryCompleted(true);
            SYSLOG("TurboAPU", "UserPatchEngine: all core display and UMA patches completed (hits=%u, probes=%u)",
                   gDisplayPatches.totalHits(), gVnodeClassifier.probeCount());
        }
    };

    PatchTargetKind target {};
    if (!gVnodeClassifier.classify(static_cast<vnode_t>(vp), target)) {
        return;
    }
    if (target == PatchTargetKind::SharedCache) {
        const uint64_t vnodeKey = reinterpret_cast<uint64_t>(vp);
        if (pageOffset == kVcn1EncoderRulesPageOffset) {
            noteVcn1EncoderPageVnode(vnodeKey, 1U);
            refreshVcn1EncoderPageScanned();
        } else if (pageOffset == kVcn1EncoderPpsPageOffset) {
            noteVcn1EncoderPageVnode(vnodeKey, 2U);
            refreshVcn1EncoderPageScanned();
        }
    }
    if (X5000Memory::requested()) {
        size_t umaCount = 0;
        const auto* umaSites = X5000Memory::userBudgetSites(umaCount);
        for (size_t index = 0; index < umaCount && index < 64; ++index) {
            if (__atomic_load_n(&gUmaAppliedSiteCounts[index], __ATOMIC_ACQUIRE) != 0U) {
                continue;
            }
            const auto& site = umaSites[index];
            const bool sharedCache = target == PatchTargetKind::SharedCache;
            if (site.sharedCache != sharedCache ||
                (site.patch.pageOffset != UINT64_MAX && site.patch.pageOffset != pageOffset)) {
                continue;
            }
            if (!site.patch.required ||
                site.patch.context == nullptr ||
                site.patch.mask == nullptr || site.patch.replace == nullptr || site.patch.contextSize == 0 ||
                site.patch.contextSize > 4096 || site.patch.replaceSize == 0 ||
                site.patch.replaceSize > 112 || site.patch.patchOffset > site.patch.contextSize ||
                site.patch.replaceSize > site.patch.contextSize - site.patch.patchOffset) {
                continue;
            }
            const uint8_t* hit = PatternMatch::findPattern(pageData, 4096, site.patch.context,
                                                           site.patch.mask, site.patch.contextSize);
            if (hit == nullptr) {
                continue;
            }
            const size_t matchOffset = static_cast<size_t>(hit - pageData);
            const uint8_t* second = PatternMatch::findPattern(pageData + matchOffset + 1,
                                                              4096 - matchOffset - 1,
                                                              site.patch.context, site.patch.mask,
                                                              site.patch.contextSize);
            if (second != nullptr) {
                SYSLOG("TurboAPU", "UMA budget site %zu is ambiguous on page 0x%llX", index,
                       static_cast<unsigned long long>(pageOffset));
                continue;
            }
            const size_t writeOffset = matchOffset + site.patch.patchOffset;
            if (writeOffset + site.patch.replaceSize > 4096) {
                continue;
            }
            uint8_t original[112] {};
            memcpy(original, pageData + writeOffset, site.patch.replaceSize);
            if (!gPageCache.recordCachedSite(tag, static_cast<uint16_t>(writeOffset), site.patch.replace,
                                            static_cast<uint8_t>(site.patch.replaceSize), original,
                                            reinterpret_cast<uint64_t>(vp), pageOffset)) {
                SYSLOG("TurboAPU", "UMA budget site %zu could not be cached", index);
                continue;
            }
            if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS) {
                SYSLOG("TurboAPU", "UMA budget site %zu cannot enable kernel writes", index);
                continue;
            }
            memcpy(pageData + writeOffset, site.patch.replace, site.patch.replaceSize);
            MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
            __atomic_fetch_add(&gUmaAppliedSiteCounts[index], 1U, __ATOMIC_RELEASE);
            X5000Memory::userBudgetSiteApplied(index);
            SYSLOG("TurboAPU", "UMA budget site %zu patched at page 0x%llX + 0x%zX", index,
                   static_cast<unsigned long long>(pageOffset), writeOffset);
        }
    }
    if (gDisplayPatches.targetCompleted(target)) {
        updateDiscoveryCompletion();
        return;
    }
    const uint32_t patched = gDisplayPatches.scanAndPatchPage(target, tag, pageData, 4096, gPageCache,
                                                              reinterpret_cast<uint64_t>(vp), pageOffset);
    if (patched > 0 && target == PatchTargetKind::SharedCache &&
        (pageOffset == kVcn1EncoderRulesPageOffset || pageOffset == kVcn1EncoderPpsPageOffset)) {
        // Real hits on an encoder page identify the AMDRadeonVADriver2 image vnode.
        markVcn1EncoderHostVnode(reinterpret_cast<uint64_t>(vp));
    }
    if (patched > 0) {
        SYSLOG("TurboAPU", "UserPatchEngine: patched target=%u hits=%u completed=%d",
               static_cast<uint32_t>(target), gDisplayPatches.totalHits(), gDisplayPatches.allCompleted() ? 1 : 0);
        gDisplayPatches.logRuleState(target == PatchTargetKind::SharedCache ? "sharedcache" : "gldriver");
    }
    updateDiscoveryCompletion();
}

void wrapCsValidatePage(void* vp, void* pager, uint64_t offset, const void* data,
                        int* validated, int* tainted, int* nx) {
#ifdef KERNEL
    if (gOrgCsValidatePage != 0 && vp != nullptr && data != nullptr && (offset & 4095ULL) == 0) {
        const uint64_t tag = PagePatchCache::makePageTag(reinterpret_cast<uint64_t>(vp), offset);
        if (gPageCache.findCachedSite(tag, reinterpret_cast<uint64_t>(vp), offset) != nullptr &&
            withShadowOriginals(gCsPagePool, vp, offset, static_cast<const uint8_t*>(data), 4096U, nullptr,
                                [&](const uint8_t* shadow) {
                                    reinterpret_cast<void (*)(void*, void*, uint64_t, const void*, int*, int*, int*)>(
                                        gOrgCsValidatePage)(vp, pager, offset, shadow, validated, tainted, nx);
                                })) {
            return;
        }
    }
#endif
    if (gOrgCsValidatePage != 0) {
        reinterpret_cast<void (*)(void*, void*, uint64_t, const void*, int*, int*, int*)>(gOrgCsValidatePage)(
            vp, pager, offset, data, validated, tainted, nx);
    }
    if (data != nullptr && (offset & 4095ULL) == 0 &&
        validated != nullptr && (*validated == 1 || *validated == 0xF) &&
        tainted != nullptr && *tainted == 0 &&
        nx != nullptr && *nx == 0) {
        handleValidatedPage(vp, offset, const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(data)));
    }
}

boolean_t wrapCsValidateRange(void* vp, void* pager, uint64_t offset, const void* data, uint64_t size,
                              unsigned* tainted) {
    boolean_t res = 1;
    bool validatedWithShadow = false;
#ifdef KERNEL
    if (gOrgCsValidateRange != 0 && vp != nullptr && data != nullptr && size >= 4096 &&
        (offset & 4095ULL) == 0 && gPageCache.recordedSites() > 0 &&
        gVnodeClassifier.isPatchedTarget(static_cast<vnode_t>(vp))) {
        validatedWithShadow = withShadowOriginals(
            gCsRangePool, vp, offset, static_cast<const uint8_t*>(data), static_cast<size_t>(size), nullptr,
            [&](const uint8_t* shadow) {
                res = reinterpret_cast<boolean_t (*)(void*, void*, uint64_t, const void*, uint64_t, unsigned*)>(
                    gOrgCsValidateRange)(vp, pager, offset, shadow, size, tainted);
            });
    }
#endif
    if (!validatedWithShadow && gOrgCsValidateRange != 0) {
        res = reinterpret_cast<boolean_t (*)(void*, void*, uint64_t, const void*, uint64_t, unsigned*)>(
            gOrgCsValidateRange)(vp, pager, offset, data, size, tainted);
    }
    if (res != 0 && (tainted == nullptr || *tainted == 0) && data != nullptr && size >= 4096) {
        auto* base = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(data));
        const uint64_t alignedSize = size & ~4095ULL;
        for (uint64_t off = 0; off + 4096 <= alignedSize; off += 4096) {
            handleValidatedPage(vp, offset + off, base + off);
        }
        if (alignedSize >= 8192 && vp != nullptr && !gPageCache.isDiscoveryCompleted()) {
            PatchTargetKind target {};
            if (gVnodeClassifier.classify(static_cast<vnode_t>(vp), target) &&
                !gDisplayPatches.targetCompleted(target)) {
                const uint32_t patched = gDisplayPatches.scanAndPatchSpan(
                    target, base, static_cast<size_t>(alignedSize), gPageCache, reinterpret_cast<uint64_t>(vp), offset);
                if (patched > 0) {
                    SYSLOG("TurboAPU", "UserPatchEngine: cross-page patched target=%u hits=%u completed=%d",
                           static_cast<uint32_t>(target), gDisplayPatches.totalHits(),
                           gDisplayPatches.allCompleted() ? 1 : 0);
                    gDisplayPatches.logRuleState(target == PatchTargetKind::SharedCache ? "sharedcache-span"
                                                                                        : "gldriver-span");
                }
            }
        }
    }
    return res;
}

int wrapApfsVnopVerify(void* ap) {
    const auto callOriginal = [](void* args) -> int {
        return gOrgApfsVnopVerify != 0 ? reinterpret_cast<int (*)(void*)>(gOrgApfsVnopVerify)(args) : 0;
    };
    if (ap == nullptr) {
        return callOriginal(ap);
    }

#ifdef KERNEL
    // XNU vnop_verify argument block on x86_64. Only the fields the restore path
    // needs are named; the offsets are asserted so a future SDK change fails the
    // build instead of silently corrupting the caller's argument block.
    struct ApfsVerifyArguments {
        void* descriptor;
        vnode_t vnode;
        int64_t offset;
        const uint8_t* data;
        size_t size;
        size_t* blockSize;
        void** context;
        uint32_t flags;
        void* vfsContext;
    };
    static_assert(sizeof(ApfsVerifyArguments) == 72, "unexpected vnop_verify ABI size");
    static_assert(offsetof(ApfsVerifyArguments, data) == 24, "unexpected vnop_verify data slot");

    ApfsVerifyArguments args {};
    memcpy(&args, ap, sizeof(args));

    // Strict vnode gate: everything except patched targets (dyld_shared_cache
    // and AMDRadeonX5000GLDriver) is a plain pass-through.
    if (!gVnodeClassifier.isPatchedTarget(args.vnode)) {
        return callOriginal(ap);
    }

    // Bounded protocol-shape telemetry. This is the "confirm before choosing"
    // sample: one-shot (size == whole file, one call) vs streaming (repeated
    // offset/size/blockSize/context calls) is decided by these lines on real HW.
    if (gVerifyShapeLogs < 8) {
        ++gVerifyShapeLogs;
        DBGLOG("TurboAPU", "APFS verify shape: off=%lld size=%zu block=%zu ctx=%d flags=%u",
               static_cast<long long>(args.offset), args.size,
               args.blockSize != nullptr ? *args.blockSize : 0U,
               args.context != nullptr && *args.context != nullptr ? 1 : 0, args.flags);
    }

    const bool shapeOk = args.data != nullptr && args.size >= 4096 && args.offset >= 0 &&
                         (static_cast<uint64_t>(args.offset) & 4095ULL) == 0;
    if (!shapeOk || gPageCache.recordedSites() == 0) {
        return callOriginal(ap);
    }
    if (args.size > kVerifyScratchBytes || !gVerifyPool.initialized) {
        const uint32_t n = __atomic_add_fetch(&gVerifyFallbacks, 1, __ATOMIC_RELAXED);
        if (n <= 4U) {
            DBGLOG("TurboAPU", "APFS verify fail-open #%u size=%zu", n, args.size);
        }
        if (args.size > kVerifyScratchBytes) {
            __atomic_fetch_add(&gVerifyOversize, 1, __ATOMIC_RELAXED);
        }
        return callOriginal(ap);
    }

    int rc = 0;
    uint32_t restored = 0;
    const bool handled = withShadowOriginals(
        gVerifyPool, args.vnode, static_cast<uint64_t>(args.offset), args.data, args.size, &restored,
        [&](const uint8_t* shadow) {
            auto* dataSlot = reinterpret_cast<const uint8_t**>(
                static_cast<uint8_t*>(ap) + offsetof(ApfsVerifyArguments, data));
            const uint8_t* savedData = *dataSlot;
            *dataSlot                = shadow;
            rc                       = callOriginal(ap);
            *dataSlot                = savedData;
        });
    if (!handled) {
        return callOriginal(ap);
    }

    __atomic_fetch_add(&gVerifyRestores, restored, __ATOMIC_RELAXED);
    return rc;
#else
    return callOriginal(ap);
#endif
}

} // namespace

void UserPatchEngine::processPatcher(KernelPatcher& patcher) {
    const auto flags = computeUserPatchFlags(Config::current());
    gPageCache.init();
    gPageCache.clear();
    for (auto& count : gUmaAppliedSiteCounts) {
        __atomic_store_n(&count, 0, __ATOMIC_RELEASE);
    }
    gVnodeClassifier.init();
    gVnodeClassifier.reset();
    gSharedCacheId.reset();
    MetalTopologyParams metalParams {};
    const auto& prof = Controller::singleton().profile();
    const auto& cfg  = Config::current();
    gVnodeClassifier.setTargetArchitecture(prof.architecture);
    if (prof.architecture == ApuArchitecture::VegaGfx9) {
        if (prof.dcn == DcnVersion::Dcn21) {
            metalParams.addrLibCs2 = 0x0DU;
        } else if (prof.family == ApuFamily::Raven2) {
            metalParams.addrLibCs2 = 0x01U;
        } else {
            metalParams.addrLibCs2 = 0x03U;
        }
    }
    const auto& pci = Controller::singleton().pci();
    const bool hasExternalAmdGpu = pci.hasExternalAmdGpu();
    Vcn1PatchParams vcn1Params {};
    vcn1Params.decodeEnabled     = Media::isVcn1DecodeRequested(prof, cfg, hasExternalAmdGpu);
    vcn1Params.encodeEnabled     = Media::isVcn1EncodeEnabled(prof, cfg, hasExternalAmdGpu);
    vcn1Params.hevcEncodeEnabled = Media::isVcn1HevcEncodeEnabled(prof, cfg, hasExternalAmdGpu);
    // VCN1 AVC rate-control stub (addPacket hook + RC cave): only for VCN 1.0 with -tavcn1 + -tavcn1avcenc.
    vcn1Params.avcEncodeEnabled  = Media::isVcn1AvcEncodeEnabled(prof, cfg, hasExternalAmdGpu);
    __atomic_store_n(&gVcn1AvcEncodeGate, vcn1Params.avcEncodeEnabled, __ATOMIC_RELEASE);
    gDisplayPatches.resetForArchitecture(prof.architecture, flags, static_cast<uint32_t>(getKernelVersion()),
                                         metalParams, {}, vcn1Params);
#ifdef KERNEL
    gCsPagePool.init();
    gCsRangePool.init();
#endif

    const bool anyUserRules = gDisplayPatches.hasEnabledTarget(PatchTargetKind::GlDriver) ||
                              gDisplayPatches.hasEnabledTarget(PatchTargetKind::SharedCache);
    if (anyUserRules != flags.enableApfsVerifyRestore) {
        SYSLOG("TurboAPU", "UserPatchEngine: restore flag (%d) disagrees with active user rule set (%d)",
               flags.enableApfsVerifyRestore ? 1 : 0, anyUserRules ? 1 : 0);
    }

    KernelPatcher::RouteRequest pageReq{"_cs_validate_page",
                                        reinterpret_cast<mach_vm_address_t>(wrapCsValidatePage),
                                        gOrgCsValidatePage};
    if (!patcher.routeMultipleLong(KernelPatcher::KernelID, &pageReq, 1)) {
        patcher.clearError();
        gOrgCsValidatePage = 0;
    }

    KernelPatcher::RouteRequest rangeReq{"_cs_validate_range",
                                         reinterpret_cast<mach_vm_address_t>(wrapCsValidateRange),
                                         gOrgCsValidateRange};
    if (!patcher.routeMultipleLong(KernelPatcher::KernelID, &rangeReq, 1)) {
        patcher.clearError();
        gOrgCsValidateRange = 0;
    }

    if (gOrgCsValidatePage != 0 || gOrgCsValidateRange != 0) {
        gStatus = {"UserSpace", SubsystemHealth::Active, "none", 2, 0};
    } else {
        gStatus = {"UserSpace", SubsystemHealth::Degraded, "cs_validate", 0, 1};
    }

    SYSLOG("TurboAPU", "UserPatchEngine: cs_validate_page=%d cs_validate_range=%d",
           gOrgCsValidatePage != 0 ? 1 : 0, gOrgCsValidateRange != 0 ? 1 : 0);

    DBGLOG("TurboAPU", "UserPatchEngine: health=%s metalSE=%d glFix=%d vda=%d vcn1=%d vcn1enc=%d vcn1hevcenc=%d vcn1avcenc=%d",
           subsystemHealthName(gStatus.health), flags.enableMetalSeFix ? 1 : 0, flags.enableGlDualSource ? 1 : 0,
           flags.enableVda ? 1 : 0, vcn1Params.decodeEnabled ? 1 : 0, vcn1Params.encodeEnabled ? 1 : 0,
           vcn1Params.hevcEncodeEnabled ? 1 : 0, vcn1Params.avcEncodeEnabled ? 1 : 0);
}

void UserPatchEngine::processApfs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
    if (!computeUserPatchFlags(Config::current()).enableApfsVerifyRestore) {
        return;
    }
#ifdef KERNEL
    // One-time wired allocation. If allocation fails the hook stays
    // installed but degrades to a well-logged pass-through.
    if (!gVerifyPool.init()) {
        SYSLOG("TurboAPU", "APFS verify: scratch pool allocation failed, hook falls back to pass-through");
        return;
    }
#endif
    PatchUtils::routeSymbolSafe(patcher, id, "_apfs_vnop_verify",
                                reinterpret_cast<mach_vm_address_t>(wrapApfsVnopVerify), gOrgApfsVnopVerify, slide, size);
}

void UserPatchEngine::publishDiagnostics(IORegistryEntry* target) {
    publishSubsystemDiagnostic(target, "turboapu-sub-userspace", gStatus);
}

const SubsystemStatus& UserPatchEngine::status() {
    return gStatus;
}

SharedCacheIdentity& UserPatchEngine::sharedCacheIdentity() {
    return gSharedCacheId;
}

bool UserPatchEngine::vcn1EncoderRulesReady(bool hevc) {
    if (gDisplayPatches.vcn1EncoderPatchesReady(hevc)) {
        return true;
    }
    uint32_t applied = 0U;
    uint32_t total   = 0U;
    gDisplayPatches.vcn1EncoderRuleStats(hevc, applied, total);
    if (total == 0U) {
        return false;
    }
    // Until the encoder command page has actually been validated and scanned its rules are
    // "pending": the cs_validate_page hook applies them before the first instruction on that page
    // executes, so the encode context may be created optimistically. Once the page has been
    // scanned and hits are still missing, the patterns do not match this driver build and the
    // context has to be rejected.
    return !__atomic_load_n(&gVcn1EncoderPageScanned, __ATOMIC_ACQUIRE);
}

bool UserPatchEngine::vcn1EncoderPageScanned() {
    return __atomic_load_n(&gVcn1EncoderPageScanned, __ATOMIC_ACQUIRE);
}

uint64_t UserPatchEngine::vcn1EncoderHostVnode() {
    return __atomic_load_n(&gVcn1EncoderHostVnode, __ATOMIC_ACQUIRE);
}

void UserPatchEngine::vcn1EncoderRuleStats(bool hevc, uint32_t& applied, uint32_t& total) {
    gDisplayPatches.vcn1EncoderRuleStats(hevc, applied, total);
}

uint32_t UserPatchEngine::debugRuleState(const char* label) {
    return gDisplayPatches.debugRuleState(label);
}

uint32_t UserPatchEngine::debugCompletedRuleCount() {
    return gDisplayPatches.debugCompletedRuleCount();
}

uint32_t UserPatchEngine::debugTotalHits() {
    return gDisplayPatches.totalHits();
}

bool UserPatchEngine::vcn1AvcEncodeGateEnabled() {
    return __atomic_load_n(&gVcn1AvcEncodeGate, __ATOMIC_ACQUIRE);
}

} // namespace TurboAPU::Subsystems::UserSpace
