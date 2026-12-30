//
//  VcnMediaController.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Subsystems/Media/VcnMediaController.hpp>
#include <Core/Config.hpp>
#include <Core/PatchUtils.hpp>
#include <Core/PatternMatch.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <string.h>

namespace TurboAPU::Subsystems::Media {

namespace {

const char* gMediaStatus {"unknown"};

bool gVcnRequested {false};
bool gX5000Ready {false};
bool gX6000Ready {false};
bool gX6000LoadAttempted {false};
bool gVcn2Allocated {false};

const OSMetaClass* gVcn2EngineMC {nullptr};
const OSMetaClass* gX6000SharedMC {nullptr};
const OSMetaClass* gX6000ClientMC {nullptr};

struct MetaClassPair {
    const OSMetaClass* x5000;
    const OSMetaClass* x6000;
};
MetaClassPair gMetaPairs[4] {};

using NewVideoContextFn = void* (*)(void*);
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
using VcnVoidFn = void (*)(void*);
using VcnBoolFn = bool (*)(void*);
using CommitIcbFn = uint32_t (*)(void*, void*);
using EngineResetFn = bool (*)(void*, uint32_t, uint32_t*);
using VcnInitHwFn = bool (*)(void*, uint32_t);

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
VcnInitHwFn gVcnInitHardware {nullptr};
GetVmFaultInfoFn gFnGetVmFaultInfo {nullptr};
ClearVmFaultFn gFnClearVmFault {nullptr};
void* gVcnHwObj {nullptr};
void* gVcn2EngineObj {nullptr};
bool gEngineResetting {false};
bool gGroupResetting {false};
uint32_t gReplayActiveMask {0U};
uint32_t gReplayStoppedQueues {0U};
bool gReplayQueuesRestarted {false};

uint32_t gMmhubMmioApplied {0U};
uint32_t gMmhubSdmaApplied {0U};
uint32_t gGroupResets {0U};
uint32_t gFenceReplays {0U};
uint32_t gX6000VtableFixed {0U};
uint32_t gVideoCmdGuarded {0U};
uint32_t gVcnFaultsCleared {0U};
uint32_t gVcnEngineResets {0U};
uint32_t gDecConsecutiveResets {0U};
uint32_t gStuckDecTs {0U};
uint32_t gLastDecTs {0U};
uint32_t gLastDecIbSize {0U};
uint32_t gLastDecFlags {0U};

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

constexpr uint32_t kVcnChannelDec = 8U;
constexpr uint32_t kVcnChannelEnc = 9U;
constexpr uint32_t kVcnChannelEncLlq = 10U;
constexpr uint32_t kVcnChannelJpeg = 12U;

// IAMDHWChannel::getType() (vtable +0x120) returns HW channel indices (12..14),
// distinct from eAMDAccelVideoChannel (8..12) passed to AMDVCNHWEngine queue ops.
constexpr uint32_t kHwChannelTypeVcn0Dec = 12U;
constexpr uint32_t kHwChannelTypeVcn0Enc = 13U;
constexpr uint32_t kHwChannelTypeVcn0EncLlq = 14U;

enum ReplayQueueBit : uint32_t {
    ReplayQueueDec  = 1U << 0,
    ReplayQueueEnc  = 1U << 1,
    ReplayQueueJpeg = 1U << 2,
};

bool restartStoppedQueues(void* vcnEngine, uint32_t queueMask) {
    if (vcnEngine == nullptr || gVcnStartQueue == nullptr || queueMask == 0U) {
        return true;
    }
    bool ok = true;
    if ((queueMask & ReplayQueueDec) != 0U) {
        if (!gVcnStartQueue(vcnEngine, kVcnChannelDec)) {
            ok = false;
        }
    }
    if ((queueMask & ReplayQueueEnc) != 0U) {
        if (!gVcnStartQueue(vcnEngine, kVcnChannelEnc)) {
            ok = false;
        }
        if (!gVcnStartQueue(vcnEngine, kVcnChannelEncLlq)) {
            ok = false;
        }
    }
    if ((queueMask & ReplayQueueJpeg) != 0U) {
        if (!gVcnStartQueue(vcnEngine, kVcnChannelJpeg)) {
            ok = false;
        }
    }
    if (gVcnEnableTimestampIrq != nullptr && !gVcnEnableTimestampIrq(vcnEngine)) {
        ok = false;
    }
    return ok;
}

constexpr size_t kHwEngineVcn0Offset = 0x3F8U; // 0x3B8 + 8 * 8 (kAMDHWEngineTypeVCN0)
constexpr size_t kAccelHwOffset = 0x5C8U;      // AMDAccelChannel::m_pHW (+0x18 is AMDGraphicsAccelerator*)
constexpr size_t kAccelHwChannelOffset = 0xE8U;
constexpr size_t kHwChannelGetTypeVtableOff = 0x120U;

constexpr size_t kVcnEngineDecUsersOff = 0x2B8U;
constexpr size_t kVcnEngineEncUsersOff = 0x2BCU;
constexpr size_t kVcnEngineJpegUsersOff = 0x2C0U;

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
    uint32_t unk04;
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

bool isVcnVideoChannel(uint32_t ch) {
    return ch == kHwChannelTypeVcn0Dec || ch == kHwChannelTypeVcn0Enc || ch == kHwChannelTypeVcn0EncLlq;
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

bool wrapEngineReset(void* engine, uint32_t ring, uint32_t* mask) {
    if (engine == nullptr || mask == nullptr || gOrgEngineReset == nullptr) {
        return false;
    }
    if (ring >= 3U || !VcnMediaController::isVcnReady() || gVcnInitHardware == nullptr ||
        gVcnEnableTimestampIrq == nullptr || engine != __atomic_load_n(&gVcn2EngineObj, __ATOMIC_ACQUIRE)) {
        return gOrgEngineReset(engine, ring, mask);
    }
    *mask = 0U;
    if (__atomic_exchange_n(&gEngineResetting, true, __ATOMIC_ACQUIRE)) {
        return false;
    }

    const auto engBase      = reinterpret_cast<uintptr_t>(engine);
    const bool hadDec       = *reinterpret_cast<const uint32_t*>(engBase + kVcnEngineDecUsersOff) != 0U;
    const bool hadEnc       = *reinterpret_cast<const uint32_t*>(engBase + kVcnEngineEncUsersOff) != 0U;
    const uint32_t replay   = __atomic_load_n(&gReplayActiveMask, __ATOMIC_ACQUIRE);
    const uint32_t active   = (hadDec ? 1U : 0U) | (hadEnc ? 6U : 0U) | replay | (1U << ring);

    void* hw  = __atomic_load_n(&gVcnHwObj, __ATOMIC_ACQUIRE);
    void* vmm = vmmFromHw(hw);
    VmFaultInfo before {};
    const bool hasFault =
        (vmm != nullptr && gFnGetVmFaultInfo != nullptr && gFnGetVmFaultInfo(vmm, 1U, &before));

    uint32_t stopped  = 0U;
    uint32_t combined = 0U;
    bool ok           = true;
    for (uint32_t i = 0U; ok && i < 3U; ++i) {
        const uint32_t r   = (ring + i) % 3U;
        const uint32_t bit = 1U << r;
        if ((active & bit) == 0U) {
            continue;
        }
        uint32_t affected = 0U;
        const bool res    = gOrgEngineReset(engine, r, &affected);
        if (!res || (affected & combined) != 0U) {
            ok = false;
            break;
        }
        if (affected != 0U) {
            stopped |= bit;
            combined |= affected;
        }
    }
    if (ok && combined == 0U) {
        ok = false;
    }

    if (ok && hasFault && gFnClearVmFault != nullptr) {
        VmFaultInfo current {};
        if (gFnGetVmFaultInfo(vmm, 1U, &current) && current.address == before.address &&
            current.status == before.status && current.vmid == before.vmid && current.client == before.client) {
            gFnClearVmFault(vmm, 1U);
            __atomic_fetch_add(&gVcnFaultsCleared, 1U, __ATOMIC_RELAXED);
        }
    }

    const bool groupResetting    = __atomic_load_n(&gGroupResetting, __ATOMIC_ACQUIRE);
    const uint32_t stoppedQueues = groupResetting
                                       ? __atomic_exchange_n(&gReplayStoppedQueues, 0U, __ATOMIC_ACQ_REL)
                                       : 0U;

    bool restarted = false;
    for (uint32_t q = 0U; q < 3U; ++q) {
        if ((stopped & (1U << q)) == 0U) {
            continue;
        }
        if ((q == 0U && (stoppedQueues & ReplayQueueDec) != 0U) ||
            (q > 0U && (stoppedQueues & ReplayQueueEnc) != 0U)) {
            continue;
        }
        if (gVcnInitHardware(engine, kVcnChannelDec + q)) {
            restarted = true;
        } else {
            ok = false;
        }
    }
    if (restarted && !gVcnEnableTimestampIrq(engine)) {
        ok = false;
    }
    // Restart stopped companion queues BEFORE resetHardwareAndReplay() replays pending
    // command buffers; otherwise post-replay startQueue() re-initializes the ring and zeros WPTR.
    if (stoppedQueues != 0U && gVcnStartQueue != nullptr) {
        if (!restartStoppedQueues(engine, stoppedQueues)) {
            ok = false;
        }
        __atomic_store_n(&gReplayQueuesRestarted, true, __ATOMIC_RELEASE);
    }
    if (ok) {
        *mask = combined;
    }
    __atomic_fetch_add(&gVcnEngineResets, 1U, __ATOMIC_RELAXED);
    __atomic_store_n(&gEngineResetting, false, __ATOMIC_RELEASE);
    return ok;
}

uint32_t resetHardwareAndReplayCommon(void* self, ResetAndReplayFn orgFn) {
    if (self == nullptr || !VcnMediaController::isVcnReady() || gVcnStopQueue == nullptr || gVcnStartQueue == nullptr) {
        return orgFn != nullptr ? orgFn(self) : 0U;
    }

    const auto channelBase = reinterpret_cast<uintptr_t>(self);
    void* hwChannel        = *reinterpret_cast<void**>(channelBase + kAccelHwChannelOffset);
    const uint32_t chType  = getChannelType(hwChannel);
    if (!isVcnVideoChannel(chType)) {
        return orgFn != nullptr ? orgFn(self) : 0U;
    }

    void* hw        = *reinterpret_cast<void**>(channelBase + kAccelHwOffset);
    void* vcnEngine = hw != nullptr ? *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(hw) + kHwEngineVcn0Offset) : nullptr;
    void* apuEngine = __atomic_load_n(&gVcn2EngineObj, __ATOMIC_ACQUIRE);
    if (vcnEngine == nullptr || (apuEngine != nullptr && vcnEngine != apuEngine)) {
        DBGLOG("TurboAPU", "VCN: resetHardwareAndReplay ch=%u skipped (vcnEngine=%p apu=%p hw=%p)",
               chType, vcnEngine, apuEngine, hw);
        if (Config::current().debug) {
            IOLog("TurboAPU: VCN resetHardwareAndReplay ch=%u skipped (vcnEngine=%p apu=%p hw=%p)\n",
                  chType, vcnEngine, apuEngine, hw);
        }
        return orgFn != nullptr ? orgFn(self) : 0U;
    }

    if (__atomic_exchange_n(&gGroupResetting, true, __ATOMIC_ACQUIRE)) {
        return orgFn != nullptr ? orgFn(self) : 0U;
    }
    if (hw != nullptr) {
        __atomic_store_n(&gVcnHwObj, hw, __ATOMIC_RELEASE);
    }

    const auto engBase   = reinterpret_cast<uintptr_t>(vcnEngine);
    const bool hadDec    = (*reinterpret_cast<const uint32_t*>(engBase + kVcnEngineDecUsersOff) != 0U);
    const bool hadEnc    = (*reinterpret_cast<const uint32_t*>(engBase + kVcnEngineEncUsersOff) != 0U);
    const bool hadJpeg   = (*reinterpret_cast<const uint32_t*>(engBase + kVcnEngineJpegUsersOff) != 0U);

    uint32_t activeMask = (hadDec ? 1U : 0U) | (hadEnc ? 6U : 0U);
    if (chType == kHwChannelTypeVcn0Dec) {
        activeMask |= 1U;
    } else if (chType == kHwChannelTypeVcn0Enc) {
        activeMask |= 2U;
    } else if (chType == kHwChannelTypeVcn0EncLlq) {
        activeMask |= 4U;
    }

    // Stop active companion queues so HWLibs active_queue_count drops to 0 and triggers
    // full _engine_uninitialize / _engine_initialize instead of a no-op reset.
    if (hadDec) {
        (void)gVcnStopQueue(vcnEngine, kVcnChannelDec);
    }
    if (hadEnc) {
        (void)gVcnStopQueue(vcnEngine, kVcnChannelEnc);
        (void)gVcnStopQueue(vcnEngine, kVcnChannelEncLlq);
    }
    if (hadJpeg) {
        (void)gVcnStopQueue(vcnEngine, kVcnChannelJpeg);
    }

    uint32_t decResets = 0U;
    if (chType == kHwChannelTypeVcn0Dec) {
        decResets = __atomic_add_fetch(&gDecConsecutiveResets, 1U, __ATOMIC_ACQ_REL);
        if (Config::current().debug) {
            IOLog("TurboAPU: VCN0Dec reset #%u (lastTs=0x%x lastIbSize=0x%x lastFlags=0x%x)\n",
                  decResets,
                  __atomic_load_n(&gLastDecTs, __ATOMIC_RELAXED),
                  __atomic_load_n(&gLastDecIbSize, __ATOMIC_RELAXED),
                  __atomic_load_n(&gLastDecFlags, __ATOMIC_RELAXED));
        }
    }

    // Preserve the pre-stop active ring mask for wrapEngineReset(), since stopQueue()
    // decrements the user counters at 0x2B8/0x2BC before orgFn(self) runs.
    const uint32_t stoppedQueues =
        (hadDec ? ReplayQueueDec : 0U) | (hadEnc ? ReplayQueueEnc : 0U) | (hadJpeg ? ReplayQueueJpeg : 0U);
    __atomic_store_n(&gReplayActiveMask, activeMask, __ATOMIC_RELEASE);
    __atomic_store_n(&gReplayStoppedQueues, stoppedQueues, __ATOMIC_RELEASE);
    __atomic_store_n(&gReplayQueuesRestarted, false, __ATOMIC_RELEASE);
    const uint32_t outMask = orgFn != nullptr ? orgFn(self) : 0U;
    __atomic_store_n(&gReplayStoppedQueues, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&gReplayActiveMask, 0U, __ATOMIC_RELEASE);

    if (__atomic_load_n(&gDecConsecutiveResets, __ATOMIC_ACQUIRE) >= 2U) {
        __atomic_store_n(&gDecConsecutiveResets, 0U, __ATOMIC_RELEASE);
        __atomic_store_n(&gStuckDecTs, 0U, __ATOMIC_RELEASE);
    }

    if (!__atomic_exchange_n(&gReplayQueuesRestarted, false, __ATOMIC_ACQ_REL)) {
        (void)restartStoppedQueues(vcnEngine, stoppedQueues);
    }

    __atomic_fetch_add(&gGroupResets, 1U, __ATOMIC_RELAXED);
    DBGLOG("TurboAPU", "VCN: companion group reset completed (ch=%u dec=%d enc=%d jpeg=%d mask=0x%x)",
           chType, hadDec ? 1 : 0, hadEnc ? 1 : 0, hadJpeg ? 1 : 0, outMask);
    __atomic_store_n(&gGroupResetting, false, __ATOMIC_RELEASE);
    return outMask;
}

uint32_t wrapResetHardwareAndReplay(void* self) {
    return resetHardwareAndReplayCommon(self, gOrgResetAndReplay);
}

uint32_t wrapX6000ResetHardwareAndReplay(void* self) {
    return resetHardwareAndReplayCommon(self, gOrgX6000ResetAndReplay);
}

uint32_t submitFenceOnlyReplay(void* channel, SubmitCmdBufInfoHeader* info, size_t frameSize) {
    if (channel == nullptr || info == nullptr || frameSize < 0x80U || frameSize > 0x100U) {
        return 0U;
    }
    const auto base     = reinterpret_cast<uintptr_t>(channel);
    void* hwLibs        = *reinterpret_cast<void**>(base + 0x140U);
    const uint32_t ch   = *reinterpret_cast<const uint32_t*>(base + 0x138U);
    const uint32_t eng  = *reinterpret_cast<const uint32_t*>(base + 0x150U);
    const auto* tmpl    = *reinterpret_cast<const uint8_t* const*>(base + 0x158U);
    if (hwLibs == nullptr || tmpl == nullptr) {
        return info->timestamp;
    }

    auto* vtable = *reinterpret_cast<uintptr_t**>(hwLibs);
    if (vtable == nullptr) {
        return info->timestamp;
    }

    using GetSlotFn  = void (*)(void*, uint32_t, uint32_t, uint32_t, void*);
    using PatchFn    = void (*)(void*, uint32_t, uint32_t, void*, void*);
    using SubmitFn   = void (*)(void*, uint32_t, uint32_t, void*);

    auto getSlot = reinterpret_cast<GetSlotFn>(vtable[0x90U / sizeof(uintptr_t)]);
    auto patchFn = reinterpret_cast<PatchFn>(vtable[0x98U / sizeof(uintptr_t)]);
    auto submit  = reinterpret_cast<SubmitFn>(vtable[0xA0U / sizeof(uintptr_t)]);
    if (getSlot == nullptr || patchFn == nullptr || submit == nullptr) {
        return info->timestamp;
    }

    uint8_t frame[0x100] {};
    memcpy(frame, tmpl, frameSize);

    // Fill the IB submission slot (bytes [0x10 .. 0x48)) with the trailing NOP dword from the template
    // so only the fence completion packet executes.
    uint32_t nopDword = 0U;
    memcpy(&nopDword, frame + frameSize - sizeof(uint32_t), sizeof(uint32_t));
    for (size_t off = 0x10U; off < 0x48U; off += sizeof(uint32_t)) {
        memcpy(frame + off, &nopDword, sizeof(uint32_t));
    }

    uint32_t slotInfo[4] {};
    getSlot(hwLibs, eng, ch, 2U, slotInfo); // slot type 2 = fence
    uint32_t patchDesc[8] {};
    patchDesc[0] = slotInfo[0];
    patchDesc[2] = 4U;
    patchDesc[4] = info->timestamp;
    patchFn(hwLibs, eng, ch, patchDesc, frame + 0x48U);
    submit(hwLibs, eng, ch, frame);

    __atomic_fetch_add(&gFenceReplays, 1U, __ATOMIC_RELAXED);
    return info->timestamp;
}

uint32_t wrapCommitVcn2Dec(void* self, void* infoPtr) {
    auto* info = static_cast<SubmitCmdBufInfoHeader*>(infoPtr);
    if (info != nullptr) {
        const bool resetting = __atomic_load_n(&gGroupResetting, __ATOMIC_ACQUIRE);
        if (!resetting) {
            __atomic_store_n(&gLastDecTs, info->timestamp, __ATOMIC_RELAXED);
            __atomic_store_n(&gLastDecIbSize, info->ibSize, __ATOMIC_RELAXED);
            __atomic_store_n(&gLastDecFlags, info->flags, __ATOMIC_RELAXED);
            if (__atomic_load_n(&gDecConsecutiveResets, __ATOMIC_ACQUIRE) != 0U &&
                info->timestamp != __atomic_load_n(&gStuckDecTs, __ATOMIC_RELAXED)) {
                __atomic_store_n(&gDecConsecutiveResets, 0U, __ATOMIC_RELEASE);
                __atomic_store_n(&gStuckDecTs, 0U, __ATOMIC_RELEASE);
            }
        } else {
            const uint32_t consec = __atomic_load_n(&gDecConsecutiveResets, __ATOMIC_ACQUIRE);
            const uint32_t stuckTs = __atomic_load_n(&gStuckDecTs, __ATOMIC_ACQUIRE);
            if (consec >= 2U && info->timestamp == stuckTs) {
                IOLog("TurboAPU: VCN0Dec stuck after %u resets, dropping bad IB (ts=0x%x ibSize=0x%x flags=0x%x)\n",
                      consec, info->timestamp, info->ibSize, info->flags);
                return submitFenceOnlyReplay(self, info, 0x100U);
            }
            if (stuckTs == 0U || info->timestamp != stuckTs) {
                __atomic_store_n(&gStuckDecTs, info->timestamp, __ATOMIC_RELEASE);
                if (consec >= 2U) {
                    __atomic_store_n(&gDecConsecutiveResets, 1U, __ATOMIC_RELEASE);
                }
            }
            if (Config::current().debug) {
                IOLog("TurboAPU: VCN0Dec replay #%u (ts=0x%x ibSize=0x%x flags=0x%x)\n",
                      consec, info->timestamp, info->ibSize, info->flags);
            }
        }
        if ((info->flags & 2U) != 0U || info->ibSize == 0U) {
            return submitFenceOnlyReplay(self, info, 0x100U);
        }
    }
    return gOrgCommitVcn2Dec != nullptr ? gOrgCommitVcn2Dec(self, infoPtr) : 0U;
}

uint32_t wrapCommitVcn2Enc(void* self, void* infoPtr) {
    auto* info = static_cast<SubmitCmdBufInfoHeader*>(infoPtr);
    if (info != nullptr && ((info->flags & 2U) != 0U || info->ibSize == 0U)) {
        return submitFenceOnlyReplay(self, info, 0x80U);
    }
    return gOrgCommitVcn2Enc != nullptr ? gOrgCommitVcn2Enc(self, infoPtr) : 0U;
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

void VcnMediaController::processX5000(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                      const HardwareProfile& profile, bool hasExternalAmdGpu) {
    (void)slide;
    (void)size;
    const uint8_t codecs = selectCodecMask(profile, Config::current(), hasExternalAmdGpu);
    if (codecs == CodecNone) {
        gVcnRequested = false;
        gMediaStatus  = hasExternalAmdGpu ? "disabled-external-gpu" : "disabled";
        DBGLOG("TurboAPU", "VCN/VDA policy: %s", gMediaStatus);
        return;
    }

    gVcnRequested = true;
    gMediaStatus  = "vcn2-pending";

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

    gX5000Ready = true;
    if (isVcnReady()) {
        gMediaStatus = "vcn2-ready";
    }
    DBGLOG("TurboAPU", "VCN/VDA policy: codecs=0x%x x5000Ready=1 (x6000Ready=%d)", codecs, gX6000Ready ? 1 : 0);
}

void VcnMediaController::processX6000(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                      const HardwareProfile& profile, bool hasExternalAmdGpu) {
    (void)slide;
    (void)size;
    const uint8_t codecs = selectCodecMask(profile, Config::current(), hasExternalAmdGpu);
    if (codecs == CodecNone) {
        return;
    }

    const auto mcSym = patcher.solveSymbol(id, "__ZN30AMDRadeonX6000_AMDVCN2HWEngine10gMetaClassE");
    if (mcSym == 0) {
        patcher.clearError();
        gMediaStatus = "x6000-mc-missing";
        DBGLOG("TurboAPU", "VCN: AMDVCN2HWEngine::gMetaClass missing in X6000");
        return;
    }
    gVcn2EngineMC = reinterpret_cast<const OSMetaClass*>(mcSym);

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
    gVcnInitHardware = reinterpret_cast<VcnInitHwFn>(
        patcher.solveSymbol(id, "__ZN30AMDRadeonX6000_AMDVCN2HWEngine12initHardwareE21eAMDAccelVideoChannel"));
    if (gVcnInitHardware == nullptr) {
        patcher.clearError();
    }
    if (gMetaPairs[0].x6000 == nullptr || gMetaPairs[1].x6000 == nullptr || gMetaPairs[2].x6000 == nullptr ||
        gMetaPairs[3].x6000 == nullptr || gX6000SharedMC == nullptr || gX6000ClientMC == nullptr ||
        gX6000CreateSml == nullptr || gX6000NewVideoContext == nullptr || gVcnStopQueue == nullptr ||
        gVcnStartQueue == nullptr || gVcnEnableTimestampIrq == nullptr) {
        patcher.clearError();
        gMediaStatus = "x6000-sym-missing";
        DBGLOG("TurboAPU", "VCN: required X6000 VCN2 symbols missing");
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
    };
    if (!patcher.routeMultiple(id, requests, arrsize(requests), slide, size)) {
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

    if (!installVideoCommandGuard(
            patcher, id, slide, size, "__ZN35AMDRadeonX6000_AMDAccelVideoContext14processCommandEPj16VideoCommandTypeS0_j",
            "__ZN35AMDRadeonX6000_AMDAccelVideoContext13fetchResourceEP22_AMDVideoResourceParamP21_AMDVideoResourceInfo")) {
        DBGLOG("TurboAPU", "VCN: X6000 VideoCommandGuard skipped");
    }

    gX6000Ready = true;
    if (isVcnReady()) {
        gMediaStatus = "vcn2-ready";
    }
    DBGLOG("TurboAPU", "VCN: X6000 VCN2 bridge prepared (ready=%d)", isVcnReady() ? 1 : 0);
}

void VcnMediaController::publishAcceleratorProperties(IORegistryEntry* accelService) {
    if (accelService == nullptr || !isVcnReady()) {
        return;
    }

    accelService->setProperty("IODVDBundleName", "AMDRadeonVADriver2");
    accelService->setProperty("IOGVACodec", "AMDVCN2");

    auto setInt = [](OSDictionary* d, const char* k, uint32_t v) {
        if (auto* n = OSNumber::withNumber(v, 32)) {
            d->setObject(k, n);
            n->release();
        }
    };

    if (auto* h264Enc = OSDictionary::withCapacity(2)) {
        setInt(h264Enc, "VTQualityRating", 50U);
        setInt(h264Enc, "VTRating", 350U);
        accelService->setProperty("IOGVAH264EncodeCapabilities", h264Enc);
        h264Enc->release();
    }

    const auto& cfg = Config::current();
    if (!cfg.disableHevc) {
        accelService->setProperty("IOGVAHEVCDecode", "1");
        accelService->setProperty("IOGVAHEVCEncode", "1");

        if (auto* hevcDec = OSDictionary::withCapacity(2)) {
            if (auto* profiles = OSDictionary::withCapacity(3)) {
                const char* keys[3] = {"1", "2", "3"};
                for (const char* k : keys) {
                    if (auto* det = OSDictionary::withCapacity(1)) {
                        setInt(det, "VTMaxDecodeLevel", 153U);
                        profiles->setObject(k, det);
                        det->release();
                    }
                }
                hevcDec->setObject("VTPerProfileDetails", profiles);
                profiles->release();
            }
            if (auto* arr = OSArray::withCapacity(3)) {
                for (uint32_t p = 1U; p <= 3U; ++p) {
                    if (auto* n = OSNumber::withNumber(p, 32)) {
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
    }
    DBGLOG("TurboAPU", "VCN: published IODVDBundleName/IOGVA capabilities on accelerator");
}

void VcnMediaController::publishDiagnostics(IORegistryEntry* target) {
    if (target == nullptr) {
        return;
    }
    target->setProperty("turboapu-sub-media", gMediaStatus);
    target->setProperty("turboapu-vcn-ready", isVcnReady() ? 1ULL : 0ULL, 32);
    target->setProperty("turboapu-vcn-mmhub-mmio", static_cast<uint64_t>(gMmhubMmioApplied), 32);
    target->setProperty("turboapu-vcn-mmhub-sdma", static_cast<uint64_t>(gMmhubSdmaApplied), 32);
    target->setProperty("turboapu-vcn-group-resets", static_cast<uint64_t>(gGroupResets), 32);
    target->setProperty("turboapu-vcn-fence-replays", static_cast<uint64_t>(gFenceReplays), 32);
    target->setProperty("turboapu-vcn-vtable-fixed", static_cast<uint64_t>(gX6000VtableFixed), 32);
    target->setProperty("turboapu-vcn-cmd-guarded", static_cast<uint64_t>(gVideoCmdGuarded), 32);
    target->setProperty("turboapu-vcn-faults-cleared", static_cast<uint64_t>(gVcnFaultsCleared), 32);
    target->setProperty("turboapu-vcn-engine-resets", static_cast<uint64_t>(gVcnEngineResets), 32);
}

} // namespace TurboAPU::Subsystems::Media
