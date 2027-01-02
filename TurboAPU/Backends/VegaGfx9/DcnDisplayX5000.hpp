//
//  DcnDisplayX5000.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Subsystems/Display/Backlight.hpp>
#include <Backends/VegaGfx9/DcnSurfaceAbi.hpp>
#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <Core/HardwareProfile.hpp>
#include <Core/PatchUtils.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_patcher.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/IOTypes.h>
#include <kern/clock.h>
#include <libkern/c++/OSData.h>
#include <mach/i386/vm_param.h>
#include <stdint.h>
#include <string.h>

namespace TurboAPU::VegaGfx9 {

namespace DcnDisplayDetail {

inline constexpr uint32_t kMaxDcnPipes = 4U;
inline constexpr uint32_t kMaxHwPipes  = 6U;

// AMDHWDisplayState::Status bit layout on macOS 13-26
inline constexpr uint32_t kStatusEnabled         = 1U << 0U;
inline constexpr uint32_t kStatusInterlaced      = 1U << 1U;
inline constexpr uint32_t kStatusBuiltIn         = 1U << 2U;
inline constexpr uint32_t kStatusAccelBacked     = 1U << 5U;
inline constexpr uint32_t kStatusIofbFlipEnabled = 1U << 6U;
inline constexpr uint32_t kStatusWsaaSupported   = 1U << 7U;
inline constexpr uint32_t kStatusDptSupported    = 1U << 8U;

inline uint32_t gGetDispLogCount {0};
inline uint32_t gWriteFlipLogCount {0};
inline uint32_t gWriteFlipTiledLogCount {0};
inline uint32_t gComputeSubmitLogCount {0};
/// Number of compute submissions that have been snapshotted by `-tadump` (non-fatal path).
inline uint32_t gComputeUQSnapshotCount {0};
/// APU UQ manager observed at addUserQueue; accepted only when its owner matches gApuHwInterface.
inline void* gUqManager {nullptr};
inline uint32_t gAddQueueLogCount {0};
inline uint32_t gApuAddQueueCount {0};
inline uint32_t gOtherAddQueueCount {0};
inline mach_vm_address_t gOrgAddUserQueue {0};
/// `AMDGFX9Hardware::hardwareDidStart()` original trampoline, set by AccelX5000.cpp.
inline mach_vm_address_t gOrgGfx9HardwareDidStart {0};
/// `AMDGFX9UserQueueManager::setSchedulerResources(u16,u32,u32,u32)` (0x43A132C on 26.7.1).
inline mach_vm_address_t gSetSchedulerResources {0};
/// Fallback MEC SET_RESOURCES VMID mask (bits 12..15 = VMIDs 12..15).
/// Verified across macOS 13.6.7, 14.3, 14.8.9, 15.6, 15.8.1, and 26.7.1:
/// `AMDGFX9Hardware::hardwareDidStartEv` passes `0xF000` (NOT `0xFF`, which steals
/// VMIDs 0..7 from GFX/Kernel and causes channel 23 GFX + HIQ hangs).
inline constexpr uint16_t kUqSchedulerQueueMask {0xF000U};
inline uint32_t gUqSchedulerFixupCount {0};
/// One-shot guard: several clients may add user queues concurrently; issuing SET_RESOURCES
/// twice would reset MEC's HQD pool mid-flight.
inline uint32_t gUqSchedulerFixupDone {0};

// State globals
inline DcnVersion gDcnVersion {DcnVersion::None};
inline DcnPipeRegOffsets gPipeRegs[kMaxDcnPipes] {};
inline DcnFlipParam gSavedFlipParam[kMaxDcnPipes] {};

inline void* gApuHwInterface {nullptr};
inline void* gApuDisplayObj {nullptr};

inline mach_vm_address_t gOrgHwDisplayInit {0};
inline mach_vm_address_t gOrgGfx9DisplayInit {0};
inline mach_vm_address_t gOrgDceInitRegs {0};
inline mach_vm_address_t gOrgDceRestoreRegs {0};
inline mach_vm_address_t gOrgWriteWaitForVLine {0};
inline mach_vm_address_t gOrgGetPixelMode {0};
inline mach_vm_address_t gOrgGetPixelFormat {0};
inline mach_vm_address_t gOrgWriteFlipParameters {0};
inline mach_vm_address_t gOrgGetViewportInfo {0};
inline mach_vm_address_t gOrgIsCtrlEnabled {0};
inline mach_vm_address_t gOrgIsInterlaceEnabled {0};
inline mach_vm_address_t gOrgGfx9GetDisplayInfo {0};
inline mach_vm_address_t gOrgHwGetDisplayInfo {0};
inline mach_vm_address_t gOrgGetFlipOption {0};

inline uint32_t (*gAddr2GetPref44)(void*, DcnAddr2PrefSurfIn44*, DcnAddr2PrefSurfOut*) {nullptr};
inline uint32_t (*gAddr2GetPref50)(void*, DcnAddr2PrefSurfIn50*, DcnAddr2PrefSurfOut*) {nullptr};

inline mach_vm_address_t gFnNotifyGfxAccess {0};
inline mach_vm_address_t gOrgComputeSubmitCmd {0};

template <typename T>
inline T& memberAt(void* obj, size_t offset) {
    return *reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(obj) + offset);
}

/// Bounded pointer dereference for the forensic snapshot. The queue fields are kernel pointers
/// whose lifetime we do not own, so every read is range-checked before it happens.
inline uint64_t uqRead64(uintptr_t addr) {
    if (addr < 0x10000ULL || addr > 0xFFFFFFF000000000ULL) {
        return 0U;
    }
    return *reinterpret_cast<const uint64_t*>(addr);
}

inline uint8_t uqRead8(uintptr_t addr) {
    if (addr < 0x10000ULL || addr > 0xFFFFFFF000000000ULL) {
        return 0U;
    }
    return *reinterpret_cast<const uint8_t*>(addr);
}

inline uint16_t uqRead16(uintptr_t addr) {
    if (addr < 0x10000ULL || addr > 0xFFFFFFF000000000ULL) {
        return 0U;
    }
    return *reinterpret_cast<const uint16_t*>(addr);
}

inline uint32_t uqRead32(uintptr_t addr) {
    if (addr < 0x10000ULL || addr > 0xFFFFFFF000000000ULL) {
        return 0U;
    }
    return *reinterpret_cast<const uint32_t*>(addr);
}

inline bool uqAddressValid(uintptr_t addr) {
    return addr >= 0x10000ULL && addr <= 0xFFFFFFF000000000ULL;
}

/// Dereference a slot pointer that comes out of another object's memory. Returns 0 instead of
/// faulting when the pointer was already unwound or recycled.
inline uint64_t uqRead64Checked(uint64_t ptr) {
    return uqAddressValid(static_cast<uintptr_t>(ptr)) ? uqRead64(static_cast<uintptr_t>(ptr)) : 0U;
}

inline uint32_t uqRead32Checked(uint64_t ptr) {
    return uqAddressValid(static_cast<uintptr_t>(ptr)) ? uqRead32(static_cast<uintptr_t>(ptr)) : 0U;
}

/**
 * Dump `AMDGFX9UserQueueManager` scheduling state.
 *
 * Field map, recovered from `writeDiagnosisReport` (0x43A24AC), `startScheduling` (0x43A19CA),
 * `stopScheduling` (0x43A161C) and `populateRunListBuffer` (0x43A1AEE):
 *
 *   +0x474 process count             +0x478 process list head (circular, +0x00 prev / +0x08 next)
 *   +0x4a8 run list 0 descriptor     +0x4b0 size   +0x4b8 sequence/stamp   +0x4c0 procCount
 *   +0x4c8 run list 1 descriptor     +0x4d0 size   +0x4d8 sequence/stamp   +0x4e0 procCount
 *   The submitted GPU address is descriptor[+0x10], not manager[+0x4b8/+0x4d8].
 *   +0x4e8 active run list index     +0x4ee Running bit0   +0x4ef Updated bit0
 *   +0x4f4 max run list entries      +0x4f8 walk cursor
 *   +0x490 command stream            +0x4a0 hw interface   +0x498 queue helper
 *   +0x510 hws timer   +0x518 preemption timer   +0x520 cleanup timer   +0x530 dedicated queue
 *   +0x528 / +0x52c run list buffer allocation bookkeeping
 *
 * `startScheduling` early-returns without touching anything when
 * `[mgr + 0x4c0 + [mgr+0x4e8]*0x20] == 0`, so a procCount of zero is a hard stall.
 *
 * The diagnosis report's "Running FALSE, Updated TRUE" line is NOT sufficient evidence on its
 * own: `resetScheduler` can write this pair as part of recovery, while `getProgressCountDelta`
 * and `hwsTimerCallback` can stop/start scheduling around sampling. Interpret run/count fields
 * together and capture multiple submits; this snapshot may itself be taken at the first submit,
 * before the 1 ms HWS timer has completed.
 *
 * Important: do not place expensive MMIO/queue waits or arbitrary delays in display callbacks.
 * The 2026-12-09 Tahoe watchdog stack shows WindowServer blocked through IOGraphics into the
 * X5000 progress/recovery path while the AMDAccelEventMachine worker is involved. Any future
 * progress workaround must be time-bounded, APU-owner scoped, and preserve the normal engine
 * state machine; no scheduler hook is installed here.
 *
 * Lines are deliberately short: os_log splits/drops long single messages, which is why the
 * previous single-line snapshot never reached the tracev3 stream even though the panic payload
 * (a different transport) did.
 */
inline void snapshotUqManager(const char* tag, uint32_t seq) {
    const uintptr_t mgr = reinterpret_cast<uintptr_t>(gUqManager);
    if (mgr == 0U) {
        SYSLOG("TurboAPU", "DcnDisplayX5000: uqm[%s#%u] no manager captured (addUserQueue never ran)",
               tag != nullptr ? tag : "-", seq);
        return;
    }
    const uint32_t proc   = uqRead32(mgr + 0x474U);
    const uint64_t head   = uqRead64(mgr + 0x478U);
    const uint64_t cur    = uqRead64(mgr + 0x4F8U);
    const uint32_t idx    = uqRead32(mgr + 0x4E8U);
    const uint8_t  run    = uqRead8(mgr + 0x4EEU) & 1U;
    const uint8_t  upd    = uqRead8(mgr + 0x4EFU) & 1U;
    const uint32_t maxEnt = uqRead32(mgr + 0x4F4U);
    const uint16_t setRes = uqRead16(mgr + 0x4ECU);

    const uint64_t r0Desc = uqRead64(mgr + 0x4A8U);
    const uint32_t r0Size = uqRead32(mgr + 0x4B0U);
    const uint64_t r0Gpu  = uqRead64(mgr + 0x4B8U);
    const uint32_t r0Cnt  = uqRead32(mgr + 0x4C0U);
    const uint64_t r1Desc = uqRead64(mgr + 0x4C8U);
    const uint32_t r1Size = uqRead32(mgr + 0x4D0U);
    const uint64_t r1Gpu  = uqRead64(mgr + 0x4D8U);
    const uint32_t r1Cnt  = uqRead32(mgr + 0x4E0U);

    SYSLOG("TurboAPU",
           "DcnDisplayX5000: uqm[%s#%u] mgr=0x%llX proc32=%u head=0x%llX cur=0x%llX idx32=%u run8=%u upd8=%u max32=%u setres16=%u",
           tag != nullptr ? tag : "-", seq, static_cast<unsigned long long>(mgr), proc,
           static_cast<unsigned long long>(head), static_cast<unsigned long long>(cur), idx, run, upd, maxEnt,
           static_cast<unsigned int>(setRes));
    SYSLOG("TurboAPU",
           "DcnDisplayX5000: uqm[%s#%u] r0 desc=0x%llX sz32=0x%X gpuAddr=0x%llX cnt32=%u "
           "| r1 desc=0x%llX sz32=0x%X gpuAddr=0x%llX cnt32=%u",
           tag != nullptr ? tag : "-", seq, static_cast<unsigned long long>(r0Desc), r0Size,
           static_cast<unsigned long long>(r0Gpu), r0Cnt, static_cast<unsigned long long>(r1Desc), r1Size,
           static_cast<unsigned long long>(r1Gpu), r1Cnt);
    SYSLOG("TurboAPU",
           "DcnDisplayX5000: uqm[%s#%u] cs=0x%llX hw=0x%llX qh=0x%llX "
           "t510=0x%llX t518=0x%llX t520=0x%llX s530=0x%llX s528=%u s52c=%u",
           tag != nullptr ? tag : "-", seq, static_cast<unsigned long long>(uqRead64(mgr + 0x490U)),
           static_cast<unsigned long long>(uqRead64(mgr + 0x4A0U)),
           static_cast<unsigned long long>(uqRead64(mgr + 0x498U)),
           static_cast<unsigned long long>(uqRead64(mgr + 0x510U)),
           static_cast<unsigned long long>(uqRead64(mgr + 0x518U)),
           static_cast<unsigned long long>(uqRead64(mgr + 0x520U)),
           static_cast<unsigned long long>(uqRead64(mgr + 0x530U)),
           uqRead32(mgr + 0x528U), uqRead32(mgr + 0x52CU));

    // [mgr+0x4ec] is a u16 written by exactly one function, `setSchedulerResources(u16,u32,u32,u32)`
    // (0x43A132C), which then tail-calls `AMDGFX9HIQHWChannel::submitSetResourcesPacket` (0x43A0840)
    // with that value as the queue count. `resetScheduler` (0x43A2260) re-issues the same packet from
    // the stored value. A zero here means MEC was told "zero user queues" and will never map an HQD,
    // which is indistinguishable at the MEC-ACTIVE level from a healthy scheduler.
    const uintptr_t hiq = static_cast<uintptr_t>(uqRead64(mgr + 0x4A0U));
    SYSLOG("TurboAPU",
           "DcnDisplayX5000: uqm[%s#%u] setres16=%u hiq=0x%llX h138_32=0x%X h13c_32=0x%X h140_32=0x%X",
           tag != nullptr ? tag : "-", seq, uqRead16(mgr + 0x4ECU),
           static_cast<unsigned long long>(hiq), uqRead32(hiq + 0x138U), uqRead32(hiq + 0x13CU),
           uqRead32(hiq + 0x140U));
}

/**
 * Forensic snapshot of a compute user queue.
 *
 * Must be called AFTER the real submit, because `AMDSWScheduler::advance` reaches this wrapper
 * before the ring is written and before `AMDUserQueue::updateDoorbell` runs; sampling earlier
 * reports wptr/rptr/doorbell as zero and reads as "nothing happened" even when the chain is fine.
 *
 * AMDUserQueue layout, re-derived from AMDRadeonX5000 7.0.1 `AMDUserQueue::init` (0x4350B48):
 *   +0x30 ring size in dwords      +0x38 ring memory object   +0x40 ring CPU base
 *   +0x48 ring GPU base            +0x68 ctx memory object    +0x70 ctx GPU base
 *   +0x78 ctx CPU base             +0x80 ctx total size       +0xB0 ring offset in ctx
 *   +0xB8 MQD offset in ctx        +0xD0 memory doorbell ptr  +0xD8 UQ resource block
 *   +0xE8 = ctx_cpu+0x00   +0xF0 = ctx_gpu+0x00   (wptr slot A)
 *   +0xF8 = ctx_cpu+0x08   +0x100 = ctx_gpu+0x08  (rptr report slot B)
 *   +0x108 = ctx_cpu+0x10  +0x110 = ctx_gpu+0x10  (wptr poll slot C)
 * `AMDUserQueue::updateDoorbell` (0x43513FE) is exactly two stores: *(q+0x108) and *(q+0xD0).
 * `AMDGFX9PM4Engine::fillMQDTable` then points MEC at ctx_gpu+0x10 (MQD+0x234) and ctx_gpu+0x08
 * (MQD+0x22C), so the doorbell address the driver writes and the address MEC polls are the same
 * by construction — any mismatch in the dump means a slot pointer was overwritten, not a layout bug.
 */
/**
 * Classify a slot value WITHOUT dereferencing it.
 *
 * The previous version of this file dereferenced [q+0x108] and faulted (CR2 = 0x0401000008,
 * a GMC-aperture address) inside AMD's work loop, where any not-present page is an immediate
 * panic. A slot may legitimately hold a GPU address, a torn value or a stale pointer, so the
 * only safe diagnostic is to print the value and name the address space it belongs to.
 * The caller must only pass a value it already loaded from the queue object itself.
 */
inline const char* classifyAddressSpace(uint64_t v) {
    if (v == 0U) {
        return "null";
    }
    if (v >= 0xFFFF800000000000ULL) {
        return "kern";
    }
    if (v >= 0x0000000100000000ULL && v < 0x0000010000000000ULL) {
        return "gpu";
    }
    if (v < 0x0000000000100000ULL) {
        return "low";
    }
    return "other";
}

inline void snapshotComputeUQ(void* self, uint32_t seq) {
    const uintptr_t ch    = reinterpret_cast<uintptr_t>(self);
    const void* chHwIf    = self != nullptr ? memberAt<void*>(self, 0x20U) : nullptr;
    if (gApuHwInterface == nullptr || chHwIf != gApuHwInterface) {
        return;
    }
    const uintptr_t queue = memberAt<uintptr_t>(self, 0x140U); // AMDPM4HWChannel::attachUserQueue
    const uintptr_t cType = memberAt<uint32_t>(self, 0x14U);
    const uintptr_t cIdx  = memberAt<uint32_t>(self, 0x18U);
    const uintptr_t w     = memberAt<uint32_t>(self, 0x84U);
    const uintptr_t r     = memberAt<uint32_t>(self, 0x80U);

    if (queue == 0U) {
        SYSLOG("TurboAPU", "DcnDisplayX5000: computeUQ#%u no queue (ch=0x%llX t=%llu i=%llu w=0x%llX r=0x%llX)",
               seq, static_cast<unsigned long long>(ch), static_cast<unsigned long long>(cType),
               static_cast<unsigned long long>(cIdx), static_cast<unsigned long long>(w),
               static_cast<unsigned long long>(r));
        return;
    }

    void* q = reinterpret_cast<void*>(queue);
    const uintptr_t q78  = memberAt<uintptr_t>(q, 0x78U);
    const uintptr_t qD0  = memberAt<uintptr_t>(q, 0xD0U);
    const uintptr_t qD8  = memberAt<uintptr_t>(q, 0xD8U);
    // Raw slot values, loaded but never dereferenced. The 12:25 panic proved a slot can hold a
    // GMC-aperture address (CR2 = 0x0401000008) while the driver still considers the queue live,
    // so these are reported with their address space instead of being followed.
    const uint64_t slotD0  = uqRead64(reinterpret_cast<uintptr_t>(q) + 0xD0U);
    const uint64_t slot100 = uqRead64(reinterpret_cast<uintptr_t>(q) + 0x100U);
    const uint64_t slot108 = uqRead64(reinterpret_cast<uintptr_t>(q) + 0x108U);
    const uint64_t slot110 = uqRead64(reinterpret_cast<uintptr_t>(q) + 0x110U);

    const uint64_t c0  = uqRead64(q78);
    const uint64_t c10 = uqRead64(q78 + 0x10U);
    const uint64_t db  = uqRead64(qD0);

    // getUQResourcesInfo copies [q+0xD8]+{0x10,0x18,0x20,0x28} into info[0..3]; initUserQueueMQD
    // bzeroes and fills the MQD through info[0], so that — not [q+0x78]+[q+0xB8] — is the MQD page.
    const uint64_t i0 = uqRead64(qD8 + 0x10U);
    const uint64_t i1 = uqRead64(qD8 + 0x18U);
    const uint64_t i2 = uqRead64(qD8 + 0x20U);
    const uint64_t i3 = uqRead64(qD8 + 0x28U);
    const uint64_t m0 = (i0 >= 0x10000ULL && i0 <= 0xFFFFFFF000000000ULL) ? uqRead64(i0) : 0U;

    // MQD UQ-enable fields. The queue header (m0 == 0xC0310800) only proves the MQD exists; these
    // are the fields `AMDGFX9PM4Engine::fillMQDTable` writes ONLY when the engine's CWSR switch
    // (`[engine+0x320]`) is on. If the MEC never takes a packet while `0x2B4` and `0x2AC` read
    // back as zero, the MQD was programmed as a plain kernel queue, not a user queue — which is
    // exactly the failure shape "doorbell written, nothing consumed".
    const uint64_t m2AC = uqRead64(i0 + 0x2ACU);
    const uint64_t m2B4 = uqRead64(i0 + 0x2B4U);
    const uint32_t m213 = uqRead32(i0 + 0x213U);
    const uint64_t m2B8 = uqRead64(i0 + 0x2B8U);
    const uint64_t m2C0 = uqRead64(i0 + 0x2C0U);
    const uint64_t m2C4 = uqRead64(i0 + 0x2C4U);

    const uintptr_t mgr = reinterpret_cast<uintptr_t>(gUqManager);
    const uint32_t listIdx = uqRead32(mgr + 0x4E8U) & 1U;
    const uintptr_t listOff = static_cast<uintptr_t>(listIdx) * 0x20U;
    const uint64_t activeDesc = uqRead64(mgr + 0x4A8U + listOff);
    const uint32_t activeSize = uqRead32(mgr + 0x4B0U + listOff);
    const uint64_t activeGpu = uqRead64(mgr + 0x4B8U + listOff);
    const uint32_t activeCount = uqRead32(mgr + 0x4C0U + listOff);
    const uint64_t activeDescGpu = uqAddressValid(static_cast<uintptr_t>(activeDesc))
                                       ? uqRead64(static_cast<uintptr_t>(activeDesc) + 0x10U)
                                       : 0U;

    // Short lines on purpose: os_log splits or drops long messages, which is why the previous
    // single ~600 character snapshot never reached the tracev3 stream even though the short
    // computeSubmit line did.
    const uint32_t n = __atomic_fetch_add(&gComputeUQSnapshotCount, 1U, __ATOMIC_RELAXED);
    if (n < 4U) {
        SYSLOG("TurboAPU", "DcnDisplayX5000: computeUQ#%u ch=0x%llX q=0x%llX w=0x%llX r=0x%llX", seq,
               static_cast<unsigned long long>(ch), static_cast<unsigned long long>(queue),
               static_cast<unsigned long long>(w), static_cast<unsigned long long>(r));
        SYSLOG("TurboAPU",
               "DcnDisplayX5000: computeUQ#%u ctx=0x%llX c0=0x%llX c10=0x%llX db=0x%llX mqd=0x%llX m0=0x%llX", seq,
               static_cast<unsigned long long>(q78), static_cast<unsigned long long>(c0),
               static_cast<unsigned long long>(c10), static_cast<unsigned long long>(db),
               static_cast<unsigned long long>(i0), static_cast<unsigned long long>(m0));
        SYSLOG("TurboAPU",
               "DcnDisplayX5000: computeUQ#%u res i0=0x%llX i1=0x%llX i2=0x%llX i3=0x%llX",
               seq, static_cast<unsigned long long>(i0), static_cast<unsigned long long>(i1),
               static_cast<unsigned long long>(i2), static_cast<unsigned long long>(i3));
        SYSLOG("TurboAPU",
               "DcnDisplayX5000: computeUQ#%u list idx=%u desc=0x%llX size=0x%X gpuAddr=0x%llX cnt=%u descGpu=0x%llX",
               seq, listIdx, static_cast<unsigned long long>(activeDesc), activeSize,
               static_cast<unsigned long long>(activeGpu), activeCount,
               static_cast<unsigned long long>(activeDescGpu));
        // Split over two short lines: os_log drops very long messages (see the note above).
        SYSLOG("TurboAPU", "DcnDisplayX5000: computeUQ#%u uq 2ac=0x%llX 2b4=0x%llX 213=0x%X", seq,
               static_cast<unsigned long long>(m2AC), static_cast<unsigned long long>(m2B4), m213);
        SYSLOG("TurboAPU", "DcnDisplayX5000: computeUQ#%u uq 2b8=0x%llX 2c0=0x%llX 2c4=0x%llX", seq,
               static_cast<unsigned long long>(m2B8), static_cast<unsigned long long>(m2C0),
               static_cast<unsigned long long>(m2C4));
        // Slots as values plus their address space. "gpu" here means the driver writes a doorbell
        // to a GMC address MEC never polls, which would be indistinguishable from "MEC ignores
        // the queue" in every multi-submission sample.
        SYSLOG("TurboAPU", "DcnDisplayX5000: computeUQ#%u slot d0=%s 100=%s 108=%s 110=%s", seq,
               classifyAddressSpace(slotD0), classifyAddressSpace(slot100), classifyAddressSpace(slot108),
               classifyAddressSpace(slot110));
        SYSLOG("TurboAPU", "DcnDisplayX5000: computeUQ#%u slotraw d0=0x%llX 100=0x%llX 108=0x%llX 110=0x%llX", seq,
               static_cast<unsigned long long>(slotD0), static_cast<unsigned long long>(slot100),
               static_cast<unsigned long long>(slot108), static_cast<unsigned long long>(slot110));
        snapshotUqManager("submit", seq);
    }

    // Panic only on the first submission: it is the only sample guaranteed to be pre-reset, and
    // the payload is the only transport that is not subject to os_log truncation.
    if (!Config::current().dumpPowerUpState || seq != 0U) {
        return;
    }

    // The queue side of the pipeline (MQD programming, doorbell write, ring base) has already
    // been proven correct; what is unresolved is the MEC run-list scheduler. Put that state in
    // the panic payload, which is the only transport that is not subject to os_log truncation.
    const uint32_t  uProc  = uqRead32(mgr + 0x474U);
    const uint64_t  uHead  = uqRead64(mgr + 0x478U);
    const uint64_t  uCur   = uqRead64(mgr + 0x4F8U);
    const uint32_t  uIdx   = uqRead32(mgr + 0x4E8U);
    const uint8_t   uRun   = uqRead8(mgr + 0x4EEU) & 1U;
    const uint8_t   uUpd   = uqRead8(mgr + 0x4EFU) & 1U;
    const uint32_t  uMax   = uqRead32(mgr + 0x4F4U);
    const uint64_t  uR0D   = uqRead64(mgr + 0x4A8U);
    const uint32_t  uR0S   = uqRead32(mgr + 0x4B0U);
    const uint64_t  uR0G   = uqRead64(mgr + 0x4B8U);
    const uint32_t  uR0C   = uqRead32(mgr + 0x4C0U);
    const uint64_t  uR1D   = uqRead64(mgr + 0x4C8U);
    const uint32_t  uR1S   = uqRead32(mgr + 0x4D0U);
    const uint64_t  uR1G   = uqRead64(mgr + 0x4D8U);
    const uint32_t  uR1C   = uqRead32(mgr + 0x4E0U);
    const uint64_t  uCs    = uqRead64(mgr + 0x490U);
    const uint64_t  uHw    = uqRead64(mgr + 0x4A0U);
    const uint64_t  uT510  = uqRead64(mgr + 0x510U);
    const uint64_t  uT518  = uqRead64(mgr + 0x518U);
    const uint64_t  uT520  = uqRead64(mgr + 0x520U);
    const uint64_t  uS530  = uqRead64(mgr + 0x530U);
    const uint32_t  uS528  = uqRead32(mgr + 0x528U);
    const uint32_t  uS52C  = uqRead32(mgr + 0x52CU);
    const uint16_t  uSetRes = uqRead16(mgr + 0x4ECU);

    PANIC("TurboAPU",
          "computeUQ#%u ch=0x%llX t=%llu i=%llu q=0x%llX w=0x%llX r=0x%llX c0=0x%llX c10=0x%llX db=0x%llX m0=0x%llX "
          "| UQM mgr=0x%llX proc32=%u head=0x%llX cur=0x%llX idx32=%u run8=%u upd8=%u max32=%u setres16=%u "
          "| active idx=%u desc=0x%llX size32=0x%X managerValue=0x%llX descGpu=0x%llX count32=%u "
          "| r0 d=0x%llX s32=0x%X managerValue=0x%llX c32=%u "
          "| r1 d=0x%llX s32=0x%X managerValue=0x%llX c32=%u "
          "| cs=0x%llX hw=0x%llX t510=0x%llX t518=0x%llX t520=0x%llX s530=0x%llX s528_32=%u s52c_32=%u",
          seq, static_cast<unsigned long long>(ch), static_cast<unsigned long long>(cType),
          static_cast<unsigned long long>(cIdx), static_cast<unsigned long long>(queue),
          static_cast<unsigned long long>(w), static_cast<unsigned long long>(r),
          static_cast<unsigned long long>(c0), static_cast<unsigned long long>(c10),
          static_cast<unsigned long long>(db), static_cast<unsigned long long>(m0),
          static_cast<unsigned long long>(mgr), uProc, static_cast<unsigned long long>(uHead),
          static_cast<unsigned long long>(uCur), uIdx, static_cast<unsigned int>(uRun),
          static_cast<unsigned int>(uUpd), uMax, static_cast<unsigned int>(uSetRes),
          listIdx, static_cast<unsigned long long>(activeDesc), activeSize,
          static_cast<unsigned long long>(activeGpu), static_cast<unsigned long long>(activeDescGpu), activeCount,
          static_cast<unsigned long long>(uR0D), uR0S, static_cast<unsigned long long>(uR0G), uR0C,
          static_cast<unsigned long long>(uR1D), uR1S, static_cast<unsigned long long>(uR1G), uR1C,
          static_cast<unsigned long long>(uCs), static_cast<unsigned long long>(uHw),
          static_cast<unsigned long long>(uT510), static_cast<unsigned long long>(uT518),
          static_cast<unsigned long long>(uT520), static_cast<unsigned long long>(uS530), uS528, uS52C);
}

inline bool isApuDisplay(void* self) {
    return self != nullptr && (self == gApuDisplayObj || gApuDisplayObj == nullptr);
}

inline void initPipeRegTable(DcnVersion dcn) {
    gDcnVersion = dcn;
    constexpr uint32_t kDcnBase2 = 0x34C0U;
    constexpr uint32_t kOtgStride = 0x80U;
    const uint32_t hubpStride     = (dcn == DcnVersion::Dcn21) ? 0xDCU : 0xC4U;
    const uint32_t vpStartOff     = (dcn == DcnVersion::Dcn21) ? 0x5E9U : 0x55CU;
    const uint32_t vpDimOff       = (dcn == DcnVersion::Dcn21) ? 0x5EAU : 0x55DU;
    for (uint32_t i = 0; i < kMaxDcnPipes; ++i) {
        gPipeRegs[i].hubpPriViewportStart     = kDcnBase2 + vpStartOff + hubpStride * i;
        gPipeRegs[i].hubpPriViewportDimension = kDcnBase2 + vpDimOff + hubpStride * i;
        gPipeRegs[i].otgControl               = kDcnBase2 + 0x1B41U + kOtgStride * i;
        gPipeRegs[i].otgInterlaceControl      = kDcnBase2 + 0x1B44U + kOtgStride * i;
    }
}

inline uint32_t getPreferredSwizzleMode2(void* alignMgr, const DcnAddr2ComputeSurfInfoIn* infoIn) {
    void* addrlib = memberAt<void*>(alignMgr, 0x18U);
    if (addrlib == nullptr) {
        return 0U;
    }
    DcnAddr2PrefSurfOut out {};
    if (gAddr2GetPref50 != nullptr) {
        DcnAddr2PrefSurfIn50 in {};
        in.flags              = infoIn->flags;
        in.resourceType       = infoIn->resourceType;
        in.format             = infoIn->format;
        in.bpp                = infoIn->bpp;
        in.width              = infoIn->width;
        in.height             = infoIn->height;
        in.numSlices          = infoIn->numSlices;
        in.numSamples         = infoIn->numSamples;
        in.forbiddenBlock.var = 1U;
        if (gAddr2GetPref50(addrlib, &in, &out) == 0U) {
            return out.swizzleMode;
        }
    }
    if (gAddr2GetPref44 != nullptr) {
        out = {};
        DcnAddr2PrefSurfIn44 in {};
        in.flags              = infoIn->flags;
        in.resourceType       = infoIn->resourceType;
        in.format             = infoIn->format;
        in.bpp                = infoIn->bpp;
        in.width              = infoIn->width;
        in.height             = infoIn->height;
        in.numSlices          = infoIn->numSlices;
        in.numSamples         = infoIn->numSamples;
        in.forbiddenBlock.var = 1U;
        if (gAddr2GetPref44(addrlib, &in, &out) == 0U) {
            return out.swizzleMode;
        }
    }
    return 0U;
}

inline IOReturn callGetSurfaceInfo2(void* alignMgr, DcnAddr2ComputeSurfInfoIn* in, DcnAddr2ComputeSurfInfoOut* out) {
    void* vtable = memberAt<void*>(alignMgr, 0U);
    return memberAt<IOReturn (*)(void*, DcnAddr2ComputeSurfInfoIn*, DcnAddr2ComputeSurfInfoOut*)>(vtable, 0x130U)(
        alignMgr, in, out);
}

/**
 * @brief Computes Addr2 surface geometry with automatic SW_LINEAR fallback.
 *
 * @param[in]     alignMgr AMDHWAlignManager instance.
 * @param[in,out] in       Surface request; swizzleMode is updated to SW_LINEAR (0) if fallback runs.
 * @param[out]    out      Computed pitch, height, and alignment parameters.
 *
 * @return kIOReturnSuccess on success, or the Addr2 error status if fallback also fails.
 */
inline IOReturn callGetSurfaceInfo2WithLinearFallback(void* alignMgr, DcnAddr2ComputeSurfInfoIn& in,
                                                      DcnAddr2ComputeSurfInfoOut& out) {
    constexpr uint32_t kAddr2SwizzleLinear = 0U;
    IOReturn ret                           = callGetSurfaceInfo2(alignMgr, &in, &out);
    if (ret != kIOReturnSuccess && in.swizzleMode != kAddr2SwizzleLinear) {
        out            = {};
        in.swizzleMode = kAddr2SwizzleLinear;
        ret            = callGetSurfaceInfo2(alignMgr, &in, &out);
    }
    return ret;
}

inline uint32_t callGetAddrFormat(void* alignMgr, DcnPixelMode mode) {
    void* vtable = memberAt<void*>(alignMgr, 0U);
    return memberAt<uint32_t (*)(void*, DcnPixelMode)>(vtable, 0x1C8U)(alignMgr, mode);
}

inline void* getHwInterfaceFromDisplay(void* display) {
    return memberAt<void*>(display, 0x18U);
}

inline void* getAlignManagerFromDisplay(void* display) {
    void* hwIf = getHwInterfaceFromDisplay(display);
    if (hwIf == nullptr) {
        return nullptr;
    }
    void* vt = memberAt<void*>(hwIf, 0U);
    // IAMDHWInterface::getHWAlignManager() slot
    return memberAt<void* (*)(void*)>(vt, 0x300U)(hwIf);
}

inline uint64_t getVisibleVramSizeFromDisplay(void* display) {
    void* hwIf = getHwInterfaceFromDisplay(display);
    if (hwIf == nullptr) {
        return 0ULL;
    }
    void* vt    = memberAt<void*>(hwIf, 0U);
    void* hwMem = memberAt<void* (*)(void*)>(vt, 0x2D8U)(hwIf);
    if (hwMem == nullptr) {
        return 0ULL;
    }
    void* memVt = memberAt<void*>(hwMem, 0U);
    return memberAt<uint64_t (*)(void*)>(memVt, 0x1D8U)(hwMem);
}

inline void wrapAlignGetSurfaceInfo(void* self, DcnSurfaceInfoStruct* pStruct) {
    if (pStruct == nullptr || self == nullptr) {
        return;
    }
    if (pStruct->version != 1U || pStruct->revision != 0U || pStruct->sizeOf != sizeof(DcnSurfaceInfoStruct)) {
        return;
    }
    pStruct->outWidth      = 0U;
    pStruct->outHeight     = 0U;
    pStruct->outTilingMode = 0U;

    DcnAddr2ComputeSurfInfoIn in {};
    in.width         = pStruct->inWidth;
    in.height        = pStruct->inHeight;
    in.bpp           = static_cast<uint32_t>(pStruct->bytesPerPixel) * 8U;
    in.resourceType  = 1U;
    in.numSamples    = 1U;
    in.numSlices     = 1U;
    in.flags.display = 1U;
    in.swizzleMode   = getPreferredSwizzleMode2(self, &in);

    DcnAddr2ComputeSurfInfoOut out {};
    const IOReturn surfRet = callGetSurfaceInfo2WithLinearFallback(self, in, out);
    if (surfRet == kIOReturnSuccess && out.pitch <= UINT16_MAX && out.height <= UINT16_MAX) {
        pStruct->outWidth      = static_cast<uint16_t>(out.pitch);
        pStruct->outHeight     = static_cast<uint16_t>(out.height);
        pStruct->outTilingMode = in.swizzleMode;
    }
}

inline bool wrapGfx9DisplayInit(void* self, void* hwInterface, void* fbParams) {
    if (gApuHwInterface != nullptr && hwInterface != gApuHwInterface) {
        if (gOrgGfx9DisplayInit != 0) {
            return reinterpret_cast<bool (*)(void*, void*, void*)>(gOrgGfx9DisplayInit)(self, hwInterface, fbParams);
        }
        return false;
    }

    gApuDisplayObj = self;
    bool ok        = false;
    if (gOrgHwDisplayInit != 0) {
        ok = reinterpret_cast<bool (*)(void*, void*, void*)>(gOrgHwDisplayInit)(self, hwInterface, fbParams);
    } else if (gOrgGfx9DisplayInit != 0) {
        ok = reinterpret_cast<bool (*)(void*, void*, void*)>(gOrgGfx9DisplayInit)(self, hwInterface, fbParams);
    }
    if (ok && self != nullptr) {
        memberAt<bool>(self, 0x518U) = true; // isDCN
    }
    DBGLOG("TurboAPU", "DcnDisplayX5000: init(self=%p, hwIf=%p) -> %d (dcn=%d)",
           self, hwInterface, ok ? 1 : 0, static_cast<int>(gDcnVersion));
    return ok;
}

inline void wrapDceInitRegs(void* self) {
    if (!isApuDisplay(self) && gOrgDceInitRegs != 0) {
        reinterpret_cast<void (*)(void*)>(gOrgDceInitRegs)(self);
    }
}

inline void wrapDceRestoreRegs(void* self, uint32_t a, uint64_t b) {
    if (!isApuDisplay(self) && gOrgDceRestoreRegs != 0) {
        reinterpret_cast<void (*)(void*, uint32_t, uint64_t)>(gOrgDceRestoreRegs)(self, a, b);
    }
}

inline uint32_t wrapWriteWaitForVLine(void* self, uint32_t* buf, uint32_t a, int32_t& b, int32_t& c, bool d, bool e) {
    if (!isApuDisplay(self) && gOrgWriteWaitForVLine != 0) {
        return reinterpret_cast<uint32_t (*)(void*, uint32_t*, uint32_t, int32_t&, int32_t&, bool, bool)>(
            gOrgWriteWaitForVLine)(self, buf, a, b, c, d, e);
    }
    return 0U;
}

inline DcnPixelMode wrapGetPixelMode(void* self, DcnCrtDepth depth, DcnCrtFormat format) {
    if (!isApuDisplay(self) && gOrgGetPixelMode != 0) {
        return reinterpret_cast<DcnPixelMode (*)(void*, DcnCrtDepth, DcnCrtFormat)>(gOrgGetPixelMode)(self, depth,
                                                                                                      format);
    }
    if (depth == DcnCrtDepth::Depth8 && format == DcnCrtFormat::Format8) {
        return DcnPixelMode::C8;
    }
    if (depth == DcnCrtDepth::Depth16) {
        if (format == DcnCrtFormat::Format8) {
            return DcnPixelMode::C1_5_5_5;
        }
        if (format == DcnCrtFormat::Format10) {
            return DcnPixelMode::C5_6_5;
        }
        if (format == DcnCrtFormat::Format12) {
            return DcnPixelMode::C4_4_4_4;
        }
    }
    if (depth == DcnCrtDepth::Depth32) {
        if (format == DcnCrtFormat::Format8) {
            return DcnPixelMode::C8_8_8_8;
        }
        if (format == DcnCrtFormat::Format10) {
            return DcnPixelMode::C2_10_10_10;
        }
    }
    if (depth == DcnCrtDepth::Depth64 && format == DcnCrtFormat::Format8) {
        return DcnPixelMode::C16_16_16_16;
    }
    return DcnPixelMode::HwDefined;
}

inline DcnAtiFormat wrapGetPixelFormat(void* self, DcnPixelMode mode) {
    if (!isApuDisplay(self) && gOrgGetPixelFormat != 0) {
        return reinterpret_cast<DcnAtiFormat (*)(void*, DcnPixelMode)>(gOrgGetPixelFormat)(self, mode);
    }
    switch (mode) {
        case DcnPixelMode::C8_8_8_8:
            return DcnAtiFormat::BGRA8;
        case DcnPixelMode::C2_10_10_10:
            return DcnAtiFormat::ARGB2101010;
        case DcnPixelMode::C16_16_16_16:
            return DcnAtiFormat::RGBA16F;
        case DcnPixelMode::C5_6_5:
        case DcnPixelMode::C1_5_5_5:
            return DcnAtiFormat::ARGB1555;
        case DcnPixelMode::C8:
        default:
            return DcnAtiFormat::Luminance8;
    }
}

inline bool wrapWriteFlipParameters(void* self, DcnPipeFlip* flip, uint32_t fbIndex, uint64_t offsetLeft,
                                    uint64_t offsetRight, DcnSwapInterval swapInterval, uint32_t pitch,
                                    const DcnTilingInfo* tileInfo, DcnAtiFormat atiFormat, uint32_t pixelBytes,
                                    DcnRotationAngle* hwRotation, DcnPipeFlip* savedFlip) {
    if (!isApuDisplay(self) && gOrgWriteFlipParameters != 0) {
        return reinterpret_cast<bool (*)(void*, DcnPipeFlip*, uint32_t, uint64_t, uint64_t, DcnSwapInterval, uint32_t,
                                         const DcnTilingInfo*, DcnAtiFormat, uint32_t, DcnRotationAngle*, DcnPipeFlip*)>(
            gOrgWriteFlipParameters)(self, flip, fbIndex, offsetLeft, offsetRight, swapInterval, pitch, tileInfo,
                                     atiFormat, pixelBytes, hwRotation, savedFlip);
    }
    if (fbIndex >= kMaxDcnPipes) {
        return false;
    }

    DcnFlipParam next {};
    switch (atiFormat) {
        case DcnAtiFormat::RGB565:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::RGB565;
            break;
        case DcnAtiFormat::BGR565:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::BGR565;
            break;
        case DcnAtiFormat::ARGB1555:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::ARGB1555;
            break;
        case DcnAtiFormat::ABGR1555:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::ABGR1555;
            break;
        case DcnAtiFormat::BGRA8:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::ARGB8888;
            break;
        case DcnAtiFormat::RGBA8:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::ABGRA8888;
            break;
        case DcnAtiFormat::RGBA16F:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::ABGR16161616F;
            break;
        case DcnAtiFormat::BGRA16:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::ARGB16161616;
            break;
        case DcnAtiFormat::ABGR2101010:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::ABGR2101010;
            break;
        case DcnAtiFormat::ARGB2101010:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::ARGB2101010;
            break;
        case DcnAtiFormat::RGBA1010102:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::RGBA1010102;
            break;
        case DcnAtiFormat::BGRA1010102:
            next.dcn.surfaceFormat = DcnSurfacePixelFormat::BGRA1010102;
            break;
        default:
            return false;
    }

    const auto& prev = gSavedFlipParam[fbIndex];
    if (hwRotation == nullptr || *hwRotation == DcnRotationAngle::Undefined) {
        next.dcn.surfaceRotation = prev.dcn.surfaceRotation;
    } else if (*hwRotation <= DcnRotationAngle::Deg270) {
        next.dcn.surfaceRotation = *hwRotation;
    } else {
        return false;
    }

    if (swapInterval == DcnSwapInterval::Immediate) {
        next.dcn.flipType = DcnSurfaceFlipType::Immediate;
    } else if (swapInterval == DcnSwapInterval::VSync) {
        next.dcn.flipType = DcnSurfaceFlipType::VSync;
    } else {
        next.dcn.flipType = DcnSurfaceFlipType::HSync;
    }

    if (tileInfo == nullptr) {
        next.dcn.surfaceFormat     = prev.dcn.surfaceFormat;
        next.dcn.surfaceRotation   = prev.dcn.surfaceRotation;
        next.dcn.tilingParams.dcn2 = prev.dcn.tilingParams.dcn2;
    } else {
        const uint32_t addrCfg     = Controller::singleton().pci().readReg32(0x2000U + 0x063EU); // GB_ADDR_CONFIG
        const uint32_t maxFragsEnc = (addrCfg >> 6U) & 0x3U;
        next.dcn.tilingParams.dcn2.numPipes         = 1U << (addrCfg & 0x7U);
        next.dcn.tilingParams.dcn2.pipeInter        = (addrCfg >> 3U) & 0x7U;
        next.dcn.tilingParams.dcn2.numBanks         = 0U;
        next.dcn.tilingParams.dcn2.numShaderEngines = 0U;
        next.dcn.tilingParams.dcn2.maxFrags         = 1U << maxFragsEnc;
        next.dcn.tilingParams.dcn2.numRbPerSe       = 0U;
        next.dcn.tilingParams.dcn2.swizzleMode      = tileInfo->tilingConfig & 0x1FU;
    }

    next.dcn.surfacePitch = pitch;
    next.dcn.surfaceAddr  = offsetLeft;

    if (savedFlip != nullptr && swapInterval != DcnSwapInterval::VSync) {
        if (savedFlip->flipParam.dcn.surfaceFormat != next.dcn.surfaceFormat ||
            savedFlip->flipParam.dcn.surfaceRotation != next.dcn.surfaceRotation ||
            savedFlip->flipParam.dcn.surfacePitch != next.dcn.surfacePitch ||
            memcmp(&savedFlip->flipParam.dcn.tilingParams.dcn2, &next.dcn.tilingParams.dcn2,
                   sizeof(DcnTilingParams2)) != 0) {
            return false;
        }
    }

    gSavedFlipParam[fbIndex] = next;
    if (flip != nullptr) {
        flip->flipParam = next;
    }
    if (savedFlip != nullptr) {
        savedFlip->flipParam = next;
    }
    if (__atomic_fetch_add(&gWriteFlipLogCount, 1U, __ATOMIC_RELAXED) < 4U ||
        ((offsetLeft != 0ULL || next.dcn.tilingParams.dcn2.swizzleMode != 0U) &&
         __atomic_fetch_add(&gWriteFlipTiledLogCount, 1U, __ATOMIC_RELAXED) < 4U)) {
        SYSLOG("TurboAPU", "DcnDisplayX5000: writeFlip fb=%u ati=%u fmt=%u pitch=%u addr=0x%llX sw=%u pipes=%u",
               fbIndex, static_cast<uint32_t>(atiFormat), static_cast<uint32_t>(next.dcn.surfaceFormat), pitch,
               offsetLeft, next.dcn.tilingParams.dcn2.swizzleMode, next.dcn.tilingParams.dcn2.numPipes);
    }
    return true;
}

inline void wrapGetViewportInfo(void* self, uint32_t fbIndex, uint32_t* yStart, uint32_t* height) {
    if (!isApuDisplay(self) && gOrgGetViewportInfo != 0) {
        reinterpret_cast<void (*)(void*, uint32_t, uint32_t*, uint32_t*)>(gOrgGetViewportInfo)(self, fbIndex, yStart,
                                                                                               height);
        return;
    }
    if (fbIndex >= kMaxDcnPipes) {
        return;
    }
    const auto& pci = Controller::singleton().pci();
    if (yStart != nullptr) {
        *yStart = (pci.readReg32(gPipeRegs[fbIndex].hubpPriViewportStart) >> 16U) & 0x3FFFU;
    }
    if (height != nullptr) {
        *height = (pci.readReg32(gPipeRegs[fbIndex].hubpPriViewportDimension) >> 16U) & 0x3FFFU;
    }
}

inline bool wrapIsCtrlEnabled(void* self, uint32_t fbIndex) {
    if (!isApuDisplay(self) && gOrgIsCtrlEnabled != 0) {
        return reinterpret_cast<bool (*)(void*, uint32_t)>(gOrgIsCtrlEnabled)(self, fbIndex);
    }
    if (fbIndex >= kMaxDcnPipes) {
        return false;
    }
    return (Controller::singleton().pci().readReg32(gPipeRegs[fbIndex].otgControl) & 1U) != 0U;
}

inline bool wrapIsInterlaceEnabled(void* self, uint32_t fbIndex) {
    if (!isApuDisplay(self) && gOrgIsInterlaceEnabled != 0) {
        return reinterpret_cast<bool (*)(void*, uint32_t)>(gOrgIsInterlaceEnabled)(self, fbIndex);
    }
    if (fbIndex >= kMaxDcnPipes) {
        return false;
    }
    return (Controller::singleton().pci().readReg32(gPipeRegs[fbIndex].otgInterlaceControl) & 1U) != 0U;
}

inline DcnFlipOption wrapGetFlipOption(void* self) {
    if (isApuDisplay(self)) {
        return DcnFlipOption::Dcn2;
    }
    if (gOrgGetFlipOption != 0) {
        return reinterpret_cast<DcnFlipOption (*)(void*)>(gOrgGetFlipOption)(self);
    }
    return DcnFlipOption::Registers;
}

inline bool wrapGetDisplayInfo(void* self, uint32_t fbIndex, bool isCrtEnabled, bool ignoreCrtOffsetCheck,
                               IOFramebuffer* fb, DcnFramebufferInfo* fbInfo) {
    if (!isApuDisplay(self) && gOrgGfx9GetDisplayInfo != 0) {
        return reinterpret_cast<bool (*)(void*, uint32_t, bool, bool, IOFramebuffer*, DcnFramebufferInfo*)>(
            gOrgGfx9GetDisplayInfo)(self, fbIndex, isCrtEnabled, ignoreCrtOffsetCheck, fb, fbInfo);
    }
    const uint32_t suppCount = memberAt<uint32_t>(self, 0x58U);
    if (fb == nullptr || fbInfo == nullptr || fbIndex >= suppCount || fbIndex >= kMaxHwPipes) {
        return false;
    }

    fbInfo->crtOffset = 0ULL;
    fbInfo->size      = 0U;
    fbInfo->crtSize   = 0U;
    fbInfo->pitch     = 0U;
    fbInfo->width     = 0U;
    fbInfo->height    = 0U;

    auto* states         = memberAt<DcnDisplayState*>(self, 0x40U);
    auto& state          = states[fbIndex];
    state.framebuffer    = fb;
    constexpr uint32_t kClearMask = kStatusEnabled | kStatusAccelBacked | kStatusIofbFlipEnabled |
                                    kStatusWsaaSupported | kStatusDptSupported;
    state.status = (state.status & ~kClearMask) | (isCrtEnabled ? kStatusEnabled : 0U) | kStatusIofbFlipEnabled;

    uintptr_t wsaa = ~0ULL;
    if (fb->getAttribute('wsaa', &wsaa) == kIOReturnSuccess) {
        memberAt<uint32_t[kMaxHwPipes]>(self, 0x570U)[fbIndex] = static_cast<uint32_t>(wsaa);
        state.status |= kStatusWsaaSupported;
    }

    uintptr_t dpt      = 0U;
    const auto dptRet  = fb->getAttribute('amtr', &dpt);
    if (dptRet == kIOReturnSuccess || dptRet == kIOReturnNotReady) {
        state.status |= kStatusDptSupported;
    }

    if (const auto* crtOffData = OSDynamicCast(OSData, fb->getProperty("ATY,fb_offset")); crtOffData != nullptr) {
        if (const auto* ptr = crtOffData->getBytesNoCopy(); ptr != nullptr) {
            fbInfo->crtOffset = *static_cast<const uint64_t*>(ptr);
        }
    }
    if (const auto* crtSzData = OSDynamicCast(OSData, fb->getProperty("ATY,fb_size")); crtSzData != nullptr) {
        if (const auto* ptr = crtSzData->getBytesNoCopy(); ptr != nullptr) {
            fbInfo->crtSize = *static_cast<const uint32_t*>(ptr);
        }
    }

    auto* aperture = fb->getApertureRange(kIOFBSystemAperture);
    auto* vram     = fb->getVRAMRange();
    fbInfo->isMapped = (aperture != nullptr && vram != nullptr);
    OSSafeReleaseNULL(aperture);
    OSSafeReleaseNULL(vram);

    auto* vpStarts  = memberAt<uint32_t*>(self, 0x68U);
    auto* vpHeights = memberAt<uint32_t*>(self, 0x70U);
    wrapGetViewportInfo(self, fbIndex, &vpStarts[fbIndex], &vpHeights[fbIndex]);

    uintptr_t isOnline = 0U;
    IOReturn onlineRet = fb->getAttributeForConnection(0, kConnectionEnable, &isOnline);
    if (onlineRet != kIOReturnSuccess && fbIndex != 0U) {
        onlineRet = fb->getAttributeForConnection(static_cast<IOIndex>(fbIndex), kConnectionEnable, &isOnline);
    }
    bool online = (onlineRet == kIOReturnSuccess && isOnline != 0U);
    if (!online && isCrtEnabled && fbIndex == 0U && Backlight::hasEmbeddedPanel()) {
        // Guard primary embedded panel against early-boot eDP link training race without
        // blocking external DP/HDMI hotplug recovery on desktop or headless-FB0 topologies.
        online = true;
    }
    fbInfo->isOnline = online;

    auto* feds = memberAt<DcnFedsParamInfo*>(self, 0x50U);
    feds[fbIndex].crtIndex = 0U;
    feds[fbIndex].scaledW  = 0U;
    feds[fbIndex].scaledH  = 0U;
    feds[fbIndex].srcW     = 0U;
    feds[fbIndex].srcH     = 0U;
    memberAt<uint32_t[kMaxHwPipes]>(self, 0x500U)[fbIndex] = 0U; // scalerFlags

    IODisplayModeID displayMode = 0;
    IOIndex depth               = 0;
    if (fb->getCurrentDisplayMode(&displayMode, &depth) == kIOReturnSuccess) {
        if (fb->getPixelInformation(displayMode, depth, kIOFBSystemAperture, &state.pixelInfo) == kIOReturnSuccess) {
            const uint32_t bppBytes = state.pixelInfo.bitsPerPixel / 8U;
            if (bppBytes != 0U) {
                fbInfo->pitch = state.pixelInfo.bytesPerRow / bppBytes;
            }
            fbInfo->width  = state.pixelInfo.activeWidth;
            fbInfo->height = state.pixelInfo.activeHeight;
        }

        IODisplayModeInformation modeInfo {};
        if (fb->getInformationForDisplayMode(displayMode, &modeInfo) == kIOReturnSuccess &&
            (modeInfo.flags & kDisplayModeAcceleratorBackedFlag) != 0U) {
            state.status |= kStatusAccelBacked;
            feds[fbIndex].crtIndex = 1U;
        }

        IOTimingInformation timingInfo {};
        timingInfo.flags = kIODetailedTimingValid;
        if (fb->getTimingInfoForDisplayMode(displayMode, &timingInfo) == kIOReturnSuccess &&
            (timingInfo.flags & kIODetailedTimingValid) != 0U) {
            memberAt<uint32_t[kMaxHwPipes]>(self, 0x500U)[fbIndex] = timingInfo.detailedInfo.v2.scalerFlags;
            if (feds[fbIndex].crtIndex == 1U) {
                feds[fbIndex].scaledW = timingInfo.detailedInfo.v2.horizontalActive;
                feds[fbIndex].scaledH = timingInfo.detailedInfo.v2.verticalActive;
                feds[fbIndex].srcW    = timingInfo.detailedInfo.v2.horizontalScaled;
                feds[fbIndex].srcH    = timingInfo.detailedInfo.v2.verticalScaled;
            }
            if (fbInfo->isOnline) {
                const uint64_t vTotalMin = timingInfo.detailedInfo.v2.verticalBlanking +
                                           timingInfo.detailedInfo.v2.verticalActive;
                const uint64_t vTotalMax = vTotalMin + timingInfo.detailedInfo.v2.verticalBlankingExtension;
                const uint64_t pclk      = timingInfo.detailedInfo.v2.pixelClock;
                uint64_t hLineTime       = 0ULL;
                if (pclk != 0ULL) {
                    const uint64_t hTotal = timingInfo.detailedInfo.v2.horizontalBlanking +
                                            timingInfo.detailedInfo.v2.horizontalActive;
                    nanoseconds_to_absolutetime(hTotal * 1000000000ULL / pclk, &hLineTime);
                }
                auto& vrr                       = memberAt<DcnVrrTimestampInfo13>(self, 0x520U);
                vrr.lastTransactionTimestamp    = 0ULL;
                vrr.currentFrameStartTimestamp  = 0ULL;
                vrr.lastTransactionStartTime    = 0ULL;
                vrr.currentFrameVTotal          = vTotalMin;
                vrr.horizontalLineTime          = hLineTime;
                vrr.currentFrameTime            = 0ULL;
                vrr.vTotalMin                   = vTotalMin;
                vrr.vTotalMax                   = vTotalMax;
                vrr.transactionOnGlassTime      = 0ULL;
            }
        }
    }

    auto& hwSpec = memberAt<DcnCrtHwSpecificInfo[kMaxHwPipes]>(self, 0x7CU)[fbIndex];
    bool ret     = true;
    const uint64_t visibleVram = getVisibleVramSizeFromDisplay(self);

    if (!isCrtEnabled || (!ignoreCrtOffsetCheck && visibleVram != 0ULL && fbInfo->crtOffset >= visibleVram)) {
        fbInfo->crtOffset = 0ULL;
        fbInfo->size      = 0U;
    } else {
        switch (state.pixelInfo.bitsPerPixel) {
            case 8:
                hwSpec.graphDepth    = DcnCrtDepth::Depth8;
                hwSpec.bytesPerPixel = 1U;
                break;
            case 16:
                hwSpec.graphDepth    = DcnCrtDepth::Depth16;
                hwSpec.bytesPerPixel = 2U;
                break;
            case 32:
                hwSpec.graphDepth    = DcnCrtDepth::Depth32;
                hwSpec.bytesPerPixel = 4U;
                break;
            case 64:
                hwSpec.graphDepth    = DcnCrtDepth::Depth64;
                hwSpec.bytesPerPixel = 8U;
                break;
            default:
                hwSpec.graphDepth    = DcnCrtDepth::Depth32;
                hwSpec.bytesPerPixel = 4U;
                ret                  = false;
                break;
        }
        switch (state.pixelInfo.bitsPerComponent) {
            case 8:
                hwSpec.graphFormat = DcnCrtFormat::Format8;
                break;
            case 10:
                hwSpec.graphFormat = DcnCrtFormat::Format10;
                break;
            case 12:
                hwSpec.graphFormat = DcnCrtFormat::Format12;
                break;
            default:
                hwSpec.graphFormat = DcnCrtFormat::Format8;
                ret                = false;
                break;
        }

        hwSpec.pixelMode    = wrapGetPixelMode(self, hwSpec.graphDepth, hwSpec.graphFormat);
        hwSpec.format       = wrapGetPixelFormat(self, hwSpec.pixelMode);
        hwSpec.isInterlaced = wrapIsInterlaceEnabled(self, fbIndex);
        if (hwSpec.isInterlaced) {
            state.status |= kStatusInterlaced;
        } else {
            state.status &= ~kStatusInterlaced;
        }

        void* alignMgr = getAlignManagerFromDisplay(self);
        auto* surfOuts = memberAt<DcnAddr2ComputeSurfInfoOut[kMaxHwPipes]>(self, 0xE0U);
        if (alignMgr != nullptr) {
            DcnAddr2ComputeSurfInfoIn in {};
            in.width         = fbInfo->width;
            in.height        = fbInfo->height;
            in.bpp           = state.pixelInfo.bitsPerPixel;
            in.resourceType  = 1U;
            in.format        = callGetAddrFormat(alignMgr, hwSpec.pixelMode);
            in.numSamples    = 1U;
            in.numSlices     = 1U;
            in.flags.display = 1U;
            in.swizzleMode   = getPreferredSwizzleMode2(alignMgr, &in);
            const IOReturn surfRet = callGetSurfaceInfo2WithLinearFallback(alignMgr, in, surfOuts[fbIndex]);
            memberAt<uint32_t[kMaxHwPipes]>(self, 0x3E0U)[fbIndex] = in.swizzleMode;
            memberAt<uint32_t[kMaxHwPipes]>(self, 0x410U)[fbIndex] = in.swizzleMode;
            memberAt<uint32_t[kMaxHwPipes]>(self, 0x3F8U)[fbIndex] = in.resourceType;
            if (surfRet == kIOReturnSuccess) {
                fbInfo->size = fbInfo->pitch * surfOuts[fbIndex].height * hwSpec.bytesPerPixel;
            }
        }
        state.status |= kStatusEnabled;
    }

    uint32_t combined = 0U;
    for (uint32_t i = 0; i < suppCount && i < kMaxHwPipes; ++i) {
        combined |= states[i].status;
    }
    memberAt<uint32_t>(self, 0x48U) = combined;
    fbInfo->savedSize               = fbInfo->size;

    if (feds[fbIndex].crtIndex != 0U) {
        void* alignMgr = getAlignManagerFromDisplay(self);
        if (alignMgr != nullptr) {
            DcnAddr2ComputeSurfInfoIn in {};
            in.width         = feds[fbIndex].scaledW;
            in.height        = feds[fbIndex].scaledH;
            in.bpp           = state.pixelInfo.bitsPerPixel;
            in.swizzleMode   = memberAt<uint32_t[kMaxHwPipes]>(self, 0x3E0U)[fbIndex];
            in.resourceType  = memberAt<uint32_t[kMaxHwPipes]>(self, 0x3F8U)[fbIndex];
            in.format        = callGetAddrFormat(alignMgr, hwSpec.pixelMode);
            in.numSamples    = 1U;
            in.numSlices     = 1U;
            in.flags.display = 1U;
            DcnAddr2ComputeSurfInfoOut out {};
            const IOReturn scaledRet = callGetSurfaceInfo2WithLinearFallback(alignMgr, in, out);
            if (scaledRet == kIOReturnSuccess) {
                fbInfo->savedSize = static_cast<uint64_t>(out.height) * out.pitch * hwSpec.bytesPerPixel;
            }
        }
    }

    uint64_t baseAlign = memberAt<DcnAddr2ComputeSurfInfoOut[kMaxHwPipes]>(self, 0xE0U)[fbIndex].baseAlign;
    uint8_t shift      = 0U;
    while (PAGE_SIZE < baseAlign) {
        baseAlign >>= 1U;
        ++shift;
    }
    fbInfo->pageCount = static_cast<uint64_t>(PAGE_SIZE) << shift;
    if (__atomic_fetch_add(&gGetDispLogCount, 1U, __ATOMIC_RELAXED) < 12U) {
        const uint32_t sw = memberAt<uint32_t[kMaxHwPipes]>(self, 0x3E0U)[fbIndex];
        SYSLOG("TurboAPU", "DcnDisplayX5000: getDisplayInfo fb=%u %ux%u pitch=%u sz=0x%X sw=%u st=0x%X ret=%d",
               fbIndex, fbInfo->width, fbInfo->height, fbInfo->pitch, fbInfo->size, sw, state.status, ret ? 1 : 0);
    }
    return ret;
}

/**
 * `AMDGFX9UserQueueManager::addUserQueue` (0x43A155C) wrapper.
 *
 * This is the only place the driver ever sets `[mgr+0x4ef]` (Updated) and arms the hardware
 * scheduler timer:
 *
 *     if (!AMDUserQueueManager::addUserQueue(queue)) return 0;
 *     lock([this+0x500]);
 *     [this+0x4ef] = 1;                    // Updated
 *     [this+0x510]->vt[0x1d0](1);          // hwsTimer->setTimeout(1 ms)
 *     unlock([this+0x500]);
 *
 * `hwsTimerCallback` (0x43A11AC) is the only consumer: it calls
 * `populateRunListBuffer(this, [this+0x4ef] & 1)`, and clears Updated only when that returns
 * true. So the pair (Updated == 1, Running == 0) in a crash report means the timer either never
 * fired or `populateRunListBuffer` bailed out — and `populateRunListBuffer` returns false from
 * exactly one place (0x43A20C8) when the *inactive* run list has no descriptor at
 * `[mgr + 0x4a8 + otherIdx*0x20]`.
 *
 * Capturing `this` here is what lets the submit-time snapshot read the manager at all; nothing
 * else in the pipeline hands out that pointer.
 */
inline uint32_t wrapAddUserQueue(void* self, void* queue) {
    const uint32_t n = __atomic_fetch_add(&gAddQueueLogCount, 1U, __ATOMIC_RELAXED);
    // AMDUserQueueManager::init(hwIf) stores its owner at [+0x10] (verified in 26.7.1
    // disassembly at 0x437A243). This vtable is shared by all X5000 instances, so do not let
    // the APU-only forensic snapshot or the experimental SET_RESOURCES path touch another
    // GPU's UQ manager.
    const uintptr_t mgrAddr = reinterpret_cast<uintptr_t>(self);
    const void* ownerHwIf = self != nullptr ? reinterpret_cast<void*>(uqRead64(mgrAddr + 0x10U)) : nullptr;
    const bool isApuManager = self != nullptr && gApuHwInterface != nullptr && ownerHwIf == gApuHwInterface;
    if (isApuManager) {
        gUqManager = self;
        __atomic_fetch_add(&gApuAddQueueCount, 1U, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&gOtherAddQueueCount, 1U, __ATOMIC_RELAXED);
    }

    // MEC SET_RESOURCES fixup. `setSchedulerResources` is the ONLY writer of `[mgr+0x4ec]`
    // (vmid_mask sent to MEC) and `[mgr+0x4f4]` (per-run-list entry budget =
    // min(popcount(mask), 8)). On this APU `AMDGFX9Hardware::hardwareDidStart()` never ran,
    // leaving setres=0 and [+0x4f4]=0. Calling `hardwareDidStart` directly (with GFXOFF already
    // cleared in wrapRTHardwareDidStart) supplies the exact OS-native `0xF000` VMID mask
    // (VMIDs 12..15, avoiding GFX VMIDs 0..7), `mmSH_MEM_BASES`, and `sh_mem_config` across
    // macOS 13-26 without hardcoded offsets. Falls back to `setSchedulerResources(0xF000, ...)`
    // if `hardwareDidStart` is unavailable.
    if (isApuManager && uqRead16(mgrAddr + 0x4ECU) == 0U &&
        __atomic_exchange_n(&gUqSchedulerFixupDone, 1U, __ATOMIC_ACQ_REL) == 0U) {
        const char* via = "none";
        bool ok         = false;
        if (gOrgGfx9HardwareDidStart != 0 && ownerHwIf != nullptr) {
            reinterpret_cast<void (*)(void*)>(gOrgGfx9HardwareDidStart)(const_cast<void*>(ownerHwIf));
            via = "didStart";
            ok  = (uqRead16(mgrAddr + 0x4ECU) != 0U);
        }
        if (!ok && gSetSchedulerResources != 0) {
            using SetResFn = bool (*)(void*, uint16_t, uint32_t, uint32_t, uint32_t);
            ok             = reinterpret_cast<SetResFn>(gSetSchedulerResources)(
                self, kUqSchedulerQueueMask, 0U, 0U, 0U);
            via = "fallback";
        }
        const uint32_t fixes = __atomic_fetch_add(&gUqSchedulerFixupCount, 1U, __ATOMIC_RELAXED);
        if (fixes < 4U) {
            SYSLOG("TurboAPU",
                   "DcnDisplayX5000: uqm[setres-fix] mgr=%p via=%s ok=%d setres=0x%X budget=%u",
                   self, via, ok ? 1 : 0,
                   uqRead32(reinterpret_cast<uintptr_t>(self) + 0x4ECU) & 0xFFFFU,
                   uqRead32(reinterpret_cast<uintptr_t>(self) + 0x4F4U));
        }
    }

    uint32_t ret = 0U;
    if (gOrgAddUserQueue != 0) {
        ret = reinterpret_cast<uint32_t (*)(void*, void*)>(gOrgAddUserQueue)(self, queue);
    }
    if (n < 8U) {
        SYSLOG("TurboAPU",
               "DcnDisplayX5000: addUserQueue mgr=%p owner=%p apuHwIf=%p ownerKnown=%d isApu=%d q=%p ret=%u",
               self, ownerHwIf, gApuHwInterface, gApuHwInterface != nullptr ? 1 : 0, isApuManager ? 1 : 0,
               queue, ret & 0xFFU);
        if (isApuManager) {
            snapshotUqManager("addUser", n);
        }
    }
    return ret;
}

inline uint32_t wrapComputeSubmitCmd(void* self, void* info) {
    const uint32_t seq = __atomic_fetch_add(&gComputeSubmitLogCount, 1U, __ATOMIC_RELAXED);
    void* hwIf = self != nullptr ? memberAt<void*>(self, 0x20U) : nullptr;
    if (seq < 2U) {
        SYSLOG("TurboAPU", "DcnDisplayX5000: computeSubmit self=%p hwIf=%p notify=%d",
               self, hwIf, gFnNotifyGfxAccess != 0 ? 1 : 0);
    }
    if (gFnNotifyGfxAccess != 0 && hwIf != nullptr) {
        reinterpret_cast<void (*)(void*)>(gFnNotifyGfxAccess)(hwIf);
    }

    // The real submit runs first: it is the call that writes the ring packet and lands
    // AMDUserQueue::updateDoorbell. Only afterwards is the snapshot meaningful.
    uint32_t ret = 0U;
    if (gOrgComputeSubmitCmd != 0) {
        ret = reinterpret_cast<uint32_t (*)(void*, void*)>(gOrgComputeSubmitCmd)(self, info);
    }

    // -tadump: sample the FIRST compute submissions, post-submit. Sampling a later submission
    // lands inside AMDAccelChannel::resetHardwareAndReplay -> replayBuffers (the recovery path
    // that only runs after the watchdog has already declared the channel dead), where the
    // context block has been reset and every wptr slot reads back as zero. That is what made
    // the 00:21 capture report s2=0 while the channel wptr was 2 — post-reset contamination,
    // not a doorbell bug.
    //
    // Four samples on purpose. `addUserQueue` arms the hardware-scheduler timer with a 1 ms
    // timeout, so at the very first submit `Updated`/`procCount` may still be pre-timer and
    // would read as a stall that is really just "one millisecond early". The stable fields
    // (setres / head / descriptors) are the ones that matter at seq 0; the later samples show
    // whether the flip and the run-list population ever happened.
    if (self != nullptr && seq < 4U && gApuHwInterface != nullptr && hwIf == gApuHwInterface) {
        snapshotComputeUQ(self, seq);
    }
    // Deliberately NO multi-submission ring sampling here any more. A later attempt to follow
    // [q+0x108] every N submissions faulted at CR2 = 0x0401000008 (panic error-202612101225):
    // this wrapper is reached from AMDSWScheduler::advance inside AMD's work loop, the slot can
    // hold a GPU-aperture address, and there any not-present page is an immediate panic. The
    // slot VALUES are still reported once by snapshotComputeUQ above, which runs in the first
    // four submissions and never dereferences them.
    return ret;
}

} // namespace DcnDisplayDetail

class DcnDisplayX5000 {
public:
    static void registerApuHwInterface(void* hwInterface) {
        DcnDisplayDetail::gApuHwInterface = hwInterface;
    }

    static void install(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                        const HardwareProfile& profile) {
        using namespace DcnDisplayDetail;
        initPipeRegTable(profile.dcn);

        // 1. Resolve Addr2GetPreferredSurfaceSetting (symbol or 0x44 / 0x50 prologue)
        static constexpr uint8_t kPref44[] = {0x55, 0x48, 0x89, 0xE5, 0xF6, 0x47, 0x34, 0x04, 0x74, 0x0A,
                                              0x83, 0x3E, 0x44, 0x75, 0x12, 0x83, 0x3A, 0x20, 0x75, 0x0D};
        static constexpr uint8_t kPref50[] = {0x55, 0x48, 0x89, 0xE5, 0xF6, 0x47, 0x34, 0x04, 0x74, 0x0A,
                                              0x83, 0x3E, 0x50, 0x75, 0x12, 0x83, 0x3A, 0x20, 0x75, 0x0D};
        static constexpr const char* kPrefSym =
            "__ZNK4Addr2V23Lib31Addr2GetPreferredSurfaceSettingEPK39_ADDR2_GET_PREFERRED_SURF_SETTING_INPUTP40_"
            "ADDR2_GET_PREFERRED_SURF_SETTING_OUTPUT";

        const auto prefSymAddr = patcher.solveSymbol(id, kPrefSym, slide, size);
        patcher.clearError();
        constexpr size_t kAddr2PrefPrologueScanBytes = 32U;
        constexpr uint8_t kAddr2PrefInSize44         = static_cast<uint8_t>(sizeof(DcnAddr2PrefSurfIn44));
        constexpr uint8_t kAddr2PrefInSize50         = static_cast<uint8_t>(sizeof(DcnAddr2PrefSurfIn50));
        static constexpr uint8_t kCmpRsiSize44Pat[]  = {0x83U, 0x3EU, kAddr2PrefInSize44}; // cmp dword [rsi], 0x44
        static constexpr uint8_t kCmpRsiSize50Pat[]  = {0x83U, 0x3EU, kAddr2PrefInSize50}; // cmp dword [rsi], 0x50
        auto findUniqueInImage = [&](const uint8_t* pat, size_t patLen) -> mach_vm_address_t {
            if (slide == 0 || size > (UINT64_MAX - slide) || size < patLen) {
                return 0;
            }
            const auto* base = reinterpret_cast<const uint8_t*>(slide);
            const auto* hit  = PatchUtils::findPattern(base, size, pat, nullptr, patLen);
            if (hit == nullptr) {
                return 0;
            }
            const size_t nextOff = static_cast<size_t>(hit - base) + 1U;
            if (nextOff <= size - patLen &&
                PatchUtils::findPattern(base + nextOff, size - nextOff, pat, nullptr, patLen) != nullptr) {
                return 0;
            }
            return reinterpret_cast<mach_vm_address_t>(hit);
        };
        if (prefSymAddr != 0) {
            bool is44 = false;
            bool is50 = false;
            if (slide != 0 && size <= (UINT64_MAX - slide) && prefSymAddr >= slide &&
                size >= kAddr2PrefPrologueScanBytes && (prefSymAddr - slide) <= (size - kAddr2PrefPrologueScanBytes)) {
                const auto* code = reinterpret_cast<const uint8_t*>(prefSymAddr);
                is44 = PatchUtils::findPattern(code, kAddr2PrefPrologueScanBytes, kCmpRsiSize44Pat, nullptr,
                                               sizeof(kCmpRsiSize44Pat)) != nullptr;
                is50 = PatchUtils::findPattern(code, kAddr2PrefPrologueScanBytes, kCmpRsiSize50Pat, nullptr,
                                               sizeof(kCmpRsiSize50Pat)) != nullptr;
            }
            if (is44 && !is50) {
                gAddr2GetPref44 = reinterpret_cast<decltype(gAddr2GetPref44)>(prefSymAddr);
            } else if (is50 && !is44) {
                gAddr2GetPref50 = reinterpret_cast<decltype(gAddr2GetPref50)>(prefSymAddr);
            } else {
                // Unknown codegen: try 0x50 first, then fall back to 0x44 in getPreferredSwizzleMode2.
                gAddr2GetPref50 = reinterpret_cast<decltype(gAddr2GetPref50)>(prefSymAddr);
                gAddr2GetPref44 = reinterpret_cast<decltype(gAddr2GetPref44)>(prefSymAddr);
            }
        } else if (const auto hit50 = findUniqueInImage(kPref50, sizeof(kPref50)); hit50 != 0) {
            gAddr2GetPref50 = reinterpret_cast<decltype(gAddr2GetPref50)>(hit50);
        } else if (const auto hit44 = findUniqueInImage(kPref44, sizeof(kPref44)); hit44 != 0) {
            gAddr2GetPref44 = reinterpret_cast<decltype(gAddr2GetPref44)>(hit44);
        }

        // 2. Resolve AMDHWDisplay::init
        gOrgHwDisplayInit = patcher.solveSymbol(
            id, "__ZN27AMDRadeonX5000_AMDHWDisplay4initEP30AMDRadeonX5000_IAMDHWInterfaceP14_FB_PARAMETERS", slide,
            size);
        patcher.clearError();

        // 3. Route AMDHWAlignManager2::getSurfaceInfo & AMDGFX9Display / AMDDCEDisplay methods
        mach_vm_address_t unusedAlignOrig = 0;
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN33AMDRadeonX5000_AMDHWAlignManager214getSurfaceInfoEP24_AMD_SURFACE_INFO_STRUCT",
            reinterpret_cast<mach_vm_address_t>(wrapAlignGetSurfaceInfo), unusedAlignOrig, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id,
            "__ZN29AMDRadeonX5000_AMDGFX9Display4initEP30AMDRadeonX5000_IAMDHWInterfaceP14_FB_PARAMETERS",
            reinterpret_cast<mach_vm_address_t>(wrapGfx9DisplayInit), gOrgGfx9DisplayInit, slide, size, false);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN28AMDRadeonX5000_AMDDCEDisplay19initializeRegistersEv",
            reinterpret_cast<mach_vm_address_t>(wrapDceInitRegs), gOrgDceInitRegs, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN28AMDRadeonX5000_AMDDCEDisplay16restoreRegistersEjy",
            reinterpret_cast<mach_vm_address_t>(wrapDceRestoreRegs), gOrgDceRestoreRegs, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN29AMDRadeonX5000_AMDGFX9Display17writeWaitForVLineEPjjRiS1_bb",
            reinterpret_cast<mach_vm_address_t>(wrapWriteWaitForVLine), gOrgWriteWaitForVLine, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN29AMDRadeonX5000_AMDGFX9Display12getPixelModeEjj",
            reinterpret_cast<mach_vm_address_t>(wrapGetPixelMode), gOrgGetPixelMode, slide, size, false);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN29AMDRadeonX5000_AMDGFX9Display14getPixelFormatEh",
            reinterpret_cast<mach_vm_address_t>(wrapGetPixelFormat), gOrgGetPixelFormat, slide, size, false);
        PatchUtils::routeSymbolSafe(
            patcher, id,
            "__ZN29AMDRadeonX5000_AMDGFX9Display19writeFlipParametersEP14_AMD_PIPE_FLIPjyy17_eAMDSwapIntervaljPK15AMD_"
            "TILING_INFOjjPjS1_",
            reinterpret_cast<mach_vm_address_t>(wrapWriteFlipParameters), gOrgWriteFlipParameters, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN29AMDRadeonX5000_AMDGFX9Display34getDisplayModeViewportSpecificInfoEjPjS0_",
            reinterpret_cast<mach_vm_address_t>(wrapGetViewportInfo), gOrgGetViewportInfo, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN28AMDRadeonX5000_AMDDCEDisplay23isDisplayControlEnabledEj",
            reinterpret_cast<mach_vm_address_t>(wrapIsCtrlEnabled), gOrgIsCtrlEnabled, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN28AMDRadeonX5000_AMDDCEDisplay25isDisplayInterlaceEnabledEj",
            reinterpret_cast<mach_vm_address_t>(wrapIsInterlaceEnabled), gOrgIsInterlaceEnabled, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN29AMDRadeonX5000_AMDGFX9Display14getDisplayInfoEjbbPvP17_FRAMEBUFFER_INFO",
            reinterpret_cast<mach_vm_address_t>(wrapGetDisplayInfo), gOrgGfx9GetDisplayInfo, slide, size);
        PatchUtils::routeSymbolSafe(
            patcher, id, "__ZN27AMDRadeonX5000_AMDHWDisplay14getDisplayInfoEjbbPvP17_FRAMEBUFFER_INFO",
            reinterpret_cast<mach_vm_address_t>(wrapGetDisplayInfo), gOrgHwGetDisplayInfo, slide, size);

        // 4. Patch AMDGFX9Display vtable +0x258 (getFlipOption -> Dcn2)
        if (const auto dispVt = patcher.solveSymbol(id, "__ZTV29AMDRadeonX5000_AMDGFX9Display", slide, size);
            dispVt != 0) {
            auto* vt = reinterpret_cast<mach_vm_address_t*>(dispVt);
            if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
                // +0x258 from vtable+0x10 == index 2 + 0x258/8 == 77
                gOrgGetFlipOption = vt[2U + (0x258U / sizeof(mach_vm_address_t))];
                vt[2U + (0x258U / sizeof(mach_vm_address_t))] = reinterpret_cast<mach_vm_address_t>(wrapGetFlipOption);
                MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
            }
        }
        patcher.clearError();

        // 5. Hook AMDGFX9PM4ComputeChannel::submitCommandBuffer -> notifyGfxAccess
        gFnNotifyGfxAccess = patcher.solveSymbol(
            id, "__ZN30AMDRadeonX5000_AMDGFX9Hardware15notifyGfxAccessEv", slide, size);
        patcher.clearError();
        const auto pm4Submit = patcher.solveSymbol(
            id, "__ZN30AMDRadeonX5000_AMDPM4HWChannel19submitCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO", slide,
            size);
        patcher.clearError();
        const auto pm4ComputeVt = patcher.solveSymbol(
            id, "__ZTV39AMDRadeonX5000_AMDGFX9PM4ComputeChannel", slide, size);
        patcher.clearError();

        if (pm4ComputeVt != 0) {
            auto* vt    = reinterpret_cast<mach_vm_address_t*>(pm4ComputeVt);
            bool hooked = false;
            if (pm4Submit != 0) {
                for (size_t idx = (0x160U / sizeof(mach_vm_address_t));
                     idx <= (0x1D0U / sizeof(mach_vm_address_t)); ++idx) {
                    if (vt[idx] == pm4Submit) {
                        if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
                            gOrgComputeSubmitCmd = vt[idx];
                            vt[idx]              = reinterpret_cast<mach_vm_address_t>(wrapComputeSubmitCmd);
                            MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
                            hooked = true;
                        }
                        break;
                    }
                }
            }
            if (!hooked) {
                const bool mac14_4Plus = (getKernelVersion() > KernelVersion::Sonoma) ||
                                         (getKernelVersion() == KernelVersion::Sonoma && getKernelMinorVersion() >= 4);
                const size_t fallbackIdx = (mac14_4Plus ? 0x188U : 0x190U) / sizeof(mach_vm_address_t);
                if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
                    gOrgComputeSubmitCmd = vt[fallbackIdx];
                    vt[fallbackIdx]      = reinterpret_cast<mach_vm_address_t>(wrapComputeSubmitCmd);
                    MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
                }
            }
        }
        // 6. Hook AMDGFX9UserQueueManager::addUserQueue via its vtable. The MEC user-queue
        //    scheduler is the only part of the compute pipeline that never advances
        //    (TurboAPU_Development_Plan.md §7.13), and this virtual is both the sole writer of
        //    [+0x4ef] and the only caller that arms the 1 ms hardware-scheduler timer.
        //    Vtable hooking avoids Lilu's prologue trampoline: addUserQueue has a RIP-relative
        //    `leaq disp32(%rip), %rax` at +0x0a across macOS 13-26, which faults when executed
        //    from a relocated trampoline without RIP fixup.
        const auto addUserQueueSym = patcher.solveSymbol(
            id, "__ZN38AMDRadeonX5000_AMDGFX9UserQueueManager12addUserQueueEP27AMDRadeonX5000_AMDUserQueue", slide,
            size);
        patcher.clearError();
        const auto uqmVt = patcher.solveSymbol(id, "__ZTV38AMDRadeonX5000_AMDGFX9UserQueueManager", slide, size);
        patcher.clearError();
        if (addUserQueueSym != 0 && uqmVt != 0) {
            auto* vt = reinterpret_cast<mach_vm_address_t*>(uqmVt);
            for (size_t idx = 2U; idx < 64U; ++idx) {
                if (vt[idx] == addUserQueueSym) {
                    if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
                        gOrgAddUserQueue = vt[idx];
                        vt[idx]          = reinterpret_cast<mach_vm_address_t>(wrapAddUserQueue);
                        MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
                    }
                    break;
                }
            }
        }

        // `setSchedulerResources` is called directly (not routed) only when the live MEC queue
        // mask is zero. Symbol verified present with identical ABI on all six sampled KCs
        // (13.6.7 / 14.3 / 14.8.9 / 15.6 / 15.8.1 / 26.7.1); solveSymbolSafe degrades cleanly.
        gSetSchedulerResources = PatchUtils::solveSymbolSafe(
            patcher, id, "__ZN38AMDRadeonX5000_AMDGFX9UserQueueManager21setSchedulerResourcesEtjjj");

        SYSLOG("TurboAPU",
               "DcnDisplayX5000: installed (dcn=%d, flipOpt=%d, computeHook=%d, uqHook=%d, setresSym=%d)",
               static_cast<int>(profile.dcn), gOrgGetFlipOption != 0 ? 1 : 0, gOrgComputeSubmitCmd != 0 ? 1 : 0,
               gOrgAddUserQueue != 0 ? 1 : 0, gSetSchedulerResources != 0 ? 1 : 0);
    }
};

} // namespace TurboAPU::VegaGfx9
