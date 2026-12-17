//
//  ISubsystem.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/Config.hpp>
#include <Core/HardwareProfile.hpp>
#include <stddef.h>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_patcher.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IORegistryEntry.h>
#endif

namespace TurboAPU {

enum class SubsystemHealth : uint8_t {
    Uninitialized = 0,
    Active,
    Disabled,
    Degraded,
};

inline const char* subsystemHealthName(SubsystemHealth h) {
    switch (h) {
        case SubsystemHealth::Active:
            return "Active";
        case SubsystemHealth::Disabled:
            return "Disabled";
        case SubsystemHealth::Degraded:
            return "Degraded";
        default:
            return "Uninitialized";
    }
}

struct SubsystemStatus {
    const char* name {"unknown"};
    SubsystemHealth health {SubsystemHealth::Uninitialized};
    const char* degradeReason {"none"};
    uint32_t patchesApplied {0};
    uint32_t patchesRolledBack {0};

    void markActive(uint32_t applied) {
        health            = SubsystemHealth::Active;
        degradeReason     = "none";
        patchesApplied    = applied;
        patchesRolledBack = 0;
    }

    void markDisabled(const char* reason) {
        health        = SubsystemHealth::Disabled;
        degradeReason = reason != nullptr ? reason : "disabled";
    }

    /**
     * Records a degraded state.
     *
     * `appliedCount` and `rolledBackCount` are deliberately separate arguments:
     * the previous signature took a single count that callers filled with the
     * number of *applied* patches while the field is reported as `rollback`, so
     * the published diagnostic claimed N patches had been rolled back when in
     * fact N patches had been installed and none were reverted.
     */
    void markDegraded(const char* reason, uint32_t appliedCount = 0, uint32_t rolledBackCount = 0) {
        health            = SubsystemHealth::Degraded;
        degradeReason     = reason != nullptr ? reason : "abi-mismatch";
        patchesApplied    = appliedCount;
        patchesRolledBack = rolledBackCount;
    }
};

/**
 * Shared dyld_shared_cache identity shared between UBC static page patching
 * (UserPatchEngine) and VM dynamic cross-page address resolution (VP9 VM path).
 */
struct SharedCacheIdentity {
    uint8_t uuid[16] {};
    uint64_t baseAddress {0};
    uint64_t slide {0};
    bool resolved {false};

    void reset() {
        for (size_t i = 0; i < sizeof(uuid); ++i) {
            uuid[i] = 0;
        }
        baseAddress = 0;
        slide       = 0;
        resolved    = false;
    }
};

class ISubsystem {
public:
    virtual ~ISubsystem() = default;

    virtual const char* name() const                  = 0;
    virtual const SubsystemStatus& status() const     = 0;
    virtual void configure(const Config& cfg, const HardwareProfile& profile) = 0;

#ifdef KERNEL
    virtual bool attachKext(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) = 0;
    virtual void publishDiagnostics(IORegistryEntry* target) const = 0;
#endif
};

/**
 * Transport-agnostic sequencer for a two-phase patch transaction.
 *
 * Phase 1 asks the policy to resolve every staged entry; only if all of them
 * resolve does phase 2 ask it to apply anything. That ordering is the whole
 * point: a target kext with some functions wrapped and others native is far more
 * dangerous than one that was left completely untouched.
 *
 * Deliberately free of kernel types so host tests can drive it with a fake
 * policy and prove that one missing symbol means zero apply calls.
 */
template <typename Policy>
class TransactionCore {
public:
    explicit TransactionCore(Policy& p) : policy(p) {}

    bool run() {
        const size_t total = policy.stageCount();
        for (size_t i = 0; i < total; ++i) {
            if (!policy.resolveAt(i)) {
                return false; // nothing has been applied yet
            }
        }
        for (size_t i = 0; i < total; ++i) {
            if (!policy.applyAt(i, appliedCount)) {
                return false;
            }
            ++appliedCount;
        }
        return true;
    }

    uint32_t applied() const { return appliedCount; }

private:
    Policy& policy;
    uint32_t appliedCount {0};
};

#ifdef KERNEL
/**
 * Two-phase transactional patch helper enforcing graceful cross-version fallback.
 *
 * `routeRequired` only stages a request and never touches kernel memory.
 * `commit` resolves every staged symbol first and applies only afterwards.
 *
 * Residual window: the apply loop is not atomic. Lilu offers no per-route undo,
 * so a trampoline allocation failure mid-way is reported honestly as
 * Degraded(reason, applied=N, rollback=0) rather than silently swallowed.
 */
class PatchTransaction {
public:
    /// Maximum staged routes per transaction; the largest call site uses 20.
    static constexpr size_t kMaxRoutes = 40;

    PatchTransaction(KernelPatcher& p, SubsystemStatus& st) : patcher(p), status(st), policy {this}, core(policy) {}

    /**
     * Phase 0 — stage a route request. No side effects.
     * Returns false only when the request itself is malformed.
     */
    bool routeRequired(size_t id, const char* symbol, mach_vm_address_t replacement, mach_vm_address_t& org,
                       mach_vm_address_t slide = 0, size_t size = 0, bool longRoute = true) {
        if (symbol == nullptr) {
            rejectReason = "null-symbol";
            return false;
        }
        if (queued == 0) {
            kextId = id;
        } else if (id != kextId) {
            // Lilu routes one kext per routeMultiple call; mixing them would
            // silently route the second symbol against the wrong kinfo.
            rejectReason = "mixed-kext";
            return false;
        }
        if (queued >= kMaxRoutes) {
            rejectReason = "route-overflow";
            return false;
        }
        auto& r       = routes[queued++];
        r.symbol      = symbol;
        r.replacement = replacement;
        r.org         = &org;
        r.slide       = slide;
        r.size        = size;
        r.longRoute   = longRoute;
        return true;
    }

    /// Resolve everything, then apply. Returns true only if every route landed.
    bool commit() {
        if (rejectReason != nullptr) {
            SYSLOG("TurboAPU", "Subsystem %s: transaction rejected (%s)", status.name, rejectReason);
            status.markDegraded(rejectReason, 0, 0);
            return false;
        }
        if (queued == 0) {
            status.markActive(0);
            return true;
        }
        if (!core.run()) {
            return false;
        }
        status.markActive(core.applied());
        return true;
    }

    uint32_t applied() const { return core.applied(); }

private:
    struct RouteSpec {
        const char* symbol {nullptr};
        mach_vm_address_t replacement {0};
        mach_vm_address_t* org {nullptr};
        mach_vm_address_t slide {0};
        size_t size {0};
        bool longRoute {true};
    };

    /// Binds the generic sequencer to KernelPatcher and the diagnostic status.
    struct Policy {
        PatchTransaction* tx {nullptr};

        size_t stageCount() const { return tx->queued; }

        bool resolveAt(size_t i) {
            const auto& r = tx->routes[i];
            // Mirrors KernelPatcher::routeMultipleInternal: the ranged overload
            // rejects every address when start == 0 && size == 0, because it
            // tests `addr >= start && addr < start + size`.
            const mach_vm_address_t addr = (r.slide != 0 || r.size != 0)
                                               ? tx->patcher.solveSymbol(tx->kextId, r.symbol, r.slide, r.size, true)
                                               : tx->patcher.solveSymbol(tx->kextId, r.symbol);
            if (addr != 0) {
                return true;
            }
            tx->patcher.clearError();
            SYSLOG("TurboAPU", "Subsystem %s: unresolved %s, aborting before any patch is applied", tx->status.name,
                   r.symbol);
            tx->status.markDegraded(r.symbol, 0, 0);
            return false;
        }

        bool applyAt(size_t i, uint32_t appliedSoFar) {
            auto& r = tx->routes[i];
            KernelPatcher::RouteRequest req {r.symbol, r.replacement, *r.org};
            const bool ok = r.longRoute ? tx->patcher.routeMultipleLong(tx->kextId, &req, 1, r.slide, r.size)
                                        : tx->patcher.routeMultiple(tx->kextId, &req, 1, r.slide, r.size);
            if (!ok) {
                tx->patcher.clearError();
                SYSLOG("TurboAPU", "Subsystem %s: route failed for %s after %u applied", tx->status.name, r.symbol,
                       appliedSoFar);
                tx->status.markDegraded(r.symbol, appliedSoFar, 0);
                return false;
            }
            return true;
        }
    };

    KernelPatcher& patcher;
    SubsystemStatus& status;
    RouteSpec routes[kMaxRoutes] {};
    size_t queued {0};
    size_t kextId {0};
    const char* rejectReason {nullptr};
    Policy policy;
    TransactionCore<Policy> core;
};

inline void publishSubsystemDiagnostic(IORegistryEntry* target, const char* propKey, const SubsystemStatus& st) {
    if (target == nullptr || propKey == nullptr) {
        return;
    }
    char buf[128] {};
    snprintf(buf, sizeof(buf), "%s(applied=%u,rollback=%u,reason=%s)", subsystemHealthName(st.health),
             st.patchesApplied, st.patchesRolledBack, st.degradeReason != nullptr ? st.degradeReason : "none");
    target->setProperty(propKey, buf);
}
/**
 * Diagnostic-only structured property, gated on -tadbg.
 *
 * -tadump is a panic probe and must never be needed just to read a counter; -tadbg is
 * the supported switch for IORegistry telemetry, and it is also what the user's boot
 * args already carry. Everything published here is an observation, never a knob.
 */
inline void publishDiagnosticProperty(IORegistryEntry* target, const char* propKey, const char* value) {
    if (target == nullptr || propKey == nullptr || value == nullptr) {
        return;
    }
    target->setProperty(propKey, value);
}
#endif

} // namespace TurboAPU
