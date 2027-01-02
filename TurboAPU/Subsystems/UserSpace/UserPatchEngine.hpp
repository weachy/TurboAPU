//
//  UserPatchEngine.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/Config.hpp>
#include <Core/HardwareProfile.hpp>
#include <Core/ISubsystem.hpp>
#include <stddef.h>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_mach.hpp>
#include <Headers/kern_patcher.hpp>
#include <IOKit/IOLocks.h>
#include <IOKit/IORegistryEntry.h>
#include <sys/vnode.h>
#endif

namespace TurboAPU::Subsystems::UserSpace {

/**
 * Which on-disk image a patch rule applies to. Lives here rather than in
 * DisplayPatches.hpp because both the rule set and the vnode classifier need it.
 */
enum class PatchTargetKind : uint8_t {
    SharedCache = 0,
    GlDriver    = 1,
};

enum class PatchGroupKind : uint8_t {
    AnyUser = 0,
    Metal   = 1,
    OpenGL  = 2,
    Vda     = 3,
};

enum class PatchParamKind : uint8_t {
    None            = 0,
    ShaderEngines   = 1,
    AddrLibCs2      = 2,
    Vcn1DecodeGate  = 3,
    Vcn1EncodeGate  = 4,
    Vcn1HevcEncodeGate = 5,
    /// VCN 1.0 H.264/AVC encoder hard-rate-control stub (-tavcn1 + -tavcn1avcenc).
    /// Deliberately NOT counted as a required rule by vcn1EncoderRuleStats(): the stub lives on
    /// lazily validated VADriver2 pages (addPacket page 0x10B40000 and cave page 0x10B96000) and
    /// must never gate AVC encode context acceptance.
    Vcn1AvcEncodeGate = 6,
};

struct PatchVariantSpec {
    uint32_t darwinMin {0};
    uint32_t darwinMax {0};
    const uint8_t* pattern {nullptr};
    const uint8_t* mask {nullptr};
    size_t patternLen {0};
    size_t anchorOffset {0};
    uint16_t patchOffset {0};
    const uint8_t* patch {nullptr};
    uint8_t patchLen {0};
    /// Optional page qualification: when non-zero, the rule only runs on this
    /// absolute file page offset (e.g. a specific AMDRadeonVADriver2 code page).
    uint32_t filePageOffset {0};
};

struct PatchRuleSpec {
    const char* id {nullptr};
    PatchGroupKind group {PatchGroupKind::AnyUser};
    PatchTargetKind target {PatchTargetKind::SharedCache};
    PatchParamKind param {PatchParamKind::None};
    uint8_t maxHits {1};
    uint8_t coreMinHits {0};
    const PatchVariantSpec* variants {nullptr};
    size_t variantCount {0};
};

struct UserPatchFlags {
    bool enableMetalSeFix {true};
    bool enableGlDualSource {true};
    bool enableVda {true};
    bool enableApfsVerifyRestore {true};
};

/**
 * Lock-free fixed-capacity slot allocator using an atomic bitmask.
 * Returns a slot index in [0, NumSlots) on success, or -1 when all slots are
 * busy so the caller can fall back to a locked slow path.
 */
template <uint32_t NumSlots>
class ScratchSlotAllocator {
    static_assert(NumSlots > 0 && NumSlots <= 32, "NumSlots must fit in a 32-bit mask");

public:
    int acquireSlot() {
        uint32_t mask = __atomic_load_n(&busyMask, __ATOMIC_RELAXED);
        const uint32_t validMask = (NumSlots == 32U) ? 0xFFFFFFFFU : ((1U << NumSlots) - 1U);
        while (true) {
            const uint32_t freeMask = (~mask) & validMask;
            if (freeMask == 0U) {
                return -1;
            }
            const uint32_t idx = static_cast<uint32_t>(__builtin_ctz(freeMask));
            if (__atomic_compare_exchange_n(&busyMask, &mask, mask | (1U << idx), true, __ATOMIC_ACQUIRE,
                                              __ATOMIC_RELAXED)) {
                return static_cast<int>(idx);
            }
        }
    }

    void releaseSlot(int idx) {
        if (idx >= 0 && static_cast<uint32_t>(idx) < NumSlots) {
            __atomic_fetch_and(&busyMask, ~(1U << static_cast<uint32_t>(idx)), __ATOMIC_RELEASE);
        }
    }

private:
    uint32_t busyMask {0};
};

inline constexpr UserPatchFlags computeUserPatchFlags(const Config& cfg) {
    const bool metalSeFix   = true;
    const bool glDualSource = !cfg.disableGlFix;
    const bool vda          = !cfg.disableVda;

    // On macOS 26+, dyld_shared_cache lives on the Cryptex OS DMG and also
    // undergoes APFS verification via _apfs_vnop_verify, so any active
    // user-space patch target requires the APFS verify-restore hook.
    const bool anyUserTargeted = metalSeFix || glDualSource || vda;

    return {metalSeFix, glDualSource, vda, anyUserTargeted};
}

/**
 * Strictly matches Apple's dyld_shared_cache path without matching unrelated
 * binaries such as /usr/lib/dyld or libdyld.dylib.
 */
inline bool isDyldSharedCachePath(const char* path) {
    if (path == nullptr) {
        return false;
    }
    const char needle[] = "dyld_shared_cache";
    for (const char* p = path; *p != '\0'; ++p) {
        size_t i = 0;
        while (needle[i] != '\0' && p[i] == needle[i]) {
            ++i;
        }
        if (needle[i] == '\0') {
            return true;
        }
    }
    return false;
}

/**
 * Matches Apple's architecture-specific GLDriver bundle binary for OpenGL
 * Dual-Source blending and shader-engine topology patching.
 */
inline bool isGlDriverPath(const char* path, ApuArchitecture arch = ApuArchitecture::VegaGfx9) {
    if (path == nullptr) {
        return false;
    }
    const char* needle = (arch == ApuArchitecture::Rdna2Gfx103) ? "AMDRadeonX6000GLDriver" : "AMDRadeonX5000GLDriver";
    for (const char* p = path; *p != '\0'; ++p) {
        size_t i = 0;
        while (needle[i] != '\0' && p[i] == needle[i]) {
            ++i;
        }
        if (needle[i] == '\0') {
            return true;
        }
    }
    return false;
}

/**
 * Records a successfully patched UBC 4KB page site so that if XNU evicts
 * the clean page under memory pressure and later re-faults it from disk,
 * reapplyCachedSite() restores the patch in O(1) without re-scanning.
 * Multiple sites on the same 4KB page (or hash collisions) are linked via
 * 1-based nextInPage indices.
 */
struct CachedSite {
    uint64_t pageTag {0};
    /// Owning vnode pointer and page-aligned file offset are needed by the APFS
    /// vnop_verify restore path: it presents a file range, not a UBC page tag.
    uint64_t vnodeKey {0};
    uint64_t filePageOffset {0};
    uint32_t nextInPage {0};
    uint16_t pageOffset {0};
    uint8_t length {0};
    /// Bytes as they were before our first rewrite of this site. Only GLDriver
    /// sites need this for on-disk verification, but capturing it uniformly keeps
    /// the hot page-in path free of target-kind branching.
    // VCN1 AVC rate-control cave patches reach 255 bytes (vda-rc24-code-1..4;
    // vda-rc-probe-logger is 142 bytes). Keep every patch recordable so an
    // evicted UBC shared-cache page is re-applied completely by reapplyCachedSite().
    static constexpr uint32_t kMaxPatchLen = 256;
    uint8_t original[kMaxPatchLen] {};
    uint8_t replacement[kMaxPatchLen] {};
    bool valid {false};
};

/**
 * Fixed-size O(1) open-addressing cache for patched 4KB page tags.
 * IMPORTANT: kCapacity MUST remain a power of 2 because slotFor() uses bitwise
 * masking (`& (kCapacity - 1)`) instead of modulo, avoiding division in the
 * hot _cs_validate_page kernel path. Zero heap allocation by design.
 *
 * Concurrency: _cs_validate_page / _cs_validate_range are invoked on arbitrary
 * threads, so every accessor takes a spin lock. IOSimpleLock is used instead of
 * a mutex because blocking inside a page-in path risks a re-entrant fault
 * deadlock; the critical sections are a few array writes, so spinning is cheap.
 * Host builds compile the lock away.
 */
class PagePatchCache {
public:
    static constexpr uint32_t kCapacity = 512;
    static constexpr uint32_t kMaxSites = 256;

#ifdef KERNEL
    /// Allocates the spin lock. Safe to call repeatedly; call before first use.
    void init() {
        if (lock == nullptr) {
            lock = IOSimpleLockAlloc();
            if (lock == nullptr) {
                SYSLOG("TurboAPU", "PagePatchCache: IOSimpleLockAlloc failed, cache runs unprotected");
            }
        }
    }
#endif

    void clear() {
        Guard guard {lockHandle()};
        for (uint32_t i = 0; i < kCapacity; ++i) {
            slots[i] = 0;
        }
        for (uint32_t i = 0; i < kMaxSites; ++i) {
            sites[i] = {};
        }
        siteCount          = 0;
        reapplyCount       = 0;
        discoveryCompleted = false;
    }

    static uint64_t makePageTag(uint64_t vnodeKey, uint64_t fileOffset) {
        const uint64_t h = (vnodeKey * 0x9e3779b97f4a7c15ULL) ^ (fileOffset >> 12);
        return h == 0 ? 1ULL : h;
    }

    bool recordCachedSite(uint64_t pageTag, uint16_t pageOffset, const uint8_t* bytes, uint8_t len,
                          const uint8_t* original = nullptr, uint64_t vnodeKey = 0,
                          uint64_t filePageOffset = 0) {
        if (pageTag == 0 || bytes == nullptr || len == 0 || static_cast<size_t>(len) > sizeof(CachedSite::replacement)) {
            return false;
        }
        // Capacity must be re-checked under the lock: two threads first-scanning
        // different pages could otherwise both pass the check and overflow sites[].
        Guard guard {lockHandle()};
        if (siteCount >= kMaxSites) {
            return false;
        }
        const uint32_t slot       = slotFor(pageTag);
        const uint32_t idx        = siteCount++;
        sites[idx].pageTag        = pageTag;
        sites[idx].vnodeKey       = vnodeKey;
        sites[idx].filePageOffset = filePageOffset;
        sites[idx].nextInPage     = slots[slot];
        sites[idx].pageOffset     = pageOffset;
        sites[idx].length         = len;
        sites[idx].valid          = true;
        for (uint8_t i = 0; i < len; ++i) {
            sites[idx].replacement[i] = bytes[i];
            sites[idx].original[i]    = original != nullptr ? original[i] : bytes[i];
        }
        slots[slot] = idx + 1; // 1-based index; 0 means empty
        return true;
    }

    /**
     * APFS verify-restore helper. `source` is the caller's verification buffer
     * covering [rangeStart, rangeStart + sourceSize). For every recorded site
     * owned by `vnodeKey` whose current bytes still match our replacement, the
     * untouched original bytes are written into `scratch` at the same relative
     * position. Returns the number of sites restored; zero means the buffer can
     * be passed through unchanged. Never allocates and never takes a vnode lock.
     */
    uint32_t copyOriginalsForRange(uint64_t vnodeKey, uint64_t rangeStart, const uint8_t* source,
                                   size_t sourceSize, uint8_t* scratch, size_t scratchSize) const {
        if (vnodeKey == 0 || source == nullptr || scratch == nullptr || sourceSize == 0 ||
            sourceSize > scratchSize) {
            return 0;
        }
        const uint64_t rangeEnd = rangeStart + sourceSize;
        if (rangeEnd < rangeStart) {
            return 0;
        }
        Guard guard {lockHandle()};
        uint32_t restored = 0;
        for (uint32_t i = 0; i < siteCount; ++i) {
            const auto& site = sites[i];
            if (!site.valid || site.vnodeKey != vnodeKey || site.length == 0 ||
                static_cast<size_t>(site.length) > sizeof(CachedSite::original)) {
                continue;
            }
            const uint64_t absolute = site.filePageOffset + site.pageOffset;
            if (absolute < rangeStart || absolute >= rangeEnd) {
                continue;
            }
            const uint64_t relative = absolute - rangeStart;
            if (relative + site.length > sourceSize) {
                continue;
            }
            const auto* cursor = source + static_cast<size_t>(relative);
            bool matches = true;
            for (uint8_t j = 0; j < site.length; ++j) {
                if (cursor[j] != site.replacement[j]) {
                    matches = false;
                    break;
                }
            }
            if (!matches) {
                continue;
            }
            for (uint8_t j = 0; j < site.length; ++j) {
                scratch[static_cast<size_t>(relative) + j] = site.original[j];
            }
            ++restored;
        }
        return restored;
    }

    /**
     * Returns a pointer into the append-only site array. The pointer stays valid
     * after the lock is released because entries are never moved or invalidated
     * until clear(), which only runs once during load.
     */
    const CachedSite* findCachedSite(uint64_t pageTag, uint64_t vnodeKey = 0, uint64_t filePageOffset = 0) const {
        if (pageTag == 0) {
            return nullptr;
        }
        Guard guard {lockHandle()};
        uint32_t oneBased = slots[slotFor(pageTag)];
        while (oneBased != 0 && oneBased <= siteCount) {
            const auto& site = sites[oneBased - 1];
            if (site.valid && site.pageTag == pageTag &&
                (vnodeKey == 0 || (site.vnodeKey == vnodeKey && site.filePageOffset == filePageOffset))) {
                return &site;
            }
            oneBased = site.nextInPage;
        }
        return nullptr;
    }

    bool reapplyCachedSite(uint64_t pageTag, uint8_t* pageData, size_t pageSize,
                           uint64_t vnodeKey = 0, uint64_t filePageOffset = 0) {
        if (pageTag == 0 || pageData == nullptr) {
            return false;
        }
        uint16_t matchedIdx[32] {};
        size_t matchCount = 0;
        {
            Guard guard {lockHandle()};
            uint32_t oneBased = slots[slotFor(pageTag)];
            while (oneBased != 0 && oneBased <= siteCount) {
                const auto& site = sites[oneBased - 1];
                if (site.valid && site.pageTag == pageTag &&
                    (vnodeKey == 0 || (site.vnodeKey == vnodeKey && site.filePageOffset == filePageOffset)) &&
                    static_cast<size_t>(site.pageOffset) + site.length <= pageSize) {
                    bool hasDistinctOriginal = false;
                    for (uint8_t i = 0; i < site.length; ++i) {
                        if (site.original[i] != site.replacement[i]) {
                            hasDistinctOriginal = true;
                            break;
                        }
                    }
                    bool matchesOriginal = true;
                    if (hasDistinctOriginal) {
                        for (uint8_t i = 0; i < site.length; ++i) {
                            if (pageData[site.pageOffset + i] != site.original[i]) {
                                matchesOriginal = false;
                                break;
                            }
                        }
                    }
                    if (matchesOriginal) {
                        if (matchCount < (sizeof(matchedIdx) / sizeof(matchedIdx[0]))) {
                            matchedIdx[matchCount++] = static_cast<uint16_t>(oneBased - 1);
                        }
                        ++reapplyCount;
                    }
                }
                oneBased = site.nextInPage;
            }
        }
        if (matchCount == 0) {
            return false;
        }
#ifdef KERNEL
        MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock);
#endif
        for (size_t m = 0; m < matchCount; ++m) {
            const auto& site = sites[matchedIdx[m]];
            for (uint8_t i = 0; i < site.length; ++i) {
                pageData[site.pageOffset + i] = site.replacement[i];
            }
        }
#ifdef KERNEL
        MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
#endif
        return true;
    }

    void setDiscoveryCompleted(bool done) {
        Guard guard {lockHandle()};
        discoveryCompleted = done;
    }

    bool isDiscoveryCompleted() const {
        Guard guard {lockHandle()};
        return discoveryCompleted;
    }

    uint32_t recordedSites() const {
        Guard guard {lockHandle()};
        return siteCount;
    }

    uint32_t reappliedCount() const {
        Guard guard {lockHandle()};
        return reapplyCount;
    }

private:
    /**
     * Scoped spin-lock holder. Takes a `void*` so the same call sites compile on
     * host builds, where no lock exists.
     */
    class Guard {
    public:
        explicit Guard(void* l) : lock(l) {
#ifdef KERNEL
            if (lock != nullptr) {
                IOSimpleLockLock(static_cast<IOSimpleLock*>(lock));
            }
#endif
        }

        ~Guard() {
#ifdef KERNEL
            if (lock != nullptr) {
                IOSimpleLockUnlock(static_cast<IOSimpleLock*>(lock));
            }
#endif
        }

        Guard(const Guard&)            = delete;
        Guard& operator=(const Guard&) = delete;

    private:
        [[maybe_unused]] void* lock {nullptr};
    };

    void* lockHandle() const {
#ifdef KERNEL
        return lock;
#else
        return nullptr;
#endif
    }

    static uint32_t slotFor(uint64_t tag) {
        tag ^= tag >> 33;
        tag *= 0xff51afd7ed558ccdULL;
        tag ^= tag >> 33;
        return static_cast<uint32_t>(tag) & (kCapacity - 1);
    }

    uint32_t slots[kCapacity] {};
    CachedSite sites[kMaxSites] {};
    uint32_t siteCount {0};
    uint32_t reapplyCount {0};
    bool discoveryCompleted {false};
#ifdef KERNEL
    IOSimpleLock* lock {nullptr};
#endif
};

#ifdef KERNEL
/**
 * Caches the vnode_t of the two images we patch so the page-in hot path can
 * identify them by pointer equality instead of calling vnode_getname(), which
 * allocates memory and takes the vnode lock inside a path that usually already
 * holds it.
 *
 * Unknown vnodes are probed by name at most once while targets are still being
 * discovered; repeats are remembered in a small negative cache. Once both
 * targets are known every other vnode is rejected with no lookup at all.
 */
class VnodeClassifier {
public:
    static constexpr size_t kSharedCacheCapacity = 24;
    static constexpr size_t kRejectedCapacity    = 256; // Power of 2 for direct-mapped O(1) negative cache

    static inline size_t rejectedSlot(vnode_t vp) {
        const uintptr_t raw = reinterpret_cast<uintptr_t>(vp);
        return ((raw >> 6U) ^ (raw >> 14U)) & (kRejectedCapacity - 1U);
    }

    void init() {
        if (lock == nullptr) {
            lock = IOSimpleLockAlloc();
        }
    }

    void reset() {
        if (lock != nullptr) {
            IOSimpleLockLock(lock);
        }
        sharedCacheCount = 0;
        glDriver         = nullptr;
        rejectedCount    = 0;
        nameProbes       = 0;
        targetArch       = static_cast<uint8_t>(ApuArchitecture::VegaGfx9);
        for (size_t i = 0; i < kSharedCacheCapacity; ++i) {
            sharedCaches[i] = nullptr;
        }
        for (size_t i = 0; i < kRejectedCapacity; ++i) {
            rejected[i] = nullptr;
        }
        if (lock != nullptr) {
            IOSimpleLockUnlock(lock);
        }
    }

    void setTargetArchitecture(ApuArchitecture arch) {
        __atomic_store_n(&targetArch, static_cast<uint8_t>(arch), __ATOMIC_RELEASE);
    }

    /// True when `vp` belongs to a patch target; `kind` is set accordingly.
    bool classify(vnode_t vp, PatchTargetKind& kind) {
        if (vp == nullptr) {
            return false;
        }
        const size_t scCount = __atomic_load_n(&sharedCacheCount, __ATOMIC_ACQUIRE);
        for (size_t i = 0; i < scCount; ++i) {
            if (sharedCaches[i] == vp) {
                kind = PatchTargetKind::SharedCache;
                return true;
            }
        }
        if (vp == __atomic_load_n(&glDriver, __ATOMIC_ACQUIRE)) {
            kind = PatchTargetKind::GlDriver;
            return true;
        }
        const size_t slot = rejectedSlot(vp);
        if (__atomic_load_n(&rejected[slot], __ATOMIC_ACQUIRE) == vp) {
            return false;
        }
        const char* name = vnode_getname(vp);
        if (name == nullptr) {
            return false;
        }
        const bool isCache = isDyldSharedCachePath(name);
        const auto arch    = static_cast<ApuArchitecture>(__atomic_load_n(&targetArch, __ATOMIC_ACQUIRE));
        const bool isGl    = !isCache && isGlDriverPath(name, arch);
        vnode_putname(name);
        __atomic_fetch_add(&nameProbes, 1, __ATOMIC_RELAXED);

        if (lock != nullptr) {
            IOSimpleLockLock(lock);
        }
        if (isCache) {
            bool exists = false;
            for (size_t i = 0; i < sharedCacheCount; ++i) {
                if (sharedCaches[i] == vp) {
                    exists = true;
                    break;
                }
            }
            if (!exists && sharedCacheCount < kSharedCacheCapacity) {
                const size_t idx = sharedCacheCount;
                sharedCaches[idx] = vp;
                __atomic_store_n(&sharedCacheCount, idx + 1, __ATOMIC_RELEASE);
            }
            if (lock != nullptr) {
                IOSimpleLockUnlock(lock);
            }
            kind = PatchTargetKind::SharedCache;
            return true;
        }
        if (isGl) {
            __atomic_store_n(&glDriver, vp, __ATOMIC_RELEASE);
            if (lock != nullptr) {
                IOSimpleLockUnlock(lock);
            }
            kind = PatchTargetKind::GlDriver;
            return true;
        }
        __atomic_store_n(&rejected[rejectedSlot(vp)], vp, __ATOMIC_RELEASE);
        if (lock != nullptr) {
            IOSimpleLockUnlock(lock);
        }
        return false;
    }

    /// Pointer-only query for the APFS verify path: never calls vnode_getname
    /// and never allocates, so it is safe on the verification hot path.
    bool isGlDriver(vnode_t vp) const { return vp != nullptr && vp == __atomic_load_n(&glDriver, __ATOMIC_ACQUIRE); }

    bool isPatchedTarget(vnode_t vp) const {
        if (vp == nullptr) {
            return false;
        }
        if (vp == __atomic_load_n(&glDriver, __ATOMIC_ACQUIRE)) {
            return true;
        }
        const size_t scCount = __atomic_load_n(&sharedCacheCount, __ATOMIC_ACQUIRE);
        for (size_t i = 0; i < scCount; ++i) {
            if (sharedCaches[i] == vp) {
                return true;
            }
        }
        return false;
    }

    uint32_t probeCount() const { return __atomic_load_n(&nameProbes, __ATOMIC_RELAXED); }
    bool fullyResolved() const {
        return __atomic_load_n(&sharedCacheCount, __ATOMIC_ACQUIRE) > 0 &&
               __atomic_load_n(&glDriver, __ATOMIC_ACQUIRE) != nullptr;
    }

private:
    vnode_t sharedCaches[kSharedCacheCapacity] {};
    size_t sharedCacheCount {0};
    vnode_t glDriver {nullptr};
    vnode_t rejected[kRejectedCapacity] {};
    size_t rejectedCount {0};
    uint32_t nameProbes {0};
    uint8_t targetArch {static_cast<uint8_t>(ApuArchitecture::VegaGfx9)};
    IOSimpleLock* lock {nullptr};
};

class UserPatchEngine {
public:
    static void processPatcher(KernelPatcher& patcher);
    static void processApfs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size);
    static void publishDiagnostics(IORegistryEntry* target);
    static const SubsystemStatus& status();
    static SharedCacheIdentity& sharedCacheIdentity();
    /// VCN 1.0 encoder page patch readiness (queried by the VCN context gate).
    static bool vcn1EncoderRulesReady(bool hevc);
    static bool vcn1EncoderPageScanned();
    static uint64_t vcn1EncoderHostVnode();
    static void vcn1EncoderRuleStats(bool hevc, uint32_t& applied, uint32_t& total);
    static uint32_t debugRuleState(const char* label);
    static uint32_t debugCompletedRuleCount();
    static uint32_t debugTotalHits();
    static bool vcn1AvcEncodeGateEnabled();
};
#endif

} // namespace TurboAPU::Subsystems::UserSpace
