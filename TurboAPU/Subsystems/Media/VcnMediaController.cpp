//
//  VcnMediaController.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Subsystems/Media/VcnMediaController.hpp>
#include <Subsystems/UserSpace/UserPatchEngine.hpp>
#include <Core/Config.hpp>
#include <Core/PatchUtils.hpp>
#include <Core/PatternMatch.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <kern/task.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <libkern/OSAtomic.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdio.h>
#include <string.h>
#include <sys/proc.h>
#include <sys/sysctl.h>

SYSCTL_DECL(_debug);

namespace TurboAPU::Subsystems::Media {

namespace {

const char* gMediaStatus {"unknown"};

bool gVcnRequested {false};
bool gX5000Ready {false};
bool gX6000Ready {false};
bool gX6000LoadAttempted {false};
bool gVcn2Allocated {false};
bool gVcn1Mode {false};
bool gVcn1HwLibsMode {false};
VcnCodecCapabilities gCodecCaps {};
uint32_t gVcn1EncodeContextsOk {0};
uint32_t gVcn1EncodeContextsRejected {0};
uint32_t gVcn1AvcEncodeContextsOk {0};
uint32_t gVcn1HevcEncodeContextsOk {0};
uint32_t gVcn1StopSkipped {0};
uint32_t gVcn1ContextsCooldownRejected {0};

// VCN video-context concurrency quota (vcnmaxctx, default 6, range 1..16).
// Tracks active VCN video contexts with owning PID/process name, rejects excess context starts so
// VideoToolbox falls back to software decode instead of overloading the VCN 1.0 firmware, and exposes
// the live active-owner state in IORegistry diagnostics.
constexpr uint32_t kVcn1MaxTrackedVideoContexts = 16U;
constexpr int32_t  kVcn1DefaultMaxVideoContexts = 6;
void* gVcn1ActiveContextSlots[kVcn1MaxTrackedVideoContexts] {};
int32_t gVcn1ActiveContextPids[kVcn1MaxTrackedVideoContexts] {};
char gVcn1ActiveContextNames[kVcn1MaxTrackedVideoContexts][16] {};
int32_t gVcn1ActiveVideoContexts {0};
int32_t gVcn1MaxVideoContexts {kVcn1DefaultMaxVideoContexts};
uint32_t gVcn1QuotaFallbacks {0U};
bool gVcn1QuotaInitialized {false};

// ---- VCN 1.0 self-healing ----
// A VCN1 decode submission the firmware never completes leaves VCN0Dec with a pending HW timestamp.
// IOAcceleratorFamily2 then restarts the channel every few seconds while waiting threads hold GPU
// locks, and the resulting IPI/NMI starvation freezes the system (pmap watchdog panic). Mitigation:
// retire stuck timestamps lock-free, enter a 15 s cooldown so new VideoToolbox contexts fall back to
// software decode, and withdraw media capabilities after 3 consecutive reset/timeout events without a
// clean video context stop in between.
constexpr uint64_t kVcnCooldownNs = 15000000000ULL;
constexpr uint32_t kVcnMaxConsecutiveResets = 3U;
constexpr int kVcnStampIdxFirst = 12; // AMDAccelEventMachine stamp index: VCN0Dec
constexpr int kVcnStampIdxLast  = 14; // VCN0Dec / VCN0Enc / VCN0EncLLQ
constexpr uint32_t kVcnChannelDec = 8U;
constexpr uint32_t kVcnChannelEnc = 9U;
constexpr uint32_t kVcnChannelEncLlq = 10U;
constexpr uint32_t kVcnChannelJpeg = 12U;

uint32_t gVcnSelfHealEvents {0U};
uint32_t gVcnConsecutiveResets {0U};
uint64_t gVcnCooldownUntilNs {0ULL};
uint32_t gVcnMediaFailure {0U}; // 0 = healthy; non-zero = permanent software fallback reason
uint32_t gVcnWaitsRetired {0U};
uint32_t gVcnWaitTimeouts {0U};
uint32_t gVcnReplaysRetired {0U};
uint32_t gVcnWaitTimeoutPending {0U};
uint32_t gVcnSelfHealHooks {0U};
// 0.7.9: per-ring stuck state for AMDAccelEventMachine::waitForStamp (stamp index 12=VCN0Dec,
// 13=VCN0Enc, 14=VCN0EncLLQ). While a ring is marked stuck every wait for a stamp at or below
// the recorded value retires cleanly instead of blocking finishAllStamps()/contextStop() under
// the accelerator locks (which froze WindowServer in the 17:57 incident). Healthy rings keep
// waiting normally, unlike 0.7.7's global cooldown short-circuit that forged encoder waits.
constexpr uint32_t kVcnStuckAnyStamp = 0xFFFFFFFFU;
uint32_t gVcnStuckStamp[3] {0U, 0U, 0U};
uint32_t gVcnStampTimeouts {0U};
uint32_t gVcnStampSkips {0U};
uint32_t gVcnStampRecoveries {0U};
IORegistryEntry* gAccelEntry {nullptr};

// Runtime diagnostics (0.7.8): the registry snapshot published at kext load used to stay frozen
// because every counter below was updated from hooks that never refreshed the IORegistry entry.
IORegistryEntry* gDiagTarget {nullptr};
uint64_t gLastDiagRefreshNs {0ULL};
uint32_t gLastTimeoutStamp {0U};
uint32_t gLastTimeoutCompleted {0U};
uint32_t gLastTimeoutCh {0U};
uint32_t gLastTimeoutCount {0U};
uint32_t gLastResetCh {0U};
uint32_t gLastResetRings {0U};
uint32_t gLastResetOk {0U};
uint32_t gLastGroupResetCh {0U};
uint32_t gLastGroupResetMask {0U};
uint32_t gEncCommits {0U};
uint32_t gEncCommitFlags2 {0U};
uint32_t gEncCommitZeroIb {0U};
uint32_t gEncCommitBadFlags {0U};
uint32_t gEncLastFlags {0U};
uint32_t gEncLastIbSize {0U};
uint32_t gEncLastTs {0U};
uint32_t gEncFirstFlags {0U};
uint32_t gEncFirstIbSize {0U};
uint32_t gEncFirstTs {0U};
uint32_t gDecCommits {0U};
uint32_t gDecCommitFlags2 {0U};
uint32_t gDecCommitZeroIb {0U};
uint32_t gDecLastFlags {0U};
uint32_t gDecLastIbSize {0U};
uint32_t gDecLastTs {0U};
char gEncInfoDump[0xA1] {};
bool gEncInfoDumpDone {false};
bool gEncInfoDumpPending {false};

constexpr uint32_t kVcnTraceSlots = 24U;
constexpr size_t kVcnTraceLen = 88U;
char gVcnTrace[kVcnTraceSlots][kVcnTraceLen] {};
uint32_t gVcnTraceTotal {0U};
IOLock* gVcnTraceLock {nullptr};

const OSMetaClass* gVcn2EngineMC {nullptr};
const OSMetaClass* gX6000SharedMC {nullptr};
const OSMetaClass* gX5000ClientMC {nullptr};
const OSMetaClass* gX6000ClientMC {nullptr};

struct MetaClassPair {
    const OSMetaClass* x5000;
    const OSMetaClass* x6000;
};
MetaClassPair gMetaPairs[4] {};

using NewVideoContextFn = void* (*)(void*);
using ChannelWaitStampFn = bool (*)(void*, uint32_t);
using ChannelSubmitFn = uint64_t (*)(void*, void*);
using AccelWaitStampFn = IOReturn (*)(void*, int, uint32_t, uint32_t*);
using VideoContextStartFn = bool (*)(void*);
using VideoContextStopFn = void (*)(void*);
using NewObjFn = void* (*)();
using SafeMetaCastFn = OSMetaClassBase* (*)(const OSMetaClassBase*, const OSMetaClass*);
using ClientLifecycleFn = bool (*)(void*, void*);
using ClientStopFn = void (*)(void*, void*);
using SurfaceCopyFn = uint64_t (*)(void*, void*, uint64_t, void*);
using CreateSmlFn = void* (*)(uint32_t);
using NotifyGfxAccessFn = void (*)(void*);
using InitVmInvalidateFn = void (*)(void*);
using ResetAndReplayFn = uint32_t (*)(void*);
using VcnQueueOpFn = bool (*)(void*, uint32_t);
using VcnBoolFn = bool (*)(void*);
using CommitIcbFn = uint32_t (*)(void*, void*);
using EngineResetFn = bool (*)(void*, uint32_t, uint32_t*);
using HwInitRingFn = uint32_t (*)(void*);
using InitVcnContextFn = bool (*)(void*, void*, void*, void*);
using Vcn1WaitForIdleFn = int (*)(void*);
using CheckTimestampsFn = void (*)(void*);
using VcnEngineIsIdleFn = bool (*)(void*);
using VcnGetHwChannelFn = void* (*)(void*, uint32_t);
using VcnChannelIsEmptyFn = bool (*)(void*);

struct VmFaultInfo {
    uint64_t address;
    uint32_t vmid;
    uint32_t access;
    uint32_t client;
    uint32_t status;
};
static_assert(sizeof(VmFaultInfo) == 0x18U && offsetof(VmFaultInfo, status) == 0x14U, "VmFaultInfo ABI");

using GetVmFaultInfoFn = bool (*)(void*, uint32_t, VmFaultInfo*);
using ClearVmFaultFn = void (*)(void*, uint32_t);

NewVideoContextFn gOrgX5000NewVideoContext {nullptr};
NewVideoContextFn gX6000NewVideoContext {nullptr};
NewObjFn gOrgNewShared {nullptr};
NewObjFn gOrgNewClient {nullptr};
SafeMetaCastFn gOrgSafeMetaCast {nullptr};
ClientLifecycleFn gX5000ClientStart {nullptr};
ClientLifecycleFn gOrgX6000ClientStart {nullptr};
ClientStopFn gX5000ClientStop {nullptr};
ClientStopFn gOrgX6000ClientStop {nullptr};
StableClockFn gX5000StableClock {nullptr};
mach_vm_address_t gOrgX6000StableClock {0};
SurfaceCopyFn gX5000SurfaceCopy {nullptr};
SurfaceCopyFn gOrgX6000SurfaceCopy {nullptr};
CreateSmlFn gOrgCreateSml5000 {nullptr};
CreateSmlFn gX6000CreateSml {nullptr};
NotifyGfxAccessFn gX5000NotifyGfxAccess {nullptr};
InitVmInvalidateFn gOrgInitVmInvalidate {nullptr};
ResetAndReplayFn gOrgResetAndReplay {nullptr};
ResetAndReplayFn gOrgX6000ResetAndReplay {nullptr};
VcnQueueOpFn gVcnStopQueue {nullptr};
VcnQueueOpFn gVcnStartQueue {nullptr};
VcnBoolFn gVcnEnableTimestampIrq {nullptr};
CommitIcbFn gOrgCommitVcn2Dec {nullptr};
CommitIcbFn gOrgCommitVcn2Enc {nullptr};
EngineResetFn gOrgEngineReset {nullptr};
HwInitRingFn gOrgHwInitRing {nullptr};
HwInitRingFn gOrgHwResetRing {nullptr};
VcnQueueOpFn gVcnInitHardware {nullptr};
VcnQueueOpFn gVcnReleaseHardware {nullptr};
InitVcnContextFn gOrgInitVcnContext {nullptr};
Vcn1WaitForIdleFn gOrgVcn1DecodeWait {nullptr};
Vcn1WaitForIdleFn gOrgVcn1EncodeWait {nullptr};
Vcn1WaitForIdleFn gOrgVcn1EnhanceWait {nullptr};
Vcn1WaitForIdleFn gOrgVcn1JpegWait {nullptr};
ChannelWaitStampFn gOrgWaitForHwStamp {nullptr};
ChannelSubmitFn gOrgChannelSubmit {nullptr};
AccelWaitStampFn gOrgAccelWaitForStamp {nullptr};
CheckTimestampsFn gFnCheckVcnTimestamps {nullptr};
VcnEngineIsIdleFn gFnVcnEngineIsIdle {nullptr};
VcnGetHwChannelFn gFnVcnGetHwChannel {nullptr};
VcnChannelIsEmptyFn gFnVcnChannelIsEmpty {nullptr};
VideoContextStartFn gOrgVideoContextStart {nullptr};
VideoContextStopFn gOrgVideoContextStop {nullptr};
VideoContextStopFn gOrgVideoContextDestroy {nullptr};
bool gVcn1WaitTimeoutPatched {false};
uint32_t gVcn1WaitHooks {0U};

GetVmFaultInfoFn gFnGetVmFaultInfo {nullptr};
ClearVmFaultFn gFnClearVmFault {nullptr};
void* gVcnHwObj {nullptr};
void* gVcn2EngineObj {nullptr};
bool gDecodeChannelLayoutVerified {false};
bool gEngineResetting {false};
thread_t gReplayOwner {nullptr};
uint32_t gVcnRecoveryEpoch {0U};

uint32_t gMmhubMmioApplied {0U};
uint32_t gMmhubSdmaApplied {0U};
uint32_t gGroupResets {0U};
uint32_t gFenceReplays {0U};
uint32_t gX6000VtableFixed {0U};
uint32_t gVideoCmdGuarded {0U};
uint32_t gVcnFaultsCleared {0U};
uint32_t gVcnEngineResets {0U};
uint32_t gVcnRingClears {0U};
uint32_t gVcnResetRingClears {0U};

// IORegistry contains a startup snapshot. Expose the existing counters by
// reference so monitoring does not allocate or publish from a reset handler.
SYSCTL_NODE(_debug, OID_AUTO, turboapu_vcn, CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, "TurboAPU VCN recovery");
SYSCTL_UINT(_debug_turboapu_vcn, OID_AUTO, engine_resets, CTLFLAG_RD | CTLFLAG_LOCKED, &gVcnEngineResets, 0,
            "VCN engine reset attempts");
SYSCTL_UINT(_debug_turboapu_vcn, OID_AUTO, group_resets, CTLFLAG_RD | CTLFLAG_LOCKED, &gGroupResets, 0,
            "VCN channel group resets");
SYSCTL_UINT(_debug_turboapu_vcn, OID_AUTO, fence_replays, CTLFLAG_RD | CTLFLAG_LOCKED, &gFenceReplays, 0,
            "VCN fence-only replay submissions");
SYSCTL_UINT(_debug_turboapu_vcn, OID_AUTO, faults_cleared, CTLFLAG_RD | CTLFLAG_LOCKED, &gVcnFaultsCleared, 0,
            "Matching MMHUB faults cleared during VCN recovery");
SYSCTL_UINT(_debug_turboapu_vcn, OID_AUTO, ring_clears, CTLFLAG_RD | CTLFLAG_LOCKED, &gVcnRingClears, 0,
            "Decode command rings cleared after hardware ring initialization");
SYSCTL_UINT(_debug_turboapu_vcn, OID_AUTO, reset_ring_clears, CTLFLAG_RD | CTLFLAG_LOCKED, &gVcnResetRingClears, 0,
            "Decode command rings cleared before hardware ring reset");

void registerRecoveryCounters() {
    static bool registered = false;
    if (__atomic_exchange_n(&registered, true, __ATOMIC_ACQ_REL)) { return; }
    sysctl_register_oid(&sysctl__debug_turboapu_vcn);
    sysctl_register_oid(&sysctl__debug_turboapu_vcn_engine_resets);
    sysctl_register_oid(&sysctl__debug_turboapu_vcn_group_resets);
    sysctl_register_oid(&sysctl__debug_turboapu_vcn_fence_replays);
    sysctl_register_oid(&sysctl__debug_turboapu_vcn_faults_cleared);
    sysctl_register_oid(&sysctl__debug_turboapu_vcn_ring_clears);
    sysctl_register_oid(&sysctl__debug_turboapu_vcn_reset_ring_clears);
}

uint64_t vcnNowNs() {
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

void vcnTrace(const char* tag, uint32_t a = 0U, uint32_t b = 0U, uint32_t c = 0U, uint32_t d = 0U) {
    if (gVcnTraceLock == nullptr) {
        gVcnTraceLock = IOLockAlloc();
    }
    if (gVcnTraceLock == nullptr) {
        return;
    }
    const uint32_t idx  = __atomic_fetch_add(&gVcnTraceTotal, 1U, __ATOMIC_RELAXED);
    const uint32_t slot = idx % kVcnTraceSlots;
    const uint64_t now  = vcnNowNs();
    char line[kVcnTraceLen] {};
    snprintf(line, sizeof(line), "%llu.%03llu %s %x %x %x %x",
             static_cast<unsigned long long>(now / 1000000000ULL),
             static_cast<unsigned long long>((now / 1000000ULL) % 1000ULL), tag, a, b, c, d);
    IOLockLock(gVcnTraceLock);
    memcpy(gVcnTrace[slot], line, sizeof(line));
    gVcnTrace[slot][kVcnTraceLen - 1U] = '\0';
    IOLockUnlock(gVcnTraceLock);
}

void vcnHexDump(char* out, size_t outLen, const void* data, size_t len) {
    static const char kHex[] = "0123456789abcdef";
    auto* in                 = static_cast<const uint8_t*>(data);
    size_t j                 = 0U;
    for (size_t i = 0U; i < len && j + 2U < outLen; ++i) {
        out[j++] = kHex[in[i] >> 4];
        out[j++] = kHex[in[i] & 0x0FU];
    }
    out[j] = '\0';
}

// Live IORegistry diagnostics refresh. Called from the media hooks (throttled unless forced) so the
// ioreg values reflect what actually happened during the run instead of the boot-time snapshot.
void refreshDiagnostics(bool force = false) {
    IORegistryEntry* target = __atomic_load_n(&gDiagTarget, __ATOMIC_ACQUIRE);
    if (target == nullptr) {
        return;
    }
    const uint64_t now  = vcnNowNs();
    const uint64_t last = __atomic_load_n(&gLastDiagRefreshNs, __ATOMIC_RELAXED);
    if (!force && now >= last && (now - last) < 200000000ULL) {
        return;
    }
    __atomic_store_n(&gLastDiagRefreshNs, now, __ATOMIC_RELAXED);
    VcnMediaController::publishDiagnostics(target);
}

bool vcnMediaFailed() {
    return __atomic_load_n(&gVcnMediaFailure, __ATOMIC_ACQUIRE) != 0U;
}

bool vcnInCooldown() {
    if (vcnMediaFailed()) {
        return true;
    }
    const uint64_t until = __atomic_load_n(&gVcnCooldownUntilNs, __ATOMIC_ACQUIRE);
    return until != 0ULL && vcnNowNs() < until;
}

void vcnSetCooldown(uint64_t durationNs) {
    __atomic_store_n(&gVcnCooldownUntilNs, vcnNowNs() + durationNs, __ATOMIC_RELEASE);
}

// ---- VCN 1.0 video-context concurrency quota ----
void* const kVcn1ReservedContextSlot = reinterpret_cast<void*>(static_cast<uintptr_t>(1));

void initVcn1ContextQuota() {
    if (__atomic_load_n(&gVcn1QuotaInitialized, __ATOMIC_ACQUIRE)) {
        return;
    }
    int32_t maxCtx = kVcn1DefaultMaxVideoContexts;
    if (PE_parse_boot_argn("vcnmaxctx", &maxCtx, sizeof(maxCtx))) {
        if (maxCtx < 1) {
            maxCtx = 1;
        } else if (maxCtx > static_cast<int32_t>(kVcn1MaxTrackedVideoContexts)) {
            maxCtx = static_cast<int32_t>(kVcn1MaxTrackedVideoContexts);
        }
    }
    __atomic_store_n(&gVcn1MaxVideoContexts, maxCtx, __ATOMIC_RELEASE);
    __atomic_store_n(&gVcn1QuotaInitialized, true, __ATOMIC_RELEASE);
    vcnTrace("quotaInit", static_cast<uint32_t>(maxCtx), kVcn1MaxTrackedVideoContexts, 0U, 0U);
}

int findVcn1ContextSlot(void* context) {
    if (context == nullptr) {
        return -1;
    }
    for (uint32_t i = 0U; i < kVcn1MaxTrackedVideoContexts; ++i) {
        if (__atomic_load_n(&gVcn1ActiveContextSlots[i], __ATOMIC_ACQUIRE) == context) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int allocateVcn1ContextSlot() {
    for (uint32_t i = 0U; i < kVcn1MaxTrackedVideoContexts; ++i) {
        void* expected = nullptr;
        if (__atomic_compare_exchange_n(&gVcn1ActiveContextSlots[i], &expected, kVcn1ReservedContextSlot,
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool reserveVcn1ContextQuota() {
    int32_t current = __atomic_load_n(&gVcn1ActiveVideoContexts, __ATOMIC_RELAXED);
    for (;;) {
        const int32_t limit = __atomic_load_n(&gVcn1MaxVideoContexts, __ATOMIC_RELAXED);
        if (current >= limit || current >= static_cast<int32_t>(kVcn1MaxTrackedVideoContexts)) {
            return false;
        }
        if (__atomic_compare_exchange_n(&gVcn1ActiveVideoContexts, &current, current + 1, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            return true;
        }
    }
}

void releaseVcn1ContextQuota() {
    int32_t current = __atomic_load_n(&gVcn1ActiveVideoContexts, __ATOMIC_RELAXED);
    while (current > 0) {
        if (__atomic_compare_exchange_n(&gVcn1ActiveVideoContexts, &current, current - 1, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            return;
        }
    }
}

void fillVcn1ContextOwner(int slot) {
    if (slot < 0 || slot >= static_cast<int>(kVcn1MaxTrackedVideoContexts)) {
        return;
    }
    char name[16] {};
    proc_selfname(name, sizeof(name));
    __atomic_store_n(&gVcn1ActiveContextPids[slot], proc_selfpid(), __ATOMIC_RELEASE);
    memcpy(gVcn1ActiveContextNames[slot], name, sizeof(gVcn1ActiveContextNames[slot]));
}

bool untrackVcn1VideoContext(void* context) {
    if (context == nullptr || context == kVcn1ReservedContextSlot) {
        return false;
    }
    for (uint32_t i = 0U; i < kVcn1MaxTrackedVideoContexts; ++i) {
        void* expected = context;
        if (__atomic_compare_exchange_n(&gVcn1ActiveContextSlots[i], &expected, nullptr, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            __atomic_store_n(&gVcn1ActiveContextPids[i], 0, __ATOMIC_RELEASE);
            memset(gVcn1ActiveContextNames[i], 0, sizeof(gVcn1ActiveContextNames[i]));
            releaseVcn1ContextQuota();
            return true;
        }
    }
    return false;
}

void copyVcn1ActiveOwners(char* out, size_t cap) {
    if (out == nullptr || cap == 0U) {
        return;
    }
    size_t used = 0U;
    out[0] = '\0';
    for (uint32_t i = 0U; i < kVcn1MaxTrackedVideoContexts; ++i) {
        const void* const slot = __atomic_load_n(&gVcn1ActiveContextSlots[i], __ATOMIC_ACQUIRE);
        if (slot == nullptr || slot == kVcn1ReservedContextSlot) {
            continue;
        }
        const int32_t pid = __atomic_load_n(&gVcn1ActiveContextPids[i], __ATOMIC_ACQUIRE);
        char name[16] {};
        memcpy(name, gVcn1ActiveContextNames[i], sizeof(name) - 1U);
        const int n = snprintf(out + used, cap - used, "%s%s:%d", used != 0U ? "," : "",
                               name[0] != '\0' ? name : "?", pid);
        if (n < 0) {
            break;
        }
        if (static_cast<size_t>(n) >= cap - used) {
            used = cap - 1U;
            break;
        }
        used += static_cast<size_t>(n);
    }
    if (used == 0U) {
        snprintf(out, cap, "none");
    }
}

void withdrawAcceleratorMediaProperties(IORegistryEntry* entry) {
    if (entry == nullptr) {
        return;
    }
    static const char* const kKeys[] = {
        "IODVDBundleName",  "IOGVACodec",       "IOGVAHEVCDecode",
        "IOGVAHEVCDecodeCapabilities", "IOGVAHEVCEncode", "IOGVAHEVCEncodeCapabilities",
        "IOGVAH264EncodeCapabilities",
    };
    for (size_t i = 0; i < arrsize(kKeys); ++i) {
        entry->removeProperty(kKeys[i]);
    }
}

void failVcnMedia(uint32_t reason) {
    if (reason == 0U || !OSCompareAndSwap(0U, reason, &gVcnMediaFailure)) {
        return;
    }
    gMediaStatus = "vcn1-media-failed";
    IORegistryEntry* entry = __atomic_load_n(&gAccelEntry, __ATOMIC_ACQUIRE);
    withdrawAcceleratorMediaProperties(entry);
    vcnTrace("mediaFail", reason, gVcnSelfHealEvents, gVcnConsecutiveResets, gLastTimeoutStamp);
    SYSLOG("TurboAPU", "VCN: media bridge failed (reason=%u); capabilities withdrawn, software fallback until reboot",
           reason);
    refreshDiagnostics(true);
}

void triggerVcnSelfHealingCooldown(const char* reason) {
    // VCN 1.0 only: never let VCN 2.x reset paths arm the VCN1 cooldown/circuit breaker.
    if (!gVcn1Mode) {
        return;
    }
    const uint32_t total  = __atomic_add_fetch(&gVcnSelfHealEvents, 1U, __ATOMIC_RELAXED);
    const uint32_t streak = __atomic_add_fetch(&gVcnConsecutiveResets, 1U, __ATOMIC_RELAXED);
    vcnSetCooldown(kVcnCooldownNs);
    vcnTrace("cooldown", total, streak, gLastTimeoutStamp, gLastTimeoutCh);
    SYSLOG("TurboAPU", "VCN: reset/timeout event (%s): total=%u consecutive=%u; 15s self-healing cooldown",
           reason != nullptr ? reason : "?", total, streak);
    if (streak >= kVcnMaxConsecutiveResets) {
        failVcnMedia(19U);
    }
    refreshDiagnostics(true);
}

static inline bool vcnPlausibleKernelPtr(const volatile void* p) {
    return reinterpret_cast<uintptr_t>(p) >= 0xFFFF800000000000ULL;
}

// Retires AMDRadeonX6000_AMDHWChannel's pending HW timestamp lock-free (+0x80 submitted,
// +0x84 completed pointer, +0xC0 timestamp pointer; layout verified across macOS 13-26).
uint32_t retireChannelTimestampLockFree(void* hwChannel) {
    if (hwChannel == nullptr) {
        return 0U;
    }
    const auto* base = static_cast<const uint8_t*>(hwChannel);
    uint32_t submitted = 0U;
    memcpy(&submitted, base + 0x80U, sizeof(submitted));
    volatile uint32_t* completedPtr = nullptr;
    memcpy(&completedPtr, base + 0x84U, sizeof(completedPtr));
    volatile uint32_t* tsPtr = nullptr;
    memcpy(&tsPtr, base + 0xC0U, sizeof(tsPtr));
    if (completedPtr != nullptr && vcnPlausibleKernelPtr(completedPtr)) {
        __atomic_store_n(completedPtr, submitted, __ATOMIC_RELEASE);
    }
    if (tsPtr != nullptr && vcnPlausibleKernelPtr(tsPtr) && tsPtr != completedPtr) {
        __atomic_store_n(tsPtr, submitted, __ATOMIC_RELEASE);
    }
    return submitted;
}

uint32_t getChannelType(void* hwChannel);

int vcnStampIndexForChannelType(uint32_t chType) {
    if (chType == kVcnChannelDec) {
        return kVcnStampIdxFirst; // 12: VCN0Dec
    }
    if (chType == kVcnChannelEnc) {
        return kVcnStampIdxFirst + 1; // 13: VCN0Enc
    }
    if (chType == kVcnChannelEncLlq) {
        return kVcnStampIdxFirst + 2; // 14: VCN0EncLLQ
    }
    return -1;
}

void markVcnStampStuck(int stampIdx, uint32_t stamp) {
    if (stampIdx < kVcnStampIdxFirst || stampIdx > kVcnStampIdxLast) {
        return;
    }
    uint32_t& slot = gVcnStuckStamp[stampIdx - kVcnStampIdxFirst];
    const uint32_t cur = __atomic_load_n(&slot, __ATOMIC_ACQUIRE);
    if (cur == kVcnStuckAnyStamp) {
        return;
    }
    if (stamp == kVcnStuckAnyStamp) {
        __atomic_store_n(&slot, kVcnStuckAnyStamp, __ATOMIC_RELEASE);
        return;
    }
    if (cur == 0U || stamp > cur) {
        __atomic_store_n(&slot, stamp, __ATOMIC_RELEASE);
    }
}

bool isVcnStampStuck(int stampIdx, uint32_t stamp) {
    if (stampIdx < kVcnStampIdxFirst || stampIdx > kVcnStampIdxLast) {
        return false;
    }
    const uint32_t cur = __atomic_load_n(&gVcnStuckStamp[stampIdx - kVcnStampIdxFirst], __ATOMIC_ACQUIRE);
    if (cur == 0U) {
        return false;
    }
    if (cur == kVcnStuckAnyStamp) {
        return true;
    }
    return static_cast<int32_t>(stamp - cur) <= 0;
}

void clearVcnStuckStamps() {
    for (uint32_t i = 0U; i < 3U; ++i) {
        __atomic_store_n(&gVcnStuckStamp[i], 0U, __ATOMIC_RELEASE);
    }
}

// Reads the completed HW timestamp of the VCN ring behind AMDAccelEventMachine::waitForStamp.
// Layout mirrors AMDAccelEventMachine::waitForStamp (macOS 13-26): self+0x10 -> hardware,
// hardware+0x1A78+idx*8 -> HW channel, channel+0x1B0 -> pointer to completed timestamp.
uint32_t readVcnStampCompleted(void* self, int stampIdx) {
    if (self == nullptr) {
        return 0U;
    }
    auto* base = static_cast<uint8_t*>(self);
    void* hw   = nullptr;
    memcpy(&hw, base + 0x10U, sizeof(hw));
    if (hw == nullptr || !vcnPlausibleKernelPtr(hw)) {
        return 0U;
    }
    void* ch = nullptr;
    memcpy(&ch, static_cast<uint8_t*>(hw) + 0x1A78U + static_cast<size_t>(stampIdx) * 8U, sizeof(ch));
    if (ch == nullptr || !vcnPlausibleKernelPtr(ch)) {
        return 0U;
    }
    volatile uint32_t* completedPtr = nullptr;
    memcpy(&completedPtr, static_cast<uint8_t*>(ch) + 0x1B0U, sizeof(completedPtr));
    if (completedPtr == nullptr || !vcnPlausibleKernelPtr(completedPtr)) {
        return 0U;
    }
    return __atomic_load_n(completedPtr, __ATOMIC_ACQUIRE);
}

// The original AMDAccelEventMachine::waitForStamp loop calls the software scheduler's
// checkTimestamps(), which in turn invokes each HW channel's timestampUpdated(). Polling the
// shared completed pointer directly without that pump leaves the CPU copy stale even while the
// ring is draining normally, so every wait falsely times out and contextStop's wait_for_idle
// stalls. Resolve AMDSWScheduler::checkTimestamps (X5000) and pump it on each poll iteration.
void* getVcnStampScheduler(void* self, int stampIdx) {
    if (self == nullptr) {
        return nullptr;
    }
    auto* base = static_cast<uint8_t*>(self);
    void* hw   = nullptr;
    memcpy(&hw, base + 0x10U, sizeof(hw));
    if (hw == nullptr || !vcnPlausibleKernelPtr(hw)) {
        return nullptr;
    }
    void* ch = nullptr;
    memcpy(&ch, static_cast<uint8_t*>(hw) + 0x1A78U + static_cast<size_t>(stampIdx) * 8U, sizeof(ch));
    if (ch == nullptr || !vcnPlausibleKernelPtr(ch)) {
        return nullptr;
    }
    void* hwChannel = nullptr;
    memcpy(&hwChannel, static_cast<uint8_t*>(ch) + 0x5C8U, sizeof(hwChannel));
    if (hwChannel == nullptr || !vcnPlausibleKernelPtr(hwChannel)) {
        return nullptr;
    }
    void* vtable = nullptr;
    memcpy(&vtable, hwChannel, sizeof(vtable));
    if (vtable == nullptr || !vcnPlausibleKernelPtr(vtable)) {
        return nullptr;
    }
    void* getSchedulerPtr = nullptr;
    memcpy(&getSchedulerPtr, static_cast<uint8_t*>(vtable) + 0x3B8U, sizeof(getSchedulerPtr));
    if (getSchedulerPtr == nullptr || !vcnPlausibleKernelPtr(getSchedulerPtr)) {
        return nullptr;
    }
    auto getScheduler = reinterpret_cast<void* (*)(void*)>(getSchedulerPtr);
    void* scheduler = getScheduler(hwChannel);
    return (scheduler != nullptr && vcnPlausibleKernelPtr(scheduler)) ? scheduler : nullptr;
}

inline void pumpVcnStampScheduler(void* scheduler) {
    if (scheduler != nullptr && gFnCheckVcnTimestamps != nullptr) {
        gFnCheckVcnTimestamps(scheduler);
    }
}

bool wrapChannelWaitForHwStamp(void* self, uint32_t stamp) {
    // 0.7.8: never fake-complete a healthy wait while the cooldown is active. 0.7.7 returned true
    // and overwrote the channel's completed timestamp for *every* wait during the 15 s cooldown,
    // which desynchronised the ring timestamp memory for fresh jobs (encoder submissions from an
    // already-open VT encoder session) and wedged VCN0EncLLQ behind an unrelated VCN0Dec timeout.
    // Only a wait the original implementation actually timed out on is retired.
    const bool ok = gOrgWaitForHwStamp != nullptr ? gOrgWaitForHwStamp(self, stamp) : true;
    if (ok) {
        return true;
    }
    uint32_t submitted = 0U;
    uint32_t completed = 0U;
    uint32_t chType    = 0U;
    if (self != nullptr) {
        const auto* base = static_cast<const uint8_t*>(self);
        memcpy(&submitted, base + 0x80U, sizeof(submitted));
        memcpy(&completed, base + 0x84U, sizeof(completed));
        chType = getChannelType(self);
    }
    const uint32_t retired = retireChannelTimestampLockFree(self);
    __atomic_fetch_add(&gVcnWaitsRetired, 1U, __ATOMIC_RELAXED);
    const uint32_t toCount = __atomic_add_fetch(&gVcnWaitTimeouts, 1U, __ATOMIC_RELAXED);
    gLastTimeoutStamp     = stamp;
    gLastTimeoutCompleted = completed;
    gLastTimeoutCh        = chType;
    gLastTimeoutCount     = toCount;
    vcnTrace("waitTO", chType, stamp, completed, submitted);
    markVcnStampStuck(vcnStampIndexForChannelType(chType), stamp);
    triggerVcnSelfHealingCooldown("AMDHWChannel::waitForHwStamp timeout");
    (void)retired;
    refreshDiagnostics(true);
    return true;
}

uint64_t wrapChannelSubmitCommandBuffer(void* self, void* infoPtr) {
    const uint32_t flags = infoPtr != nullptr ? *reinterpret_cast<const uint32_t*>(infoPtr) : 0U;
    const uint64_t result = gOrgChannelSubmit != nullptr ? gOrgChannelSubmit(self, infoPtr) : 0ULL;
    if ((flags & 2U) != 0U && self != nullptr) {
        const uint32_t retired = retireChannelTimestampLockFree(self);
        __atomic_fetch_add(&gVcnReplaysRetired, 1U, __ATOMIC_RELAXED);
        vcnSetCooldown(kVcnCooldownNs);
        vcnTrace("skipReplay", getChannelType(self), flags, retired, 0U);
        refreshDiagnostics(true);
    } else {
        refreshDiagnostics(false);
    }
    return result;
}

IOReturn wrapAccelWaitForStamp(void* self, int stampIdx, uint32_t stamp, uint32_t* statusOut) {
    const bool vcnStamp = stampIdx >= kVcnStampIdxFirst && stampIdx <= kVcnStampIdxLast;
    if (vcnStamp) {
        // Already-known stuck ring (or permanent media failure): never fabricate a completed
        // timestamp here, because the caller would hand an unwritten surface to VideoToolbox
        // (pure red frames: Y=0 / Cb=0 / Cr=255). Return the same timeout status the original
        // waitForStamp returns on failure and let the cooldown drain/reset the ring.
        if (vcnMediaFailed() || isVcnStampStuck(stampIdx, stamp)) {
            if (statusOut != nullptr) {
                *statusOut = stamp;
            }
            __atomic_fetch_add(&gVcnStampSkips, 1U, __ATOMIC_RELAXED);
            return kIOReturnTimeout;
        }
        // Pump the software scheduler timestamp check while waiting, exactly as the original
        // waitForStamp loop does via its helper call. Without this the completed timestamp never
        // advances during our polling and every frame hits the recovery path.
        void* scheduler = getVcnStampScheduler(self, stampIdx);
        pumpVcnStampScheduler(scheduler);
        uint32_t completed = readVcnStampCompleted(self, stampIdx);
        if (static_cast<int32_t>(completed - stamp) < 0) {
            bool done = false;
            // Poll briefly at 50 us for fast completions, then use 20 ms sleeps for
            // the full 2 s safety budget. Pump the scheduler before every read.
            for (uint32_t i = 0U; i < 40U; ++i) {
                IODelay(50U);
                pumpVcnStampScheduler(scheduler);
                completed = readVcnStampCompleted(self, stampIdx);
                if (static_cast<int32_t>(completed - stamp) >= 0) {
                    done = true;
                    break;
                }
            }
            if (!done) {
                for (uint32_t i = 0U; i < 100U; ++i) {
                    IOSleep(20U);
                    pumpVcnStampScheduler(scheduler);
                    completed = readVcnStampCompleted(self, stampIdx);
                    if (static_cast<int32_t>(completed - stamp) >= 0) {
                        done = true;
                        break;
                    }
                }
            }
            if (!done) {
                markVcnStampStuck(stampIdx, stamp);
                const uint32_t toCount = __atomic_add_fetch(&gVcnStampTimeouts, 1U, __ATOMIC_RELAXED);
                gLastTimeoutStamp     = stamp;
                gLastTimeoutCompleted = completed;
                gLastTimeoutCh        = static_cast<uint32_t>(stampIdx);
                gLastTimeoutCount     = toCount;
                if (statusOut != nullptr) {
                    *statusOut = stamp;
                }
                vcnTrace("stampTO", static_cast<uint32_t>(stampIdx), stamp, completed, 0U);
                triggerVcnSelfHealingCooldown("AMDAccelEventMachine::waitForStamp timeout");
                refreshDiagnostics(true);
                return kIOReturnTimeout;
            }
        }
    }
    const IOReturn ret = gOrgAccelWaitForStamp != nullptr
                             ? gOrgAccelWaitForStamp(self, stampIdx, stamp, statusOut)
                             : kIOReturnSuccess;
    if (vcnStamp && ret != kIOReturnSuccess) {
        markVcnStampStuck(stampIdx, stamp);
        const uint32_t toCount = __atomic_add_fetch(&gVcnStampTimeouts, 1U, __ATOMIC_RELAXED);
        gLastTimeoutStamp = stamp;
        gLastTimeoutCh    = static_cast<uint32_t>(stampIdx);
        gLastTimeoutCount = toCount;
        if (statusOut != nullptr) {
            *statusOut = stamp;
        }
        vcnTrace("stampRet", static_cast<uint32_t>(stampIdx), stamp, static_cast<uint32_t>(ret), 0U);
        triggerVcnSelfHealingCooldown("AMDAccelEventMachine::waitForStamp error");
        refreshDiagnostics(true);
        return kIOReturnTimeout;
    }
    return ret;
}

bool wrapVideoContextStart(void* self) {
    if (gVcn1Mode && vcnInCooldown()) {
        __atomic_fetch_add(&gVcn1ContextsCooldownRejected, 1U, __ATOMIC_RELAXED);
        vcnTrace("ctxStartReject", gVcnConsecutiveResets, gVcnMediaFailure, gLastTimeoutCh, gLastTimeoutStamp);
        DBGLOG("TurboAPU", "VCN1: video context start during cooldown/failure; software decode fallback");
        refreshDiagnostics(true);
        return false;
    }
    int reservedSlot = -1;
    if (gVcn1Mode && self != nullptr && findVcn1ContextSlot(self) < 0) {
        if (!reserveVcn1ContextQuota()) {
            const uint32_t fallbacks = __atomic_add_fetch(&gVcn1QuotaFallbacks, 1U, __ATOMIC_RELAXED);
            const int32_t active = __atomic_load_n(&gVcn1ActiveVideoContexts, __ATOMIC_ACQUIRE);
            const int32_t maxCtx = __atomic_load_n(&gVcn1MaxVideoContexts, __ATOMIC_ACQUIRE);
            vcnTrace("ctxQuota", static_cast<uint32_t>(active), static_cast<uint32_t>(maxCtx), fallbacks, 0U);
            DBGLOG("TurboAPU", "VCN1: video context quota reached (%d/%d, fallbacks=%u); software decode fallback",
                   active, maxCtx, fallbacks);
            refreshDiagnostics(true);
            return false;
        }
        reservedSlot = allocateVcn1ContextSlot();
        if (reservedSlot < 0) {
            releaseVcn1ContextQuota();
            const uint32_t fallbacks = __atomic_add_fetch(&gVcn1QuotaFallbacks, 1U, __ATOMIC_RELAXED);
            vcnTrace("ctxQuotaNoSlot", static_cast<uint32_t>(gVcn1MaxVideoContexts), fallbacks, 0U, 0U);
            refreshDiagnostics(true);
            return false;
        }
        fillVcn1ContextOwner(reservedSlot);
    }
    const bool ok = gOrgVideoContextStart != nullptr ? gOrgVideoContextStart(self) : false;
    if (gVcn1Mode && reservedSlot >= 0) {
        if (ok) {
            __atomic_store_n(&gVcn1ActiveContextSlots[reservedSlot], self, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&gVcn1ActiveContextSlots[reservedSlot], nullptr, __ATOMIC_RELEASE);
            __atomic_store_n(&gVcn1ActiveContextPids[reservedSlot], 0, __ATOMIC_RELEASE);
            memset(gVcn1ActiveContextNames[reservedSlot], 0, sizeof(gVcn1ActiveContextNames[reservedSlot]));
            releaseVcn1ContextQuota();
        }
    }
    if (ok && gVcn1Mode) {
        // 1.0.1 (ported from VagaVDA 0.7.14): a newly started VCN1 video context begins a fresh
        // ring epoch. Stuck-stamp watermarks from a previous (timed-out) session must not leak in:
        // isVcnStampStuck() compares raw 32-bit stamps, so an old high watermark (e.g. 0x2d7) would
        // swallow every wait of a new session whose stamps restart lower, returning "frame done"
        // for surfaces the hardware never wrote (pure red frames: Y=0 / Cb=0 / Cr=255).
        clearVcnStuckStamps();
        vcnTrace("ctxEpoch", gVcnConsecutiveResets, gVcnMediaFailure, gVcnStampTimeouts, gVcnStampSkips);
        refreshDiagnostics(true);
    }
    return ok;
}

// VCN1 only: bounded queue drain before tearing down a video context's VMID page tables.
// Bounded VCN queue drain: wait until the VCN engine is idle and all three HW
// channels (dec / enc / enc-llq) are empty; bounded to 1 ms spin + 3 ms yield so a wedged
// ring cannot deadlock accelerator locks. Never runs on VCN 2.x (gVcn1Mode gate).
void drainVcn1Queues(const char* reason) {
    if (!gVcn1Mode || gFnVcnEngineIsIdle == nullptr) {
        return;
    }
    void* engine = __atomic_load_n(&gVcn2EngineObj, __ATOMIC_ACQUIRE);
    if (engine == nullptr || !vcnPlausibleKernelPtr(engine)) {
        return;
    }
    auto isQuiet = [&]() -> bool {
        if (!gFnVcnEngineIsIdle(engine)) {
            return false;
        }
        if (gFnVcnGetHwChannel != nullptr && gFnVcnChannelIsEmpty != nullptr) {
            for (uint32_t ringType = 0U; ringType < 3U; ++ringType) {
                void* ch = gFnVcnGetHwChannel(engine, ringType);
                if (ch != nullptr && vcnPlausibleKernelPtr(ch) && !gFnVcnChannelIsEmpty(ch)) {
                    return false;
                }
            }
        }
        return true;
    };
    if (isQuiet()) {
        return;
    }
    for (uint32_t i = 0U; i < 20U; ++i) {
        IODelay(50U);
        if (isQuiet()) {
            return;
        }
    }
    for (uint32_t i = 0U; i < 3U; ++i) {
        IOSleep(1U);
        if (isQuiet()) {
            return;
        }
    }
    vcnTrace("drainTO", gVcn1StopSkipped, gVcnStampRecoveries, gVcnWaitTimeouts, 0U);
    DBGLOG("TurboAPU", "VCN1 drainVCN(%s): still busy after 4ms; proceeding with context stop",
           reason != nullptr ? reason : "?");
}

void wrapVideoContextStop(void* self) {
    if (gVcn1Mode) {
        drainVcn1Queues("videoContextStop");
        untrackVcn1VideoContext(self);
    }
    if (gOrgVideoContextStop != nullptr) {
        gOrgVideoContextStop(self);
    }
    const uint64_t until = __atomic_load_n(&gVcnCooldownUntilNs, __ATOMIC_ACQUIRE);
    if (until != 0ULL && !vcnMediaFailed() && vcnNowNs() >= until) {
        __atomic_store_n(&gVcnCooldownUntilNs, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&gVcnConsecutiveResets, 0U, __ATOMIC_RELEASE);
        clearVcnStuckStamps();
        vcnTrace("cooldownEnd", 0U, 0U, 0U, 0U);
    }
    refreshDiagnostics(true);
}

void wrapVideoContextDestroy(void* self) {
    if (gVcn1Mode) {
        drainVcn1Queues("videoContextDestroy");
        untrackVcn1VideoContext(self);
    }
    if (gOrgVideoContextDestroy != nullptr) {
        gOrgVideoContextDestroy(self);
    }
    if (gVcn1Mode) {
        refreshDiagnostics(true);
    }
}

bool patchHwVtableSlot(KernelPatcher& patcher, size_t id, const char* symbol, uint32_t oldDisp, uint32_t newDisp,
                       size_t expectedHits = 1U, size_t scanLimit = 0x200U) {
    const mach_vm_address_t fnAddr = patcher.solveSymbol(id, symbol);
    if (fnAddr == 0) {
        patcher.clearError();
        DBGLOG("TurboAPU", "VCN: missing %s for vtable alignment", symbol);
        return false;
    }
    auto* fnBytes     = reinterpret_cast<uint8_t*>(fnAddr);
    size_t hitOffsets[8] {};
    size_t hitCount   = 0U;
    for (size_t i = 2; i + sizeof(uint32_t) <= scanLimit; ++i) {
        if (fnBytes[i - 2U] == 0xFFU && ((fnBytes[i - 1U] & 0xF0U) == 0x90U || (fnBytes[i - 1U] & 0xF0U) == 0x50U)) {
            uint32_t disp = 0U;
            memcpy(&disp, fnBytes + i, sizeof(disp));
            if (disp == oldDisp) {
                if (hitCount < arrsize(hitOffsets)) {
                    hitOffsets[hitCount] = i;
                }
                ++hitCount;
            }
        }
    }
    if (hitCount != expectedHits) {
        DBGLOG("TurboAPU", "VCN: 0x%x vtable call count=%zu (expected=%zu) in %s", oldDisp, hitCount, expectedHits,
               symbol);
        return false;
    }
    if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS) {
        return false;
    }
    for (size_t k = 0; k < hitCount; ++k) {
        memcpy(fnBytes + hitOffsets[k], &newDisp, sizeof(newDisp));
    }
    MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
    __atomic_fetch_add(&gX6000VtableFixed, static_cast<uint32_t>(hitCount), __ATOMIC_RELAXED);
    return true;
}

// CPU MMIO MMHUB REQ readback barrier in AMDGFX9VMM::programAndInvalidateVM:
//   83 38 00       cmp dword ptr [rax], 0
//   75 ??          jne +0x0F / +0x10 (skips readReg32(REQ) when hubType != 0)
//   8B 75 B8       mov esi, dword ptr [rbp - 0x48]
// Patching `75 ??` -> `90 90` restores the posted-write readback for MMHUB.
const uint8_t kMmhubMmioPattern[] = {0x83, 0x38, 0x00, 0x75, 0x00, 0x8B, 0x75, 0xB8};
const uint8_t kMmhubMmioMask[]    = {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0xFF};

constexpr size_t kHwEngineVcn0Offset = 0x3F8U; // 0x3B8 + 8 * 8 (kAMDHWEngineTypeVCN0)
constexpr size_t kAccelHwOffset = 0x5C8U;      // AMDAccelChannel::m_pHW (+0x18 is AMDGraphicsAccelerator*)
constexpr size_t kAccelHwChannelOffset = 0xE8U;
constexpr size_t kHwChannelRingOffset = 0x18U;
constexpr size_t kHwChannelGetTypeVtableOff = 0x120U;
constexpr size_t kHwChannelSentOffset = 0x80U;
constexpr size_t kHwChannelDoneOffset = 0x84U;
constexpr size_t kVcnEngineChannelsOffset = 0xC0U;
constexpr size_t kVcnChannelInstanceOffset = 0x138U;
constexpr size_t kVcnChannelTtlOffset = 0x140U;
constexpr size_t kVcnChannelNopWordsOffset = 0x14CU;
constexpr size_t kVcnChannelQueueOffset = 0x150U;
constexpr size_t kVcnEngineTtlOffset = 0x250U;
constexpr size_t kVcnEngineInstanceOffset = 0x25CU;
constexpr size_t kTtlDecodeHandleOffset = 0x978U;
constexpr size_t kVcnHandleQueueOffset = 0x8U;
constexpr uint32_t kVcnClient = 9U;
constexpr size_t kVcnQueueIndexOffset = 0x50U;

constexpr size_t kVcnEngineDecUsersOff = 0x2B8U;
constexpr size_t kVcnEngineEncUsersOff = 0x2BCU;

constexpr size_t kSdmaGfxHubPollOff = 0x440U;
constexpr size_t kSdmaGfxHubAckOff = 0x458U;
constexpr size_t kSdmaMmHubPollOff = 0x640U;
constexpr size_t kSdmaMmHubAckOff = 0x658U;
constexpr size_t kSdmaPollPacketBytes = 24U; // 6 DWORDs
constexpr uint32_t kSdmaOpPollRegMemAlways = 0x00000008U;
constexpr uint32_t kSdmaOpPollRegMemEqual = 0x30000008U;
constexpr uint32_t kSdmaOpNop = 0x00050000U;

struct SubmitCmdBufInfoHeader {
    uint32_t flags;
    uint32_t pad04;
    uint64_t unk08;
    uint64_t unk10;
    uint32_t timestamp;
    uint32_t pad1C[12];
    uint32_t ibSize;
};
static_assert(offsetof(SubmitCmdBufInfoHeader, timestamp) == 0x18U, "timestamp offset mismatch");
static_assert(offsetof(SubmitCmdBufInfoHeader, ibSize) == 0x4CU, "ibSize offset mismatch");

void patchMmhubMmioBarrier(KernelPatcher& patcher, size_t id) {
    const mach_vm_address_t fnAddr = patcher.solveSymbol(
        id, "__ZN25AMDRadeonX5000_AMDGFX9VMM22programAndInvalidateVMEPK22AMD_VM_INVALIDATE_INFO");
    if (fnAddr == 0) {
        patcher.clearError();
        DBGLOG("TurboAPU", "VCN: programAndInvalidateVM symbol not found, skipping MMHUB MMIO barrier");
        return;
    }

    auto* fnBytes = reinterpret_cast<uint8_t*>(fnAddr);
    constexpr size_t kScanLimit = 0x1A0U;
    size_t matchOff = SIZE_MAX;
    for (size_t i = 0; i + sizeof(kMmhubMmioPattern) <= kScanLimit; ++i) {
        bool matched = true;
        for (size_t j = 0; j < sizeof(kMmhubMmioPattern); ++j) {
            if ((fnBytes[i + j] & kMmhubMmioMask[j]) != (kMmhubMmioPattern[j] & kMmhubMmioMask[j])) {
                matched = false;
                break;
            }
        }
        if (matched) {
            if (matchOff != SIZE_MAX) {
                DBGLOG("TurboAPU", "VCN: ambiguous MMHUB MMIO pattern in programAndInvalidateVM, skipping");
                return;
            }
            matchOff = i;
        }
    }
    if (matchOff == SIZE_MAX) {
        DBGLOG("TurboAPU", "VCN: MMHUB MMIO pattern not found in programAndInvalidateVM, skipping");
        return;
    }

    if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
        fnBytes[matchOff + 3U] = 0x90U;
        fnBytes[matchOff + 4U] = 0x90U;
        MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
        __atomic_fetch_add(&gMmhubMmioApplied, 1U, __ATOMIC_RELAXED);
        DBGLOG("TurboAPU", "VCN: patched MMHUB MMIO REQ readback barrier (+0x%zx)", matchOff + 3U);
    }
}

void wrapInitializeVMInvalidateFrame(void* self) {
    if (gOrgInitVmInvalidate != nullptr) {
        gOrgInitVmInvalidate(self);
    }
    if (self == nullptr) {
        return;
    }

    const auto base = reinterpret_cast<uintptr_t>(self);
    const uint32_t gfxPoll = *reinterpret_cast<const uint32_t*>(base + kSdmaGfxHubPollOff);
    const uint32_t gfxAck  = *reinterpret_cast<const uint32_t*>(base + kSdmaGfxHubAckOff);
    const uint32_t mmPoll  = *reinterpret_cast<const uint32_t*>(base + kSdmaMmHubPollOff);
    const uint32_t mmAck   = *reinterpret_cast<const uint32_t*>(base + kSdmaMmHubAckOff);
    if (gfxPoll != kSdmaOpPollRegMemAlways || gfxAck != kSdmaOpPollRegMemEqual ||
        mmPoll != kSdmaOpNop || mmAck != kSdmaOpPollRegMemEqual) {
        DBGLOG("TurboAPU", "VCN: SDMA VMInvalidate template mismatch (gfx=0x%x/0x%x mm=0x%x/0x%x), skipping",
               gfxPoll, gfxAck, mmPoll, mmAck);
        return;
    }

    const uint32_t gfxReqReg = *reinterpret_cast<const uint32_t*>(base + kSdmaGfxHubPollOff + 4U);
    const uint32_t gfxAckReg = *reinterpret_cast<const uint32_t*>(base + kSdmaGfxHubAckOff + 4U);
    const uint32_t mmAckReg  = *reinterpret_cast<const uint32_t*>(base + kSdmaMmHubAckOff + 4U);
    if (gfxAckReg <= gfxReqReg) {
        return;
    }
    const uint32_t ackReqDelta = gfxAckReg - gfxReqReg;
    if (ackReqDelta == 0U || ackReqDelta > 0x80U || mmAckReg <= ackReqDelta) {
        return;
    }

    memcpy(reinterpret_cast<void*>(base + kSdmaMmHubPollOff),
           reinterpret_cast<const void*>(base + kSdmaGfxHubPollOff), kSdmaPollPacketBytes);
    *reinterpret_cast<uint32_t*>(base + kSdmaMmHubPollOff + 4U) = mmAckReg - ackReqDelta;
    __atomic_fetch_add(&gMmhubSdmaApplied, 1U, __ATOMIC_RELAXED);
    DBGLOG("TurboAPU", "VCN: installed SDMA0 MMHUB REQ readback barrier (reg=0x%x)", mmAckReg - ackReqDelta);
}

bool isVcnBridgeActive() {
    return VcnMediaController::isVcnReady() && __atomic_load_n(&gVcn2Allocated, __ATOMIC_ACQUIRE);
}

OSMetaClassBase* wrapSafeMetaCast(const OSMetaClassBase* object, const OSMetaClass* target) {
    OSMetaClassBase* result = gOrgSafeMetaCast != nullptr ? gOrgSafeMetaCast(object, target) : nullptr;
    if (result != nullptr || object == nullptr || target == nullptr || !VcnMediaController::isVcnReady()) {
        return result;
    }
    for (const auto& pair : gMetaPairs) {
        const OSMetaClass* alt = target == pair.x5000 ? pair.x6000 : (target == pair.x6000 ? pair.x5000 : nullptr);
        if (alt == nullptr) {
            continue;
        }
        result = gOrgSafeMetaCast(object, alt);
        if (result != nullptr && result->getMetaClass()->getClassSize() >= target->getClassSize()) {
            return result;
        }
    }
    return nullptr;
}

template <typename Fn, typename... Args>
inline auto dispatchBridge(Fn primary, Fn fallback, Args... args) -> decltype(primary(args...)) {
    const Fn target = (isVcnBridgeActive() && primary != nullptr) ? primary : fallback;
    if (target == nullptr) {
        using Ret = decltype(primary(args...));
        if constexpr (!__is_same(Ret, void)) {
            return Ret{};
        } else {
            return;
        }
    }
    return target(args...);
}

inline void* allocOrFallback(const OSMetaClass* mc, NewObjFn fallback) {
    if (isVcnBridgeActive() && mc != nullptr) {
        return mc->alloc();
    }
    return fallback != nullptr ? fallback() : nullptr;
}

void* wrapNewShared() {
    return allocOrFallback(gX6000SharedMC, gOrgNewShared);
}

void* wrapNewSharedUserClient() {
    return allocOrFallback(gX6000ClientMC, gOrgNewClient);
}

bool wrapClientStart(void* self, void* provider) {
    return dispatchBridge(gX5000ClientStart, gOrgX6000ClientStart, self, provider);
}

void wrapClientStop(void* self, void* provider) {
    dispatchBridge(gX5000ClientStop, gOrgX6000ClientStop, self, provider);
}

// A shared client borrowed from X6000 still targets the X5000 hardware.
// Route the entire method so all queries, changes and cleanup use one ABI.
// Use the original cast: wrapSafeMetaCast deliberately aliases both families.
IOReturn wrapSetStableClockMode(void* self, const void* input, void* output) {
    if (self == nullptr || input == nullptr || output == nullptr) {
        return kIOReturnBadArgument;
    }
    const bool active = isVcnBridgeActive();
    auto* provider = active ? static_cast<IORegistryEntry*>(self)->copyParentEntry(gIOServicePlane) : nullptr;
    const auto& accel = gMetaPairs[0];
    const bool canIdentify = provider != nullptr && gOrgSafeMetaCast != nullptr &&
                             accel.x5000 != nullptr && accel.x6000 != nullptr;
    const bool isX5000 = canIdentify && gOrgSafeMetaCast(provider, accel.x5000) != nullptr;
    const bool isX6000 = canIdentify && gOrgSafeMetaCast(provider, accel.x6000) != nullptr;
    const auto handler = selectStableClockHandler(
        active, isX5000, isX6000, isX5000 && gX5000ClientMC ? gX5000ClientMC->getClassSize() : 0U,
        isX5000 && gX6000ClientMC ? gX6000ClientMC->getClassSize() : 0U, gX5000StableClock,
        reinterpret_cast<StableClockFn>(gOrgX6000StableClock));
    const IOReturn result = handler != nullptr ? handler(self, input, output) : kIOReturnUnsupported;
    if (provider != nullptr) {
        provider->release();
    }
    return result;
}

uint64_t wrapSurfaceCopy(void* self, void* input, uint64_t size, void* event) {
    return dispatchBridge(gX5000SurfaceCopy, gOrgX6000SurfaceCopy, self, input, size, event);
}

void* wrapCreateSmlInterface(uint32_t configuration) {
    // AMDRadeonX5000::createSMLInterface tests 0xFFF8FFFF; X6000 tests 0xFFC0FFFF.
    constexpr uint32_t kX5000GfxSmlMask = 0xFFF8FFFFU;
    if (VcnMediaController::isVcnReady() && gX6000CreateSml != nullptr && (configuration & kX5000GfxSmlMask) != 0U) {
        return gX6000CreateSml(configuration | 1U);
    }
    return gOrgCreateSml5000 != nullptr ? gOrgCreateSml5000(configuration) : nullptr;
}

void* wrapX5000NewVideoContext(void* self) {
    return dispatchBridge(gX6000NewVideoContext, gOrgX5000NewVideoContext, self);
}

bool isApuVcnChannel(const void* channel) {
    const auto engine = reinterpret_cast<uintptr_t>(__atomic_load_n(&gVcn2EngineObj, __ATOMIC_ACQUIRE));
    if (engine == 0 || channel == nullptr) {
        return false;
    }
    // AMDHWChannel::vtable[0x120] returns the scheduler index (12 for
    // VCN0Dec on Renoir). The engine's channel table is indexed by ring.
    const auto ring = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(channel) + kHwChannelRingOffset);
    const auto* channels = reinterpret_cast<const void* const*>(engine + kVcnEngineChannelsOffset);
    return ownsVcnRing(channel, channels, ring);
}

uint32_t getChannelType(void* hwChannel) {
    if (hwChannel == nullptr) {
        return 0U;
    }
    auto* vtable = *reinterpret_cast<uintptr_t**>(hwChannel);
    if (vtable == nullptr) {
        return 0U;
    }
    auto fn = reinterpret_cast<uint32_t (*)(void*)>(vtable[kHwChannelGetTypeVtableOff / sizeof(uintptr_t)]);
    return fn != nullptr ? fn(hwChannel) : 0U;
}

void* vmmFromHw(void* hw) {
    if (hw == nullptr) {
        return nullptr;
    }
    return *reinterpret_cast<void* const*>(reinterpret_cast<uintptr_t>(hw) + 0x388U);
}

bool matchVideoCompletion(const uint8_t* code) {
    static constexpr uint8_t kPat[48] = {
        0x41, 0x89, 0x96, 0xD0, 0x11, 0x00, 0x00,
        0x48, 0x8B, 0x85, 0x00, 0xFF, 0xFF, 0xFF,
        0x8B, 0x4D, 0x00,
        0x89, 0x08,
        0x41, 0xC7, 0x86, 0x44, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x48, 0x81, 0xC4, 0x00, 0x03, 0x00, 0x00,
        0x5B, 0x41, 0x5C, 0x41, 0x5D, 0x41, 0x5E, 0x41, 0x5F, 0x5D, 0xC3,
    };
    static constexpr uint8_t kMask[48] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0x00,
        0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    };
    for (size_t i = 0; i < sizeof(kPat); ++i) {
        if ((code[i] & kMask[i]) != kPat[i]) {
            return false;
        }
    }
    return true;
}

bool installVideoCommandGuard(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                              const char* processSym, const char* fetchSym) {
    const mach_vm_address_t process = patcher.solveSymbol(id, processSym, slide, size);
    const mach_vm_address_t fetch   = patcher.solveSymbol(id, fetchSym, slide, size);
    if (process == 0 || fetch == 0) {
        patcher.clearError();
        return false;
    }
    if (process < slide || process - slide >= size) {
        return false;
    }
    const size_t avail  = size - static_cast<size_t>(process - slide);
    const size_t length = avail < 0x580U ? avail : 0x580U;
    auto* code          = reinterpret_cast<uint8_t*>(process);
    if (length < 0x60U) {
        return false;
    }

    static constexpr uint8_t kInitErr[10] = {0xC7, 0x87, 0x44, 0x06, 0x00, 0x00, 0xFA, 0xFF, 0xFF, 0xFF};
    bool hasInitErr                       = false;
    for (size_t i = 0x20U; i + sizeof(kInitErr) <= 0x60U; ++i) {
        if (memcmp(code + i, kInitErr, sizeof(kInitErr)) == 0) {
            hasInitErr = true;
            break;
        }
    }
    if (!hasInitErr) {
        return false;
    }

    size_t success = 0U;
    for (size_t i = 0x180U; i + 48U <= length; ++i) {
        if (matchVideoCompletion(code + i)) {
            if (success != 0U) {
                return false;
            }
            success = i;
        }
    }
    if (success == 0U) {
        return false;
    }
    const size_t failure = success + 30U;

    size_t branch = 0U;
    for (size_t i = 0x48U; i + 16U <= length && i < 0x280U; ++i) {
        if (code[i] != 0xE8U) {
            continue;
        }
        int32_t callRel = 0;
        memcpy(&callRel, code + i + 1U, sizeof(callRel));
        const mach_vm_address_t target = process + i + 5U + static_cast<mach_vm_address_t>(static_cast<int64_t>(callRel));
        if (target != fetch) {
            continue;
        }
        if (code[i + 5U] != 0x8BU || code[i + 6U] != 0x55U || code[i + 8U] != 0x84U || code[i + 9U] != 0xC0U ||
            code[i + 10U] != 0x0FU || code[i + 11U] != 0x84U || branch != 0U) {
            return false;
        }
        branch = i + 10U;
    }
    if (branch == 0U) {
        return false;
    }

    int32_t rel = 0;
    memcpy(&rel, code + branch + 2U, sizeof(rel));
    const int64_t curTarget = static_cast<int64_t>(branch + 6U) + rel;
    if (curTarget == static_cast<int64_t>(failure)) {
        __atomic_fetch_add(&gVideoCmdGuarded, 1U, __ATOMIC_RELAXED);
        return true;
    }
    if (curTarget != static_cast<int64_t>(success)) {
        return false;
    }
    const int32_t newRel = static_cast<int32_t>(static_cast<int64_t>(failure) - static_cast<int64_t>(branch + 6U));
    if (!PatchUtils::patchBytesSafe(code + branch + 2U, reinterpret_cast<const uint8_t*>(&newRel), nullptr,
                                    sizeof(newRel))) {
        return false;
    }
    __atomic_fetch_add(&gVideoCmdGuarded, 1U, __ATOMIC_RELAXED);
    return true;
}

// Never wait inside a native callback. A clear must exclude a reset through
// the last write, even if recovery starts after the initial stamp check.
class VcnReservation {
public:
    enum class Purpose { Recovery, Clear };

    explicit VcnReservation(Purpose purpose) {
        acquired = __atomic_compare_exchange_n(&gReplayOwner, &previous, current_thread(), false,
                                                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        if (acquired && purpose == Purpose::Recovery) {
            __atomic_fetch_add(&gVcnRecoveryEpoch, 1U, __ATOMIC_RELEASE);
        }
    }

    ~VcnReservation() {
        if (acquired) {
            __atomic_store_n(&gReplayOwner, static_cast<thread_t>(nullptr), __ATOMIC_RELEASE);
        }
    }

    VcnReservation(const VcnReservation&) = delete;
    VcnReservation& operator=(const VcnReservation&) = delete;
    bool acquired {false};
    thread_t previous {nullptr};
};

bool wrapEngineReset(void* engine, uint32_t ring, uint32_t* mask) {
    if (engine == nullptr || mask == nullptr || gOrgEngineReset == nullptr) {
        return false;
    }
    if (ring >= 3U || !VcnMediaController::isVcnReady() ||
        engine != __atomic_load_n(&gVcn2EngineObj, __ATOMIC_ACQUIRE)) {
        return gOrgEngineReset(engine, ring, mask);
    }
    // Only the group owner may reset between the scheduler pause and replay.
    const VcnReservation reservation(VcnReservation::Purpose::Recovery);
    const bool replay = !reservation.acquired && reservation.previous == current_thread() && gVcnHwObj != nullptr;
    if ((!reservation.acquired && !replay) || __atomic_exchange_n(&gEngineResetting, true, __ATOMIC_ACQUIRE)) {
        *mask = 0U;
        return false;
    }
    if (gVcnInitHardware == nullptr || gVcnReleaseHardware == nullptr) {
        const bool result = gOrgEngineReset(engine, ring, mask);
        __atomic_store_n(&gEngineResetting, false, __ATOMIC_RELEASE);
        return result;
    }
    *mask = 0U;

    const auto engBase = reinterpret_cast<uintptr_t>(engine);
    const VcnQueues users {*reinterpret_cast<const uint32_t*>(engBase + kVcnEngineDecUsersOff),
                           *reinterpret_cast<const uint32_t*>(engBase + kVcnEngineEncUsersOff)};
    void* vmm = replay ? vmmFromHw(gVcnHwObj) : nullptr;    VmFaultInfo before {};
    const bool hasFault =
        (vmm != nullptr && gFnGetVmFaultInfo != nullptr && gFnGetVmFaultInfo(vmm, 1U, &before));

    const uint32_t active = users.activeRings() | (1U << ring);
    VcnQueues stoppedQueues {};
    uint32_t releasedRings = 0U;
    bool ok = true;
    if (replay) {
        if (users.dec == 1U && gVcnStopQueue(engine, kVcnChannelDec)) {
            stoppedQueues.dec = 1U;
        }
        if (users.enc == 1U && gVcnStopQueue(engine, kVcnChannelEnc)) {
            stoppedQueues.enc = 1U;
        }
        ok = (users.dec != 1U || stoppedQueues.dec) && (users.enc != 1U || stoppedQueues.enc);
        const uint32_t shared = users.sharedRings();
        for (uint32_t q = 0U; ok && q < 3U; ++q) {
            if ((shared & (1U << q)) == 0U) {
                continue;
            }
            ok = gVcnReleaseHardware(engine, kVcnChannelDec + q);
            if (ok) {
                releasedRings |= 1U << q;
            }
        }
    }

    uint32_t combined = 0U;
    for (uint32_t i = 0U; ok && i < 3U; ++i) {
        const uint32_t r   = (ring + i) % 3U;
        const uint32_t bit = 1U << r;
        if ((active & bit) == 0U) {
            continue;
        }
        uint32_t affected = 0U;
        const bool res = gOrgEngineReset(engine, r, &affected);
        if (!res || (affected & combined) != 0U) {
            ok = false;
            break;
        }
        combined |= affected;
        if (affected != 0U && (stoppedQueues.activeRings() & bit) == 0U) {
            releasedRings |= bit;
        }
    }
    if (ok && combined == 0U) {
        ok = false;
    }

    // Restore every successful stop even on a partial reset. The native
    // encoder start initializes both rings. A second start would leak a user.
    for (uint32_t q = 0U; q < 3U; ++q) {
        if ((releasedRings & (1U << q)) != 0U && !gVcnInitHardware(engine, kVcnChannelDec + q)) {
            ok = false;
        }
    }
    if (stoppedQueues.dec && !gVcnStartQueue(engine, kVcnChannelDec)) {
        ok = false;
    }
    if (stoppedQueues.enc && !gVcnStartQueue(engine, kVcnChannelEnc)) {
        ok = false;
    }
    if ((releasedRings || stoppedQueues.activeRings()) && !gVcnEnableTimestampIrq(engine)) {
        ok = false;
    }
    // Keep the original fault available if any queue or IRQ restore fails.
    if (ok && hasFault && gFnClearVmFault != nullptr) {
        VmFaultInfo current {};
        if (gFnGetVmFaultInfo(vmm, 1U, &current) && current.address == before.address &&
            current.status == before.status && current.vmid == before.vmid && current.client == before.client &&
            current.access == before.access) {
            gFnClearVmFault(vmm, 1U);
            __atomic_fetch_add(&gVcnFaultsCleared, 1U, __ATOMIC_RELAXED);
        }
    }
    if (ok) {
        *mask = combined;
    }
    const uint32_t attempt = __atomic_add_fetch(&gVcnEngineResets, 1U, __ATOMIC_RELAXED);
    if (gVcn1Mode) {
        for (uint32_t q = 0U; q < 3U; ++q) {
            if ((combined & (1U << q)) != 0U) {
                markVcnStampStuck(kVcnStampIdxFirst + static_cast<int>(q), kVcnStuckAnyStamp);
            }
        }
        gLastResetCh    = ring;
        gLastResetRings = combined;
        gLastResetOk    = ok ? 1U : 0U;
        vcnTrace("engReset", ring, active, combined, ok ? 1U : 0U);
        triggerVcnSelfHealingCooldown("AMDHWEngine::reset");
    }
    __atomic_store_n(&gEngineResetting, false, __ATOMIC_RELEASE);
    // The reset can clear the only MMHUB snapshot. Keep the first observation
    // in the kernel log, including the pre-reset channel and queue state.
    if (attempt == 1U || !ok) {
        SYSLOG("TurboAPU", "VCN: reset=%u ring=%u users=%u/%u mask=0x%x ok=%u MMHUB=%u "
               "va=0x%llx vmid=%u client=%u write=%u status=0x%x",
               attempt, ring, users.dec, users.enc, combined, static_cast<unsigned>(ok),
               static_cast<unsigned>(hasFault),
               static_cast<unsigned long long>(before.address),
               before.vmid, before.client, before.access, before.status);
    }
    return ok;
}

uint32_t resetHardwareAndReplayCommon(void* self, ResetAndReplayFn orgFn) {
    if (self == nullptr || !VcnMediaController::isVcnReady()) {
        return orgFn != nullptr ? orgFn(self) : 0U;
    }

    const auto channelBase = reinterpret_cast<uintptr_t>(self);
    void* hwChannel        = *reinterpret_cast<void**>(channelBase + kAccelHwChannelOffset);
    if (!isApuVcnChannel(hwChannel)) {
        return orgFn != nullptr ? orgFn(self) : 0U;
    }

    void* hw = *reinterpret_cast<void**>(channelBase + kAccelHwOffset);
    const auto engine = __atomic_load_n(&gVcn2EngineObj, __ATOMIC_ACQUIRE);
    if (hw == nullptr || *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(hw) + kHwEngineVcn0Offset) != engine) {
        return orgFn != nullptr ? orgFn(self) : 0U;
    }

    const VcnReservation reservation(VcnReservation::Purpose::Recovery);
    if (!reservation.acquired) {
        return orgFn != nullptr ? orgFn(self) : 0U;
    }
    gVcnHwObj = hw;
    const uint32_t result = orgFn != nullptr ? orgFn(self) : 0U;
    gVcnHwObj = nullptr;
    __atomic_fetch_add(&gGroupResets, 1U, __ATOMIC_RELAXED);

    // VCN 1.0 self-healing: a channel group reset invalidates the pending HW stamps of the
    // reset rings. Retire waits for the group until the cooldown expires instead of leaving
    // contextStop()/submit blocked on stamps that will never arrive.
    // VCN 2.x users keep upstream 0.7.5 behaviour untouched.
    if (gVcn1Mode) {
        const uint32_t chType = getChannelType(hwChannel);
        if (chType == kVcnChannelDec) {
            uint32_t submitted = 0U;
            if (hwChannel != nullptr) {
                memcpy(&submitted, static_cast<uint8_t*>(hwChannel) + 0x80U, sizeof(submitted));
            }
            markVcnStampStuck(kVcnStampIdxFirst, submitted != 0U ? submitted : kVcnStuckAnyStamp);
        } else if (chType == kVcnChannelEnc || chType == kVcnChannelEncLlq) {
            markVcnStampStuck(kVcnStampIdxFirst + 1, kVcnStuckAnyStamp);
            markVcnStampStuck(kVcnStampIdxFirst + 2, kVcnStuckAnyStamp);
        }
        vcnSetCooldown(kVcnCooldownNs);
        gLastGroupResetCh   = chType;
        gLastGroupResetMask = result;
        vcnTrace("groupReset", chType, 0U, result, 0U);
        DBGLOG("TurboAPU", "VCN: channel group reset completed (ch=%u out=0x%x)", chType, result);
        refreshDiagnostics(true);
    }
    return result;
}

uint32_t wrapResetHardwareAndReplay(void* self) {
    return resetHardwareAndReplayCommon(self, gOrgResetAndReplay);
}

uint32_t wrapX6000ResetHardwareAndReplay(void* self) {
    return resetHardwareAndReplayCommon(self, gOrgX6000ResetAndReplay);
}

uint32_t submitFenceOnlyReplay(void* channel, const SubmitCmdBufInfoHeader* info,
                              const VcnFenceLayout& layout) {
    const auto base     = reinterpret_cast<uintptr_t>(channel);
    void* hwLibs        = *reinterpret_cast<void**>(base + kVcnChannelTtlOffset);
    const uint32_t ch   = *reinterpret_cast<const uint32_t*>(base + kVcnChannelInstanceOffset);
    const uint32_t eng  = *reinterpret_cast<const uint32_t*>(base + kVcnChannelQueueOffset);
    const auto* tmpl    = *reinterpret_cast<const uint8_t* const*>(base + 0x158U);
    const auto nopWords = *reinterpret_cast<const uint32_t*>(base + kVcnChannelNopWordsOffset);
    if (hwLibs == nullptr || tmpl == nullptr || nopWords != layout.nopBytes / sizeof(uint32_t)) {
        return info->timestamp;
    }

    auto* vtable = *reinterpret_cast<uintptr_t**>(hwLibs);
    if (vtable == nullptr) {
        return info->timestamp;
    }

    using GetSlotFn  = uint32_t (*)(void*, uint32_t, uint32_t, uint32_t, void*);
    using PatchFn    = uint32_t (*)(void*, uint32_t, uint32_t, void*, void*);
    using SubmitFn   = uint32_t (*)(void*, uint32_t, uint32_t, void*);

    auto getSlot = reinterpret_cast<GetSlotFn>(vtable[0x90U / sizeof(uintptr_t)]);
    auto patchFn = reinterpret_cast<PatchFn>(vtable[0x98U / sizeof(uintptr_t)]);
    auto submit  = reinterpret_cast<SubmitFn>(vtable[0xA0U / sizeof(uintptr_t)]);
    if (getSlot == nullptr || patchFn == nullptr || submit == nullptr) {
        return info->timestamp;
    }

    // generateNOPs returns the requested word count even when TTL fails.
    // Query and build directly so a failed command never leaves a live IB.
    uint32_t nopInfo[4] {};
    uint32_t fenceInfo[4] {};
    if (getSlot(hwLibs, eng, ch, layout.nopSlot, nopInfo) != 0U ||
        nopInfo[0] != layout.nopId || nopInfo[1] != layout.nopBytes ||
        getSlot(hwLibs, eng, ch, layout.fenceSlot, fenceInfo) != 0U ||
        fenceInfo[0] != layout.fenceId || fenceInfo[1] != layout.fenceBytes) {
        return info->timestamp;
    }

    alignas(8) uint32_t frame[vcnDecodeFence.frameBytes / sizeof(uint32_t)] {};
    memcpy(frame, tmpl, layout.frameBytes);
    auto* ib = frame + layout.ibOffset / sizeof(uint32_t);
    auto* fence = frame + layout.fenceOffset / sizeof(uint32_t);
    auto& stamp = fence[layout.stampOffset / sizeof(uint32_t)];
    // A template can already contain zeros or the requested stamp. Force
    // no-write and short-write callbacks to leave a detectable mismatch.
    for (uint32_t i = 0; i < layout.ibWords(); ++i) {
        ib[i] = UINT32_MAX;
    }
    const uint32_t repeats = (layout.fenceOffset - layout.ibOffset) / layout.nopBytes;
    uint32_t nopDesc[8] {nopInfo[0], 0U, repeats};
    if (patchFn(hwLibs, eng, ch, nopDesc, ib) != 0U) {
        return info->timestamp;
    }
    stamp = ~info->timestamp;
    uint32_t fenceDesc[8] {fenceInfo[0], 0U, 4U, 0U, info->timestamp};
    if (patchFn(hwLibs, eng, ch, fenceDesc, fence) != 0U || stamp != info->timestamp) {
        return info->timestamp;
    }
    for (uint32_t i = 0; i < layout.ibWords(); ++i) {
        const uint32_t expected = layout.nopBytes == 8U && (i & 1U) == 0U ? 0x53FU : 0U;
        if (ib[i] != expected) {
            return info->timestamp;
        }
    }
    // The fence address, start, trap and end packets belong to the template.
    const auto* bytes = reinterpret_cast<const uint8_t*>(frame);
    const auto tail = layout.fenceOffset + layout.stampOffset + sizeof(stamp);
    if (memcmp(bytes, tmpl, layout.ibOffset) != 0 ||
        memcmp(bytes + layout.fenceOffset, tmpl + layout.fenceOffset, layout.stampOffset) != 0 ||
        memcmp(bytes + tail, tmpl + tail, layout.frameBytes - tail) != 0 ||
        submit(hwLibs, eng, ch, frame) != 0U) {
        return info->timestamp;
    }

    __atomic_fetch_add(&gFenceReplays, 1U, __ATOMIC_RELAXED);
    return info->timestamp;
}

uint32_t wrapCommitVcn2Dec(void* self, void* infoPtr) {
    auto* info     = static_cast<SubmitCmdBufInfoHeader*>(infoPtr);
    if (!gVcn1Mode) {
        // VCN 2.x keeps upstream 0.7.5 behaviour: build native fence-only replay packets.
        if (info != nullptr && isApuVcnChannel(self) &&
            ((info->flags & 2U) != 0U || info->ibSize == 0U)) {
            return submitFenceOnlyReplay(self, info, vcnDecodeFence);
        }
        return gOrgCommitVcn2Dec != nullptr ? gOrgCommitVcn2Dec(self, infoPtr) : 0U;
    }
    const uint32_t flags = info != nullptr ? info->flags : 0U;
    const uint32_t ibSize = info != nullptr ? info->ibSize : 0U;
    const uint32_t ts     = info != nullptr ? info->timestamp : 0U;

    // 0.7.8: pass every commit to the original channel implementation. 0.7.7 replaced commits with
    // flags&2 (skip/replay) or ibSize==0 with a home-made "fence only" frame built from the HWLibs
    // template and submitted through HWLibs::submit() behind the channel's back; that desynchronised
    // the channel ring/timestamps and left the VCN0Dec/EncLLQ rings stuck on replay.
    const uint32_t result = gOrgCommitVcn2Dec != nullptr ? gOrgCommitVcn2Dec(self, infoPtr) : 0U;

    __atomic_fetch_add(&gDecCommits, 1U, __ATOMIC_RELAXED);
    if ((flags & 2U) != 0U) {
        __atomic_fetch_add(&gDecCommitFlags2, 1U, __ATOMIC_RELAXED);
    }
    if (ibSize == 0U) {
        __atomic_fetch_add(&gDecCommitZeroIb, 1U, __ATOMIC_RELAXED);
    }
    gDecLastFlags  = flags;
    gDecLastIbSize = ibSize;
    gDecLastTs     = ts;
    if (flags != 0U || ibSize == 0U) {
        vcnTrace("commitDec", flags, ibSize, ts, result);
    }
    refreshDiagnostics(false);
    return result;
}

uint32_t wrapCommitVcn2Enc(void* self, void* infoPtr) {
    auto* info     = static_cast<SubmitCmdBufInfoHeader*>(infoPtr);
    if (!gVcn1Mode) {
        // VCN 2.x keeps upstream 0.7.5 behaviour: build native fence-only replay packets.
        if (info != nullptr && isApuVcnChannel(self) &&
            ((info->flags & 2U) != 0U || info->ibSize == 0U)) {
            return submitFenceOnlyReplay(self, info, vcnEncodeFence);
        }
        return gOrgCommitVcn2Enc != nullptr ? gOrgCommitVcn2Enc(self, infoPtr) : 0U;
    }
    const uint32_t flags = info != nullptr ? info->flags : 0U;
    const uint32_t ibSize = info != nullptr ? info->ibSize : 0U;
    const uint32_t ts     = info != nullptr ? info->timestamp : 0U;

    if (info != nullptr && gEncInfoDumpPending && !gEncInfoDumpDone) {
        gEncInfoDumpDone    = true;
        gEncInfoDumpPending = false;
        vcnHexDump(gEncInfoDump, sizeof(gEncInfoDump), info, 0x50U);
    }

    const uint32_t result = gOrgCommitVcn2Enc != nullptr ? gOrgCommitVcn2Enc(self, infoPtr) : 0U;

    const uint32_t count = __atomic_add_fetch(&gEncCommits, 1U, __ATOMIC_RELAXED);
    if (count == 1U) {
        gEncFirstFlags  = flags;
        gEncFirstIbSize = ibSize;
        gEncFirstTs     = ts;
    }
    if ((flags & 2U) != 0U) {
        __atomic_fetch_add(&gEncCommitFlags2, 1U, __ATOMIC_RELAXED);
    }
    if (ibSize == 0U) {
        __atomic_fetch_add(&gEncCommitZeroIb, 1U, __ATOMIC_RELAXED);
    }
    if ((flags & ~2U) != 0U) {
        __atomic_fetch_add(&gEncCommitBadFlags, 1U, __ATOMIC_RELAXED);
    }
    gEncLastFlags  = flags;
    gEncLastIbSize = ibSize;
    gEncLastTs     = ts;
    if (flags != 0U || ibSize == 0U || count <= 2U) {
        vcnTrace("commitEnc", flags, ibSize, ts, result);
    }
    refreshDiagnostics(false);
    return result;
}

// sVideoContextCreateInfo + 4 holds the context/codec type across macOS 13-26.
// Type 5 is AV1 (VCN 1.0/2.x have no AV1 decoder); types 6/7 are AVC/HEVC encode.
// On VCN 1.0 the encode contexts are only accepted when the matching boot-arg is
// enabled AND every VCN1 encoder page patch rule has been applied.
constexpr uint32_t kVcnContextTypeAv1        = 5U;
constexpr uint32_t kVcnContextTypeAvcEncode  = 6U;
constexpr uint32_t kVcnContextTypeHevcEncode = 7U;

bool wrapInitVcnContext(void* self, void* accelerator, void* context, void* createInfo) {
    if (createInfo == nullptr) {
        return false;
    }
    if (!gVcn1Mode) {
        return gOrgInitVcnContext != nullptr
                   ? gOrgInitVcnContext(self, accelerator, context, createInfo)
                   : false;
    }

    uint32_t type = 0U;
    memcpy(&type, static_cast<const uint8_t*>(createInfo) + sizeof(uint32_t), sizeof(type));

    if (vcnInCooldown()) {
        __atomic_fetch_add(&gVcn1ContextsCooldownRejected, 1U, __ATOMIC_RELAXED);
        vcnTrace("ctxReject", type, 1U, gVcnConsecutiveResets, gVcnMediaFailure);
        DBGLOG("TurboAPU", "VCN1: rejected video context during self-healing cooldown/failure");
        refreshDiagnostics(true);
        return false;
    }

    if (type == kVcnContextTypeAv1) {
        vcnTrace("ctxAv1Reject", type, 0U, 0U, 0U);
        DBGLOG("TurboAPU", "VCN1: rejected AV1 context");
        refreshDiagnostics(true);
        return false;
    }
    if (type == kVcnContextTypeAvcEncode || type == kVcnContextTypeHevcEncode) {
        const bool hevc    = type == kVcnContextTypeHevcEncode;
        const bool allowed = hevc ? gCodecCaps.hevcEncode : gCodecCaps.h264Encode;
        const bool ready   = allowed && UserSpace::UserPatchEngine::vcn1EncoderRulesReady(hevc);
        if (!ready) {
            __atomic_fetch_add(&gVcn1EncodeContextsRejected, 1U, __ATOMIC_RELAXED);
            vcnTrace("ctxEncReject", type, allowed ? 1U : 0U, ready ? 1U : 0U, 0U);
            DBGLOG("TurboAPU", "VCN1: rejected %s encode context (allowed=%d rulesReady=%d)",
                   hevc ? "HEVC" : "AVC", allowed ? 1 : 0, ready ? 1 : 0);
            refreshDiagnostics(true);
            return false;
        }
        const bool ok =
            gOrgInitVcnContext != nullptr && gOrgInitVcnContext(self, accelerator, context, createInfo);
        if (ok) {
            __atomic_fetch_add(&gVcn1EncodeContextsOk, 1U, __ATOMIC_RELAXED);
            __atomic_fetch_add(hevc ? &gVcn1HevcEncodeContextsOk : &gVcn1AvcEncodeContextsOk, 1U,
                               __ATOMIC_RELAXED);
            gEncInfoDumpDone    = false;
            gEncInfoDumpPending = true;
        } else {
            __atomic_fetch_add(&gVcn1EncodeContextsRejected, 1U, __ATOMIC_RELAXED);
        }
        vcnTrace(ok ? "ctxEncOk" : "ctxEncFail", type, hevc ? 1U : 0U,
                 gVcnConsecutiveResets, gVcnMediaFailure);
        DBGLOG("TurboAPU", "VCN1: %s encode context init -> %s", hevc ? "HEVC" : "AVC", ok ? "ok" : "failed");
        refreshDiagnostics(true);
        return ok;
    }
    const bool ok =
        gOrgInitVcnContext != nullptr && gOrgInitVcnContext(self, accelerator, context, createInfo);
    vcnTrace(ok ? "ctxDecOk" : "ctxDecFail", type, 0U, gVcnConsecutiveResets, gVcnMediaFailure);
    refreshDiagnostics(true);
    return ok;
}

// VCN1 hardware teardown (AMDNavi10VideoContext::contextStop -> AMDVCNHWEngine::stopQueue ->
// AMDVCN2HWEngine::releaseHardware -> Ttl notifyEngine -> _ipiVcnStopQueue -> _vcn_stop_queue)
// calls the per-queue *_1_0_wait_for_idle callback, which polls VCN firmware registers through
// _vcn_wait_on_reg_read with a 5 second timeout per register (up to 10 s per queue). If the
// engine does not acknowledge (VCN1 decode/encode mismatch or a wedged ring), stopQueue blocks
// the accelerator work loop long enough for the WindowServer watchdog to panic the system.
// Bound the register timeout and make the idle wait non-fatal during stop on VCN1.
int wrapVcn1WaitForIdle(Vcn1WaitForIdleFn org, void* queue, const char* name) {
    if (org == nullptr) {
        return 0;
    }
    if (!gVcn1HwLibsMode) {
        return org(queue);
    }
    if (gVcn1WaitTimeoutPatched && gVcn1WaitHooks != 0U) {
        const int res = org(queue);
        if (res == 0) {
            return 0;
        }
        const uint32_t forced = __atomic_add_fetch(&gVcn1StopSkipped, 1U, __ATOMIC_RELAXED);
        DBGLOG("TurboAPU", "VCN1: %s queue wait_for_idle failed (res=%d), forcing stop", name, res);
        // 1.0.1 (ported from VagaVDA 0.7.14): a wait_for_idle timeout means the firmware refused
        // to acknowledge the VCN2->VCN1 queue stop. Forcing the stop is still required
        // (contextStop must finish), but the engine is now half-stopped: starting the next
        // VideoToolbox decoder session on it turned seek churn into a dead decode ring (teardown
        // grew from ~40 ms to ~750 ms = 2 x 250 ms idle timeouts, then the system froze while
        // creating the next session). Arm the self-healing cooldown once per window so every new
        // context and decode submit falls back to software until it expires.
        if (vcnInCooldown() || vcnMediaFailed()) {
            vcnTrace("stopStallRx", forced, gVcnConsecutiveResets, gVcnMediaFailure, 0U);
        } else {
            vcnTrace("stopStall", forced, gVcnConsecutiveResets, gVcnSelfHealEvents, 0U);
            triggerVcnSelfHealingCooldown("VCN1 queue wait_for_idle timeout");
        }
        return 0;
    }
    // Safety valve: the callback is routed but the internal 5 second register timeout could not
    // be shortened. Never enter an unbounded firmware wait from the queue stop path.
    __atomic_fetch_add(&gVcn1StopSkipped, 1U, __ATOMIC_RELAXED);
    return 0;
}

int wrapVcn1DecodeWaitForIdle(void* queue) {
    return wrapVcn1WaitForIdle(gOrgVcn1DecodeWait, queue, "decode");
}

int wrapVcn1EncodeWaitForIdle(void* queue) {
    return wrapVcn1WaitForIdle(gOrgVcn1EncodeWait, queue, "encode");
}

int wrapVcn1EnhanceWaitForIdle(void* queue) {
    return wrapVcn1WaitForIdle(gOrgVcn1EnhanceWait, queue, "enhancement");
}

int wrapVcn1JpegWaitForIdle(void* queue) {
    return wrapVcn1WaitForIdle(gOrgVcn1JpegWait, queue, "jpeg");
}

// The X5000HWLibs decode ring is a 256-entry command descriptor ring reused
// across VideoToolbox sessions. Its slot stores the full frame descriptor,
// including the IB GPU address. Clear the ring in two cases:
//  - after a successful init, so slots beyond a short session's write pointer
//    do not keep descriptors from an earlier session;
//  - before a decode queue reset, when the channel is drained. VCN firmware can
//    replay the current session's descriptors after reset; its MMHUB support
//    buffer reads would otherwise outlive the session and hit unmapped pages.
bool clearDecodeRing(void* q, bool afterInit) {
    const auto queueBase = reinterpret_cast<uintptr_t>(q);
    // Native init can return success without resetting the write index.
    if (afterInit && *reinterpret_cast<const uint32_t*>(queueBase + kVcnQueueIndexOffset) != 0U) {
        return false;
    }
    const uint32_t allocated = *reinterpret_cast<const uint32_t*>(queueBase + 0x18U);
    const uint64_t ringBase = *reinterpret_cast<const uint64_t*>(queueBase + 0x38U);
    const uint32_t slots = *reinterpret_cast<const uint32_t*>(queueBase + 0x54U);
    const uint32_t stride = *reinterpret_cast<const uint32_t*>(queueBase + 0x58U);
    if (!canClearVcnRing(ringBase, slots, stride, allocated)) {
        return false;
    }
    memset(reinterpret_cast<void*>(static_cast<uintptr_t>(ringBase)), 0,
           static_cast<size_t>(slots) * stride);
    return true;
}

bool vcnRecoveryActive() {
    return __atomic_load_n(&gEngineResetting, __ATOMIC_ACQUIRE) ||
           __atomic_load_n(&gReplayOwner, __ATOMIC_ACQUIRE) != nullptr;
}

bool tryClearDecodeQueue(void* q, bool afterInit, uint32_t epoch) {
    if (q == nullptr || !__atomic_load_n(&gDecodeChannelLayoutVerified, __ATOMIC_ACQUIRE)) {
        return false;
    }
    const VcnReservation reservation(VcnReservation::Purpose::Clear);
    if (!reservation.acquired || epoch != __atomic_load_n(&gVcnRecoveryEpoch, __ATOMIC_ACQUIRE)) {
        return false;
    }
    const auto engine = reinterpret_cast<uintptr_t>(__atomic_load_n(&gVcn2EngineObj, __ATOMIC_ACQUIRE));
    if (engine == 0 || *reinterpret_cast<const uint32_t*>(engine + kVcnEngineInstanceOffset) != 0U) {
        return false;
    }
    // TTL stores handles at +0x978 + 0x20 * queue type + 8 * instance.
    // Only the APU decoder (type 0, VCN0) can authorize a ring clear.
    const auto channel = *reinterpret_cast<const uintptr_t*>(engine + kVcnEngineChannelsOffset);
    if (channel == 0 || (channel & 7U) != 0 ||
        *reinterpret_cast<const uint32_t*>(channel + kVcnChannelQueueOffset) != 0U ||
        *reinterpret_cast<const uint32_t*>(channel + kVcnChannelInstanceOffset) != 0U) {
        return false;
    }
    const auto ttl = *reinterpret_cast<const uintptr_t*>(channel + kVcnChannelTtlOffset);
    if (ttl == 0 || (ttl & 7U) != 0 || ttl != *reinterpret_cast<const uintptr_t*>(engine + kVcnEngineTtlOffset)) {
        return false;
    }
    const auto handle = *reinterpret_cast<const uintptr_t*>(ttl + kTtlDecodeHandleOffset);
    if (handle == 0 || (handle & 7U) != 0 || *reinterpret_cast<const uint32_t*>(handle) != kVcnClient) {
        return false;
    }
    const auto sent = *reinterpret_cast<const uint32_t*>(channel + kHwChannelSentOffset);
    const auto done = *reinterpret_cast<const uint32_t*>(channel + kHwChannelDoneOffset);
    const bool matches = *reinterpret_cast<void* const*>(handle + kVcnHandleQueueOffset) == q;
    const bool resetting = __atomic_load_n(&gEngineResetting, __ATOMIC_ACQUIRE);
    return shouldClearDecodeRing(matches, resetting, sent, done) && clearDecodeRing(q, afterInit);
}

uint32_t wrapHwInitRing(void* q) {
    if (gOrgHwInitRing == nullptr) {
        return 3U;
    }
    // A recovery can start and finish inside the native init call.
    const auto epoch = __atomic_load_n(&gVcnRecoveryEpoch, __ATOMIC_ACQUIRE);
    const bool recovery = vcnRecoveryActive();
    const uint32_t result = gOrgHwInitRing(q);
    if (result == 0U && !recovery && tryClearDecodeQueue(q, true, epoch)) {
        __atomic_fetch_add(&gVcnRingClears, 1U, __ATOMIC_RELAXED);
    }
    return result;
}

uint32_t wrapHwResetRing(void* q) {
    if (gOrgHwResetRing == nullptr) {
        return 0U;
    }
    const auto epoch = __atomic_load_n(&gVcnRecoveryEpoch, __ATOMIC_ACQUIRE);
    if (tryClearDecodeQueue(q, false, epoch)) {
        __atomic_fetch_add(&gVcnResetRingClears, 1U, __ATOMIC_RELAXED);
    }
    return gOrgHwResetRing(q);
}

// Check the loaded image before using the 25G450 queue and channel offsets.
// A matching symbol alone does not guarantee the same object layout.
template <size_t N>
bool matchesVcnCode(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                    const char* symbol, size_t offset, const char (&bytes)[N]) {
    const auto address = PatchUtils::solveSymbolSafe(patcher, id, symbol);
    if (address == 0 || address < slide || address - slide >= size) {
        return false;
    }
    const size_t available = size - (address - slide);
    return offset <= available && N - 1 <= available - offset &&
           memcmp(reinterpret_cast<const void*>(address + offset), bytes, N - 1) == 0;
}

bool verifyDecodeRingLayout(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
    // Pin both the queue geometry and the handle indirection used by TTL.
    // The allocator stores slots * stride at +0x18 and the CPU pointer at +0x38.
    return matchesVcnCode(patcher, id, slide, size, "_queue_decode_2_0_init_ring", 0x10,
                          "\x8b\x77\x54\x0f\xaf\x77\x58\x48\x89\x77\x18") &&
           matchesVcnCode(patcher, id, slide, size, "_queue_decode_2_0_init_ring", 0x47,
                          "\x48\x89\x43\x38") &&
           matchesVcnCode(patcher, id, slide, size, "_queue_decode_2_0_hw_init_ring", 0,
                          "\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x54\x53\x48\x8b\x47\x08") &&
           matchesVcnCode(patcher, id, slide, size, "_queue_decode_2_0_hw_init_ring", 0x1e,
                          "\x48\x83\x7f\x38\x00") &&
           matchesVcnCode(patcher, id, slide, size, "_queue_decode_2_0_hw_init_ring", 0x3a,
                          "\x41\x8b\x7e\x54\x41\x0f\xaf\x7e\x58") &&
           matchesVcnCode(patcher, id, slide, size, "_queue_decode_2_0_hw_reset_ring", 0,
                          "\x55\x48\x89\xe5\x41\x56\x53\x48\x89\xfb\x48\x8b\x7f\x08") &&
           matchesVcnCode(patcher, id, slide, size, "_queue_decode_2_0_hw_reset_ring", 0x19,
                          "\xbe\x01\x00\x00\x00\xba\x69\x02\x00\x00") &&
           matchesVcnCode(patcher, id, slide, size, "_queue_decode_2_0_hw_init_ring", 0x34,
                          "\x31\xdb\x41\x89\x5e\x50") &&
           matchesVcnCode(patcher, id, slide, size,
                          "__ZN14AmdTtlServices12notifyEngineE19AMD_SWIP_QUEUE_TYPEj20AMD_TTL_ENGINE_EVENT", 0x22,
                          "\x41\x89\xd6\x41\x89\xf7\x89\xf2\x44\x89\xf6\x48\xc1\xe2\x05\x48\x01\xda\x48\x8b\xb4\xf2\x78\x09\x00\x00") &&
           matchesVcnCode(patcher, id, slide, size,
                          "__ZN14AmdTtlServices11submitFrameE19AMD_SWIP_QUEUE_TYPEjPv", 0x2d,
                          "\x89\xf6\x89\xd2\x48\xc1\xe6\x05\x4c\x01\xf6\x48\x8b\xb4\xd6\x78\x09\x00\x00") &&
           matchesVcnCode(patcher, id, slide, size, "_ipi_vcn_create_queue", 0xf0,
                          "\x48\x89\x74\x1a\x08\xc7\x01\x09\x00\x00\x00\x41\x8b\x56\x04\x89\x51\x04\x49\x89\x0f") &&
           matchesVcnCode(patcher, id, slide, size, "_ipiVcnStartQueue", 0x1c,
                          "\x48\x8b\x76\x08\xff\x54\x08\x48") &&
           matchesVcnCode(patcher, id, slide, size, "_ipiVcnStopQueue", 0x1c,
                          "\x48\x8b\x76\x08\xff\x54\x08\x50") &&
           matchesVcnCode(patcher, id, slide, size, "_ipi_vcn_submit_frame", 0x1c,
                          "\x48\x8b\x76\x08\xff\x54\x08\x38");
}

template <size_t N>
bool matchesVcnCodeNear(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                        const char* symbol, size_t scanLen, const char (&bytes)[N]) {
    const auto address = PatchUtils::solveSymbolSafe(patcher, id, symbol);
    if (address == 0 || address < slide || address - slide >= size) {
        return false;
    }
    const size_t available = size - (address - slide);
    const size_t limit = scanLen < available ? scanLen : available;
    const size_t patLen = N - 1;
    if (patLen > limit) {
        return false;
    }
    const auto* base = reinterpret_cast<const uint8_t*>(address);
    for (size_t i = 0; i + patLen <= limit; ++i) {
        if (memcmp(base + i, bytes, patLen) == 0) {
            return true;
        }
    }
    return false;
}

template <size_t N>
size_t countUniqueBytes(const uint8_t* base, size_t size, const char (&bytes)[N], size_t& firstOff) {
    const size_t patLen = N - 1;
    size_t count = 0U;
    firstOff = SIZE_MAX;
    if (base == nullptr || patLen == 0U || patLen > size) {
        return 0U;
    }
    for (size_t i = 0; i + patLen <= size; ++i) {
        if (memcmp(base + i, bytes, patLen) == 0) {
            if (firstOff == SIZE_MAX) {
                firstOff = i;
            }
            ++count;
            if (count > 1U) {
                return count;
            }
        }
    }
    return count;
}

// Locate stripped _queue_decode_2_0_hw_init_ring and _queue_decode_2_0_hw_reset_ring
// by their unique paired prologue and immediate-tag signature in X5000HWLibs.
// Verified 1/1 across macOS 13.6.7, 14.3, 14.8.9, and 15.8.1 (VCN 3.0 lacks the
// paired reset routine within +0x200).
bool findStrippedVcn2RingPair(mach_vm_address_t slide, size_t size, mach_vm_address_t& outInit,
                              mach_vm_address_t& outReset) {
    outInit = 0;
    outReset = 0;
    if (slide == 0 || size < 0x300U) {
        return false;
    }
    static constexpr char kInitPrologue[] =
        "\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x54\x53\x48\x8b\x47\x08";
    static constexpr char kResetPrologue[] =
        "\x55\x48\x89\xe5\x41\x56\x53\x48\x89\xfb\x48\x8b\x7f\x08";
    static constexpr char kResetTag[] = "\xbe\x01\x00\x00\x00\xba\x69\x02\x00\x00";
    static constexpr char kInitSize[] = "\x8b\x77\x54\x0f\xaf\x77\x58\x48\x89\x77\x18";
    static constexpr char kInitPtr[] = "\x48\x89\x43\x38";
    constexpr size_t kPairDelta = 0x196U;
    constexpr size_t kResetTagOff = 0x19U;
    constexpr size_t kInitProlLen = sizeof(kInitPrologue) - 1;
    constexpr size_t kResetProlLen = sizeof(kResetPrologue) - 1;
    constexpr size_t kResetTagLen = sizeof(kResetTag) - 1;

    const auto* base = reinterpret_cast<const uint8_t*>(slide);
    size_t pairCount = 0U;
    for (size_t i = 0; i + kPairDelta + kResetTagOff + kResetTagLen <= size; ++i) {
        if (memcmp(base + i, kInitPrologue, kInitProlLen) != 0) {
            continue;
        }
        const size_t rst = i + kPairDelta;
        if (memcmp(base + rst, kResetPrologue, kResetProlLen) != 0 ||
            memcmp(base + rst + kResetTagOff, kResetTag, kResetTagLen) != 0) {
            continue;
        }
        if (i < 0x100U) {
            continue;
        }
        size_t sizeOff = SIZE_MAX;
        size_t ptrOff = SIZE_MAX;
        if (countUniqueBytes(base + i - 0x100U, 0x100U, kInitSize, sizeOff) != 1U ||
            countUniqueBytes(base + i - 0x100U, 0x100U, kInitPtr, ptrOff) != 1U || ptrOff <= sizeOff) {
            continue;
        }
        outInit = slide + i;
        outReset = slide + rst;
        ++pairCount;
    }
    if (pairCount != 1U) {
        outInit = 0;
        outReset = 0;
        return false;
    }
    // Verify TTL/IPI indirections uniquely in the stripped image.
    // submitFrame and ipi_vcn_create_queue have one encoding on 13.6.7/14.3 and
    // another on 14.8.9/15+/26+; both pairs are mutually exclusive and unique.
    size_t dummy = 0;
    const bool hasSubmit =
        countUniqueBytes(base, size,
                         "\x89\xf6\x89\xd2\x48\xc1\xe6\x05\x4c\x01\xf6\x48\x8b\xb4\xd6\x78\x09\x00\x00",
                         dummy) == 1U ||
        countUniqueBytes(base, size,
                         "\x89\xf6\x89\xd2\x48\xc1\xe6\x05\x48\x01\xde\x48\x8b\xb4\xd6\x78\x09\x00\x00",
                         dummy) == 1U;
    const bool hasCreate =
        countUniqueBytes(base, size,
                         "\x48\x89\x74\x1a\x08\xc7\x01\x09\x00\x00\x00\x41\x8b\x56\x04\x89\x51\x04\x49\x89\x0f",
                         dummy) == 1U ||
        countUniqueBytes(base, size,
                         "\xc7\x01\x09\x00\x00\x00\x41\x8b\x57\x04\x89\x51\x04\x48\x8b\x55\xd0\x48\x89\x0a",
                         dummy) == 1U;
    return hasSubmit && hasCreate &&
           countUniqueBytes(base, size,
                            "\x41\x89\xd6\x41\x89\xf7\x89\xf2\x44\x89\xf6\x48\xc1\xe2\x05\x48\x01\xda\x48\x8b\xb4\xf2\x78\x09\x00\x00",
                            dummy) == 1U &&
           countUniqueBytes(base, size, "\x48\x8b\x76\x08\xff\x54\x08\x48", dummy) == 1U &&
           countUniqueBytes(base, size, "\x48\x8b\x76\x08\xff\x54\x08\x50", dummy) == 1U &&
           countUniqueBytes(base, size, "\x48\x8b\x76\x08\xff\x54\x08\x38", dummy) == 1U;
}

bool verifyAllocateChannelsLayout(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
    // Matches REX+`mov [reg + 0xC0], reg` (13.6.7: r15/r14, 14.x: rbx/r14, 15+/26+: rbx/r15)
    // and REX+`mov [reg + 0x130], rax` within allocateHWChannels().
    const auto address = PatchUtils::solveSymbolSafe(
        patcher, id, "__ZN30AMDRadeonX6000_AMDVCN2HWEngine18allocateHWChannelsEv");
    if (address == 0 || address < slide || address - slide >= size) {
        return false;
    }
    const size_t available = size - (address - slide);
    const size_t limit = available < 0x80U ? available : 0x80U;
    const auto* base = reinterpret_cast<const uint8_t*>(address);
    bool hasC0 = false;
    bool has130 = false;
    for (size_t i = 0; i + 7U <= limit; ++i) {
        if ((base[i] == 0x4CU || base[i] == 0x4DU) && base[i + 1U] == 0x89U &&
            base[i + 3U] == 0xC0U && base[i + 4U] == 0x00U &&
            base[i + 5U] == 0x00U && base[i + 6U] == 0x00U) {
            hasC0 = true;
        }
        if ((base[i] == 0x48U || base[i] == 0x49U) && base[i + 1U] == 0x89U &&
            base[i + 3U] == 0x30U && base[i + 4U] == 0x01U &&
            base[i + 5U] == 0x00U && base[i + 6U] == 0x00U) {
            has130 = true;
        }
    }
    return hasC0 && has130;
}

bool verifyDecodeChannelLayout(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size) {
    // Verify the engine and channel use the same TTL service and instance fields.
    return verifyAllocateChannelsLayout(patcher, id, slide, size) &&
           matchesVcnCode(patcher, id, slide, size,
                          "__ZN27AMDRadeonX6000_AMDHWChannel19submitCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
                          0x130, "\x41\x8b\x46\x18\x89\x83\x80\x00\x00\x00") &&
           matchesVcnCode(patcher, id, slide, size,
                          "__ZN27AMDRadeonX6000_AMDHWChannel27getCommandLastReadTimestampEv", 0x4,
                          "\x8b\x87\x84\x00\x00\x00") &&
           matchesVcnCode(patcher, id, slide, size,
                          "__ZN32AMDRadeonX6000_AMDVCN2DecChannel4initEiP30AMDRadeonX6000_IAMDHWInterfaceP27AMDRadeonX6000_IAMDHWEngineP25AMDRadeonX6000_IAMDHWRingPKc", 0x5c,
                          "\x89\x8b\x38\x01\x00\x00\xc7\x83\x50\x01\x00\x00\x00\x00\x00\x00") &&
           matchesVcnCode(patcher, id, slide, size,
                          "__ZN32AMDRadeonX6000_AMDVCN2DecChannel4initEiP30AMDRadeonX6000_IAMDHWInterfaceP27AMDRadeonX6000_IAMDHWEngineP25AMDRadeonX6000_IAMDHWRingPKc", 0x7c,
                          "\xff\x90\xc0\x02\x00\x00\x48\x89\x83\x40\x01\x00\x00") &&
           matchesVcnCode(patcher, id, slide, size,
                          "__ZN30AMDRadeonX6000_AMDVCN2HWEngine12initHardwareE21eAMDAccelVideoChannel", 0xc,
                          "\x48\x8b\x87\x50\x02\x00\x00\x8b\x97\x5c\x02\x00\x00") &&
           matchesVcnCode(patcher, id, slide, size,
                          "__ZN30AMDRadeonX6000_AMDVCN2HWEngine15releaseHardwareE21eAMDAccelVideoChannel", 0xc,
                          "\x48\x8b\x87\x50\x02\x00\x00\x8b\x97\x5c\x02\x00\x00") &&
           matchesVcnCodeNear(patcher, id, slide, size,
                              "__ZN32AMDRadeonX6000_AMDVCN2DecChannel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
                              0x200U,
                              "\x49\x8b\xbe\x40\x01\x00\x00\x41\x8b\xb6\x50\x01\x00\x00\x41\x8b\x96\x38\x01\x00\x00");
}

} // namespace

void VcnMediaController::requestX6000Load() {
    if (!gVcnRequested || gX6000Ready || gX6000LoadAttempted) {
        return;
    }
    gX6000LoadAttempted = true;
    const OSReturn ret = OSKextLoadKextWithIdentifier("com.apple.kext.AMDRadeonX6000");
    DBGLOG("TurboAPU", "VCN: OSKextLoadKextWithIdentifier(AMDRadeonX6000) -> 0x%x (ready=%d)", ret,
           gX6000Ready ? 1 : 0);
}

bool VcnMediaController::isVcnReady() {
    return gVcnRequested && gX5000Ready && gX6000Ready && gVcn2EngineMC != nullptr && gX6000NewVideoContext != nullptr;
}

OSObject* VcnMediaController::allocVcn2Engine() {
    if (!isVcnReady() || gVcn2EngineMC == nullptr) {
        return nullptr;
    }
    OSObject* obj = gVcn2EngineMC->alloc();
    if (obj != nullptr) {
        __atomic_store_n(&gVcn2EngineObj, obj, __ATOMIC_RELEASE);
        __atomic_store_n(&gVcn2Allocated, true, __ATOMIC_RELEASE);
    }
    return obj;
}

void VcnMediaController::processHWLibs(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                       const HardwareProfile& profile, bool hasExternalAmdGpu) {
    // VCN 1.0 HWLibs stop hardening (ported from TurboAPU 1.0.3).
    const auto& cfg = Config::current();
    if (isVcn1DecodeRequested(profile, cfg, hasExternalAmdGpu)) {
        gVcn1HwLibsMode = true;

        // Shorten the hard-coded 5000 ms timeout in _vcn_wait_on_reg_read (mov ecx, 0x1388) to 250 ms.
        // Every VCN1 *_1_0_wait_for_idle performs up to two of these waits while stopping a queue.
        if (const auto waitAddr = patcher.solveSymbol(id, "_vcn_wait_on_reg_read", slide, size); waitAddr != 0) {
            auto* code = reinterpret_cast<uint8_t*>(waitAddr);
            static constexpr uint8_t kMovEcx5000[5] = {0xB9, 0x88, 0x13, 0x00, 0x00};
            constexpr uint32_t kShortTimeoutMs = 250U;
            for (size_t i = 0; i + sizeof(kMovEcx5000) <= 0x40U; ++i) {
                if (memcmp(code + i, kMovEcx5000, sizeof(kMovEcx5000)) != 0) {
                    continue;
                }
                if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
                    memcpy(code + i + 1U, &kShortTimeoutMs, sizeof(kShortTimeoutMs));
                    MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
                    gVcn1WaitTimeoutPatched = true;
                }
                break;
            }
        } else {
            patcher.clearError();
        }

        auto routeWait = [&](const char* symbol, mach_vm_address_t replacement, Vcn1WaitForIdleFn& org) {
            mach_vm_address_t original = 0;
            if (PatchUtils::routeSymbolSafe(patcher, id, symbol, replacement, original, slide, size) &&
                original != 0) {
                org = reinterpret_cast<Vcn1WaitForIdleFn>(original);
                __atomic_fetch_add(&gVcn1WaitHooks, 1U, __ATOMIC_RELAXED);
            }
        };
        routeWait("_queue_decode_1_0_wait_for_idle", reinterpret_cast<mach_vm_address_t>(wrapVcn1DecodeWaitForIdle),
                  gOrgVcn1DecodeWait);
        routeWait("_queue_encode_1_0_wait_for_idle", reinterpret_cast<mach_vm_address_t>(wrapVcn1EncodeWaitForIdle),
                  gOrgVcn1EncodeWait);
        routeWait("_queue_enhancement_1_0_wait_for_idle",
                  reinterpret_cast<mach_vm_address_t>(wrapVcn1EnhanceWaitForIdle), gOrgVcn1EnhanceWait);
        routeWait("_queue_jpeg_1_0_wait_for_idle", reinterpret_cast<mach_vm_address_t>(wrapVcn1JpegWaitForIdle),
                  gOrgVcn1JpegWait);

        DBGLOG("TurboAPU", "VCN1: HWLibs stop hardening timeoutPatched=%d waitHooks=%u",
               gVcn1WaitTimeoutPatched ? 1 : 0, gVcn1WaitHooks);
    }

    // Stale decode ring descriptors survive across sessions and can be fetched
    // by firmware after their IB has been unmapped. VCN firmware can also replay
    // the current session's descriptors after a decode queue reset. Install the
    // init and pre-reset ring clears for all supported VCN 2.2 APUs.
    const auto kver = getKernelVersion();
    const bool supportedKernel = kver >= KernelVersion::Ventura && kver <= KernelVersion::Tahoe;
    const bool clearRing = shouldClearDecodeRingOnInit(profile, Config::current(), hasExternalAmdGpu,
                                                       supportedKernel);
    if (!clearRing) {
        return;
    }
    if (verifyDecodeRingLayout(patcher, id, slide, size)) {
        KernelPatcher::RouteRequest initRingRoute {
            "_queue_decode_2_0_hw_init_ring", wrapHwInitRing, gOrgHwInitRing};
        if (!patcher.routeMultiple(id, &initRingRoute, 1, slide, size) || gOrgHwInitRing == nullptr) {
            patcher.clearError();
            SYSLOG("TurboAPU", "VCN: decoder ring init hook unavailable; stale command slots are not cleared");
        }
        KernelPatcher::RouteRequest resetRingRoute {
            "_queue_decode_2_0_hw_reset_ring", wrapHwResetRing, gOrgHwResetRing};
        if (!patcher.routeMultiple(id, &resetRingRoute, 1, slide, size) || gOrgHwResetRing == nullptr) {
            patcher.clearError();
            SYSLOG("TurboAPU", "VCN: decoder ring reset hook unavailable; current-session slots are not cleared");
        }
        return;
    }
    mach_vm_address_t initAddr = 0;
    mach_vm_address_t resetAddr = 0;
    if (findStrippedVcn2RingPair(slide, size, initAddr, resetAddr)) {
        gOrgHwInitRing = reinterpret_cast<HwInitRingFn>(
            patcher.routeFunction(initAddr, reinterpret_cast<mach_vm_address_t>(wrapHwInitRing), true));
        if (gOrgHwInitRing == nullptr) {
            patcher.clearError();
            SYSLOG("TurboAPU", "VCN: stripped decoder ring init hook failed");
        }
        gOrgHwResetRing = reinterpret_cast<HwInitRingFn>(
            patcher.routeFunction(resetAddr, reinterpret_cast<mach_vm_address_t>(wrapHwResetRing), true));
        if (gOrgHwResetRing == nullptr) {
            patcher.clearError();
            SYSLOG("TurboAPU", "VCN: stripped decoder ring reset hook failed");
        }
        DBGLOG("TurboAPU", "VCN: stripped decoder ring hooks installed (init=0x%llx reset=0x%llx)",
               static_cast<unsigned long long>(initAddr - slide),
               static_cast<unsigned long long>(resetAddr - slide));
        return;
    }
    SYSLOG("TurboAPU", "VCN: unrecognized decoder ring layout; skipping ring clears");
}

void VcnMediaController::processX5000(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                      const HardwareProfile& profile, bool hasExternalAmdGpu) {
    (void)slide;
    (void)size;
    const auto& cfg      = Config::current();
    const uint8_t codecs = selectCodecMask(profile, cfg, hasExternalAmdGpu);
    gVcn1Mode            = isVcn1DecodeRequested(profile, cfg, hasExternalAmdGpu);
    gCodecCaps           = selectVcnCodecCapabilities(profile, cfg, hasExternalAmdGpu);
    if (codecs == CodecNone) {
        gVcnRequested = false;
        gVcn1Mode     = false;
        if (hasExternalAmdGpu) {
            gMediaStatus = "disabled-external-gpu";
        } else if (profile.vcn == VcnVersion::Vcn10) {
            gMediaStatus = "disabled-vcn1-optin";
        } else {
            gMediaStatus = "disabled";
        }
        DBGLOG("TurboAPU", "VCN/VDA policy: %s", gMediaStatus);
        return;
    }

    gVcnRequested = true;
    gMediaStatus  = gVcn1Mode ? "vcn1-pending" : "vcn2-pending";
    if (gVcn1Mode) {
        initVcn1ContextQuota();
    }

    // Always install MMHUB REQ readback barriers on GFX9 VMM & SDMA0 when VCN2 is active.
    patchMmhubMmioBarrier(patcher, id);

    gX5000NotifyGfxAccess = reinterpret_cast<NotifyGfxAccessFn>(
        patcher.solveSymbol(id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware15notifyGfxAccessEv"));
    gFnGetVmFaultInfo = reinterpret_cast<GetVmFaultInfoFn>(patcher.solveSymbol(
        id, "__ZN25AMDRadeonX5000_AMDGFX9VMM14getVMFaultInfoE16eAMD_VM_HUB_TYPEPN23AMDRadeonX5000_AMDHWVMM13VM_FAULT_INFOE"));
    if (gFnGetVmFaultInfo == nullptr) {
        patcher.clearError();
    }
    gFnClearVmFault = reinterpret_cast<ClearVmFaultFn>(
        patcher.solveSymbol(id, "__ZN25AMDRadeonX5000_AMDGFX9VMM12clearVMFaultE16eAMD_VM_HUB_TYPE"));
    if (gFnClearVmFault == nullptr) {
        patcher.clearError();
    }
    if (!installVideoCommandGuard(
            patcher, id, slide, size, "__ZN35AMDRadeonX5000_AMDAccelVideoContext14processCommandEPj16VideoCommandTypeS0_j",
            "__ZN35AMDRadeonX5000_AMDAccelVideoContext13fetchResourceEP22_AMDVideoResourceParamP21_AMDVideoResourceInfo")) {
        DBGLOG("TurboAPU", "VCN: X5000 VideoCommandGuard skipped");
    }
    gMetaPairs[0].x5000 = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN37AMDRadeonX5000_AMDGraphicsAccelerator10gMetaClassE"));
    gMetaPairs[1].x5000 = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN35AMDRadeonX5000_AMDAccelVideoContext10gMetaClassE"));
    gMetaPairs[2].x5000 = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN30AMDRadeonX5000_AMDAccelChannel10gMetaClassE"));
    gMetaPairs[3].x5000 = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN28AMDRadeonX5000_IAMDHWChannel10gMetaClassE"));
    gX5000ClientStart = reinterpret_cast<ClientLifecycleFn>(
        patcher.solveSymbol(id, "__ZN39AMDRadeonX5000_AMDAccelSharedUserClient5startEP9IOService"));
    gX5000ClientStop = reinterpret_cast<ClientStopFn>(
        patcher.solveSymbol(id, "__ZN39AMDRadeonX5000_AMDAccelSharedUserClient4stopEP9IOService"));
    // If either optional X5000 symbol is absent, reject just the profiling
    // method for bridged clients. Never substitute the X6000 hardware layout.
    gX5000ClientMC = reinterpret_cast<const OSMetaClass*>(PatchUtils::solveSymbolSafe(
        patcher, id, "__ZN39AMDRadeonX5000_AMDAccelSharedUserClient10gMetaClassE"));
    gX5000StableClock = reinterpret_cast<StableClockFn>(PatchUtils::solveSymbolSafe(
        patcher, id, "__ZN39AMDRadeonX5000_AMDAccelSharedUserClient18SetStableClockModeEPK31AMDSetStableClockModeCtrlPacketP25AMDSetProfilingModeResult"));
    gX5000SurfaceCopy = reinterpret_cast<SurfaceCopyFn>(
        patcher.solveSymbol(id, "__ZN29AMDRadeonX5000_AMDAccelShared11SurfaceCopyEPjyP12IOAccelEvent"));

    if (gX5000NotifyGfxAccess == nullptr || gMetaPairs[0].x5000 == nullptr || gMetaPairs[1].x5000 == nullptr ||
        gMetaPairs[2].x5000 == nullptr || gMetaPairs[3].x5000 == nullptr || gX5000ClientStart == nullptr ||
        gX5000ClientStop == nullptr || gX5000SurfaceCopy == nullptr) {
        patcher.clearError();
        DBGLOG("TurboAPU", "VCN: required X5000 VCN2 bridge symbols missing, disabling VCN2 bridge");
        gMediaStatus = "x5000-symbol-missing";
        return;
    }

    KernelPatcher::RouteRequest requests[] = {
        {"__ZN33AMDRadeonX5000_AMDGFX9SDMAChannel27initializeVMInvalidateFrameEv", wrapInitializeVMInvalidateFrame,
         gOrgInitVmInvalidate},
        {"__ZN37AMDRadeonX5000_AMDGraphicsAccelerator9newSharedEv", wrapNewShared, gOrgNewShared},
        {"__ZN37AMDRadeonX5000_AMDGraphicsAccelerator19newSharedUserClientEv", wrapNewSharedUserClient,
         gOrgNewClient},
        {"__ZN41AMDRadeonX5000_AMDGFX9GraphicsAccelerator15newVideoContextEv", wrapX5000NewVideoContext,
         gOrgX5000NewVideoContext},
        {"__ZN31AMDRadeonX5000_IAMDSMLInterface18createSMLInterfaceEj", wrapCreateSmlInterface, gOrgCreateSml5000},
        {"__ZN30AMDRadeonX5000_AMDAccelChannel22resetHardwareAndReplayEv", wrapResetHardwareAndReplay,
         gOrgResetAndReplay},
    };
    const bool routed = patcher.routeMultiple(id, requests, arrsize(requests), slide, size);
    KernelPatcher::RouteRequest castReq {"__ZN15OSMetaClassBase12safeMetaCastEPKS_PK11OSMetaClass", wrapSafeMetaCast,
                                         gOrgSafeMetaCast};
    const bool castRouted = routed && patcher.routeMultipleLong(KernelPatcher::KernelID, &castReq, 1);
    if (!routed || !castRouted) {
        patcher.clearError();
        DBGLOG("TurboAPU", "VCN: X5000 VCN2 routeMultiple failed, falling back to graphics-only");
        gMediaStatus = "x5000-route-failed";
        return;
    }

    if (gVcn1Mode) {
        gFnCheckVcnTimestamps = reinterpret_cast<CheckTimestampsFn>(PatchUtils::solveSymbolSafe(
            patcher, id, "__ZN29AMDRadeonX5000_AMDSWScheduler15checkTimestampsEv"));
        if (gFnCheckVcnTimestamps == nullptr) {
            patcher.clearError();
            DBGLOG("TurboAPU", "VCN1: AMDSWScheduler::checkTimestamps unavailable; waitForStamp will poll raw");
        }
        // VCN 1.0 self-healing: retire VCN event-machine waits once a reset/cooldown is active.
        mach_vm_address_t original = 0;
        if (PatchUtils::routeSymbolSafe(patcher, id, "__ZN35AMDRadeonX5000_AMDAccelEventMachine12waitForStampEijPj",
                                        reinterpret_cast<mach_vm_address_t>(wrapAccelWaitForStamp), original, slide,
                                        size) &&
            original != 0) {
            gOrgAccelWaitForStamp = reinterpret_cast<AccelWaitStampFn>(original);
            __atomic_fetch_add(&gVcnSelfHealHooks, 1U, __ATOMIC_RELAXED);
        } else {
            patcher.clearError();
            DBGLOG("TurboAPU", "VCN: optional AMDAccelEventMachine::waitForStamp route unavailable");
        }
    }

    gX5000Ready = true;
    if (isVcnReady()) {
        gMediaStatus = gVcn1Mode ? "vcn1-ready" : "vcn2-ready";
    }
    DBGLOG("TurboAPU", "VCN/VDA policy: codecs=0x%x x5000Ready=1 (x6000Ready=%d vcn1=%d)", codecs,
           gX6000Ready ? 1 : 0, gVcn1Mode ? 1 : 0);
}


void VcnMediaController::processX6000(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                      const HardwareProfile& profile, bool hasExternalAmdGpu) {
    const auto& cfg      = Config::current();
    const uint8_t codecs = selectCodecMask(profile, cfg, hasExternalAmdGpu);
    gVcn1Mode            = isVcn1DecodeRequested(profile, cfg, hasExternalAmdGpu);
    gCodecCaps           = selectVcnCodecCapabilities(profile, cfg, hasExternalAmdGpu);
    if (codecs == CodecNone) {
        return;
    }
    if (gVcn1Mode) {
        initVcn1ContextQuota();
    }

    const auto mcSym = patcher.solveSymbol(id, "__ZN30AMDRadeonX6000_AMDVCN2HWEngine10gMetaClassE");
    if (mcSym == 0) {
        patcher.clearError();
        gMediaStatus = "x6000-mc-missing";
        DBGLOG("TurboAPU", "VCN: AMDVCN2HWEngine::gMetaClass missing in X6000");
        return;
    }
    gVcn2EngineMC = reinterpret_cast<const OSMetaClass*>(mcSym);
    const auto kver = getKernelVersion();
    const bool supportedKernel = kver >= KernelVersion::Ventura && kver <= KernelVersion::Tahoe;
    if (shouldClearDecodeRingOnInit(profile, Config::current(), hasExternalAmdGpu, supportedKernel)) {
        const bool verified = verifyDecodeChannelLayout(patcher, id, slide, size);
        __atomic_store_n(&gDecodeChannelLayoutVerified, verified, __ATOMIC_RELEASE);
        if (!verified) {
            SYSLOG("TurboAPU", "VCN: unrecognized decoder channel layout; skipping ring clears");
        }
    }

    gMetaPairs[0].x6000 = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN37AMDRadeonX6000_AMDGraphicsAccelerator10gMetaClassE"));
    gMetaPairs[1].x6000 = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN35AMDRadeonX6000_AMDAccelVideoContext10gMetaClassE"));
    gMetaPairs[2].x6000 = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN30AMDRadeonX6000_AMDAccelChannel10gMetaClassE"));
    gMetaPairs[3].x6000 = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN28AMDRadeonX6000_IAMDHWChannel10gMetaClassE"));
    gX6000SharedMC = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN29AMDRadeonX6000_AMDAccelShared10gMetaClassE"));
    gX6000ClientMC = reinterpret_cast<const OSMetaClass*>(
        patcher.solveSymbol(id, "__ZN39AMDRadeonX6000_AMDAccelSharedUserClient10gMetaClassE"));
    gX6000CreateSml = reinterpret_cast<CreateSmlFn>(
        patcher.solveSymbol(id, "__ZN31AMDRadeonX6000_IAMDSMLInterface18createSMLInterfaceEj"));

    gX6000NewVideoContext = reinterpret_cast<NewVideoContextFn>(
        patcher.solveSymbol(id, "__ZN42AMDRadeonX6000_AMDGFX10GraphicsAccelerator15newVideoContextEv"));
    gVcnStopQueue = reinterpret_cast<VcnQueueOpFn>(
        patcher.solveSymbol(id, "__ZN29AMDRadeonX6000_AMDVCNHWEngine9stopQueueE21eAMDAccelVideoChannel"));
    gVcnStartQueue = reinterpret_cast<VcnQueueOpFn>(
        patcher.solveSymbol(id, "__ZN29AMDRadeonX6000_AMDVCNHWEngine10startQueueE21eAMDAccelVideoChannel"));
    gVcnEnableTimestampIrq = reinterpret_cast<VcnBoolFn>(
        patcher.solveSymbol(id, "__ZN29AMDRadeonX6000_AMDVCNHWEngine24enableTimestampInterruptEv"));
    if (gVcn1Mode) {
        gFnVcnEngineIsIdle = reinterpret_cast<VcnEngineIsIdleFn>(PatchUtils::solveSymbolSafe(
            patcher, id, "__ZN30AMDRadeonX6000_AMDVCN2HWEngine6isIdleEv"));
        gFnVcnGetHwChannel = reinterpret_cast<VcnGetHwChannelFn>(PatchUtils::solveSymbolSafe(
            patcher, id, "__ZN26AMDRadeonX6000_AMDHWEngine12getHWChannelE18_eAMD_HW_RING_TYPE"));
        gFnVcnChannelIsEmpty = reinterpret_cast<VcnChannelIsEmptyFn>(PatchUtils::solveSymbolSafe(
            patcher, id, "__ZN27AMDRadeonX6000_AMDHWChannel7isEmptyEv"));
    }
    gVcnInitHardware = reinterpret_cast<VcnQueueOpFn>(
        PatchUtils::solveSymbolSafe(patcher, id, "__ZN30AMDRadeonX6000_AMDVCN2HWEngine12initHardwareE21eAMDAccelVideoChannel"));
    gVcnReleaseHardware = reinterpret_cast<VcnQueueOpFn>(
        PatchUtils::solveSymbolSafe(patcher, id, "__ZN30AMDRadeonX6000_AMDVCN2HWEngine15releaseHardwareE21eAMDAccelVideoChannel"));
    if (gMetaPairs[0].x6000 == nullptr || gMetaPairs[1].x6000 == nullptr || gMetaPairs[2].x6000 == nullptr ||
        gMetaPairs[3].x6000 == nullptr || gX6000SharedMC == nullptr || gX6000ClientMC == nullptr ||
        gX6000CreateSml == nullptr || gX6000NewVideoContext == nullptr || gVcnStopQueue == nullptr ||
        gVcnStartQueue == nullptr || gVcnEnableTimestampIrq == nullptr) {
        patcher.clearError();
        gMediaStatus = "x6000-sym-missing";
        DBGLOG("TurboAPU", "VCN: required X6000 VCN2 symbols missing");
        return;
    }

    // Never allocate X6000 clients on X5000 unless the entry point is guarded.
    const bool clockRouted = PatchUtils::routeSymbolSafe(
        patcher, id,
        "__ZN39AMDRadeonX6000_AMDAccelSharedUserClient18SetStableClockModeEPK31AMDSetStableClockModeCtrlPacketP25AMDSetProfilingModeResult",
        reinterpret_cast<mach_vm_address_t>(wrapSetStableClockMode), gOrgX6000StableClock, slide, size);
    if (!clockRouted || gOrgX6000StableClock == 0) {
        gMediaStatus = "x6000-clock-route-failed";
        return;
    }

    KernelPatcher::RouteRequest requests[] = {
        {"__ZN39AMDRadeonX6000_AMDAccelSharedUserClient5startEP9IOService", wrapClientStart, gOrgX6000ClientStart},
        {"__ZN39AMDRadeonX6000_AMDAccelSharedUserClient4stopEP9IOService", wrapClientStop, gOrgX6000ClientStop},
        {"__ZN29AMDRadeonX6000_AMDAccelShared11SurfaceCopyEPjyP12IOAccelEvent", wrapSurfaceCopy, gOrgX6000SurfaceCopy},
        {"__ZN32AMDRadeonX6000_AMDVCN2DecChannel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
         wrapCommitVcn2Dec, gOrgCommitVcn2Dec},
        {"__ZN32AMDRadeonX6000_AMDVCN2EncChannel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
         wrapCommitVcn2Enc, gOrgCommitVcn2Enc},
        {"__ZN30AMDRadeonX6000_AMDAccelChannel22resetHardwareAndReplayEv", wrapX6000ResetHardwareAndReplay,
         gOrgX6000ResetAndReplay},
        {"__ZN26AMDRadeonX6000_AMDHWEngine5resetE18_eAMD_HW_RING_TYPEPj", wrapEngineReset, gOrgEngineReset},
        {"__ZN33AMDRadeonX6000_AMDAccelVCNContext4initEP37AMDRadeonX6000_AMDGraphicsAcceleratorP35AMDRadeonX6000_AMDAccelVideoContextP23sVideoContextCreateInfo",
         wrapInitVcnContext, gOrgInitVcnContext},
    };
    // VCN 1.0 exposes AVC/HEVC encode only through the gated context path above:
    // the hook rejects AV1 and gates encode contexts on boot-args + page patches.
    // VCN 2.x keeps the untouched X6000 routing.
    const size_t routeCount = arrsize(requests) - (gVcn1Mode ? 0U : 1U);
    if (!patcher.routeMultiple(id, requests, routeCount, slide, size)) {
        patcher.clearError();
        gMediaStatus = "x6000-route-failed";
        DBGLOG("TurboAPU", "VCN: X6000 commitIndirectCommandBuffer routeMultiple failed");
        return;
    }

    if (gX5000NotifyGfxAccess != nullptr) {
        KernelPatcher::RouteRequest sigReq {"__ZN26AMDRadeonX6000_AMDHardware22signalGPUWorkSubmittedEv",
                                            gX5000NotifyGfxAccess};
        if (!patcher.routeMultiple(id, &sigReq, 1, slide, size)) {
            patcher.clearError();
        }
    }

    // Align shifted AMDGFX10Hardware -> AMDGFX9Hardware vtable slots:
    //   0x2A0 (isDeviceValid)  -> 0x298
    //   0x2B0 (getter +0x30E)  -> 0x2A8
    //   0x3B0 (getSWScheduler) -> 0x3B8 (0x3A8 was resetHardware!)
    //   0x3C0 (getter +0x20548)-> 0x3C8
    //   0x3E0 (disableGfxOff)  -> 0x3E8
    //   0x3E8 (enableGfxOff)   -> 0x3F0
    bool vtableOk = true;
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN30AMDRadeonX6000_AMDVCN2HWEngine6isIdleEv", 0x2A0U, 0x298U);
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN27AMDRadeonX6000_AMDHWChannel14waitForHwStampEj", 0x2A0U, 0x298U);
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN27AMDRadeonX6000_AMDHWChannel24enableTimestampInterruptEv", 0x2A0U, 0x298U);
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN26AMDRadeonX6000_AMDHWEngine5resetE18_eAMD_HW_RING_TYPEPj", 0x2A0U, 0x298U);
    vtableOk &= patchHwVtableSlot(patcher, id,
                                  "__ZN36AMDRadeonX6000_AMDNavi10VideoContext21setSuspendResumeStateEb", 0x2B0U, 0x2A8U,
                                  1U, 0x100U);
    vtableOk &= patchHwVtableSlot(patcher, id,
                                  "__ZN27AMDRadeonX6000_AMDHWChannel4initEiP30AMDRadeonX6000_IAMDHWInterfaceP27AMDRadeonX6000_IAMDHWEngineP25AMDRadeonX6000_IAMDHWRingPKc",
                                  0x3B0U, 0x3B8U, 1U, 0x260U);
    vtableOk &= patchHwVtableSlot(patcher, id,
                                  "__ZN27AMDRadeonX6000_AMDHWChannel4initEiP30AMDRadeonX6000_IAMDHWInterfaceP27AMDRadeonX6000_IAMDHWEngineP25AMDRadeonX6000_IAMDHWRingPKc",
                                  0x3C0U, 0x3C8U, 5U, 0x400U);
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN27AMDRadeonX6000_AMDHWChannel16timestampUpdatedEv", 0x3B0U, 0x3B8U);
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN27AMDRadeonX6000_AMDHWChannel5resetEv", 0x3B0U, 0x3B8U);
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN27AMDRadeonX6000_AMDHWChannel20writeDiagnosisReportERPcRj",
                                  0x3B0U, 0x3B8U, 2U, 0xA00U);
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN27AMDRadeonX6000_AMDHWChannel20writeDiagnosisReportERPcRj",
                                  0x3C0U, 0x3C8U, 1U, 0xB00U);
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN27AMDRadeonX6000_AMDHWChannel11waitForIdleEj", 0x3E0U, 0x3E8U);
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN27AMDRadeonX6000_AMDHWChannel11waitForIdleEj", 0x3E8U, 0x3F0U, 2U);
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN26AMDRadeonX6000_AMDHWEngine11waitForIdleEj", 0x3E0U, 0x3E8U);
    vtableOk &= patchHwVtableSlot(patcher, id, "__ZN26AMDRadeonX6000_AMDHWEngine11waitForIdleEj", 0x3E8U, 0x3F0U, 2U);

    // Replace `call qword ptr [rax + 0x230]` in AMDHWChannel::submitCommandBuffer with a direct
    // call to X6000::signalGPUWorkSubmitted (already routed to X5000::notifyGfxAccess).
    const mach_vm_address_t sigFn =
        patcher.solveSymbol(id, "__ZN26AMDRadeonX6000_AMDHardware22signalGPUWorkSubmittedEv");
    const mach_vm_address_t subFn =
        patcher.solveSymbol(id, "__ZN27AMDRadeonX6000_AMDHWChannel19submitCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO");
    if (sigFn == 0 || subFn == 0) {
        patcher.clearError();
        vtableOk = false;
    } else {
        auto* subBytes = reinterpret_cast<uint8_t*>(subFn);
        size_t hitOff  = SIZE_MAX;
        for (size_t i = 2; i + sizeof(uint32_t) <= 0x200U; ++i) {
            if (subBytes[i - 2U] == 0xFFU && subBytes[i - 1U] == 0x90U) {
                uint32_t disp = 0U;
                memcpy(&disp, subBytes + i, sizeof(disp));
                if (disp == 0x230U) {
                    hitOff = i - 2U;
                    break;
                }
            }
        }
        if (hitOff == SIZE_MAX) {
            vtableOk = false;
        } else {
            const int64_t rel = static_cast<int64_t>(sigFn) - static_cast<int64_t>(subFn + hitOff + 5U);
            if (rel < INT32_MIN || rel > INT32_MAX ||
                MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS) {
                vtableOk = false;
            } else {
                const int32_t rel32 = static_cast<int32_t>(rel);
                subBytes[hitOff]      = 0xE8U;
                memcpy(subBytes + hitOff + 1U, &rel32, sizeof(rel32));
                subBytes[hitOff + 5U] = 0x90U;
                MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
                __atomic_fetch_add(&gX6000VtableFixed, 1U, __ATOMIC_RELAXED);
            }
        }
    }
    if (!vtableOk) {
        gMediaStatus = "x6000-vt-failed";
        DBGLOG("TurboAPU", "VCN: X6000->X5000 hardware vtable alignment failed, keeping VCN2 disabled");
        return;
    }

    if (gVcn1Mode) {
        // VCN 1.0 self-healing routes. Installed AFTER the vtable/submit call-site patches above so
        // those byte scans still see the original function bodies.
        auto routeOptional = [&](const char* symbol, mach_vm_address_t replacement, mach_vm_address_t& orgOut) {
            mach_vm_address_t original = 0;
            if (PatchUtils::routeSymbolSafe(patcher, id, symbol, replacement, original, slide, size) &&
                original != 0) {
                orgOut = original;
                __atomic_fetch_add(&gVcnSelfHealHooks, 1U, __ATOMIC_RELAXED);
            } else {
                patcher.clearError();
                DBGLOG("TurboAPU", "VCN: optional self-heal route %s unavailable", symbol);
            }
        };
        mach_vm_address_t org = 0;
        routeOptional("__ZN27AMDRadeonX6000_AMDHWChannel14waitForHwStampEj",
                      reinterpret_cast<mach_vm_address_t>(wrapChannelWaitForHwStamp), org);
        gOrgWaitForHwStamp = reinterpret_cast<ChannelWaitStampFn>(org);
        org = 0;
        routeOptional("__ZN27AMDRadeonX6000_AMDHWChannel19submitCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
                      reinterpret_cast<mach_vm_address_t>(wrapChannelSubmitCommandBuffer), org);
        gOrgChannelSubmit = reinterpret_cast<ChannelSubmitFn>(org);
        org = 0;
        routeOptional("__ZN35AMDRadeonX6000_AMDAccelVideoContext12contextStartEv",
                      reinterpret_cast<mach_vm_address_t>(wrapVideoContextStart), org);
        gOrgVideoContextStart = reinterpret_cast<VideoContextStartFn>(org);
        org = 0;
        routeOptional("__ZN35AMDRadeonX6000_AMDAccelVideoContext11contextStopEv",
                      reinterpret_cast<mach_vm_address_t>(wrapVideoContextStop), org);
        gOrgVideoContextStop = reinterpret_cast<VideoContextStopFn>(org);
        // AMDAccelVideoContextD2Ev is a 10-byte tail-jump thunk:
        //   55 48 89 e5 5d e9 <rel32>
        // Lilu's long/auto route copies 14 bytes into a trampoline without relocating the
        // embedded e9. When TurboAPU is loaded >2GB away from AMDRadeonX6000 (load address
        // varies per boot), the trampoline jumps to a garbage address and panics (NX fault).
        // Only install this hook with a 5-byte short jump; if the wrapper is out of short
        // range, skip the destructor hook (Start/Stop quota tracking remains active).
        org = 0;
        const char* destroySymbol = "__ZN35AMDRadeonX6000_AMDAccelVideoContextD2Ev";
        const mach_vm_address_t destroyAddr = patcher.solveSymbol(id, destroySymbol, slide, size, false);
        if (destroyAddr != 0) {
            const auto* destroyBytes = reinterpret_cast<const uint8_t*>(destroyAddr);
            const mach_vm_address_t replacement =
                reinterpret_cast<mach_vm_address_t>(wrapVideoContextDestroy);
            const mach_vm_address_t diff = replacement - (destroyAddr + 5U);
            const int32_t rel32 = static_cast<int32_t>(diff);
            const bool thunkSafe = destroyBytes[0] == 0x55U && destroyBytes[1] == 0x48U &&
                                   destroyBytes[2] == 0x89U && destroyBytes[3] == 0xE5U &&
                                   destroyBytes[4] == 0x5DU && destroyBytes[5] == 0xE9U;
            if (thunkSafe && diff == static_cast<mach_vm_address_t>(rel32)) {
                KernelPatcher::RouteRequest req {destroySymbol, replacement, org};
                if (patcher.routeMultipleShort(id, &req, 1, slide, size) && org != 0) {
                    gOrgVideoContextDestroy = reinterpret_cast<VideoContextStopFn>(org);
                    __atomic_fetch_add(&gVcnSelfHealHooks, 1U, __ATOMIC_RELAXED);
                } else {
                    patcher.clearError();
                    DBGLOG("TurboAPU", "VCN1: D2Ev short route failed, destructor hook skipped");
                }
            } else {
                DBGLOG("TurboAPU", "VCN1: D2Ev thunk unsafe/out of range, destructor hook skipped");
            }
        } else {
            patcher.clearError();
            DBGLOG("TurboAPU", "VCN1: D2Ev symbol unavailable, destructor hook skipped");
        }
        DBGLOG("TurboAPU", "VCN1: self-heal hooks installed=%u", gVcnSelfHealHooks);
    }

    if (!installVideoCommandGuard(
            patcher, id, slide, size, "__ZN35AMDRadeonX6000_AMDAccelVideoContext14processCommandEPj16VideoCommandTypeS0_j",
            "__ZN35AMDRadeonX6000_AMDAccelVideoContext13fetchResourceEP22_AMDVideoResourceParamP21_AMDVideoResourceInfo")) {
        DBGLOG("TurboAPU", "VCN: X6000 VideoCommandGuard skipped");
    }

    gX6000Ready = true;
    if (isVcnReady()) {
        gMediaStatus = gVcn1Mode ? "vcn1-ready" : "vcn2-ready";
    }
    DBGLOG("TurboAPU", "VCN: X6000 VCN2 bridge prepared (ready=%d vcn1=%d)", isVcnReady() ? 1 : 0,
           gVcn1Mode ? 1 : 0);
}

void VcnMediaController::publishAcceleratorProperties(IORegistryEntry* accelService) {
    if (accelService == nullptr || !isVcnReady()) {
        return;
    }
    if (gVcn1Mode && vcnMediaFailed()) {
        withdrawAcceleratorMediaProperties(accelService);
        return;
    }

    // Remember the accelerator registry entry so the self-healing circuit breaker can withdraw the
    // advertised media capabilities at runtime. Reference is intentionally kept for the kext lifetime.
    accelService->retain();
    (void)__atomic_exchange_n(&gAccelEntry, accelService, __ATOMIC_ACQ_REL);

    const VcnCodecCapabilities& caps = gCodecCaps;

    registerRecoveryCounters();
    accelService->setProperty("IODVDBundleName", "AMDRadeonVADriver2");
    accelService->setProperty("IOGVACodec", "AMDVCN2");

    auto setInt = [](OSDictionary* d, const char* k, uint32_t v) {
        if (auto* n = OSNumber::withNumber(v, 32)) {
            d->setObject(k, n);
            n->release();
        }
    };

    if (caps.h264Encode) {
        if (auto* h264Enc = OSDictionary::withCapacity(2)) {
            setInt(h264Enc, "VTQualityRating", 50U);
            setInt(h264Enc, "VTRating", 350U);
            accelService->setProperty("IOGVAH264EncodeCapabilities", h264Enc);
            h264Enc->release();
        }
    } else {
        accelService->removeProperty("IOGVAH264EncodeCapabilities");
    }

    if (caps.hevcDecode) {
        accelService->setProperty("IOGVAHEVCDecode", "1");

        // Profile IDs: 1 = Main, 2 = Main 10, 3 = Main Still Picture.
        // VCN 1.0 drops Main Still Picture (and Main 10 unless explicitly requested).
        uint32_t profiles[3] {};
        uint32_t profileCount = 0U;
        profiles[profileCount++] = 1U;
        if (caps.hevcDecodeMain10) {
            profiles[profileCount++] = 2U;
        }
        if (caps.hevcDecodeMainStillPicture) {
            profiles[profileCount++] = 3U;
        }

        if (auto* hevcDec = OSDictionary::withCapacity(2)) {
            if (auto* details = OSDictionary::withCapacity(profileCount)) {
                const char* const profileKeys[3] = {"1", "2", "3"};
                for (uint32_t i = 0U; i < profileCount; ++i) {
                    if (auto* det = OSDictionary::withCapacity(1)) {
                        setInt(det, "VTMaxDecodeLevel", 153U);
                        details->setObject(profileKeys[profiles[i] - 1U], det);
                        det->release();
                    }
                }
                hevcDec->setObject("VTPerProfileDetails", details);
                details->release();
            }
            if (auto* arr = OSArray::withCapacity(profileCount)) {
                for (uint32_t i = 0U; i < profileCount; ++i) {
                    if (auto* n = OSNumber::withNumber(profiles[i], 32)) {
                        arr->setObject(n);
                        n->release();
                    }
                }
                hevcDec->setObject("VTSupportedProfileArray", arr);
                arr->release();
            }
            accelService->setProperty("IOGVAHEVCDecodeCapabilities", hevcDec);
            hevcDec->release();
        }
    } else {
        accelService->removeProperty("IOGVAHEVCDecode");
        accelService->removeProperty("IOGVAHEVCDecodeCapabilities");
    }

    if (caps.hevcEncode) {
        accelService->setProperty("IOGVAHEVCEncode", "1");
        if (auto* hevcEnc = OSDictionary::withCapacity(4)) {
            if (auto* profiles = OSDictionary::withCapacity(1)) {
                if (auto* det = OSDictionary::withCapacity(1)) {
                    setInt(det, "VTMaxEncodeLevel", 153U);
                    profiles->setObject("1", det);
                    det->release();
                }
                hevcEnc->setObject("VTPerProfileDetails", profiles);
                profiles->release();
            }
            setInt(hevcEnc, "VTQualityRating", 50U);
            setInt(hevcEnc, "VTRating", 350U);
            if (auto* arr = OSArray::withCapacity(1)) {
                if (auto* n = OSNumber::withNumber(1U, 32)) {
                    arr->setObject(n);
                    n->release();
                }
                hevcEnc->setObject("VTSupportedProfileArray", arr);
                arr->release();
            }
            accelService->setProperty("IOGVAHEVCEncodeCapabilities", hevcEnc);
            hevcEnc->release();
        }
    } else {
        accelService->removeProperty("IOGVAHEVCEncode");
        accelService->removeProperty("IOGVAHEVCEncodeCapabilities");
    }
    DBGLOG("TurboAPU", "VCN: published IODVDBundleName/IOGVA capabilities on accelerator "
                       "(vcn1=%d h264Enc=%d hevcDec=%d hevc10=%d hevcEnc=%d)",
           gVcn1Mode ? 1 : 0, caps.h264Encode ? 1 : 0, caps.hevcDecode ? 1 : 0,
           caps.hevcDecodeMain10 ? 1 : 0, caps.hevcEncode ? 1 : 0);
}

void VcnMediaController::publishDiagnostics(IORegistryEntry* target) {
    if (target == nullptr) {
        return;
    }
    if (__atomic_load_n(&gDiagTarget, __ATOMIC_ACQUIRE) != target) {
        target->retain();
        IORegistryEntry* prev = __atomic_exchange_n(&gDiagTarget, target, __ATOMIC_ACQ_REL);
        if (prev != nullptr && prev != target) {
            prev->release();
        }
    }
    target->setProperty("turboapu-sub-media", gMediaStatus);
    target->setProperty("turboapu-vcn-clock-guard", gOrgX6000StableClock != 0 ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn-ready", isVcnReady() ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn1-mode", gVcn1Mode ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn-hevc-dec", gCodecCaps.hevcDecode ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn-hevc10-dec", gCodecCaps.hevcDecodeMain10 ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn-encode", (gCodecCaps.h264Encode || gCodecCaps.hevcEncode) ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn1-avc-enc", gCodecCaps.h264Encode ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn1-hevc-enc", gCodecCaps.hevcEncode ? 1ULL : 0ULL, 32);
    uint32_t encApplied = 0U;
    uint32_t encTotal   = 0U;
    UserSpace::UserPatchEngine::vcn1EncoderRuleStats(true, encApplied, encTotal);
    target->setProperty("turboapu-vcn1-avc-enc-gate",
                        UserSpace::UserPatchEngine::vcn1AvcEncodeGateEnabled() ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn1-enc-rules-applied", static_cast<uint64_t>(encApplied), 32);
    target->setProperty("turboapu-vcn1-enc-rules-total", static_cast<uint64_t>(encTotal), 32);
    target->setProperty("turboapu-vcn1-enc-ctx-ok", static_cast<uint64_t>(gVcn1EncodeContextsOk), 32);
    target->setProperty("vagavda-rh-hook", static_cast<uint64_t>(UserSpace::UserPatchEngine::debugRuleState("vda-probe-pkt-hook")), 32);
    target->setProperty("vagavda-rh-s1", static_cast<uint64_t>(UserSpace::UserPatchEngine::debugRuleState("vda-probe-pkt-stub-1")), 32);
    target->setProperty("vagavda-rh-s2", static_cast<uint64_t>(UserSpace::UserPatchEngine::debugRuleState("vda-probe-pkt-stub-2")), 32);
    target->setProperty("vagavda-rh-s3", static_cast<uint64_t>(UserSpace::UserPatchEngine::debugRuleState("vda-probe-pkt-stub-3")), 32);
    target->setProperty("vagavda-rh-s4", static_cast<uint64_t>(UserSpace::UserPatchEngine::debugRuleState("vda-probe-pkt-stub-4")), 32);
    target->setProperty("vagavda-rh-qmap", static_cast<uint64_t>(UserSpace::UserPatchEngine::debugRuleState("vcn1-enc-pkt-qp-map")), 32);
    target->setProperty("vagavda-rh-gate", static_cast<uint64_t>(UserSpace::UserPatchEngine::debugRuleState("vda-probe-pkt-gate")), 32);
    target->setProperty("vagavda-rh-hit-rules", static_cast<uint64_t>(UserSpace::UserPatchEngine::debugCompletedRuleCount()), 32);
    target->setProperty("vagavda-rh-total-hits", static_cast<uint64_t>(UserSpace::UserPatchEngine::debugTotalHits()), 32);
    target->setProperty("turboapu-vcn1-enc-ctx-rejected", static_cast<uint64_t>(gVcn1EncodeContextsRejected), 32);
    target->setProperty("turboapu-vcn1-avc-enc-ctx-ok", static_cast<uint64_t>(gVcn1AvcEncodeContextsOk), 32);
    target->setProperty("turboapu-vcn1-hevc-enc-ctx-ok", static_cast<uint64_t>(gVcn1HevcEncodeContextsOk), 32);
    target->setProperty("turboapu-vcn-mmhub-mmio", static_cast<uint64_t>(gMmhubMmioApplied), 32);
    target->setProperty("turboapu-vcn-mmhub-sdma", static_cast<uint64_t>(gMmhubSdmaApplied), 32);
    target->setProperty("turboapu-vcn-group-resets", static_cast<uint64_t>(gGroupResets), 32);
    target->setProperty("turboapu-vcn-fence-replays", static_cast<uint64_t>(gFenceReplays), 32);
    target->setProperty("turboapu-vcn-vtable-fixed", static_cast<uint64_t>(gX6000VtableFixed), 32);
    target->setProperty("turboapu-vcn-cmd-guarded", static_cast<uint64_t>(gVideoCmdGuarded), 32);
    target->setProperty("turboapu-vcn-faults-cleared", static_cast<uint64_t>(gVcnFaultsCleared), 32);
    target->setProperty("turboapu-vcn-engine-resets", static_cast<uint64_t>(gVcnEngineResets), 32);
    target->setProperty("turboapu-vcn1-hwlibs", gVcn1HwLibsMode ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn1-wait-timeout", gVcn1WaitTimeoutPatched ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn1-wait-hooks", static_cast<uint64_t>(gVcn1WaitHooks), 32);
    target->setProperty("turboapu-vcn1-stop-forced", static_cast<uint64_t>(gVcn1StopSkipped), 32);
    target->setProperty("turboapu-vcn1-enc-page-scanned",
                        UserSpace::UserPatchEngine::vcn1EncoderPageScanned() ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn1-enc-host-vnode",
                        UserSpace::UserPatchEngine::vcn1EncoderHostVnode(), 32);
    target->setProperty("turboapu-vcn1-stamp-pump", gFnCheckVcnTimestamps != nullptr ? 1ULL : 0ULL, 32);
    uint32_t drainReady = 0U;
    if (gFnVcnEngineIsIdle != nullptr) {
        drainReady |= 1U;
    }
    if (gFnVcnGetHwChannel != nullptr) {
        drainReady |= 2U;
    }
    if (gFnVcnChannelIsEmpty != nullptr) {
        drainReady |= 4U;
    }
    target->setProperty("turboapu-vcn1-drain-ready", static_cast<uint64_t>(drainReady), 32);
    target->setProperty("turboapu-vcn-selfheal-hooks", static_cast<uint64_t>(gVcnSelfHealHooks), 32);
    target->setProperty("turboapu-vcn-selfheal-events", static_cast<uint64_t>(gVcnSelfHealEvents), 32);
    target->setProperty("turboapu-vcn-selfheal-streak", static_cast<uint64_t>(gVcnConsecutiveResets), 32);
    target->setProperty("turboapu-vcn-cooldown", vcnInCooldown() ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn-media-failed", static_cast<uint64_t>(gVcnMediaFailure), 32);
    target->setProperty("turboapu-vcn-waits-retired", static_cast<uint64_t>(gVcnWaitsRetired), 32);
    target->setProperty("turboapu-vcn-wait-timeouts", static_cast<uint64_t>(gVcnWaitTimeouts), 32);
    target->setProperty("turboapu-vcn-replays-retired", static_cast<uint64_t>(gVcnReplaysRetired), 32);
    uint32_t stuckMask = 0U;
    for (uint32_t i = 0U; i < 3U; ++i) {
        if (__atomic_load_n(&gVcnStuckStamp[i], __ATOMIC_ACQUIRE) != 0U) {
            stuckMask |= (1U << i);
        }
    }
    target->setProperty("turboapu-vcn-stuck-mask", static_cast<uint64_t>(stuckMask), 32);
    target->setProperty("turboapu-vcn-stamp-timeouts", static_cast<uint64_t>(gVcnStampTimeouts), 32);
    target->setProperty("turboapu-vcn-stamp-skips", static_cast<uint64_t>(gVcnStampSkips), 32);
    target->setProperty("turboapu-vcn1-stamp-recoveries", static_cast<uint64_t>(gVcnStampRecoveries), 32);
    target->setProperty("turboapu-vcn1-ctx-cooldown-rejected",
                        static_cast<uint64_t>(gVcn1ContextsCooldownRejected), 32);
    if (gVcn1Mode) {
        const int32_t active = __atomic_load_n(&gVcn1ActiveVideoContexts, __ATOMIC_ACQUIRE);
        const int32_t maxCtx = __atomic_load_n(&gVcn1MaxVideoContexts, __ATOMIC_ACQUIRE);
        target->setProperty("turboapu-vcn1-max-contexts", static_cast<uint64_t>(maxCtx), 32);
        target->setProperty("turboapu-vcn1-active-contexts",
                            static_cast<uint64_t>(active > 0 ? active : 0), 32);
        target->setProperty("turboapu-vcn1-quota-fallbacks",
                            static_cast<uint64_t>(__atomic_load_n(&gVcn1QuotaFallbacks, __ATOMIC_ACQUIRE)), 32);
        char activeOwners[256] {};
        copyVcn1ActiveOwners(activeOwners, sizeof(activeOwners));
        target->setProperty("turboapu-vcn1-active-owners", activeOwners);
    }
    target->setProperty("turboapu-vcn-last-timeout-ch", static_cast<uint64_t>(gLastTimeoutCh), 32);
    target->setProperty("turboapu-vcn-last-timeout-stamp", static_cast<uint64_t>(gLastTimeoutStamp), 32);
    target->setProperty("turboapu-vcn-last-timeout-completed", static_cast<uint64_t>(gLastTimeoutCompleted), 32);
    target->setProperty("turboapu-vcn-last-timeout-count", static_cast<uint64_t>(gLastTimeoutCount), 32);
    target->setProperty("turboapu-vcn-last-reset-ch", static_cast<uint64_t>(gLastResetCh), 32);
    target->setProperty("turboapu-vcn-last-reset-rings", static_cast<uint64_t>(gLastResetRings), 32);
    target->setProperty("turboapu-vcn-last-reset-ok", static_cast<uint64_t>(gLastResetOk), 32);
    target->setProperty("turboapu-vcn-last-groupreset-ch", static_cast<uint64_t>(gLastGroupResetCh), 32);
    target->setProperty("turboapu-vcn-last-groupreset-mask", static_cast<uint64_t>(gLastGroupResetMask), 32);
    target->setProperty("turboapu-vcn-enc-commits", static_cast<uint64_t>(gEncCommits), 32);
    target->setProperty("turboapu-vcn-enc-commit-flags2", static_cast<uint64_t>(gEncCommitFlags2), 32);
    target->setProperty("turboapu-vcn-enc-commit-zeroib", static_cast<uint64_t>(gEncCommitZeroIb), 32);
    target->setProperty("turboapu-vcn-enc-commit-badflags", static_cast<uint64_t>(gEncCommitBadFlags), 32);
    target->setProperty("turboapu-vcn-enc-last-flags", static_cast<uint64_t>(gEncLastFlags), 32);
    target->setProperty("turboapu-vcn-enc-last-ibsize", static_cast<uint64_t>(gEncLastIbSize), 32);
    target->setProperty("turboapu-vcn-enc-last-ts", static_cast<uint64_t>(gEncLastTs), 32);
    target->setProperty("turboapu-vcn-enc-first-flags", static_cast<uint64_t>(gEncFirstFlags), 32);
    target->setProperty("turboapu-vcn-enc-first-ibsize", static_cast<uint64_t>(gEncFirstIbSize), 32);
    target->setProperty("turboapu-vcn-enc-first-ts", static_cast<uint64_t>(gEncFirstTs), 32);
    target->setProperty("turboapu-vcn-dec-commits", static_cast<uint64_t>(gDecCommits), 32);
    target->setProperty("turboapu-vcn-dec-commit-flags2", static_cast<uint64_t>(gDecCommitFlags2), 32);
    target->setProperty("turboapu-vcn-dec-commit-zeroib", static_cast<uint64_t>(gDecCommitZeroIb), 32);
    target->setProperty("turboapu-vcn-dec-last-flags", static_cast<uint64_t>(gDecLastFlags), 32);
    target->setProperty("turboapu-vcn-dec-last-ibsize", static_cast<uint64_t>(gDecLastIbSize), 32);
    target->setProperty("turboapu-vcn-dec-last-ts", static_cast<uint64_t>(gDecLastTs), 32);
    target->setProperty("turboapu-vcn-enc-info-dump", gEncInfoDump);

    char traceBuf[1900] {};
    size_t off   = 0U;
    const uint32_t total = __atomic_load_n(&gVcnTraceTotal, __ATOMIC_ACQUIRE);
    const uint32_t slots = total < kVcnTraceSlots ? total : kVcnTraceSlots;
    const uint32_t start = (total - slots) % kVcnTraceSlots;
    if (gVcnTraceLock != nullptr) {
        for (uint32_t i = 0U; i < slots && off + kVcnTraceLen < sizeof(traceBuf); ++i) {
            char line[kVcnTraceLen] {};
            IOLockLock(gVcnTraceLock);
            memcpy(line, gVcnTrace[(start + i) % kVcnTraceSlots], kVcnTraceLen);
            IOLockUnlock(gVcnTraceLock);
            line[kVcnTraceLen - 1U] = '\0';
            size_t len = 0U;
            while (len + 1U < kVcnTraceLen && line[len] != '\0') {
                ++len;
            }
            memcpy(traceBuf + off, line, len);
            off += len;
            traceBuf[off++] = '\n';
        }
    }
    traceBuf[off < sizeof(traceBuf) ? off : sizeof(traceBuf) - 1U] = '\0';
    target->setProperty("turboapu-vcn-trace", traceBuf);
}

} // namespace TurboAPU::Subsystems::Media
