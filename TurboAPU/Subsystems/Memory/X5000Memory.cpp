//
//  X5000Memory.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//
//  Opt-in unified-memory placement for Renoir-family accelerators. The
//  implementation intentionally keeps the native carve-out path available:
//  pageable system backings are installed only after both Apple binary ABIs
//  pass their structural checks.
//

#include <Core/Config.hpp>
#include <Core/Controller.hpp>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Subsystems/Memory/GLResourceBudgetPatch.hpp>
#include <Subsystems/Memory/X5000Memory.hpp>
#include <Subsystems/Memory/X5000MemoryPolicy.hpp>
#include <kern/clock.h>
#include <kern/task.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSString.h>
#include <sys/sysctl.h>

SYSCTL_DECL(_debug);

using namespace TurboAPU::VegaGfx9;

namespace {

    struct UnifiedMemoryKernelVersion {
        uint32_t majorValue;

        constexpr uint32_t major() const { return majorValue; }
        constexpr bool majorMatches(const UnifiedMemoryKernelVersion& other) const {
            return majorValue == other.majorValue;
        }
    };

    inline UnifiedMemoryKernelVersion currentKernelVersion()
    {
        return {static_cast<uint32_t>(getKernelVersion())};
    }

    constexpr UnifiedMemoryKernelVersion MACOS_13{22};
    constexpr UnifiedMemoryKernelVersion MACOS_14{23};
    constexpr UnifiedMemoryKernelVersion MACOS_15{24};
    constexpr UnifiedMemoryKernelVersion MACOS_26{25};

namespace
{

    using X5000Memory::BackingKind;
    using X5000Memory::Residency;
    using X5000Memory::ResourceKind;

    constexpr char allocPrimarySymbol[] = "__ZN16IOAccelResource211allocMemoryEP14IOAccelShared2";
    constexpr char allocDataSymbol[]    = "__ZN16IOAccelResource221allocDataBufferMemoryEP14IOAccelShared2bj";
    constexpr char resourceFreeSymbol[] = "__ZN16IOAccelResource24freeEv";
    constexpr char sysFactorySymbol[] =
        "__ZN16IOAccelSysMemory11withOptionsEP22IOGraphicsAccelerator2P4taskP14IOAccelShared2P16IOAccelResource2jyb";
    constexpr char poolFactorySymbol[] =
        "__ZN34IOAccelBufferMemoryDescriptorPool229newWiredDescriptorsWithLengthEyPjP4taskP12IOAccelEventbPb";
    constexpr char acceleratorStartSymbol[] = "__ZN22IOGraphicsAccelerator25startEP9IOService";
    constexpr char poolNewSymbol[]          = "__ZN34IOAccelBufferMemoryDescriptorPool2nwEm";
    constexpr char poolInitSymbol[] =
        "__ZN34IOAccelBufferMemoryDescriptorPool219initWithAcceleratorEP22IOGraphicsAccelerator2";
    constexpr char poolReleaseSymbol[] =
        "__"
        "ZN34IOAccelBufferMemoryDescriptorPool218releaseDescriptorsEPP24IOBufferMemoryDescriptorjP4taskP12IOAccelEvent";
    constexpr char poolKickSymbol[]      = "__ZN22IOGraphicsAccelerator219kickMemoryPoolTimerEv";
    constexpr char commitPTESymbol[]     = "__ZN16IOAccelMemoryMap10commit_pteEv";
    constexpr char releasePTEIOSymbol[]  = "__ZN16IOAccelMemoryMap11release_pteEv";
    constexpr char eventMachineSymbol[]  = "__ZNK13IOAccelMemory15getEventMachineEv";
    constexpr char mergeEventsSymbol[]   = "__ZN13IOAccelMemory20merge_mapping_eventsEP12IOAccelEvent";
    constexpr char sharedReleaseSymbol[] = "__ZN25IOAccelOrphanedMemoryPool13sharedReleaseEP14IOAccelShared2";
    constexpr char memoryReleaseSymbol[] = "__ZNK13IOAccelMemory7releaseEv";
    constexpr char pteUpdateSymbol[] =
        "__ZN29AMDRadeonX5000_AMDHWVMContext36updateContiguousPTEsWithDMAUsingAddrEyyyyy";
    constexpr char mapVMPTSymbol[] = "__ZN29AMDRadeonX5000_AMDHWVMContext7mapVMPTEP12AMD_VMPT_CTL15eAMD_VMPT_LEVELjyyy";
    constexpr char mapVASymbol[] =
        "__ZN29AMDRadeonX5000_AMDHWVMContext5mapVAEyP13IOAccelMemoryyyN24AMDRadeonX5000_IAMDHWVMM10VmMapFlagsE";
    constexpr char unmapVASymbol[]     = "__ZN29AMDRadeonX5000_AMDHWVMContext7unmapVAEyy";
    constexpr char poolReserveSymbol[] = "__ZN35AMDRadeonX5000_AMDCommandBufferPool17getBufferStartPtrEj";
    constexpr char poolCommitSymbol[]  = "__ZN35AMDRadeonX5000_AMDCommandBufferPool15setBufferEndPtrEPj";
    constexpr char poolSubmitSymbol[]  = "__ZN35AMDRadeonX5000_AMDCommandBufferPool12submitBufferEy";
    constexpr char clientBufferSymbol[] =
        "__ZN16IOAccelSysMemory16withClientBufferEP22IOGraphicsAccelerator2P4taskP14IOAccelShared2yy";
    constexpr char freeSymbol[]        = "__ZN16IOAccelSysMemory4freeEv";
    constexpr char wiredLimitSymbol[]  = "__ZN22IOGraphicsAccelerator224getMaxWiredSysMemorySizeEv";
    constexpr char singleLimitSymbol[] = "__ZN22IOGraphicsAccelerator225getMaxSingleSysMemorySizeEv";
    constexpr char configSymbol[]      = "__ZN14IOAccelDevice210get_configEP23IOAccelDeviceConfigData";
    constexpr char wiredSymbol[]       = "__ZN22IOGraphicsAccelerator212sysmem_wiredEP16IOAccelSysMemory";
    constexpr char unwiredSymbol[]     = "__ZN22IOGraphicsAccelerator214sysmem_unwiredEP16IOAccelSysMemory";
    constexpr char purgeRequestSymbol[] =
        "__ZN24IOAccelSharedUserClient222set_resource_purgeableEj25eIOAccelResourcePurgeablePS0_";
    constexpr char resourcePurgeableSymbol[] = "__ZN16IOAccelResource212setPurgeableEjjPj";
    constexpr char memoryPurgeableSymbol[]   = "__ZN16IOAccelSysMemory12setPurgeableEjPj";
    constexpr char prepareCountSymbol[]      = "__ZNK13IOAccelMemory15getPrepareCountEv";
    constexpr char testEventsSymbol[]        = "__ZN13IOAccelMemory12testAllEventEv";
    constexpr char unwireSymbol[]            = "__ZN16IOAccelSysMemory6unwireEv";
    constexpr char setFlagsSymbol[]          = "__ZN13IOAccelMemory8setFlagsEj";
    constexpr char mapReleaseSymbol[]        = "__ZNK16IOAccelMemoryMap7releaseEv";
    constexpr char orphanSymbol[]            = "__ZN16IOAccelSysMemory8orphanItEv";
    constexpr char pruneSymbol[]             = "__ZN13IOAccelMemory21pruneOrphanedMappingsEv";
    constexpr char mapAtSymbol[]      = "__ZN13IOAccelMemory34createMappingInTaskAtAddressLengthEP11IOAccelTaskjyy";
    constexpr char taskSymbol[]       = "__ZNK16IOAccelResource210getGPUTaskEv";
    constexpr char storageSymbol[]    = "__ZN16IOAccelResource218getStorageResourceEv";
    constexpr char sharedInitSymbol[] = "__ZN14IOAccelShared24initEP22IOGraphicsAccelerator2P4task";
    constexpr char allocationParametersSymbol[] = "__ZN31AMDRadeonX5000_AMDAccelResource23getMemoryAllocParameterEv";
    constexpr char sysInitSymbol[] = "__ZN32AMDRadeonX5000_AMDAccelSysMemory4initEP22IOGraphicsAccelerator2";
    constexpr char mapInitSymbol[] =
        "__ZN32AMDRadeonX5000_AMDAccelMemoryMap4initEP22IOGraphicsAccelerator2P11IOAccelTaskP13IOAccelMemoryj";
    constexpr char mapFreeSymbol[]    = "__ZN32AMDRadeonX5000_AMDAccelMemoryMap4freeEv";
    constexpr char commitSymbol[]     = "__ZN32AMDRadeonX5000_AMDAccelMemoryMap22commitIntoGPUPageTableEv";
    constexpr char releasePTESymbol[] = "__ZN32AMDRadeonX5000_AMDAccelMemoryMap23releaseFromGPUPageTableEv";
    constexpr char surfaceLayoutSymbol[] =
        "__ZN31AMDRadeonX5000_AMDAccelResource38calculateIOSurfaceDeviceCacheVRAMBytesEPyS0_";
    constexpr char flipSymbol[] =
        "__ZN27AMDRadeonX5000_AMDHWDisplay29getDisplayPipeTransactionFlipEjP16IOAccelResource2S1_17_eAMDSwapInterval"
        "P14_AMD_PIPE_FLIPb42AMDAccelDisplayPipeTransactionPipeRotationS4_";

    constexpr size_t resourceFlags             = 0x0C;
    constexpr size_t resourceType              = 0x14;
    constexpr size_t resourceAccelerator       = 0x18;
    constexpr size_t backingMemory             = 0x80;
    constexpr size_t primaryMemory             = 0x88;
    constexpr size_t resourceSurface           = 0xE0;
    constexpr size_t dataBufferFlags           = 0xF4;
    constexpr UInt8  dataBufferNativePlacement = 1;
    constexpr size_t surfaceLayout             = 0x180;
    constexpr size_t resourceCopyFlags         = 0x1B4;
    constexpr size_t surfaceFlags              = 0x1B8;
    constexpr size_t allocationAlignment       = 0x218;
    constexpr size_t maskStorage[]             = {0x188, 0x190, 0x198, 0x1A0};
    constexpr UInt32 specialResource           = (1U << 26) | (1U << 30) | (1U << 31);
    constexpr UInt8  surfaceInitialized        = 0x08;
    constexpr UInt8  displayAddress            = 0x20;
    constexpr UInt8  externalSurfaceLayout     = 0x80;
    constexpr UInt32 copyKindMask              = 0xFU << 26;
    constexpr UInt32 copyKindLinear            = 4U << 26;
    constexpr UInt32 copyFormatMask            = 0xFF;
    constexpr size_t memoryFlags               = 0x0C;
    constexpr UInt8  clientBufferMemory        = 0x40;
    constexpr UInt32 wiredMemory               = 1U << 1;
    constexpr UInt32 pooledMemory              = 1U << 13;
    constexpr UInt32 purgeableShift            = 7;
    constexpr UInt32 purgeableMask             = 7;
    constexpr size_t memorySize                = 0x40;
    constexpr size_t memoryOptionsOffset       = 0xD8;
    constexpr size_t sysMemoryAlignment        = 0x1A0;
    constexpr size_t memoryField14             = 0x14;
    constexpr size_t memoryPoolState           = 0xC0;
    constexpr size_t memoryAcceleratorRef      = 0xE0;
    constexpr size_t acceleratorWiredLimit     = 0x348;
    constexpr size_t acceleratorWiredBytes     = 0x350;
    constexpr size_t deviceAccelerator         = 0x108;
    constexpr size_t configTextureBudget       = 0x08;
    constexpr size_t configNativeVram          = 0x10;
    constexpr size_t configWiredBudget         = 0x20;
    constexpr UInt32 configSeparateWorkingSet  = 1U << 31;
    constexpr size_t sharedTask                = 0x88;
    constexpr size_t mappingMemory             = 0x18;
    constexpr size_t mappingAccelerator        = 0x88;
    constexpr size_t mappingTask               = 0x90;
    constexpr size_t mappingGPUAddress         = 0x98;
    constexpr size_t taskPageTable             = 0x260;
    constexpr size_t taskFlags                 = 0x268;
    constexpr UInt8  perTaskPageTable          = 1;

    // The gates of IOAccelResource2::allocMemory and IOGraphicsAccelerator2::start are located by their instruction
    // structure: the register assignment differs between macOS 13, 14 and 15+, the operands do not.
    //   allocMemory: [movq %rsi, %r15][movq %rdi, %rbx|%r14] movq 0x18(%rdi), %rdi; movl 0xc90(%rdi), %eax;
    //                btl $0x15, %eax; jb <system memory>
    //   start:       testb $0x20, 0xc92(%rbx|%r14); je skip; movl $0x1b0, %edi; callq IOAccelBufferMemoryDescriptorPool2::new
    constexpr UInt8 primaryHead[]      = {0x48, 0x8B, 0x7F, 0x18, 0x8B, 0x87, 0x90, 0x0C, 0, 0, 0x0F, 0xBA, 0xE0, 0x15};
    constexpr UInt8 movRsiR15[]        = {0x49, 0x89, 0xF7};
    constexpr UInt8 movRdiRbx[]        = {0x48, 0x89, 0xFB};
    constexpr UInt8 movRdiR14[]        = {0x49, 0x89, 0xFE};
    constexpr UInt8 systemHeadRbx[]    = {0x48, 0x8B, 0x8B, 0xC8, 0, 0, 0};
    constexpr UInt8 systemHeadR14[]    = {0x49, 0x8B, 0x8E, 0xC8, 0, 0, 0};
    constexpr UInt8 poolSizeArg[]      = {0xBF, 0xB0, 0x01, 0, 0};
    constexpr UInt8 poolConfigTestRbx[] = {0xF6, 0x83, 0x92, 0x0C, 0, 0, 0x20, 0x74};
    constexpr UInt8 poolConfigTestR14[] = {0x41, 0xF6, 0x86, 0x92, 0x0C, 0, 0, 0x20, 0x74};
    // IOAccelMemory flag 2 makes IOAccelMemoryMap::release keep a task's last mapping, with its GPU address and
    // committed page-table entries, on the task's orphan list instead of freeing it. createMappingInTaskAtAddressLength
    // revives it for the same task. setFlags: testb $0x2, %sil; je; orbs $0x10 into byte 0xd. release: movq 0x18(%rbx),
    // %rcx; testb $0x10, 0xd(%rcx); jne orphan.
    constexpr UInt32 keepOrphanedMappings   = 2;
    constexpr UInt32 keptMappings           = 1U << 12;
    constexpr UInt8  setFlagsKeepMappings[] = {0x40, 0xF6, 0xC6, 0x02, 0x74, 0x04, 0x80, 0x4F, 0x0D, 0x10};
    // pruneOrphanedMappings walks the mapping array: movswq|movzwl 0x5a(%rdi).
    constexpr size_t memoryMappingCount = 0x5A;

    // Native buffer pool. IOAccelSysMemory::orphanIt hands a pooled backing's descriptors back with
    // releaseDescriptors(pool = accel+0xc30 if accel+0x9bc, memory+0xf8, memory+0x100, *(shared+0x80) or kernel_task,
    // merged mapping events) and then clears flag 0x800, so the later unwire does not mark them Volatile.
    constexpr size_t memoryAccelerator      = 0x28;
    constexpr size_t memoryShared           = 0x30;
    constexpr size_t memoryResource         = 0x38;
    constexpr size_t memoryDescriptors      = 0xF8;
    constexpr size_t memoryDescriptorCount  = 0x100;
    constexpr size_t sharedPoolTask         = 0x80;
    constexpr size_t acceleratorPoolEnabled = 0x9BC;
    constexpr size_t acceleratorPool        = 0xC30;
    constexpr UInt32 orphanedPurgeable      = 1U << 11;
    constexpr UInt32 nonVolatileState       = 2;
    constexpr UInt32 volatileState          = 3;
    // Slots are offsets from the object's vptr (vtable symbol + 0x10). Verified live through an AMDAccelSysMemory
    // vptr: 0x1c0 orphanIt, 0x1d0 increment_wire_count (called from commit_pte+0x51), 0x1d8 decrement_wire_count
    // (release_pte+0x72); event machine 0x140 initEvent, 0x1b0 copyEvent, 0x1b8 mergeEvent.
    constexpr size_t incrementWireSlot = 0x1D0;
    constexpr size_t decrementWireSlot = 0x1D8;
    constexpr size_t eventInitSlot     = 0x140;
    // merge_mapping_events and the pool's dirty hit call this slot as mergeEvent(machine, source, destination).
    constexpr size_t eventMergeSlot = 0x1B8;
    // AMDHWVMContext::getPageTableUpdateEvent returns context+0x40. After unmapVA returns it holds the VMPT queue
    // (software channel 15) stamp of the buffer that carries the PTE clear and the VM invalidation.
    constexpr size_t contextUpdateEvent = 0x40;
    constexpr size_t sharedAccelerator  = 0x78;
    constexpr size_t poolDirtySlots     = 0x110;
    constexpr size_t poolDirtyMask      = 0x120;
    constexpr size_t poolDirtySlotBytes = 0x10;
    constexpr size_t poolDirtyEvents    = 0x118;
    // IOAccelMemory::release: once only orphaned mappings are left and their events are done it retains, calls
    // pruneOrphanedMappings at +0xa6 and tail-calls release. This, not orphanIt, is how almost every pooled backing
    // ends; orphanIt only runs while mapping events are still pending.
    constexpr size_t releasePruneCall   = 0xA6;
    constexpr UInt8  releasePruneTail[] = {0x48, 0x8B, 0x0B, 0x48, 0x83, 0xC1, 0x28};
    constexpr size_t eventBytes         = 0x40;
    constexpr size_t poolBuckets        = 5;
    constexpr size_t poolWiredCount     = 0x28;
    constexpr size_t poolPurgeableCount = 0xA0;
    constexpr size_t poolBucketStride   = 0x18;
    constexpr size_t poolDirtyCount     = 0x128;
    constexpr size_t poolDirtyStride    = 0x20;
    // initWithAccelerator reads (shift, capacity) per bucket from sWiredPoolInfo and sPurgeablePoolInfo through
    // leaq disp(%rip), %rcx and stores a fixed prefill of 24 (movabsq $0x1800000000). newWiredDescriptorsWithLength
    // caps a request at prefill << shift of the first bucket and gathers at most 64 descriptors in a stack array
    // (memset 0x200). With the native first bucket of 1 MiB the cap is 24 MiB.
    constexpr UInt8  poolPrefill[]     = {0x48, 0xB8, 0, 0, 0, 0, 0x18, 0, 0, 0};
    constexpr UInt8  poolStack[]       = {0x48, 0x8D, 0xBD, 0xD0, 0xFD, 0xFF, 0xFF, 0xBA, 0x00, 0x02, 0x00, 0x00};
    constexpr UInt32 nativeWiredInfo[15]     = {20, 64, 24, 18, 32, 24, 16, 32, 24, 14, 32, 24, 12, 32, 24};
    constexpr UInt32 nativePurgeableInfo[15] = {20, 64, 0, 18, 16, 0, 16, 16, 0, 14, 16, 0, 12, 16, 0};
    // A 4 MiB first bucket raises the cap to 96 MiB (24 << 22), which covers WindowServer's 10-bit full-screen
    // textures (25-64 MiB). The worst case below the cap is 23 + 3 + 3 + 3 + 15 = 47 descriptors. The 16 KiB bucket
    // is dropped, so remainders below 64 KiB use 4 KiB pieces. Idle wired memory: 24-32 x 4 MiB in the first bucket.
    constexpr UInt32 largeWiredInfo[15]     = {22, 32, 24, 20, 64, 24, 18, 32, 24, 16, 32, 24, 12, 32, 24};
    constexpr UInt32 largePurgeableInfo[15] = {22, 32, 0, 20, 64, 0, 18, 16, 0, 16, 16, 0, 12, 16, 0};
    constexpr UInt64 nativePoolLimit        = 24ULL << 20;
    constexpr size_t poolRequestBuckets     = 7;
    constexpr UInt64 poolRequestLimits[poolRequestBuckets] = {
        64ULL << 10, 256ULL << 10, 1ULL << 20, 4ULL << 20, 24ULL << 20, 96ULL << 20, UINT64_MAX,
    };
    constexpr UInt8  purgeRequestArgs[]     = {0x48, 0x89, 0xC7, 0x44, 0x89, 0xFE, 0x44, 0x89, 0xFA};
    constexpr UInt8  wiredLimitBody[]       = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x8B, 0x87, 0x48, 0x03, 0, 0, 0x5D, 0xC3};
    constexpr UInt8  singleLimitHead[]      = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x8B, 0x87, 0x48,
                                               0x03, 0,    0,    0x48, 0x8D, 0x0C, 0x40};
    constexpr UInt8  taskHead[]             = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x8B, 0x47, 0x68, 0x48, 0x85, 0xC0};
    constexpr UInt8  nativeAlignmentField[] = {0x48, 0x81, 0xC3, 0x18, 0x02, 0, 0, 0x48, 0x89, 0xD8};
    constexpr UInt8  sysAlignmentInit[]     = {0xC7, 0x87, 0xA0, 0x01, 0, 0, 0, 0, 0, 0};
    constexpr UInt8  flipEligibility[]      = {0x41, 0xF6, 0x87, 0xB8, 0x01, 0, 0, 0x20};

    // Metal driver (dyld shared cache): the recommended working set and the command segment limit read the system
    // memory budget that getConfig stores in the device configuration, and fall back to the native fields otherwise.
    // The sites are found by a masked context (0x100 is a wildcard, mostly rip-relative displacements) that is unique
    // in the shared cache of macOS 13.6, 14.6, 15.8 and 26.7. The only build-specific value is the offset of the
    // device configuration inside MTLIOAccelDevice (the _configBits ivar group), so the replacement is composed at
    // boot for the running macOS version. Other versions get no Metal sites and keep the native Metal budgets.
    constexpr UInt16 metalWorkingSetSpec[] = {
        // preceding function tail
        0xE5, 0x48, 0x8B, 0x05, 0x100, 0x100, 0x100, 0x100, 0x8B, 0x44, 0x07, 0x18, 0x5D, 0xC3, 0x100, 0x100,
        // recommendedMaxWorkingSetSize (33 bytes)
        0x55, 0x48, 0x89, 0xE5, 0x48, 0x8B, 0x05, 0x100, 0x100, 0x100, 0x100, 0x48, 0x8B, 0x04, 0x07, 0x48, 0x85, 0xC0,
        0x75, 0x0B, 0x48, 0x8B, 0x05, 0x100, 0x100, 0x100, 0x100, 0x48, 0x8B, 0x04, 0x07, 0x5D, 0xC3,
        // following function
        0x100, 0x100, 0x55, 0x48, 0x89, 0xE5, 0x53, 0x50, 0x48, 0x89, 0xFB, 0x48, 0x8B, 0x3D,
    };
    constexpr size_t metalWorkingSetOffset = 16;
    constexpr size_t metalWorkingSetSize   = 33;
    // macOS 14 and later (device in %rbx): copy of the native `ivarA -> ivarB` segment limit move.
    constexpr UInt16 metalSegmentSpec[] = {
        0xEB, 0x0A, 0x100, 0x83, 0xFE, 0x04, 0x0F, 0x85, 0x100, 0x100, 0x00, 0x00,
        0x48, 0x8B, 0x05, 0x100, 0x100, 0x100, 0x100, 0x48, 0x8B, 0x00, 0x48, 0x8B, 0x04, 0x03, 0x48, 0x8B, 0x0D,
        0x100, 0x100, 0x100, 0x100, 0x48, 0x8B, 0x09, 0x48, 0x89, 0x04, 0x0B,
        0x48, 0x8B, 0x35, 0x100, 0x100, 0x100, 0x100,
    };
    // macOS 13 (device in %r12).
    constexpr UInt16 metalSegmentSpec13[] = {
        0xEB, 0x0A, 0x41, 0x83, 0xFE, 0x04, 0x0F, 0x85, 0x100, 0x100, 0x00, 0x00,
        0x48, 0x8B, 0x05, 0x100, 0x100, 0x100, 0x100, 0x48, 0x8B, 0x00, 0x49, 0x8B, 0x04, 0x04, 0x48, 0x8B, 0x0D,
        0x100, 0x100, 0x100, 0x100, 0x48, 0x8B, 0x09, 0x49, 0x89, 0x04, 0x0C,
        0x48, 0x8B, 0x35, 0x100, 0x100, 0x100, 0x100,
    };
    constexpr size_t metalSegmentOffset = 12;
    constexpr size_t metalSegmentSize   = 28;

    // The OpenGL driver's resource list takes its budget from the device configuration (UnifiedReplace replaces
    // GLResourceBudgetPatch::Find at the same site), and the share group copies it into each context. The OpenGL
    // driver is byte-identical on macOS 13.6 to 26.7 apart from its position, so these sites match on any page.
    namespace GLBudget
    {

        constexpr size_t   ConfigBudget               = 0x1C;
        constexpr uint32_t ConfigCommandBudgetPresent = 1U << 30;

        constexpr uint8_t ShareGroupFind[] = {
            0xC5, 0xF8, 0x57, 0xC0, 0xC5, 0xFC, 0x11, 0x83, 0xFC, 0x01, 0x00, 0x00, 0xC5, 0xFC, 0x11, 0x83,
            0xE8, 0x01, 0x00, 0x00, 0xC5, 0xFC, 0x11, 0x83, 0xC8, 0x01, 0x00, 0x00, 0xC5, 0xFC, 0x11, 0x83,
            0xA8, 0x01, 0x00, 0x00, 0xC5, 0xFC, 0x11, 0x83, 0x88, 0x01, 0x00, 0x00, 0xC5, 0xFC, 0x11, 0x83,
            0x68, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x43, 0x08, 0x48, 0x8B, 0xB8, 0x30, 0x02, 0x00, 0x00,
        };
        constexpr uint8_t ShareGroupReplace[] = {
            0x4C, 0x89, 0xFF, 0x31, 0xC0, 0xB9, 0x2D, 0x00, 0x00, 0x00, 0xF3, 0xAB, 0x48, 0x8B, 0x43, 0x08,
            0x48, 0x8B, 0xB8, 0x30, 0x02, 0x00, 0x00, 0x48, 0x85, 0xFF, 0x74, 0x13, 0xF6, 0x87, 0x73, 0x02,
            0x00, 0x00, 0x40, 0x74, 0x0A, 0x8B, 0x87, 0x8C, 0x02, 0x00, 0x00, 0x41, 0x89, 0x47, 0x54, 0x90,
            0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
        };
        constexpr uint8_t UnifiedReplace[] = {
            0x48, 0x8B, 0x96, 0xD8, 0x12, 0x00, 0x00, 0x0F, 0x57, 0xC0, 0x0F, 0x11, 0x07, 0x0F, 0x11, 0x47, 0x18,
            0x48, 0x89, 0x77, 0x10, 0x8B, 0x42, 0x54, 0x85, 0xC0, 0x75, 0x12, 0x8B, 0x42, 0x14, 0xC1, 0xE0, 0x09,
            0x8D, 0x8C, 0x00, 0x00, 0x00, 0xF8, 0xFF, 0x39, 0xC1, 0x0F, 0x4F, 0xC1, 0x89, 0x47, 0x20, 0xC3,
        };
        static_assert(sizeof(ShareGroupFind) == 63 && sizeof(ShareGroupFind) == sizeof(ShareGroupReplace));
        static_assert(sizeof(UnifiedReplace) == sizeof(GLResourceBudgetPatch::Find));

    }    // namespace GLBudget

    // Every byte of a site's original code must match; the context is the whole site.
    struct FullMask
    {
        UInt8 bytes[64];
        constexpr FullMask() :
            bytes{}
        {
            for (auto& byte : bytes) { byte = 0xFF; }
        }
    };
    constexpr FullMask fullMask{};

    template<size_t Size>
    constexpr X5000Memory::UserPatchSignature userSite(const UInt8 (&find)[Size],
                                                       const UInt8 (&replace)[Size],
                                                       const UInt64 page)
    {
        static_assert(Size <= sizeof(FullMask::bytes));
        return {find, fullMask.bytes, Size, 0, replace, Size, true, page};
    }

    enum UserSiteIndex : size_t
    {
        GLShareGroup,
        GLResourceList,
        MetalWorkingSet,
        MetalSegment,
        UserSiteCount
    };

    // Filled by buildUserSites() at init. Both pageOffsets are UINT64_MAX: the sites are not tied to a page.
    X5000Memory::UserSite userSites[UserSiteCount]{};
    size_t                userSiteCount{0};
    UInt8                 metalWorkingSetContext[sizeof(metalWorkingSetSpec) / sizeof(UInt16)]{};
    UInt8                 metalWorkingSetMask[sizeof(metalWorkingSetContext)]{};
    UInt8                 metalWorkingSetReplace[metalWorkingSetSize]{};
    UInt8                 metalSegmentContext[sizeof(metalSegmentSpec) / sizeof(UInt16)]{};
    UInt8                 metalSegmentMask[sizeof(metalSegmentContext)]{};
    UInt8                 metalSegmentReplace[metalSegmentSize]{};
    static_assert(sizeof(metalSegmentSpec) == sizeof(metalSegmentSpec13));

    template<size_t Count>
    void expandSpec(const UInt16 (&spec)[Count], UInt8 (&context)[Count], UInt8 (&mask)[Count])
    {
        for (size_t index = 0; index < Count; index++) {
            context[index] = static_cast<UInt8>(spec[index] & 0xFF);
            mask[index]    = spec[index] > 0xFF ? 0x00 : 0xFF;
        }
    }

    // Offset of the device configuration in MTLIOAccelDevice, read from the Metal driver of each macOS (the second
    // ivar of recommendedMaxWorkingSetSize is at +0x18, the segment limit is at +0x28). 0 for versions not sampled.
    UInt32 metalConfigOffset()
    {
        const auto& version = currentKernelVersion();
        if (version.majorMatches(MACOS_13)) { return 0x2A8; }
        if (version.majorMatches(MACOS_14)) { return 0x2A0; }
        if (version.majorMatches(MACOS_15)) { return 0x2E8; }
        if (version.majorMatches(MACOS_26)) { return 0x320; }
        return 0;
    }

    void buildUserSites()
    {
        userSites[GLShareGroup] = {
            false, userSite(GLBudget::ShareGroupFind, GLBudget::ShareGroupReplace, UINT64_MAX)};
        userSites[GLResourceList] = {
            false, userSite(GLResourceBudgetPatch::Find, GLBudget::UnifiedReplace, UINT64_MAX)};
        userSiteCount = GLResourceList + 1;

        const auto offset = metalConfigOffset();
        if (offset == 0) {
            SYSLOG("TurboAPU", "UnifiedMemory: No Metal budget sites for Darwin %u; Metal keeps its native budgets",
                   static_cast<unsigned>(currentKernelVersion().major()));
            return;
        }
        const UInt8 displacement[4] = {static_cast<UInt8>(offset), static_cast<UInt8>(offset >> 8),
                                       static_cast<UInt8>(offset >> 16), static_cast<UInt8>(offset >> 24)};

        // lea offset(%rdi), %rcx; cmpb $0, 3(%rcx); js +14; movq 0x10(%rcx), %rax; testq %rax, %rax; jne +4;
        // movq 0x18(%rcx), %rax; retq; movq 8(%rcx), %rax; retq; nop
        const UInt8 workingSet[metalWorkingSetSize] = {0x48, 0x8D, 0x8F, displacement[0], displacement[1],
                                                       displacement[2], displacement[3], 0x80, 0x79, 0x03, 0,
                                                       0x78, 0x0E, 0x48, 0x8B, 0x41, 0x10, 0x48, 0x85, 0xC0, 0x75,
                                                       0x04, 0x48, 0x8B, 0x41, 0x18, 0xC3, 0x48, 0x8B, 0x41, 0x08,
                                                       0xC3, 0x90};
        memcpy(metalWorkingSetReplace, workingSet, sizeof(workingSet));
        expandSpec(metalWorkingSetSpec, metalWorkingSetContext, metalWorkingSetMask);
        userSites[MetalWorkingSet] = {
            true,
            {metalWorkingSetContext, metalWorkingSetMask, sizeof(metalWorkingSetContext), metalWorkingSetOffset,
             metalWorkingSetReplace, sizeof(metalWorkingSetReplace), true, UINT64_MAX}};

        // lea offset(%rbx|%r12), %rax; movq 0x10(%rax), %rcx; cmpb $0, 3(%rax) [cmpl $0, (%rax)]; jns +7;
        // movq 8(%rax), %rcx; shrq %rcx; movq %rcx, 0x28(%rax)
        UInt8 segment[metalSegmentSize]{};
        if (currentKernelVersion().majorMatches(MACOS_13)) {
            const UInt8 bytes[metalSegmentSize] = {0x49, 0x8D, 0x84, 0x24, displacement[0], displacement[1],
                                                   displacement[2], displacement[3], 0x48, 0x8B, 0x48, 0x10, 0x83,
                                                   0x38, 0x00, 0x79, 0x07, 0x48, 0x8B, 0x48, 0x08, 0x48, 0xD1, 0xE9,
                                                   0x48, 0x89, 0x48, 0x28};
            memcpy(segment, bytes, sizeof(bytes));
            expandSpec(metalSegmentSpec13, metalSegmentContext, metalSegmentMask);
        }
        else {
            const UInt8 bytes[metalSegmentSize] = {0x48, 0x8D, 0x83, displacement[0], displacement[1],
                                                   displacement[2], displacement[3], 0x48, 0x8B, 0x48, 0x10, 0x80,
                                                   0x78, 0x03, 0x00, 0x79, 0x07, 0x48, 0x8B, 0x48, 0x08, 0x48,
                                                   0xD1, 0xE9, 0x48, 0x89, 0x48, 0x28};
            memcpy(segment, bytes, sizeof(bytes));
            expandSpec(metalSegmentSpec, metalSegmentContext, metalSegmentMask);
        }
        memcpy(metalSegmentReplace, segment, sizeof(segment));
        userSites[MetalSegment] = {true,
                                   {metalSegmentContext, metalSegmentMask, sizeof(metalSegmentContext),
                                    metalSegmentOffset, metalSegmentReplace, sizeof(metalSegmentReplace), true,
                                    UINT64_MAX}};
        userSiteCount = UserSiteCount;
    }

    bool               enabledAtBoot{false};
    bool               userSitesBuilt{false};
    bool               ioChecked{false};
    bool               amdChecked{false};
    bool               ioReady{false};
    bool               amdReady{false};
    UInt32             active{0};
    UInt64             telemetryVersion{1};
    UInt64             featureFlags{0};
    UInt32             requestedBudgetMiB{0};
    const OSMetaClass* acceleratorClass{nullptr};
    const OSMetaClass* sysMemoryClass{nullptr};
    void*              (*getGPUTask)(void*){nullptr};
    const void*        (*getAllocationParameters)(void*){nullptr};
    UInt32             (*getPrepareCount)(const OSObject*){nullptr};
    bool               (*allEventsComplete)(OSObject*){nullptr};
    void               (*unwireMemory)(OSObject*){nullptr};
    void               (*setMemoryFlags)(OSObject*, UInt32){nullptr};
    void               (*pruneOrphanedMappings)(OSObject*){nullptr};
    void               (*releasePoolDescriptors)(void*, void*, UInt32, void*, void*){nullptr};
    void               (*kickPoolTimer)(IOService*){nullptr};
    void*              (*getEventMachine)(const OSObject*){nullptr};
    void               (*mergeMappingEvents)(OSObject*, void*){nullptr};
    // The pooled path is installed: the pool exists, takes requests, and hands back and re-keys descriptors. Requires
    // the shared release, prune and PTE release routes; installIOAccel and installX5000 turn it off otherwise.
    bool pooledHandBack{false};
    // The 4 MiB bucket tables are installed, so requests up to 96 MiB come from the pool.
    bool largeBuckets{false};
    // The prune collector reads the VMPT event from the routed releaseFromGPUPageTable. installX5000 verifies the
    // route and turns the pooled path off without it.
    bool              releasePTERouted{false};
    void*             activePool{nullptr};
    mach_vm_address_t originalSharedRelease{0};
    mach_vm_address_t originalPrune{0};
    mach_vm_address_t releasePruneReturn{0};
    // Pool occupancy sampled under the accelerator lock (wired/purgeable/dirty per bucket), read by the sysctl.
    UInt32 poolSnapshot[poolBuckets][3]{};
    // VMPT events of the PTE releases done while a pooled backing's orphaned mappings are pruned (orphanBacking or
    // pruneFromRelease). Owned by the thread that holds the accelerator lock.
    thread_t   pruneOwner{nullptr};
    void*      pruneMachine{nullptr};
    IOService* pruneAccelerator{nullptr};
    alignas(8) UInt8 pruneEvent[eventBytes]{};
    mach_vm_address_t primaryFactoryReturn{0};
    mach_vm_address_t bufferFactoryReturn{0};
    mach_vm_address_t originalPoolFactory{0};
    // The native OpenGL client buffer flag (IOAccelSysMemory flags, 0x40) was seen in this build.
    bool         clientBufferVerified{false};
    IOService*   activeAccelerator{nullptr};
    mach_vm_address_t purgeRequestReturn{0};
    mach_vm_address_t originalDataAllocator{0};
    mach_vm_address_t originalSingleLimit{0};
    mach_vm_address_t originalGetConfig{0};
    mach_vm_address_t originalWired{0};
    mach_vm_address_t originalUnwired{0};
    mach_vm_address_t originalSetResourcePurgeable{0};
    mach_vm_address_t originalFree{0};
    mach_vm_address_t originalResourceFree{0};
    mach_vm_address_t originalMemoryRelease{0};
    mach_vm_address_t originalOrphan{0};
    mach_vm_address_t originalMapAt{0};
    mach_vm_address_t originalMapInit{0};
    mach_vm_address_t originalMapFree{0};
    mach_vm_address_t originalCommit{0};
    mach_vm_address_t originalReleasePTE{0};
    mach_vm_address_t originalFlip{0};

    UInt64 pooledAllocations{0};
    UInt64 poolReturns{0};
    UInt64 poolReturnPieces{0};
    UInt64 poolReturnSkips{0};
    UInt64 poolLargeRequests{0};
    UInt64 poolRekeyed{0};
    UInt64 poolRequests{0};
    UInt64 poolHits{0};
    UInt64 poolMisses{0};
    UInt64 poolRequestBytes{0};
    UInt64 poolRequestSizes[poolRequestBuckets]{};
    UInt32 nativeSmallBudgetMiB{96};
    UInt64 nativeSmallBudgetBytes{0};
    UInt64 nativeSmallBytes{0};
    UInt64 nativeSmallPeakBytes{0};
    UInt64 nativeSmallReservations{0};
    UInt64 nativeSmallReservationBytes{0};
    UInt64 nativeSmallLastSize{0};
    UInt64 umaLastSize{0};
    UInt64 nativeSmallReleases{0};
    UInt64 nativeSmallReleaseBytes{0};
    UInt64 nativeSmallFallbacks{0};
    UInt64 nativeSmallCandidates{0};
    UInt64 nativeSmallEligible{0};
    UInt64 nativeSmallFallbackBudget{0};
    UInt64 nativeSmallFallbackTracking{0};
    UInt64 nativeSmallFallbackUnavailable{0};
    UInt64 nativeSmallTooLarge{0};
    UInt64 nativeSmallDisabled{0};
    UInt64 nativeSmallDuplicateReservations{0};
    UInt64 nativeSmallTrackingFailures{0};
    UInt64 nativeSmallLifetimeNs{0};
    UInt64 nativeSmallLifetimeMaxNs{0};
    UInt64 nativeSmallLifetimeHistogram[X5000Memory::lifetimeBucketCount]{};
    UInt64 nativeSmallSizeHistogram[X5000Memory::sizeBucketCount]{};
    UInt64 nativeSmallCandidateSizeHistogram[X5000Memory::sizeBucketCount]{};
    UInt64 umaRequestBytes{0};
    UInt64 umaBufferRequestBytes{0};
    UInt64 umaTextureRequestBytes{0};
    UInt64 umaSurfaceRequestBytes{0};
    UInt64 umaSizeHistogram[X5000Memory::sizeBucketCount]{};
    bool   nativeSmallTracking{false};
    UInt32 hotCacheBudgetMiB{0};
    UInt64 hotCacheBudgetBytes{0};
    bool   hotCacheEnabled{false};
    UInt64 hotCacheBytes{0};
    UInt64 hotCachePeakBytes{0};
    UInt64 hotCacheHits{0};
    UInt64 hotCacheMisses{0};
    UInt64 hotCacheStores{0};
    UInt64 hotCacheEvictions{0};
    UInt64 hotCacheFlushes{0};
    UInt64 hotCacheSkips{0};
    UInt64 hotCacheEntries{0};
    UInt64 hotCachePeakEntries{0};
    UInt64 hotCacheHitBytes{0};
    UInt64 hotCacheMissBytes{0};
    UInt64 hotCacheStoreBytes{0};
    UInt64 hotCacheEvictionBytes{0};
    UInt64 hotCacheFlushBytes{0};
    UInt64 hotCacheHitAgeNs{0};
    UInt64 hotCacheHitAgeMaxNs{0};
    UInt64 hotCacheLifetimeNs{0};
    UInt64 hotCacheLifetimeMaxNs{0};
    UInt64 hotCacheHitAgeHistogram[X5000Memory::lifetimeBucketCount]{};
    UInt64 hotCacheLifetimeHistogram[X5000Memory::lifetimeBucketCount]{};
    UInt64 hotCacheSkipReasons[11]{};
    UInt64 allocationFailures{0};
    UInt64 bufferAllocations{0};
    UInt64 textureAllocations{0};
    UInt64 surfaceAllocations{0};
    UInt64 liveBytes{0};
    UInt64 unwireCount{0};
    UInt64 rewireCount{0};
    UInt64 purgeUnwires{0};
    UInt64 sameAddressRecommits{0};
    UInt64 sharedAddressRecommits{0};
    UInt64 mappingAddressChanges{0};
    UInt64 mappingTrackingFailures{0};
    UInt64 mappingInitCalls{0};
    UInt64 mappingTrackedTotal{0};
    UInt64 mappingTrackedLive{0};
    UInt64 mappingTrackedPeak{0};
    UInt64 mappingFreeCalls{0};
    UInt64 mappingTrackedFrees{0};
    UInt64 mappingNewAddresses{0};
    UInt64 mappingRecommits{0};
    UInt64 mappingOrphaned{0};
    UInt64 mappingPruneCalls{0};
    UInt64 mappingPrunedMappings{0};
    UInt64 mappingOrphanCalls{0};
    UInt64 mappingOrphanWithMappings{0};
    UInt64 mappingOrphanEmpty{0};
    UInt64 mappingPruneFromReleaseCalls{0};
    UInt64 taskCommits{0};
    UInt64 totalResidentBytes{0};
    UInt64 deniedFlips{0};
    UInt64 effectiveBudget{0};
    bool   metalSegmentReady{false};
    UInt64 metalWorkingSet{0};
    UInt64 metalBudgetPages{0};
    UInt64 metalBudgetQueries{0};
    UInt64 glBudgetKiB{0};
    UInt64 glBudgetSites{0};
    UInt64 glBudgetQueries{0};
    UInt64 allocFactoryNs{0};
    UInt64 allocFactoryMaxNs{0};
    UInt64 allocFactoryCount{0};
    UInt64 backingCreateNs{0};
    UInt64 backingCreateMaxNs{0};
    UInt64 backingCreateCount{0};
    UInt64 mappingCommitNs{0};
    UInt64 mappingCommitMaxNs{0};
    UInt64 mappingCommitCount{0};
    UInt64 mappingReleaseNs{0};
    UInt64 mappingReleaseMaxNs{0};
    UInt64 mappingReleaseCount{0};
    UInt64 backingFreeNs{0};
    UInt64 backingFreeMaxNs{0};
    UInt64 backingFreeCount{0};
    UInt64 mapVaNs{0};
    UInt64 mapVaMaxNs{0};
    UInt64 mapVaCount{0};
    UInt64 unmapVaNs{0};
    UInt64 unmapVaMaxNs{0};
    UInt64 unmapVaCount{0};
    UInt64 pteUnmapBatches{0};
    UInt64 pteUnmapEntries{0};
    UInt64 pteMapBatches{0};
    UInt64 pteMapEntries{0};
    UInt64 pteUnmapFallbacks{0};
    UInt64 pteMapFallbacks{0};
    UInt64 pteDirectWrites{0};
    UInt64 pteDirectEntries{0};
    UInt64 pteBatchPeak{0};
    UInt64 pteBatchesFull{0};
    UInt64 pteBatchSizeHistogram[X5000Memory::batchBucketCount]{};
    UInt64 pteUnmapBatchPeak{0};
    UInt64 pteUnmapBatchesFull{0};
    UInt64 pteUnmapBatchSizeHistogram[X5000Memory::batchBucketCount]{};
    UInt64 mapVaManagedCalls{0};
    UInt64 mapVaOwnerCalls{0};
    UInt64 mapVaBusySkips{0};
    UInt64 unmapVaManagedCalls{0};
    UInt64 unmapVaOwnerCalls{0};
    UInt64 unmapVaRangeSkips{0};
    UInt64 unmapVaBusySkips{0};
    UInt64 unmapVaUnavailableSkips{0};
    UInt64 allocFactoryHistogram[X5000Memory::latencyBucketCount]{};
    UInt64 backingCreateHistogram[X5000Memory::latencyBucketCount]{};
    UInt64 mappingCommitHistogram[X5000Memory::latencyBucketCount]{};
    UInt64 mappingReleaseHistogram[X5000Memory::latencyBucketCount]{};
    UInt64 backingFreeHistogram[X5000Memory::latencyBucketCount]{};
    UInt64 mapVaHistogram[X5000Memory::latencyBucketCount]{};
    UInt64 unmapVaHistogram[X5000Memory::latencyBucketCount]{};

    struct TaskMapping
    {
        const void*  object;
        const void*  task;
        TaskMapping* next;
        UInt64       address{0};
        UInt64       size{0};
        UInt64       releasedAt{0};
        bool         committed{false};
    };

    struct Backing
    {
        void*        memory;
        Backing*     next;
        UInt64       size;
        Residency    residency;
        TaskMapping* mappings{nullptr};
        UInt64       evictionEpoch{0};
        bool         poolReturned{false};
    };

    struct NativeSmallEntry
    {
        void*             resource;
        UInt64            size;
        UInt64            bornNs;
        NativeSmallEntry* next;
    };

    struct HotCacheEntry
    {
        OSObject* memory{nullptr};
        void*     shared{nullptr};
        void*     task{nullptr};
        UInt64    size{0};
        UInt32    options{0};
        UInt64    stamp{0};
    };

    constexpr size_t hotCacheSlots = 8;

    IOSimpleLock* backingLock{nullptr};
    Backing*      backingBuckets[256]{};
    IOSimpleLock*     nativeSmallLock{nullptr};
    NativeSmallEntry* nativeSmallBuckets[64]{};
    IOSimpleLock*     hotCacheLock{nullptr};
    HotCacheEntry     hotCache[hotCacheSlots]{};

    bool ready() { return __atomic_load_n(&active, __ATOMIC_ACQUIRE) != 0; }

    void increment(UInt64& counter, const UInt64 amount = 1) { __atomic_add_fetch(&counter, amount, __ATOMIC_RELAXED); }

    void updateMaximum(UInt64& maximum, const UInt64 value)
    {
        auto previous = __atomic_load_n(&maximum, __ATOMIC_RELAXED);
        while (value > previous
               && !__atomic_compare_exchange_n(&maximum, &previous, value, false, __ATOMIC_RELAXED,
                                               __ATOMIC_RELAXED))
        { }
    }

    void recordHistogram(UInt64* const buckets, const size_t bucket)
    {
        __atomic_add_fetch(&buckets[bucket], 1, __ATOMIC_RELAXED);
    }

    void recordLifetime(UInt64& total, UInt64& maximum, UInt64* const histogram, const UInt64 ns)
    {
        __atomic_add_fetch(&total, ns, __ATOMIC_RELAXED);
        updateMaximum(maximum, ns);
        recordHistogram(histogram, X5000Memory::lifetimeBucket(ns));
    }

    UInt64 monotonicNs()
    {
        UInt64 ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        return ns;
    }

    void recordDuration(UInt64& total, UInt64& maximum, UInt64& count, UInt64* const histogram, const UInt64 start)
    {
        const auto now = monotonicNs();
        if (now <= start) { return; }
        const auto elapsed = now - start;
        __atomic_add_fetch(&total, elapsed, __ATOMIC_RELAXED);
        __atomic_add_fetch(&count, 1, __ATOMIC_RELAXED);
        updateMaximum(maximum, elapsed);
        if (histogram != nullptr) { recordHistogram(histogram, X5000Memory::latencyBucket(elapsed)); }
    }

    struct StageTimer
    {
        UInt64& total;
        UInt64& maximum;
        UInt64& count;
        UInt64* histogram;
        UInt64  start;

        StageTimer(UInt64& total, UInt64& maximum, UInt64& count, UInt64* const histogram = nullptr) :
            total(total),
            maximum(maximum),
            count(count),
            histogram(histogram),
            start(monotonicNs())
        { }

        ~StageTimer() { recordDuration(total, maximum, count, histogram, start); }
    };

    // Per-thread request scopes. A thread marks the allocation it is making (the key is the accelerator or the shared
    // object) so that the hooks below it, which are plain C++ routes, can tell it from everybody else's. Slots are
    // claimed with a compare-and-swap on the thread; only the owning thread reads its own key.
    struct ThreadScope
    {
        thread_t    thread;
        const void* key;
    };
    constexpr size_t scopeSlots = 8;
    ThreadScope      pooledScopes[scopeSlots]{};
    ThreadScope      dataScopes[scopeSlots]{};

    bool enterScope(ThreadScope (&slots)[scopeSlots], const void* const key)
    {
        for (auto& slot : slots) {
            thread_t expected = nullptr;
            if (__atomic_compare_exchange_n(&slot.thread, &expected, current_thread(), false, __ATOMIC_ACQ_REL,
                                            __ATOMIC_ACQUIRE))
            {
                slot.key = key;
                return true;
            }
        }
        return false;
    }

    bool inScope(ThreadScope (&slots)[scopeSlots], const void* const key)
    {
        for (auto& slot : slots) {
            if (__atomic_load_n(&slot.thread, __ATOMIC_ACQUIRE) == current_thread() && slot.key == key) { return true; }
        }
        return false;
    }

    void leaveScope(ThreadScope (&slots)[scopeSlots], const void* const key)
    {
        for (auto& slot : slots) {
            if (__atomic_load_n(&slot.thread, __ATOMIC_ACQUIRE) == current_thread() && slot.key == key) {
                __atomic_store_n(&slot.thread, static_cast<thread_t>(nullptr), __ATOMIC_RELEASE);
                return;
            }
        }
    }

    Backing*& bucketFor(void* const memory)
    {
        const auto address = reinterpret_cast<uintptr_t>(memory);
        const auto hash    = (address >> 4) ^ (address >> 12);
        return backingBuckets[hash % arrsize(backingBuckets)];
    }

    Backing** findBacking(void* const memory)
    {
        auto** link = &bucketFor(memory);
        while (*link != nullptr && (*link)->memory != memory) { link = &(*link)->next; }
        return link;
    }

    TaskMapping** findMapping(Backing& backing, const void* const mapping)
    {
        auto** link = &backing.mappings;
        while (*link != nullptr && (*link)->object != mapping) { link = &(*link)->next; }
        return link;
    }

    void mappingAdded()
    {
        increment(mappingTrackedTotal);
        const auto live = __atomic_add_fetch(&mappingTrackedLive, 1, __ATOMIC_RELAXED);
        updateMaximum(mappingTrackedPeak, live);
    }

    void mappingsRemoved(const UInt64 count)
    {
        if (count != 0) { __atomic_sub_fetch(&mappingTrackedLive, count, __ATOMIC_RELAXED); }
    }

    void recordPrunedMappings(void* const memory, const SInt16 before)
    {
        increment(mappingPruneCalls);
        const auto after = getMember<SInt16>(memory, memoryMappingCount);
        if (before > after) { increment(mappingPrunedMappings, static_cast<UInt64>(before - after)); }
    }

    bool hasOtherTask(const Backing& backing, const TaskMapping& mapping)
    {
        for (auto* peer = backing.mappings; peer != nullptr; peer = peer->next) {
            if (peer->address != 0 && peer->task != mapping.task) { return true; }
        }
        return false;
    }

    bool isManaged(void* const memory)
    {
        if (memory == nullptr) { return false; }
        IOSimpleLockLock(backingLock);
        const auto managed = *findBacking(memory) != nullptr;
        IOSimpleLockUnlock(backingLock);
        return managed;
    }

    bool managedUnmapRange(const UInt64 address, const UInt64 length)
    {
        if (address == 0 || length == 0) { return false; }
        IOSimpleLockLock(backingLock);
        for (auto* backing : backingBuckets) {
            for (; backing != nullptr; backing = backing->next) {
                for (auto* mapping = backing->mappings; mapping != nullptr; mapping = mapping->next) {
                    if (mapping->committed && mapping->address != 0 && address >= mapping->address
                        && length <= mapping->size && address - mapping->address <= mapping->size - length)
                    {
                        IOSimpleLockUnlock(backingLock);
                        return true;
                    }
                }
            }
        }
        IOSimpleLockUnlock(backingLock);
        return false;
    }

    NativeSmallEntry*& nativeSmallBucket(void* const resource)
    {
        const auto address = reinterpret_cast<uintptr_t>(resource);
        return nativeSmallBuckets[(address >> 4) % arrsize(nativeSmallBuckets)];
    }

    UInt64 nativeSmallUsedBytes()
    {
        if (nativeSmallLock == nullptr) { return 0; }
        IOSimpleLockLock(nativeSmallLock);
        const auto used = nativeSmallBytes;
        IOSimpleLockUnlock(nativeSmallLock);
        return used;
    }

    enum class NativeSmallReservation
    {
        Reserved,
        Duplicate,
        Disabled,
        TooLarge,
        Unavailable,
        Budget,
        NoMemory,
    };

    NativeSmallReservation reserveNativeSmall(void* const resource, const UInt64 size)
    {
        if (!nativeSmallTracking || nativeSmallLock == nullptr) { return NativeSmallReservation::Unavailable; }
        if (nativeSmallBudgetBytes == 0) { return NativeSmallReservation::Disabled; }
        if (size == 0 || size > X5000Memory::nativeSmallMaxBytes) { return NativeSmallReservation::TooLarge; }
        auto* const entry = static_cast<NativeSmallEntry*>(IOMalloc(sizeof(NativeSmallEntry)));
        if (entry == nullptr) {
            increment(nativeSmallTrackingFailures);
            return NativeSmallReservation::NoMemory;
        }

        IOSimpleLockLock(nativeSmallLock);
        for (auto* existing = nativeSmallBucket(resource); existing != nullptr; existing = existing->next) {
            if (existing->resource != resource) { continue; }
            IOSimpleLockUnlock(nativeSmallLock);
            IOFree(entry, sizeof(NativeSmallEntry));
            return NativeSmallReservation::Duplicate;
        }
        if (nativeSmallBytes > nativeSmallBudgetBytes || size > nativeSmallBudgetBytes - nativeSmallBytes) {
            IOSimpleLockUnlock(nativeSmallLock);
            IOFree(entry, sizeof(NativeSmallEntry));
            return NativeSmallReservation::Budget;
        }
        auto& bucket      = nativeSmallBucket(resource);
        *entry            = {resource, size, monotonicNs(), bucket};
        bucket            = entry;
        nativeSmallBytes += size;
        if (nativeSmallBytes > nativeSmallPeakBytes) { nativeSmallPeakBytes = nativeSmallBytes; }
        IOSimpleLockUnlock(nativeSmallLock);

        increment(nativeSmallReservations);
        increment(nativeSmallReservationBytes, size);
        __atomic_store_n(&nativeSmallLastSize, size, __ATOMIC_RELAXED);
        return NativeSmallReservation::Reserved;
    }

    void releaseNativeSmall(void* const resource)
    {
        if (resource == nullptr || nativeSmallLock == nullptr) { return; }
        NativeSmallEntry* released = nullptr;
        IOSimpleLockLock(nativeSmallLock);
        auto** link = &nativeSmallBucket(resource);
        while (*link != nullptr && (*link)->resource != resource) { link = &(*link)->next; }
        if (*link != nullptr) {
            released          = *link;
            *link             = released->next;
            nativeSmallBytes -= released->size;
        }
        IOSimpleLockUnlock(nativeSmallLock);
        if (released != nullptr) {
            const auto now = monotonicNs();
            if (now > released->bornNs) {
                recordLifetime(nativeSmallLifetimeNs, nativeSmallLifetimeMaxNs, nativeSmallLifetimeHistogram,
                               now - released->bornNs);
            }
            increment(nativeSmallReleaseBytes, released->size);
            IOFree(released, sizeof(NativeSmallEntry));
            increment(nativeSmallReleases);
        }
    }

    enum HotCacheSkipReason : size_t
    {
        HotCacheSkipUnmanaged = 0,
        HotCacheSkipSize,
        HotCacheSkipShared,
        HotCacheSkipRetain,
        HotCacheSkipResource,
        HotCacheSkipPrepare,
        HotCacheSkipEvents,
        HotCacheSkipBacking,
        HotCacheSkipOtherTask,
        HotCacheSkipBudget,
        HotCacheSkipSlots,
        HotCacheSkipReasonCount,
    };

    static_assert(HotCacheSkipReasonCount == arrsize(hotCacheSkipReasons));

    void recordHotCacheSkip(const size_t reason)
    {
        increment(hotCacheSkips);
        if (reason < arrsize(hotCacheSkipReasons)) { increment(hotCacheSkipReasons[reason]); }
    }

    int hotCacheSkipReason(OSObject* const memory, void* const task)
    {
        if (memory == nullptr) { return HotCacheSkipUnmanaged; }
        if (memory->getRetainCount() != 1) { return HotCacheSkipRetain; }
        if (getMember<void*>(memory, memoryResource) != nullptr) { return HotCacheSkipResource; }
        if (getPrepareCount(memory) != 0) { return HotCacheSkipPrepare; }
        if (!allEventsComplete(memory)) { return HotCacheSkipEvents; }
        IOSimpleLockLock(backingLock);
        auto* const backing = *findBacking(memory);
        auto        reason  = HotCacheSkipReasonCount;
        if (backing == nullptr || backing->poolReturned || backing->residency != Residency::Wired) {
            reason = HotCacheSkipBacking;
        }
        else {
            for (auto* mapping = backing->mappings; mapping != nullptr; mapping = mapping->next) {
                if (mapping->address != 0 && mapping->task != task) {
                    reason = HotCacheSkipOtherTask;
                    break;
                }
            }
        }
        IOSimpleLockUnlock(backingLock);
        return reason == HotCacheSkipReasonCount ? -1 : static_cast<int>(reason);
    }

    OSObject* evictHotCacheEntry()
    {
        if (hotCacheLock == nullptr) { return nullptr; }
        HotCacheEntry* oldest = nullptr;
        IOSimpleLockLock(hotCacheLock);
        for (auto& entry : hotCache) {
            if (entry.memory == nullptr) { continue; }
            if (oldest == nullptr || entry.stamp < oldest->stamp) { oldest = &entry; }
        }
        if (oldest != nullptr) {
            auto* const memory = oldest->memory;
            const auto  size   = oldest->size;
            const auto  stamp  = oldest->stamp;
            hotCacheBytes     -= size;
            *oldest            = {};
            IOSimpleLockUnlock(hotCacheLock);
            __atomic_sub_fetch(&hotCacheEntries, 1, __ATOMIC_RELAXED);
            increment(hotCacheEvictions);
            increment(hotCacheEvictionBytes, size);
            const auto now = monotonicNs();
            if (now > stamp) {
                recordLifetime(hotCacheLifetimeNs, hotCacheLifetimeMaxNs, hotCacheLifetimeHistogram, now - stamp);
            }
            return memory;
        }
        IOSimpleLockUnlock(hotCacheLock);
        return nullptr;
    }

    void releaseMemory(OSObject* memory);

    void flushHotCacheShared(void* const shared)
    {
        if (!hotCacheEnabled || hotCacheLock == nullptr) { return; }
        OSObject* released[hotCacheSlots]{};
        UInt64    sizes[hotCacheSlots]{};
        UInt64    stamps[hotCacheSlots]{};
        size_t    count = 0;
        IOSimpleLockLock(hotCacheLock);
        for (auto& entry : hotCache) {
            if (entry.memory == nullptr || (shared != nullptr && entry.shared != shared)) { continue; }
            released[count]    = entry.memory;
            sizes[count]       = entry.size;
            stamps[count]      = entry.stamp;
            count++;
            hotCacheBytes     -= entry.size;
            entry              = {};
        }
        IOSimpleLockUnlock(hotCacheLock);
        if (count != 0) { __atomic_sub_fetch(&hotCacheEntries, count, __ATOMIC_RELAXED); }
        const auto now = monotonicNs();
        for (size_t index = 0; index < count; index++) {
            increment(hotCacheFlushes);
            increment(hotCacheFlushBytes, sizes[index]);
            if (now > stamps[index]) {
                recordLifetime(hotCacheLifetimeNs, hotCacheLifetimeMaxNs, hotCacheLifetimeHistogram,
                               now - stamps[index]);
            }
            FunctionCast(releaseMemory, originalMemoryRelease)(released[index]);
        }
    }

    bool storeHotCache(OSObject* const memory)
    {
        if (!hotCacheEnabled || hotCacheLock == nullptr) { return false; }
        if (!isManaged(memory)) {
            recordHotCacheSkip(HotCacheSkipUnmanaged);
            return false;
        }
        const auto size   = getMember<UInt64>(memory, memorySize);
        const auto shared = getMember<void*>(memory, memoryShared);
        if (size == 0 || size > 96 * X5000Memory::MiB) {
            recordHotCacheSkip(HotCacheSkipSize);
            return false;
        }
        if (shared == nullptr) {
            recordHotCacheSkip(HotCacheSkipShared);
            return false;
        }
        const auto task = getMember<void*>(shared, sharedTask);
        const auto skip = hotCacheSkipReason(memory, task);
        if (skip >= 0) {
            recordHotCacheSkip(static_cast<size_t>(skip));
            return false;
        }

        while (true) {
            IOSimpleLockLock(hotCacheLock);
            size_t freeSlot = hotCacheSlots;
            size_t used     = 0;
            for (size_t index = 0; index < hotCacheSlots; index++) {
                if (hotCache[index].memory == nullptr) { freeSlot = index; }
                else {
                    used++;
                }
            }
            const bool fits = used < hotCacheSlots && hotCacheBytes + size <= hotCacheBudgetBytes;
            if (fits) {
                auto& entry = hotCache[freeSlot];
                entry = {memory, shared, task, size, getMember<UInt32>(memory, memoryOptionsOffset), monotonicNs()};
                hotCacheBytes += size;
                updateMaximum(hotCachePeakBytes, hotCacheBytes);
                const auto entries = __atomic_add_fetch(&hotCacheEntries, 1, __ATOMIC_RELAXED);
                updateMaximum(hotCachePeakEntries, entries);
                IOSimpleLockUnlock(hotCacheLock);
                increment(hotCacheStores);
                increment(hotCacheStoreBytes, size);
                return true;
            }
            IOSimpleLockUnlock(hotCacheLock);
            auto* const evicted = evictHotCacheEntry();
            if (evicted == nullptr) { break; }
            FunctionCast(releaseMemory, originalMemoryRelease)(evicted);
        }
        recordHotCacheSkip(HotCacheSkipBudget);
        return false;
    }

    OSObject* takeHotCache(IOService* const accelerator, void* const shared, void* const resource, const UInt32 options,
                           const UInt64 size, const BackingKind kind)
    {
        if (!hotCacheEnabled || hotCacheLock == nullptr || kind != BackingKind::Texture || shared == nullptr) {
            return nullptr;
        }
        HotCacheEntry entry{};
        IOSimpleLockLock(hotCacheLock);
        for (auto& candidate : hotCache) {
            if (candidate.memory == nullptr || candidate.shared != shared || candidate.size != size
                || candidate.options != options)
            {
                continue;
            }
            entry          = candidate;
            candidate      = {};
            hotCacheBytes -= entry.size;
            break;
        }
        IOSimpleLockUnlock(hotCacheLock);
        if (entry.memory == nullptr) {
            increment(hotCacheMisses);
            increment(hotCacheMissBytes, size);
            return nullptr;
        }

        auto* const memory                               = entry.memory;
        __atomic_sub_fetch(&hotCacheEntries, 1, __ATOMIC_RELAXED);
        const auto now = monotonicNs();
        if (now > entry.stamp) {
            const auto age = now - entry.stamp;
            __atomic_add_fetch(&hotCacheHitAgeNs, age, __ATOMIC_RELAXED);
            updateMaximum(hotCacheHitAgeMaxNs, age);
            recordHistogram(hotCacheHitAgeHistogram, X5000Memory::lifetimeBucket(age));
            recordLifetime(hotCacheLifetimeNs, hotCacheLifetimeMaxNs, hotCacheLifetimeHistogram, age);
        }
        getMember<IOService*>(memory, memoryAccelerator) = accelerator;
        getMember<void*>(memory, memoryResource)         = resource;
        getMember<void*>(memory, memoryShared)           = shared;
        getMember<UInt64>(memory, memorySize)            = size;
        getMember<UInt32>(memory, memoryOptionsOffset)   = options;
        getMember<void*>(memory, memoryAcceleratorRef)   = accelerator;
        getMember<UInt32>(memory, memoryPoolState)       = 0;
        getMember<UInt32>(memory, memoryField14)         = 0;
        auto flags                                       = getMember<UInt32>(memory, memoryFlags);
        flags                                  = (flags & 0xFFFF5FFD) | 0x2002 | (shared == nullptr ? 0x8000 : 0);
        getMember<UInt32>(memory, memoryFlags) = flags;
        increment(hotCacheHits);
        increment(hotCacheHitBytes, size);
        return memory;
    }

    void updateBackingResidency(void* const memory, const bool wired)
    {
        IOSimpleLockLock(backingLock);
        if (auto* const backing = *findBacking(memory)) {
            const auto change  = X5000Memory::updateResidency(backing->residency, wired);
            backing->residency = change.state;
            if (change.evicted) {
                ++backing->evictionEpoch;
                increment(unwireCount);
            }
            if (change.rewired) { increment(rewireCount); }
        }
        IOSimpleLockUnlock(backingLock);
    }

    bool deviceAllowed() { return TurboAPU::Controller::singleton().profile().supportsUnifiedMemory; }

    bool ownsAccelerator(IOService* const accelerator)
    {
        if (!ready() || accelerator == nullptr) { return false; }
        // ready() implies a device whose profile allows unified memory: AMDRadeonX5000 routes are only installed there.
        auto* const igpu = TurboAPU::Controller::singleton().pci().igpu();
        return igpu != nullptr && accelerator->metaCast(acceleratorClass) != nullptr
               && accelerator->getProvider() == igpu;
    }

    bool hasPerTaskPageTable(void* const task)
    {
        return task != nullptr && (getMember<UInt8>(task, taskFlags) & perTaskPageTable) != 0
               && getMember<void*>(task, taskPageTable) != nullptr;
    }

    bool hasAuxiliaryStorage(void* const resource)
    {
        for (const auto offset : maskStorage) {
            if (getMember<void*>(resource, offset) != nullptr) { return true; }
        }
        return false;
    }

    X5000Memory::Requirements resourceRequirements(void* const resource, void* const shared)
    {
        if (resource == nullptr || !ownsAccelerator(getMember<IOService*>(resource, resourceAccelerator))) {
            return {};
        }

        X5000Memory::Requirements usage{};
        usage.kind               = static_cast<ResourceKind>(getMember<UInt8>(resource, resourceType));
        auto* const ownerTask    = shared != nullptr ? getMember<void*>(shared, sharedTask) : nullptr;
        usage.usesTaskVM         = hasPerTaskPageTable(ownerTask);
        usage.existingAllocation = getMember<void*>(resource, primaryMemory) != nullptr;
        usage.specialAddress     = (getMember<UInt32>(resource, resourceFlags) & specialResource) != 0;
        if (usage.kind == ResourceKind::Texture || usage.kind == ResourceKind::Surface) {
            const auto attributes  = getMember<UInt8>(resource, surfaceFlags);
            usage.importsSurface   = getMember<void*>(resource, resourceSurface) != nullptr;
            usage.directDisplay    = (attributes & displayAddress) != 0;
            usage.auxiliaryStorage = hasAuxiliaryStorage(resource);
            if (usage.kind == ResourceKind::Surface) {
                auto* const       task           = getGPUTask(resource);
                auto* const       imported       = getMember<OSObject*>(resource, backingMemory);
                const auto* const layout         = getMember<void*>(resource, surfaceLayout);
                const bool        systemBacking  = imported != nullptr && imported->metaCast(sysMemoryClass) != nullptr;
                usage.usesTaskVM                 = hasPerTaskPageTable(task);
                usage.specialAddress            |= (attributes & externalSurfaceLayout) != 0;
                usage.hasSurfaceCache = systemBacking && layout != nullptr && (attributes & surfaceInitialized) != 0;
                usage.hasLinearClientBuffer =
                    clientBufferVerified && systemBacking && layout == nullptr && attributes == 0 && task == ownerTask
                    && (getMember<UInt8>(imported, memoryFlags) & clientBufferMemory) != 0
                    && (getMember<UInt32>(resource, resourceCopyFlags) & (copyKindMask | copyFormatMask))
                           == copyKindLinear;
            }
        }
        return usage;
    }

    BackingKind primaryBackingForResource(void* const resource, void* const shared)
    {
        return X5000Memory::choosePrimaryBacking(resourceRequirements(resource, shared));
    }

    struct EntryHead
    {
        mach_vm_address_t address{0};
        UInt8             bytes[8]{};
    };

    struct Image
    {
        KernelPatcher&    patcher;
        size_t            id;
        mach_vm_address_t start;
        size_t            size;

        mach_vm_address_t resolve(const char* const symbol) const
        {
            const auto address = patcher.solveSymbol(id, symbol, start, size);
            patcher.clearError();
            return address;
        }

        bool contains(const mach_vm_address_t address, const size_t bytes) const
        {
            return address >= start && bytes <= size && address - start <= size - bytes;
        }

        template<size_t Count>
        bool matches(const mach_vm_address_t address, const UInt8 (&bytes)[Count]) const
        {
            return contains(address, Count) && memcmp(reinterpret_cast<const void*>(address), bytes, Count) == 0;
        }

        bool calls(const mach_vm_address_t address, const mach_vm_address_t target) const
        {
            if (!contains(address, 5) || !contains(target, 1) || *reinterpret_cast<const UInt8*>(address) != 0xE8) {
                return false;
            }
            SInt32 relative{};
            memcpy(&relative, reinterpret_cast<const void*>(address + 1), sizeof(relative));
            return address + 5 + static_cast<mach_vm_address_t>(static_cast<SInt64>(relative)) == target;
        }

        // Bytes of [base, base + wanted) that lie inside the image.
        size_t span(const mach_vm_address_t base, const size_t wanted) const
        {
            if (base < start || base - start >= size) { return 0; }
            const auto left = size - static_cast<size_t>(base - start);
            return wanted < left ? wanted : left;
        }

        // First address in [base, base + wanted) where predicate(bytes) holds (it may read 8 bytes), or 0.
        template<typename Predicate>
        mach_vm_address_t scan(const mach_vm_address_t base, const size_t wanted, Predicate predicate,
                               const size_t from = 0) const
        {
            const auto limit = span(base, wanted);
            for (size_t index = from; index + 8 <= limit; index++) {
                if (predicate(reinterpret_cast<const UInt8*>(base + index))) { return base + index; }
            }
            return 0;
        }

        template<size_t Count>
        mach_vm_address_t find(const mach_vm_address_t base, const size_t wanted, const UInt8 (&bytes)[Count],
                               const size_t from = 0) const
        {
            const auto limit = span(base, wanted);
            for (size_t index = from; index + Count <= limit; index++) {
                if (memcmp(reinterpret_cast<const void*>(base + index), bytes, Count) == 0) { return base + index; }
            }
            return 0;
        }

        bool hasU32(const mach_vm_address_t base, const size_t wanted, const UInt32 value) const
        {
            return scan(base, wanted,
                        [value](const UInt8* bytes)
                        {
                            UInt32 word{};
                            memcpy(&word, bytes, sizeof(word));
                            return word == value;
                        }) != 0;
        }

        // First callq <target> in [base, base + wanted), or 0.
        mach_vm_address_t findCall(const mach_vm_address_t base, const size_t wanted, const mach_vm_address_t target) const
        {
            const auto limit = span(base, wanted);
            for (size_t index = 0; index + 5 <= limit; index++) {
                if (calls(base + index, target)) { return base + index; }
            }
            return 0;
        }

        bool install(KernelPatcher::RouteRequest* routes, const size_t count) const
        {
            const auto result = patcher.routeMultipleLong(id, routes, count, start, size);
            patcher.clearError();
            return result;
        }

        // Lilu can report success after writing the trampoline without the jump; compare the entry before and after.
        EntryHead head(const char* const symbol) const
        {
            EntryHead entry{resolve(symbol)};
            if (entry.address != 0 && contains(entry.address, sizeof(entry.bytes))) {
                memcpy(entry.bytes, reinterpret_cast<const void*>(entry.address), sizeof(entry.bytes));
            }
            else {
                entry.address = 0;
            }
            return entry;
        }

        static bool patched(const EntryHead& entry)
        {
            return entry.address != 0
                   && memcmp(reinterpret_cast<const void*>(entry.address), entry.bytes, sizeof(entry.bytes)) != 0;
        }

        template<typename Function>
        bool branch(const mach_vm_address_t address, Function function) const
        {
            KernelPatcher::RouteRequest request{nullptr, function};
            request.from = address;
            return install(&request, 1);
        }
    };

}    // namespace

[[gnu::used]]
static mach_vm_address_t taUnifiedPrimaryNative asm("_taUnifiedPrimaryNative"){0};
[[gnu::used]]
static mach_vm_address_t taUnifiedPrimarySystem asm("_taUnifiedPrimarySystem"){0};
[[gnu::used]]
static mach_vm_address_t taUnifiedOriginalFactory asm("_taUnifiedOriginalFactory"){0};

extern "C" [[gnu::used, gnu::noinline]]
bool taUnifiedUseSystem(void* const resource, void* const shared)
{
    auto usage = resourceRequirements(resource, shared);
    if (X5000Memory::choosePrimaryBacking(usage) == BackingKind::Native) { return false; }

    const auto* const parameters = getAllocationParameters(resource);
    if (parameters == nullptr) { return false; }

    // The allocation parameter block starts at resource+0x218; its size field is at +0x18.
    usage.size = getMember<UInt64>(const_cast<void*>(parameters), 0x18);
    if (usage.kind == ResourceKind::Texture) {
        const bool sized = usage.size > 0 && usage.size <= X5000Memory::nativeSmallMaxBytes;
        if (sized) {
            increment(nativeSmallCandidates);
            recordHistogram(nativeSmallCandidateSizeHistogram, X5000Memory::sizeBucket(usage.size));
        }
        else if (usage.size > X5000Memory::nativeSmallMaxBytes) {
            increment(nativeSmallTooLarge);
        }
        if (nativeSmallBudgetBytes == 0) {
            if (sized) { increment(nativeSmallDisabled); }
        }
        else if (sized) {
            const auto used = nativeSmallUsedBytes();
            if (X5000Memory::nativeSmallEligible(usage, nativeSmallBudgetBytes, used)) {
                increment(nativeSmallEligible);
                const auto reservation = reserveNativeSmall(resource, usage.size);
                if (reservation == NativeSmallReservation::Reserved
                    || reservation == NativeSmallReservation::Duplicate)
                {
                    if (reservation == NativeSmallReservation::Duplicate) {
                        increment(nativeSmallDuplicateReservations);
                    }
                    recordHistogram(nativeSmallSizeHistogram, X5000Memory::sizeBucket(usage.size));
                    return false;
                }
                increment(nativeSmallFallbacks);
                if (reservation == NativeSmallReservation::Budget) { increment(nativeSmallFallbackBudget); }
                else if (reservation == NativeSmallReservation::NoMemory) {
                    increment(nativeSmallFallbackTracking);
                }
                else { increment(nativeSmallFallbackUnavailable); }
            }
            else {
                increment(nativeSmallFallbacks);
                increment(nativeSmallFallbackBudget);
            }
        }
    }

    if (!hasPerTaskPageTable(getGPUTask(resource))) { return false; }
    return X5000Memory::validAlignment(getMember<UInt64>(resource, allocationAlignment), PAGE_SIZE);
}

// IOAccelResource2::allocMemory takes the system memory path when bit 21 of the driver configuration is set. The branch
// replaces `movq 0x18(%rdi), %rdi; movl 0xc90(%rdi), %eax; btl $0x15, %eax` (14 bytes) and sends eligible Renoir
// resources to the system memory path (bit 26 cleared for the macOS 15+ code that tests it), everything else to the
// instruction after the original `jb`. %rbx|%r14 hold the resource and %r15 the shared object in every build.
[[gnu::naked]]
static void primaryBranchRbx()
{
    asm volatile("movq %rbx, %rdi\n"
                 "movq %r15, %rsi\n"
                 "callq _taUnifiedUseSystem\n"
                 "movq 0x18(%rbx), %rdi\n"
                 "testb %al, %al\n"
                 "movl 0xc90(%rdi), %eax\n"
                 "jz 1f\n"
                 "btrl $0x1a, %eax\n"
                 "jmpq *_taUnifiedPrimarySystem(%rip)\n"
                 "1:\n"
                 "btl $0x15, %eax\n"
                 "jc 2f\n"
                 "jmpq *_taUnifiedPrimaryNative(%rip)\n"
                 "2: jmpq *_taUnifiedPrimarySystem(%rip)\n");
}

[[gnu::naked]]
static void primaryBranchR14()
{
    asm volatile("movq %r14, %rdi\n"
                 "movq %r15, %rsi\n"
                 "callq _taUnifiedUseSystem\n"
                 "movq 0x18(%r14), %rdi\n"
                 "testb %al, %al\n"
                 "movl 0xc90(%rdi), %eax\n"
                 "jz 1f\n"
                 "btrl $0x1a, %eax\n"
                 "jmpq *_taUnifiedPrimarySystem(%rip)\n"
                 "1:\n"
                 "btl $0x15, %eax\n"
                 "jc 2f\n"
                 "jmpq *_taUnifiedPrimaryNative(%rip)\n"
                 "2: jmpq *_taUnifiedPrimarySystem(%rip)\n");
}

[[gnu::used]]
static mach_vm_address_t taBufferPoolCreate asm("_taBufferPoolCreate"){0};
[[gnu::used]]
static mach_vm_address_t taBufferPoolSkip asm("_taBufferPoolSkip"){0};

extern "C" [[gnu::used, gnu::noinline]]
bool taUnifiedBufferPool(IOService* const accelerator)
{
    // Without the pooled path (hand-back and re-keying) no pool is created, so no task-keyed dirty slots appear.
    if (!ownsAccelerator(accelerator) || !pooledHandBack) { return false; }
    __atomic_store_n(&activeAccelerator, accelerator, __ATOMIC_RELEASE);
    SYSLOG("TurboAPU", "UnifiedMemory: Creating the native buffer pool for unified memory backings");
    return true;
}

// Replaces the native config test so the accelerator start path also creates the pool for the Renoir accelerator.
[[gnu::naked]]
static void poolCreateBranchRbx()
{
    asm volatile("testb $0x20, 0xc92(%rbx)\n"
                 "jnz 1f\n"
                 "movq %rbx, %rdi\n"
                 "callq _taUnifiedBufferPool\n"
                 "testb %al, %al\n"
                 "jz 2f\n"
                 "1: movl $0x1b0, %edi\n"
                 "jmpq *_taBufferPoolCreate(%rip)\n"
                 "2: jmpq *_taBufferPoolSkip(%rip)\n");
}

[[gnu::naked]]
static void poolCreateBranchR14()
{
    asm volatile("testb $0x20, 0xc92(%r14)\n"
                 "jnz 1f\n"
                 "movq %r14, %rdi\n"
                 "callq _taUnifiedBufferPool\n"
                 "testb %al, %al\n"
                 "jz 2f\n"
                 "1: movl $0x1b0, %edi\n"
                 "jmpq *_taBufferPoolCreate(%rip)\n"
                 "2: jmpq *_taBufferPoolSkip(%rip)\n");
}

namespace
{

    constexpr UInt32 dataMemoryOptions =
        kIODirectionInOut | kIOMemoryPageable | kIOMemoryPurgeable | kIOMapCacheMask | kIOMemoryKernelUserShared;
    constexpr UInt32 pageablePrimaryOptions =
        kIODirectionInOut | kIOMemoryPageable | kIOMemoryPurgeable | kIOMapCopybackCache;
    static_assert(pageablePrimaryOptions == 0x363);

    bool usePageableData(void* const resource, void* const shared, const UInt32 options)
    {
        return resource != nullptr
               && getMember<UInt8>(resource, resourceType) == static_cast<UInt8>(ResourceKind::DataBuffer)
               && (getMember<UInt8>(resource, dataBufferFlags) & dataBufferNativePlacement) == 0
               && (options & ~dataMemoryOptions) == 0
               && primaryBackingForResource(resource, shared) == BackingKind::Buffer;
    }

    BackingKind backingKind(const mach_vm_address_t caller, IOService* const accelerator, void* const shared,
                            void* const resource, const UInt32 options)
    {
        if (!ownsAccelerator(accelerator) || caller != primaryFactoryReturn || options != pageablePrimaryOptions) {
            return BackingKind::Native;
        }
        return primaryBackingForResource(resource, shared);
    }

    void* ownedPool(IOService* accelerator);
    void  samplePool(void* pool);

    OSObject* newPageableBacking(IOService* const accelerator, void* const task, void* const shared,
                                 void* const resource, const UInt32 options, const UInt64 size, const bool unshared,
                                 const BackingKind kind, const UInt64 alignment, OSObject* const cachedMemory = nullptr)
    {
        StageTimer createTimer(backingCreateNs, backingCreateMaxNs, backingCreateCount, backingCreateHistogram);
        __atomic_store_n(&umaLastSize, size, __ATOMIC_RELAXED);
        increment(umaRequestBytes, size);
        recordHistogram(umaSizeHistogram, X5000Memory::sizeBucket(size));
        switch (kind) {
            case BackingKind::Buffer : increment(umaBufferRequestBytes, size); break;
            case BackingKind::Texture: increment(umaTextureRequestBytes, size); break;
            case BackingKind::Surface: increment(umaSurfaceRequestBytes, size); break;
            case BackingKind::Native : break;
        }
        const bool large     = size > nativePoolLimit;
        const bool wantsPool = pooledHandBack && (!large || largeBuckets);
        // newPoolDescriptors only serves requests made inside this scope; withOptions takes its pageable path
        // otherwise.
        const bool pooled = cachedMemory == nullptr && wantsPool && enterScope(pooledScopes, accelerator);
        if (large && pooled) { increment(poolLargeRequests); }
        OSObject* memory = cachedMemory;
        if (memory == nullptr) {
            StageTimer factoryTimer(allocFactoryNs, allocFactoryMaxNs, allocFactoryCount, allocFactoryHistogram);
            memory = static_cast<OSObject*>(
            reinterpret_cast<void* (*)(IOService*, void*, void*, void*, UInt32, UInt64, bool)>(
                taUnifiedOriginalFactory)(accelerator, task, shared, resource, options, size, unshared));
        }
        if (pooled) { leaveScope(pooledScopes, accelerator); }
        if (memory == nullptr) {
            increment(allocationFailures);
            return nullptr;
        }

        if (alignment != 0) {
            if (memory->metaCast(sysMemoryClass) == nullptr || !X5000Memory::validAlignment(alignment, PAGE_SIZE)) {
                memory->release();
                increment(allocationFailures);
                return nullptr;
            }
            getMember<UInt32>(memory, sysMemoryAlignment) = static_cast<UInt32>(alignment);
        }

        // WindowServer recreates resources on the same backing many times per second. Keeping the orphaned mapping
        // lets the next resource reuse its GPU address and page-table entries instead of rewriting every entry. The
        // native GART collector, unwire, purge and address-space reclaim still release orphaned mappings.
        setMemoryFlags(memory, keepOrphanedMappings);

        // Pool backings arrive wired; the native wired notification ran before the backing was registered.
        const auto flags     = getMember<UInt32>(memory, memoryFlags);
        const auto residency = (flags & wiredMemory) != 0 ? Residency::Wired : Residency::Cold;
        if ((flags & pooledMemory) != 0) {
            increment(pooledAllocations);
            samplePool(ownedPool(accelerator));
        }
        if (cachedMemory != nullptr) {
            IOSimpleLockLock(backingLock);
            auto* const backing = *findBacking(memory);
            if (backing != nullptr) {
                const auto oldSize    = backing->size;
                backing->size         = getMember<UInt64>(memory, memorySize);
                backing->residency    = residency;
                backing->poolReturned = false;
                if (backing->size > oldSize) { increment(liveBytes, backing->size - oldSize); }
                else if (oldSize > backing->size) {
                    __atomic_sub_fetch(&liveBytes, oldSize - backing->size, __ATOMIC_RELAXED);
                }
            }
            IOSimpleLockUnlock(backingLock);
            if (backing == nullptr) {
                memory->release();
                increment(allocationFailures);
                return nullptr;
            }
        }
        else {
            auto* const backing = static_cast<Backing*>(IOMalloc(sizeof(Backing)));
            if (backing == nullptr) {
                memory->release();
                increment(allocationFailures);
                return nullptr;
            }
        IOSimpleLockLock(backingLock);
        auto& bucket = bucketFor(memory);
        *backing     = {memory, bucket, getMember<UInt64>(memory, memorySize), residency};
        bucket       = backing;
        increment(liveBytes, backing->size);
        IOSimpleLockUnlock(backingLock);
        }
        switch (kind) {
            case BackingKind::Buffer : increment(bufferAllocations); break;
            case BackingKind::Texture: increment(textureAllocations); break;
            case BackingKind::Surface: increment(surfaceAllocations); break;
            case BackingKind::Native : break;
        }
        return memory;
    }

    [[gnu::noinline]]
    void* makeSystemMemory(IOService* const accelerator, void* const task, void* const shared, void* const resource,
                           const UInt32 options, const UInt64 size, const bool unshared)
    {
        const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
        // allocDataBufferMemory asks for its backing without a resource; allocateData marked the thread when it chose
        // a pageable data buffer.
        if (resource == nullptr && task == nullptr && bufferFactoryReturn != 0 && caller == bufferFactoryReturn
            && ownsAccelerator(accelerator) && (options & ~dataMemoryOptions) == 0 && inScope(dataScopes, shared))
        {
            return newPageableBacking(accelerator, nullptr, shared, nullptr, options | kIOMemoryPageable, size, false,
                                      BackingKind::Buffer, 0);
        }
        const auto kind = backingKind(caller, accelerator, shared, resource, options);
        if (kind == BackingKind::Native) {
            return FunctionCast(makeSystemMemory, taUnifiedOriginalFactory)(accelerator, task, shared, resource,
                                                                              options, size, unshared);
        }

        const auto alignment = resource != nullptr ? getMember<UInt64>(resource, allocationAlignment) : 0;
        auto* const cached    = takeHotCache(accelerator, shared, resource, options, size, kind);
        return newPageableBacking(accelerator, task, shared, resource, options, size, unshared, kind, alignment,
                                  cached);
    }

    bool allocateData(void* const resource, void* const shared, const bool preferVideo, const UInt32 options)
    {
        const auto original = FunctionCast(allocateData, originalDataAllocator);
        const bool pageable = usePageableData(resource, shared, options) && enterScope(dataScopes, shared);
        const auto result   = original(resource, shared, preferVideo && !pageable, options);
        if (pageable) { leaveScope(dataScopes, shared); }
        return result;
    }

    UInt64 getWiredBudget(IOService* const accelerator)
    {
        const auto native = getMember<UInt64>(accelerator, acceleratorWiredLimit);
        if (!ownsAccelerator(accelerator)) { return native; }
        const auto budget = X5000Memory::wiredBudget(native, requestedBudgetMiB);
        __atomic_store_n(&effectiveBudget, budget, __ATOMIC_RELAXED);
        return budget;
    }

    UInt64 getSingleAllocationBudget(IOService* const accelerator)
    {
        const auto native = FunctionCast(getSingleAllocationBudget, originalSingleLimit)(accelerator);
        if (!ownsAccelerator(accelerator) || requestedBudgetMiB == 0) { return native; }
        return X5000Memory::singleAllocationBudget(native, getWiredBudget(accelerator), PAGE_SIZE);
    }

    IOReturn getConfig(IORegistryEntry* const device, void* const config)
    {
        const auto result = FunctionCast(getConfig, originalGetConfig)(device, config);
        if (result != kIOReturnSuccess || !ownsAccelerator(getMember<IOService*>(device, deviceAccelerator))) {
            return result;
        }
        const auto* const api = OSDynamicCast(OSString, device->getProperty("API"));
        if (api == nullptr) { return result; }

        const auto wired = getMember<UInt64>(config, configWiredBudget);
        const auto vram  = getMember<UInt64>(config, configNativeVram);
        if (api->isEqualTo("GL/CL")) {
            const auto budget = X5000Memory::glCommandBudgetKiBForUMA(wired, vram, PAGE_SIZE);
            if (budget != 0) {
                getMember<UInt32>(config, GLBudget::ConfigBudget)  = budget;
                getMember<UInt32>(config, 0)                      |= GLBudget::ConfigCommandBudgetPresent;
                __atomic_store_n(&glBudgetKiB, budget, __ATOMIC_RELAXED);
                increment(glBudgetQueries);
            }
            return result;
        }
        if (!api->isEqualTo("Metal") || !__atomic_load_n(&metalSegmentReady, __ATOMIC_ACQUIRE)) { return result; }

        const auto budget = X5000Memory::recommendedWorkingSetForUMA(wired, vram, PAGE_SIZE);
        if (budget != 0) {
            getMember<UInt64>(config, configTextureBudget)  = budget;
            getMember<UInt32>(config, 0)                   |= configSeparateWorkingSet;
            __atomic_store_n(&metalWorkingSet, budget, __ATOMIC_RELAXED);
            increment(metalBudgetQueries);
        }
        return result;
    }

    void didWire(IOService* const accelerator, void* const memory)
    {
        FunctionCast(didWire, originalWired)(accelerator, memory);
        if (!ownsAccelerator(accelerator)) { return; }
        updateBackingResidency(memory, true);
        __atomic_store_n(&totalResidentBytes, getMember<UInt64>(accelerator, acceleratorWiredBytes), __ATOMIC_RELAXED);
    }

    void didUnwire(IOService* const accelerator, void* const memory)
    {
        FunctionCast(didUnwire, originalUnwired)(accelerator, memory);
        if (!ownsAccelerator(accelerator)) { return; }
        updateBackingResidency(memory, false);
        __atomic_store_n(&totalResidentBytes, getMember<UInt64>(accelerator, acceleratorWiredBytes), __ATOMIC_RELAXED);
    }

    bool requestsImmediatePurge(const UInt32 state)
    {
        // Volatile only permits discard under memory pressure; the native LRU can
        // still unwire it later. Unwiring immediately makes transient WindowServer
        // transitions rewire the same backing at 6-14 ms per surface.
        return state == kIOMemoryPurgeableEmpty;
    }

    void releasePurgeableBacking(OSObject* const memory, const UInt32 state)
    {
        if (!requestsImmediatePurge(state) || memory == nullptr || memory->metaCast(sysMemoryClass) == nullptr) {
            return;
        }
        constexpr UInt32 requiredOptions = kIOMemoryPageable | kIOMemoryPurgeable;
        const auto       flags           = getMember<UInt32>(memory, memoryFlags);
        if ((flags & (wiredMemory | clientBufferMemory)) != wiredMemory
            || ((flags >> purgeableShift) & purgeableMask) != state
            || (getMember<UInt32>(memory, memoryOptionsOffset) & requiredOptions) != requiredOptions
            || getPrepareCount(memory) != 0 || !allEventsComplete(memory))
        {
            return;
        }
        unwireMemory(memory);
        increment(purgeUnwires);
    }

    [[gnu::noinline]]
    void setResourcePurgeable(void* const resource, const UInt32 backingState, const UInt32 primaryState,
                              UInt32* const previous)
    {
        const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
        FunctionCast(setResourcePurgeable, originalSetResourcePurgeable)(resource, backingState, primaryState,
                                                                         previous);
        if (caller != purgeRequestReturn || !ready() || !requestsImmediatePurge(primaryState)) { return; }

        const auto kind = static_cast<ResourceKind>(getMember<UInt8>(resource, resourceType));
        if ((kind != ResourceKind::Texture && kind != ResourceKind::DataBuffer)
            || (kind == ResourceKind::Texture && getMember<void*>(resource, resourceSurface) != nullptr))
        {
            return;
        }
        auto* const primary = getMember<OSObject*>(resource, primaryMemory);
        if (!isManaged(primary)) { return; }
        auto* const backing = getMember<OSObject*>(resource, backingMemory);
        releasePurgeableBacking(primary, primaryState);
        if (backing != primary) { releasePurgeableBacking(backing, backingState); }
    }

    void freeBacking(void* const memory)
    {
        StageTimer timer(backingFreeNs, backingFreeMaxNs, backingFreeCount, backingFreeHistogram);
        if (ready()) {
            IOSimpleLockLock(backingLock);
            auto** const link    = findBacking(memory);
            auto* const  backing = *link;
            if (backing != nullptr) {
                *link = backing->next;
                __atomic_sub_fetch(&liveBytes, backing->size, __ATOMIC_RELAXED);
            }
            IOSimpleLockUnlock(backingLock);
            if (backing != nullptr) {
                UInt64 mappings = 0;
                while (backing->mappings != nullptr) {
                    auto* const mapping = backing->mappings;
                    backing->mappings   = mapping->next;
                    IOFree(mapping, sizeof(TaskMapping));
                    mappings++;
                }
                mappingsRemoved(mappings);
                IOFree(backing, sizeof(Backing));
            }
        }
        FunctionCast(freeBacking, originalFree)(memory);
    }

    void freeResource(void* const resource)
    {
        releaseNativeSmall(resource);
        FunctionCast(freeResource, originalResourceFree)(resource);
    }

    void releaseMemory(OSObject* const memory)
    {
        if (storeHotCache(memory)) { return; }
        FunctionCast(releaseMemory, originalMemoryRelease)(memory);
    }

    template<typename Function>
    Function virtualSlot(const void* const object, const size_t slot)
    {
        return reinterpret_cast<Function>((*static_cast<void* const* const*>(object))[slot / sizeof(void*)]);
    }

    // Caller holds the accelerator lock.
    void samplePool(void* const pool)
    {
        if (pool == nullptr) { return; }
        __atomic_store_n(&activePool, pool, __ATOMIC_RELEASE);
        for (size_t bucket = 0; bucket < poolBuckets; bucket++) {
            __atomic_store_n(&poolSnapshot[bucket][0],
                             getMember<UInt32>(pool, poolWiredCount + bucket * poolBucketStride), __ATOMIC_RELAXED);
            __atomic_store_n(&poolSnapshot[bucket][1],
                             getMember<UInt32>(pool, poolPurgeableCount + bucket * poolBucketStride), __ATOMIC_RELAXED);
            __atomic_store_n(&poolSnapshot[bucket][2],
                             getMember<UInt32>(pool, poolDirtyCount + bucket * poolDirtyStride), __ATOMIC_RELAXED);
        }
    }

    void* ownedPool(IOService* const accelerator)
    {
        return ownsAccelerator(accelerator) && getMember<UInt32>(accelerator, acceleratorPoolEnabled) != 0 ?
                   getMember<void*>(accelerator, acceleratorPool) :
                   nullptr;
    }

    // Dirty pool slots are matched by the raw task pointer. IOAccelShared2::free releases its orphan pools here (under
    // the accelerator lock) before it drops its task reference, so the task's dirty slots are re-keyed to kernel_task
    // first. Kernel requests never take dirty slots, so those pieces are reused only after the pool timer zero-fills
    // them, and a later task at the same address cannot receive them.
    void releaseShared(void* const orphanPool, void* const shared)
    {
        flushHotCacheShared(shared);
        auto* const pool =
            shared != nullptr && pooledHandBack ? ownedPool(getMember<IOService*>(shared, sharedAccelerator)) : nullptr;
        if (pool != nullptr) {
            auto* const task = getMember<void*>(shared, sharedPoolTask);
            for (size_t bucket = 0; task != nullptr && bucket < poolBuckets; bucket++) {
                auto* const slots = getMember<UInt8*>(pool, poolDirtySlots + bucket * poolDirtyStride);
                auto        mask  = getMember<UInt64>(pool, poolDirtyMask + bucket * poolDirtyStride);
                while (slots != nullptr && mask != 0) {
                    const auto slot  = static_cast<size_t>(__builtin_ctzll(mask));
                    mask            &= mask - 1;
                    auto& owner      = *reinterpret_cast<void**>(slots + slot * poolDirtySlotBytes + sizeof(void*));
                    if (owner == task) {
                        owner = kernel_task;
                        increment(poolRekeyed);
                    }
                }
            }
            samplePool(pool);
        }
        FunctionCast(releaseShared, originalSharedRelease)(orphanPool, shared);
    }

    // Native orphanIt merges only the events of the mappings that are left. The PTE releases of the pruned ones are
    // added to the dirty slots that now hold this backing's descriptors. Caller holds the accelerator lock.
    void addPruneEventToSlots(OSObject* const memory)
    {
        auto* const pool        = ownedPool(getMember<IOService*>(memory, memoryAccelerator));
        auto* const descriptors = getMember<void* const*>(memory, memoryDescriptors);
        const auto  count       = getMember<UInt32>(memory, memoryDescriptorCount);
        if (pool == nullptr || descriptors == nullptr || count == 0) { return; }
        for (size_t bucket = 0; bucket < poolBuckets; bucket++) {
            auto* const slots  = getMember<UInt8*>(pool, poolDirtySlots + bucket * poolDirtyStride);
            auto* const events = getMember<UInt8*>(pool, poolDirtyEvents + bucket * poolDirtyStride);
            auto        mask   = getMember<UInt64>(pool, poolDirtyMask + bucket * poolDirtyStride);
            while (slots != nullptr && events != nullptr && mask != 0) {
                const auto slot         = static_cast<size_t>(__builtin_ctzll(mask));
                mask                   &= mask - 1;
                auto* const descriptor  = *reinterpret_cast<void**>(slots + slot * poolDirtySlotBytes);
                for (UInt32 index = 0; index < count; index++) {
                    if (descriptors[index] != descriptor) { continue; }
                    virtualSlot<void (*)(void*, void*, void*)>(pruneMachine, eventMergeSlot)(
                        pruneMachine, pruneEvent, events + slot * eventBytes);
                    break;
                }
            }
        }
        samplePool(pool);
    }

    // Marks a backing's descriptors as handed back (by us or by native orphanIt). Returns false if they already were.
    bool claimPoolReturn(void* const memory)
    {
        bool claimed = false;
        IOSimpleLockLock(backingLock);
        if (auto* const backing = *findBacking(memory); backing != nullptr && !backing->poolReturned) {
            backing->poolReturned = true;
            claimed               = true;
        }
        IOSimpleLockUnlock(backingLock);
        return claimed;
    }

    // Holds a wired pooled backing while its orphaned mappings are pruned, so that the last release_pte does not
    // unwire every piece just before the backing is destroyed.
    bool holdsPooledWire(OSObject* const memory)
    {
        const auto flags = getMember<UInt32>(memory, memoryFlags);
        if ((flags & (pooledMemory | wiredMemory)) != (pooledMemory | wiredMemory)) { return false; }
        virtualSlot<void (*)(OSObject*)>(memory, incrementWireSlot)(memory);
        return true;
    }

    // Same hand-back as IOAccelSysMemory::orphanIt, for a dying pooled backing whose orphaned mappings were all idle
    // and released. Exactly one reference is left: orphanBacking's own, or the temporary one that
    // IOAccelMemory::release holds across pruneOrphanedMappings. Same-task reuse inherits the merged mapping events;
    // other tasks get the pieces after the pool timer zero-fills them once the events complete.
    bool returnPooledDescriptors(OSObject* const memory)
    {
        auto* const accelerator = getMember<IOService*>(memory, memoryAccelerator);
        auto* const descriptors = getMember<void*>(memory, memoryDescriptors);
        const auto  count       = getMember<UInt32>(memory, memoryDescriptorCount);
        auto&       flags       = getMember<UInt32>(memory, memoryFlags);
        const auto  state       = (flags >> purgeableShift) & purgeableMask;
        auto* const pool        = ownedPool(accelerator);
        if (pool == nullptr || descriptors == nullptr || count == 0 || state > volatileState
            || memory->getRetainCount() != 1 || getMember<void*>(memory, memoryResource) != nullptr
            || !claimPoolReturn(memory))
        {
            return false;
        }
        // pruneEvent already holds the VMPT stamps of the PTE releases; add the events of any mapping left.
        auto* const event = pruneEvent;
        mergeMappingEvents(memory, event);
        auto* const shared = getMember<void*>(memory, memoryShared);
        auto* const task =
            shared != nullptr ? getMember<void*>(shared, sharedPoolTask) : static_cast<void*>(kernel_task);
        // The dying backing must not re-apply a purgeable state to pieces that now belong to the pool.
        flags =
            (flags & ~(orphanedPurgeable | (purgeableMask << purgeableShift))) | (nonVolatileState << purgeableShift);
        releasePoolDescriptors(pool, descriptors, count, task, event);
        kickPoolTimer(accelerator);
        samplePool(pool);
        increment(poolReturns);
        increment(poolReturnPieces, count);
        return true;
    }

    // Starts collecting the VMPT events of the PTE releases done by the coming prune and holds the backing wired.
    // Returns false (nothing held) unless the backing is a wired pooled one and the collector is free.
    bool beginPooledPrune(OSObject* const memory)
    {
        // The collector is used under the accelerator lock; the exchange keeps a second thread out regardless.
        thread_t    expected   = nullptr;
        auto* const machine    = pooledHandBack ? getEventMachine(memory) : nullptr;
        const bool  collecting = machine != nullptr
                                && __atomic_compare_exchange_n(&pruneOwner, &expected, current_thread(), false,
                                                               __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
        const bool held = collecting && holdsPooledWire(memory);
        if (held) {
            pruneAccelerator = getMember<IOService*>(memory, memoryAccelerator);
            pruneMachine     = machine;
            memset(pruneEvent, 0xAA, sizeof(pruneEvent));
            virtualSlot<void (*)(void*, void*)>(pruneMachine, eventInitSlot)(pruneMachine, pruneEvent);
        }
        else if (collecting) {
            __atomic_store_n(&pruneOwner, nullptr, __ATOMIC_RELEASE);
        }
        return held;
    }

    void endPooledPrune()
    {
        pruneMachine     = nullptr;
        pruneAccelerator = nullptr;
        __atomic_store_n(&pruneOwner, nullptr, __ATOMIC_RELEASE);
    }

    // A backing is orphaned once only orphaned mappings reference it. Nothing can revive them any more, and a pooled
    // backing hands its pages back to the pool here, so idle mappings are released first, as in IOAccelMemory::release.
    // Mappings with GPU work still pending stay orphaned under the native rules. The gate is the registry rather than
    // the kept-mappings flag, because a fixed-address mapping clears the flag while earlier orphans remain.
    void orphanBacking(OSObject* const memory)
    {
        const auto orphan = FunctionCast(orphanBacking, originalOrphan);
        if (!isManaged(memory)) {
            orphan(memory);
            return;
        }
        memory->retain();
        const bool held = beginPooledPrune(memory);
        const auto mappingsBefore = getMember<SInt16>(memory, memoryMappingCount);
        increment(mappingOrphanCalls);
        pruneOrphanedMappings(memory);
        recordPrunedMappings(memory, mappingsBefore);
        const auto mappingsLeft = getMember<SInt16>(memory, memoryMappingCount);
        if (mappingsLeft > 0) {
            increment(mappingOrphanWithMappings);
            if (held) { virtualSlot<void (*)(OSObject*)>(memory, decrementWireSlot)(memory); }
            // Native orphanIt hands a pooled backing's descriptors back itself. If they already went back, clearing the
            // pooled flag makes orphanIt skip releaseDescriptors.
            if ((getMember<UInt32>(memory, memoryFlags) & pooledMemory) != 0 && !claimPoolReturn(memory)) {
                getMember<UInt32>(memory, memoryFlags) &= ~pooledMemory;
            }
            orphan(memory);
            if (held) { addPruneEventToSlots(memory); }
        }
        else {
            increment(mappingOrphanEmpty);
            if (held) {
                // orphanIt runs after IOAccelMemory::release dropped its reference: only ours is left.
                if (!returnPooledDescriptors(memory)) { increment(poolReturnSkips); }
                virtualSlot<void (*)(OSObject*)>(memory, decrementWireSlot)(memory);
            }
        }
        if (held) { endPooledPrune(); }
        memory->release();
    }

    // Route of IOAccelMemory::pruneOrphanedMappings. Only the call from IOAccelMemory::release is handled: that caller
    // holds one temporary reference across the prune and drops it right after, so the backing dies when the prune
    // leaves no mapping and that reference is the only one.
    void pruneFromRelease(OSObject* const memory)
    {
        const auto original = FunctionCast(pruneFromRelease, originalPrune);
        if (reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0)) != releasePruneReturn || !ready()
            || !isManaged(memory))
        {
            original(memory);
            return;
        }
        const bool held = beginPooledPrune(memory);
        const auto mappingsBefore = getMember<SInt16>(memory, memoryMappingCount);
        increment(mappingPruneFromReleaseCalls);
        original(memory);
        recordPrunedMappings(memory, mappingsBefore);
        if (held) {
            if (getMember<SInt16>(memory, memoryMappingCount) == 0 && !returnPooledDescriptors(memory)) {
                increment(poolReturnSkips);
            }
            virtualSlot<void (*)(OSObject*)>(memory, decrementWireSlot)(memory);
            endPooledPrune();
        }
    }

    // The mapping lookup returns a task's orphaned mapping without comparing the requested address. Idle orphans are
    // released before a fixed-address request so that it gets a new mapping at that address.
    OSObject* mapAtAddress(OSObject* const memory, void* const task, const UInt32 options, const UInt64 address,
                           const UInt64 length)
    {
        const auto original = FunctionCast(mapAtAddress, originalMapAt);
        if (address == 0 || length == 0 || (getMember<UInt32>(memory, memoryFlags) & keptMappings) == 0) {
            return original(memory, task, options, address, length);
        }
        memory->retain();
        const bool managed = isManaged(memory);
        const SInt16 mappingsBefore = managed ? getMember<SInt16>(memory, memoryMappingCount) : 0;
        pruneOrphanedMappings(memory);
        if (managed) { recordPrunedMappings(memory, mappingsBefore); }
        auto* const mapping = original(memory, task, options, address, length);
        memory->release();
        return mapping;
    }

    bool initMapping(void* const mapping, IOService* const accelerator, void* const task, OSObject* const memory,
                     const UInt32 options)
    {
        increment(mappingInitCalls);
        const auto result = FunctionCast(initMapping, originalMapInit)(mapping, accelerator, task, memory, options);
        if (!result || !ownsAccelerator(accelerator) || !hasPerTaskPageTable(task) || !isManaged(memory)) {
            return result;
        }

        auto* const entry = static_cast<TaskMapping*>(IOMalloc(sizeof(TaskMapping)));
        if (entry == nullptr) {
            increment(mappingTrackingFailures);
            return result;
        }
        bool tracked = false;
        IOSimpleLockLock(backingLock);
        if (auto* const backing = *findBacking(memory); backing != nullptr) {
            *entry            = {mapping, task, backing->mappings};
            backing->mappings = entry;
            tracked           = true;
            mappingAdded();
        }
        IOSimpleLockUnlock(backingLock);
        if (!tracked) { IOFree(entry, sizeof(TaskMapping)); }
        return result;
    }

    void freeMapping(void* const mapping)
    {
        increment(mappingFreeCalls);
        TaskMapping* entry = nullptr;
        if (ready()) {
            IOSimpleLockLock(backingLock);
            if (auto* const backing = *findBacking(getMember<void*>(mapping, mappingMemory))) {
                auto** const link = findMapping(*backing, mapping);
                entry             = *link;
                if (entry != nullptr) { *link = entry->next; }
            }
            IOSimpleLockUnlock(backingLock);
        }
        if (entry != nullptr) {
            increment(mappingTrackedFrees);
            mappingsRemoved(1);
            IOFree(entry, sizeof(TaskMapping));
        }
        FunctionCast(freeMapping, originalMapFree)(mapping);
    }

    bool releaseMappingPTE(void* const mapping)
    {
        StageTimer timer(mappingReleaseNs, mappingReleaseMaxNs, mappingReleaseCount, mappingReleaseHistogram);
        const auto result = FunctionCast(releaseMappingPTE, originalReleasePTE)(mapping);
        if (!result || !ready()) { return result; }
        if (__atomic_load_n(&pruneOwner, __ATOMIC_ACQUIRE) == current_thread() && pruneMachine != nullptr
            && getMember<IOService*>(mapping, mappingAccelerator) == pruneAccelerator)
        {
            auto* const task    = getMember<void*>(mapping, mappingTask);
            auto* const context = task != nullptr && (getMember<UInt8>(task, taskFlags) & perTaskPageTable) != 0 ?
                                      getMember<UInt8*>(task, taskPageTable) :
                                      nullptr;
            if (context != nullptr) {
                virtualSlot<void (*)(void*, void*, void*)>(pruneMachine, eventMergeSlot)(
                    pruneMachine, context + contextUpdateEvent, pruneEvent);
            }
        }

        IOSimpleLockLock(backingLock);
        if (auto* const backing = *findBacking(getMember<void*>(mapping, mappingMemory))) {
            if (auto* const entry = *findMapping(*backing, mapping); entry != nullptr && entry->committed) {
                entry->releasedAt = backing->evictionEpoch;
                entry->committed  = false;
                increment(mappingOrphaned);
            }
        }
        IOSimpleLockUnlock(backingLock);
        return result;
    }

    bool commitMapping(void* const mapping)
    {
        StageTimer timer(mappingCommitNs, mappingCommitMaxNs, mappingCommitCount, mappingCommitHistogram);
        const auto result = FunctionCast(commitMapping, originalCommit)(mapping);
        if (!result || !ready()) { return result; }
        auto* const task = getMember<void*>(mapping, mappingTask);
        if (!hasPerTaskPageTable(task)) { return result; }

        const auto address = getMember<UInt64>(mapping, mappingGPUAddress);
        IOSimpleLockLock(backingLock);
        if (auto* const backing = *findBacking(getMember<void*>(mapping, mappingMemory))) {
            increment(taskCommits);
            if (auto* const entry = *findMapping(*backing, mapping); entry != nullptr && address != 0) {
                if (entry->address == 0) {
                    increment(mappingNewAddresses);
                }
                else if (entry->task != task || entry->address != address) {
                    increment(mappingAddressChanges);
                }
                else if (!entry->committed) {
                    increment(mappingRecommits);
                }
                if (entry->address != 0 && entry->task == task && entry->address == address && !entry->committed
                    && entry->releasedAt != backing->evictionEpoch && backing->residency == Residency::Wired)
                {
                    increment(sameAddressRecommits);
                    if (hasOtherTask(*backing, *entry)) { increment(sharedAddressRecommits); }
                }
                entry->address   = address;
                entry->task      = task;
                entry->size      = backing->size;
                entry->committed = true;
            }
        }
        IOSimpleLockUnlock(backingLock);
        return result;
    }

    bool systemBackedDisplayResource(void* const resource)
    {
        if (resource == nullptr || !ownsAccelerator(getMember<IOService*>(resource, resourceAccelerator))) {
            return false;
        }
        auto* const owner = getMember<UInt8>(resource, resourceType) == static_cast<UInt8>(ResourceKind::SurfaceAlias) ?
                                getMember<void*>(resource, resourceSurface) :
                                resource;
        if (owner == nullptr) { return false; }
        auto* memory = getMember<void*>(owner, primaryMemory);
        if (memory == nullptr) { memory = getMember<void*>(owner, backingMemory); }
        return isManaged(memory);
    }

    bool getFlip(void* const display, const UInt32 index, void* const first, void* const second, const UInt32 interval,
                 void* const flip, const bool fill, const UInt32 rotation, void* const savedFlip)
    {
        if (systemBackedDisplayResource(first) || (fill && systemBackedDisplayResource(second))) {
            increment(deniedFlips);
            return false;
        }
        return FunctionCast(getFlip, originalFlip)(display, index, first, second, interval, flip, fill, rotation,
                                                   savedFlip);
    }

    // Page-table write coalescing. mapVMPT calls AMDHWVMContext::updateContiguousPTEsWithDMAUsingAddr once per
    // physical segment, and pageable memory gives one 4 KiB page per segment (mostly physically descending), so every
    // page costs one 10-dword SDMA PTE_PDE packet. A thread entering AMDHWVMContext::mapVA claims the coalescing scope;
    // inside it, runs of single-entry updates for consecutive page-table entries are collected and written as one SDMA
    // WRITE_LINEAR packet with explicit entries (2 dwords each), as amdgpu's sdma_v4_0_vm_write_pte does. The run is
    // written before any other reservation or submission the thread makes on the pool and whenever the outermost
    // mapVMPT returns, i.e. before mapVA ends the update (endVMPTUpdate skips an empty pool). mapVA calls were never
    // seen overlapping (828 calls, at most one active). SDMA stays the only page-table writer.
    constexpr UInt32 sdmaWriteLinear = 2;    // SDMA_OP_WRITE, SDMA_SUBOP_WRITE_LINEAR = 0
    constexpr UInt32 pteBatchMax     = 256;

    struct PTEBatch
    {
        void*  context{nullptr};
        void*  pool{nullptr};
        UInt64 firstEntry{0};
        UInt64 flags{0};
        UInt32 count{0};
        bool   unmap{false};
        UInt64 addresses[pteBatchMax]{};
    };

    thread_t          pteOwner{nullptr};    // thread inside the outermost coalescing mapVMPT call
    UInt32            pteDepth{0};    // mapVMPT nesting of pteOwner; only pteOwner reads or writes it and pteBatch
    PTEBatch          pteBatch{};
    bool              pteBatchUnmap{false};
    mach_vm_address_t originalPTEUpdate{0};
    mach_vm_address_t originalMapVMPT{0};
    mach_vm_address_t originalMapVA{0};
    mach_vm_address_t originalUnmapVA{0};
    bool              unmapPTEReady{false};
    bool              unmapCoalesceRequested{false};
    mach_vm_address_t originalPoolReserve{0};
    mach_vm_address_t originalPoolSubmit{0};
    void              (*poolCommit)(void*, UInt32*){nullptr};
    UInt64            pteBatches{0};
    UInt64            pteBatchedEntries{0};
    UInt64            pteFallbacks{0};
    UInt64            pte64KRuns{0};
    UInt64            pte64KPages{0};

    bool ownsPTEBatch() { return __atomic_load_n(&pteOwner, __ATOMIC_ACQUIRE) == current_thread(); }

    void writePTEsNative(void* const context, const UInt64 entry, const UInt64 count, const UInt64 addr,
                         const UInt64 flags, const UInt64 step)
    {
        using Update = void (*)(void*, UInt64, UInt64, UInt64, UInt64, UInt64);
        reinterpret_cast<Update>(originalPTEUpdate)(context, entry, count, addr, flags, step);
    }

    // Writes the owner's pending run into its pool. If the pool cannot take the packet, the entries go through the
    // native writer one by one, so nothing is dropped.
    void flushPTEBatch()
    {
        if (pteBatch.count == 0) { return; }
        const auto count               = pteBatch.count;
        // Count complete 64 KiB groups that a fragmented PTE could cover: the PTE index and the physical base must
        // both be 64 KiB aligned and the physical pages must be consecutive. This is diagnostic only; the entries
        // below are still written as 4 KiB pages.
        for (UInt32 i = 0; i < count;) {
            if (pteBatch.unmap) { break; }
            const UInt64 entry   = pteBatch.firstEntry + 8ULL * i;
            const UInt64 address = pteBatch.addresses[i];
            if ((entry & 0x7F) == 0 && (address & 0xFFFF) == 0) {
                UInt32 end = i + 1;
                while (end < count && pteBatch.addresses[end] == address + PAGE_SIZE * (end - i)) { end++; }
                if (end - i >= 16) {
                    increment(pte64KRuns);
                    increment(pte64KPages, (end - i) & ~15U);
                    i = end;
                    continue;
                }
            }
            i++;
        }
        if (pteBatch.unmap) {
            updateMaximum(pteUnmapBatchPeak, count);
            if (count == pteBatchMax) { increment(pteUnmapBatchesFull); }
            recordHistogram(pteUnmapBatchSizeHistogram, X5000Memory::batchBucket(count));
        }
        else {
            updateMaximum(pteBatchPeak, count);
            if (count == pteBatchMax) { increment(pteBatchesFull); }
            recordHistogram(pteBatchSizeHistogram, X5000Memory::batchBucket(count));
        }
        pteBatch.count                 = 0;
        using Reserve                  = UInt32* (*)(void*, UInt32);
        const UInt32            dwords = 4 + 2 * count;
        auto* const             out    = reinterpret_cast<Reserve>(originalPoolReserve)(pteBatch.pool, dwords);
        if (out == nullptr) {
            increment(pteFallbacks);
            increment(pteBatch.unmap ? pteUnmapFallbacks : pteMapFallbacks);
            for (UInt32 i = 0; i < count; i++) {
                writePTEsNative(pteBatch.context, pteBatch.firstEntry + 8ULL * i, 1, pteBatch.addresses[i],
                                pteBatch.flags, PAGE_SIZE);
            }
            return;
        }
        out[0] = sdmaWriteLinear;
        out[1] = static_cast<UInt32>(pteBatch.firstEntry);
        out[2] = static_cast<UInt32>(pteBatch.firstEntry >> 32);
        out[3] = 2 * count - 1;
        for (UInt32 i = 0; i < count; i++) {
            const auto value = pteBatch.addresses[i] | pteBatch.flags;
            out[4 + 2 * i]   = static_cast<UInt32>(value);
            out[5 + 2 * i]   = static_cast<UInt32>(value >> 32);
        }
        poolCommit(pteBatch.pool, out + dwords);
        increment(pteBatches);
        increment(pteBatchedEntries, count);
        if (pteBatch.unmap) {
            increment(pteUnmapBatches);
            increment(pteUnmapEntries, count);
        }
        else {
            increment(pteMapBatches);
            increment(pteMapEntries, count);
        }
    }

    // AMDHWVMContext::updateContiguousPTEsWithDMAUsingAddr(entry, count, addr, flags, increment). Only updates made
    // inside mapVMPT by the scope owner are collected.
    void updatePTEs(void* const context, const UInt64 entry, const UInt64 count, const UInt64 addr, const UInt64 flags,
                    const UInt64 step)
    {
        if (!ownsPTEBatch() || pteDepth == 0) {
            writePTEsNative(context, entry, count, addr, flags, step);
            return;
        }
        auto* const pool = getMember<void*>(context, 0x30);
        if (count == 1 && (entry & 7) == 0) {
            const bool extends = pteBatch.count != 0 && pteBatch.context == context && pteBatch.pool == pool
                                 && pteBatch.flags == flags && pteBatch.count < pteBatchMax
                                 && entry == pteBatch.firstEntry + 8ULL * pteBatch.count;
            if (!extends) {
                flushPTEBatch();
                pteBatch.context    = context;
                pteBatch.pool       = pool;
                pteBatch.firstEntry = entry;
                pteBatch.flags      = flags;
                pteBatch.unmap      = pteBatchUnmap;
            }
            pteBatch.addresses[pteBatch.count++] = addr;
            return;
        }
        flushPTEBatch();
        increment(pteDirectWrites);
        increment(pteDirectEntries, count);
        writePTEsNative(context, entry, count, addr, flags, step);
    }

    // AMDHWVMContext::mapVA(va, memory, offset, length, flags): claims the coalescing scope for this thread.
    UInt64 mapVA(void* const context, const UInt64 va, void* const memory, const UInt64 offset, const UInt64 length,
                 const UInt32 flags)
    {
        StageTimer timer(mapVaNs, mapVaMaxNs, mapVaCount, mapVaHistogram);
        const auto original = FunctionCast(mapVA, originalMapVA);
        thread_t   expected = nullptr;
        // Only unified memory backings, which belong to the Renoir accelerator, are coalesced. Other GPUs driven by
        // AMDRadeonX5000 (a Vega card next to the APU) keep the native writer.
        const bool candidate = poolCommit != nullptr && isManaged(memory);
        if (candidate) { increment(mapVaManagedCalls); }
        const bool owner = candidate
                           && __atomic_compare_exchange_n(&pteOwner, &expected, current_thread(), false,
                                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        if (candidate && !owner) { increment(mapVaBusySkips); }
        if (owner) {
            increment(mapVaOwnerCalls);
            pteDepth      = 0;
            pteBatchUnmap = false;
        }
        const auto result = original(context, va, memory, offset, length, flags);
        if (owner) {
            flushPTEBatch();    // normally already empty: the outermost mapVMPT return flushed it
            pteBatchUnmap = false;
            __atomic_store_n(&pteOwner, static_cast<thread_t>(nullptr), __ATOMIC_RELEASE);
        }
        return result;
    }

    // AMDHWVMContext::unmapVA(va, length). Coalesce the clear of managed 4 KiB PTEs just like mapVA does. The range
    // check keeps native VRAM and other GPUs on the native writer.
    UInt64 unmapVA(void* const context, const UInt64 va, const UInt64 length)
    {
        StageTimer timer(unmapVaNs, unmapVaMaxNs, unmapVaCount, unmapVaHistogram);
        const auto original = FunctionCast(unmapVA, originalUnmapVA);
        thread_t   expected = nullptr;
        const bool available = unmapPTEReady && poolCommit != nullptr;
        if (!available) { increment(unmapVaUnavailableSkips); }
        const bool managed = available && managedUnmapRange(va, length);
        if (available && !managed) { increment(unmapVaRangeSkips); }
        if (managed) { increment(unmapVaManagedCalls); }
        const bool owner = managed
                           && __atomic_compare_exchange_n(&pteOwner, &expected, current_thread(), false,
                                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        if (managed && !owner) { increment(unmapVaBusySkips); }
        if (owner) {
            increment(unmapVaOwnerCalls);
            pteBatchUnmap = true;
            pteDepth      = 1;
        }
        const auto result = original(context, va, length);
        if (owner) {
            flushPTEBatch();
            pteDepth      = 0;
            pteBatchUnmap = false;
            __atomic_store_n(&pteOwner, static_cast<thread_t>(nullptr), __ATOMIC_RELEASE);
        }
        return result;
    }

    // AMDHWVMContext::mapVMPT (recursive): the run is flushed whenever the outermost call returns.
    UInt64 mapVMPT(void* const context, void* const control, const UInt32 level, const UInt32 index, const UInt64 a,
                   const UInt64 b, const UInt64 c)
    {
        const auto original = FunctionCast(mapVMPT, originalMapVMPT);
        const bool owner    = ownsPTEBatch();
        if (owner) { pteDepth++; }
        const auto result = original(context, control, level, index, a, b, c);
        if (owner && --pteDepth == 0) { flushPTEBatch(); }
        return result;
    }

    // AMDCommandBufferPool::getBufferStartPtr: anything else this thread writes to the pool goes after the run.
    // Only the owner thread touches the run, so the owner check comes first.
    UInt32* reservePoolHook(void* const pool, const UInt32 dwords)
    {
        if (ownsPTEBatch() && pteBatch.count != 0 && pteBatch.pool == pool) { flushPTEBatch(); }
        using Reserve = UInt32* (*)(void*, UInt32);
        return reinterpret_cast<Reserve>(originalPoolReserve)(pool, dwords);
    }

    // AMDCommandBufferPool::submitBuffer: a run of this pool belongs to the buffer being submitted.
    void submitPoolHook(void* const pool, const UInt64 stamp)
    {
        if (ownsPTEBatch() && pteBatch.count != 0 && pteBatch.pool == pool) { flushPTEBatch(); }
        FunctionCast(submitPoolHook, originalPoolSubmit)(pool, stamp);
    }

    SYSCTL_NODE(_debug, OID_AUTO, turboapu_uma, CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, "X5000 unified memory");
    SYSCTL_OID(_debug_turboapu_uma, OID_AUTO, active, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, &active, 0,
               sysctl_handle_int, "IU", "Unified memory routes installed");

    struct HistogramView
    {
        UInt64*             buckets;
        size_t              count;
        const char* const*  labels;
    };

    const char* const latencyHistogramLabels[X5000Memory::latencyBucketCount] = {
        "<=0.1ms", "<=0.25ms", "<=0.5ms", "<=1ms", "<=2ms", "<=4ms", "<=8ms", "<=16ms", ">16ms",
    };
    const char* const sizeHistogramLabels[X5000Memory::sizeBucketCount] = {
        "<=64K", "<=256K", "<=1M", "<=4M", "<=16M", "<=64M", "<=256M", "<=1G", ">1G",
    };
    const char* const lifetimeHistogramLabels[X5000Memory::lifetimeBucketCount] = {
        "<=1ms", "<=10ms", "<=100ms", "<=1s", "<=10s", "<=60s", "<=10m", ">10m",
    };
    const char* const batchHistogramLabels[X5000Memory::batchBucketCount] = {
        "1", "2-3", "4-7", "8-15", "16-31", "32-63", "64-127", "128-255", "256",
    };

    int handleHistogram(struct sysctl_oid* oidp, void* arg, int, struct sysctl_req* req)
    {
        char text[512]{};
        auto* const view = static_cast<HistogramView*>(arg);
        if (view != nullptr) {
            size_t used = 0;
            for (size_t bucket = 0; bucket < view->count && used < sizeof(text); bucket++) {
                const auto written = snprintf(text + used, sizeof(text) - used, "%s%s=%llu", bucket ? " " : "",
                                              view->labels[bucket],
                                              static_cast<unsigned long long>(
                                                  __atomic_load_n(&view->buckets[bucket], __ATOMIC_RELAXED)));
                if (written < 0) { break; }
                used += static_cast<size_t>(written);
            }
        }
        return sysctl_handle_string(oidp, text, sizeof(text), req);
    }

#define UMA_COUNTER(name, value, description)                                                          \
    SYSCTL_OID(_debug_turboapu_uma, OID_AUTO, name, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED, &value, 0, \
               sysctl_handle_quad, "QU", description)
#define UMA_HISTOGRAM(name, buckets, labels, description)                                              \
    static HistogramView name##View{buckets, arrsize(buckets), labels};                                 \
    SYSCTL_PROC(_debug_turboapu_uma, OID_AUTO, name, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,          \
                &name##View, 0, handleHistogram, "A", description)
    UMA_COUNTER(pool_allocations, pooledAllocations, "Backings served pre-wired by the native buffer pool");
    UMA_COUNTER(telemetry_version, telemetryVersion, "Unified-memory telemetry schema version");
    UMA_COUNTER(feature_flags, featureFlags,
                "Bitmask: native tracking/budget, hot cache, PTE, unmap request/active, hand-back, buckets");
    UMA_COUNTER(allocation_failures, allocationFailures, "Failed pageable backing allocations");
    UMA_COUNTER(data_buffers, bufferAllocations, "Data buffers allocated with pageable backing");
    UMA_COUNTER(textures, textureAllocations, "Textures allocated with pageable primary backing");
    UMA_COUNTER(surfaces, surfaceAllocations, "Surfaces allocated with pageable primary backing");
    UMA_COUNTER(bytes_live, liveBytes, "Logical size of managed backing objects");
    UMA_COUNTER(unwire_count, unwireCount, "Managed backing unwired before destruction");
    UMA_COUNTER(rewire_count, rewireCount, "Managed backing wired again after eviction");
    UMA_COUNTER(purge_unwires, purgeUnwires, "Idle backings unwired for explicit purgeability requests");
    UMA_COUNTER(same_va_recommits, sameAddressRecommits,
                "Primary mappings restored to their task and VA after eviction");
    UMA_COUNTER(shared_va_recommits, sharedAddressRecommits,
                "Restored mappings for primary backing shared by GPU tasks");
    UMA_COUNTER(mapping_va_changes, mappingAddressChanges, "Primary mappings observed changing GPU task or VA");
    UMA_COUNTER(mapping_tracking_failures, mappingTrackingFailures, "Failed primary mapping records");
    UMA_COUNTER(mapping_init_calls, mappingInitCalls, "Native mapping init calls observed");
    UMA_COUNTER(mapping_tracked_total, mappingTrackedTotal, "Managed mapping records created");
    UMA_COUNTER(mapping_tracked_live, mappingTrackedLive, "Managed mapping records currently tracked");
    UMA_COUNTER(mapping_tracked_peak, mappingTrackedPeak, "Peak managed mapping records tracked");
    UMA_COUNTER(mapping_free_calls, mappingFreeCalls, "Native mapping free calls observed");
    UMA_COUNTER(mapping_tracked_frees, mappingTrackedFrees, "Managed mapping records removed by mapping free");
    UMA_COUNTER(mapping_new_addresses, mappingNewAddresses, "Managed mappings committed with a new GPU VA");
    UMA_COUNTER(mapping_recommits, mappingRecommits,
                "Managed mappings committed again at the same task and GPU VA");
    UMA_COUNTER(mapping_orphaned, mappingOrphaned, "Managed mappings whose PTEs were released to the orphan list");
    UMA_COUNTER(mapping_prune_calls, mappingPruneCalls, "Managed orphan-mapping prune operations");
    UMA_COUNTER(mapping_pruned_mappings, mappingPrunedMappings, "Orphaned mappings removed by pruning");
    UMA_COUNTER(mapping_orphan_calls, mappingOrphanCalls, "Managed backing orphan operations");
    UMA_COUNTER(mapping_orphan_with_mappings, mappingOrphanWithMappings,
                "Managed orphan operations that kept mappings with pending work");
    UMA_COUNTER(mapping_orphan_empty, mappingOrphanEmpty,
                "Managed orphan operations that removed all mappings");
    UMA_COUNTER(mapping_prune_from_release_calls, mappingPruneFromReleaseCalls,
                "Managed prune operations on the memory-release path");
    UMA_COUNTER(task_commits, taskCommits, "Managed backing committed into per-task GPU page tables");
    UMA_COUNTER(bytes_total_wired, totalResidentBytes, "Total system bytes wired by the accelerator");
    UMA_COUNTER(scanout_denials, deniedFlips, "System memory resources declined for native scanout");
    UMA_COUNTER(wired_budget, effectiveBudget, "Effective accelerator wired system memory limit");
    UMA_COUNTER(metal_working_set, metalWorkingSet, "Recommended working set reported to Metal");
    UMA_COUNTER(metal_budget_pages, metalBudgetPages, "Validated Metal budget code pages updated");
    UMA_COUNTER(metal_budget_queries, metalBudgetQueries, "Metal device configurations with a system memory budget");
    UMA_COUNTER(gl_command_budget_kib, glBudgetKiB, "OpenGL command resource budget in KiB");
    UMA_COUNTER(gl_budget_sites, glBudgetSites, "OpenGL budget adapter sites observed");
    UMA_COUNTER(gl_budget_queries, glBudgetQueries, "OpenGL device configurations with a system memory budget");
    UMA_COUNTER(pool_returns, poolReturns, "Destroyed pooled backings whose descriptors went back to the pool");
    UMA_COUNTER(pool_return_pieces, poolReturnPieces, "Descriptors handed back to the pool on destruction");
    UMA_COUNTER(pool_return_skips, poolReturnSkips, "Destroyed wired pooled backings not handed back");
    UMA_COUNTER(pool_large_requests, poolLargeRequests, "Backings above 24 MiB requested from the pool");
    UMA_COUNTER(pool_rekeyed, poolRekeyed, "Dirty pool slots handed to kernel_task when their task released a shared");
    UMA_COUNTER(pool_requests, poolRequests, "Unified memory descriptor requests made to the native pool");
    UMA_COUNTER(pool_hits, poolHits, "Unified memory descriptor requests served by the native pool");
    UMA_COUNTER(pool_misses, poolMisses, "Unified memory descriptor requests the native pool did not serve");
    UMA_COUNTER(pool_request_bytes, poolRequestBytes, "Total bytes requested from the native pool");
    UMA_COUNTER(pool_req_64k, poolRequestSizes[0], "Pool requests up to 64 KiB");
    UMA_COUNTER(pool_req_256k, poolRequestSizes[1], "Pool requests above 64 KiB and up to 256 KiB");
    UMA_COUNTER(pool_req_1m, poolRequestSizes[2], "Pool requests above 256 KiB and up to 1 MiB");
    UMA_COUNTER(pool_req_4m, poolRequestSizes[3], "Pool requests above 1 MiB and up to 4 MiB");
    UMA_COUNTER(pool_req_24m, poolRequestSizes[4], "Pool requests above 4 MiB and up to 24 MiB");
    UMA_COUNTER(pool_req_96m, poolRequestSizes[5], "Pool requests above 24 MiB and up to 96 MiB");
    UMA_COUNTER(pool_req_over_96m, poolRequestSizes[6], "Pool requests above 96 MiB");
    UMA_COUNTER(native_small_reservations, nativeSmallReservations,
                "Small texture allocations admitted to the native carve-out");
    UMA_COUNTER(native_small_bytes, nativeSmallReservationBytes, "Total bytes admitted to the native carve-out");
    UMA_COUNTER(native_small_live_bytes, nativeSmallBytes, "Bytes currently reserved for native-small textures");
    UMA_COUNTER(native_small_peak_bytes, nativeSmallPeakBytes, "Peak bytes reserved for native-small textures");
    UMA_COUNTER(native_small_budget_bytes, nativeSmallBudgetBytes, "Native-small reservation budget in bytes");
    UMA_COUNTER(native_small_last_size, nativeSmallLastSize, "Size of the last native-small reservation in bytes");
    UMA_COUNTER(uma_last_size, umaLastSize, "Size of the last unified backing request in bytes");
    UMA_COUNTER(uma_request_bytes, umaRequestBytes, "Total bytes requested through unified backing creation");
    UMA_COUNTER(uma_buffer_request_bytes, umaBufferRequestBytes, "Unified backing request bytes for data buffers");
    UMA_COUNTER(uma_texture_request_bytes, umaTextureRequestBytes, "Unified backing request bytes for textures");
    UMA_COUNTER(uma_surface_request_bytes, umaSurfaceRequestBytes, "Unified backing request bytes for surfaces");
    UMA_COUNTER(native_small_releases, nativeSmallReleases, "Native-small texture reservations released");
    UMA_COUNTER(native_small_release_bytes, nativeSmallReleaseBytes, "Bytes in released native-small reservations");
    UMA_COUNTER(native_small_fallbacks, nativeSmallFallbacks,
                "Small texture allocations that stayed in unified memory because the native budget was full");
    UMA_COUNTER(native_small_candidates, nativeSmallCandidates,
                "Small texture allocations that could use unified memory");
    UMA_COUNTER(native_small_eligible, nativeSmallEligible,
                "Candidates with native-small budget available before the reservation attempt");
    UMA_COUNTER(native_small_fallback_budget, nativeSmallFallbackBudget,
                "Candidates that stayed in unified memory because the native-small budget was full");
    UMA_COUNTER(native_small_fallback_tracking, nativeSmallFallbackTracking,
                "Candidates that stayed in unified memory because registry allocation failed");
    UMA_COUNTER(native_small_fallback_unavailable, nativeSmallFallbackUnavailable,
                "Candidates that stayed in unified memory because native-small tracking was unavailable");
    UMA_COUNTER(native_small_too_large, nativeSmallTooLarge,
                "Texture allocations above the 64 MiB native-small per-texture limit");
    UMA_COUNTER(native_small_disabled, nativeSmallDisabled,
                "Native-small candidates seen while the native-small budget was zero");
    UMA_COUNTER(native_small_duplicate_reservations, nativeSmallDuplicateReservations,
                "Native-small resources admitted again while already tracked");
    UMA_COUNTER(native_small_tracking_failures, nativeSmallTrackingFailures,
                "Native-small registry allocation failures");
    UMA_COUNTER(native_small_lifetime_ns, nativeSmallLifetimeNs,
                "Cumulative native-small reservation lifetime in ns");
    UMA_COUNTER(native_small_lifetime_max_ns, nativeSmallLifetimeMaxNs,
                "Maximum native-small reservation lifetime in ns");
    UMA_COUNTER(hot_cache_budget_bytes, hotCacheBudgetBytes, "Hot backing cache budget in bytes");
    UMA_COUNTER(hot_cache_bytes, hotCacheBytes, "Bytes currently held by the hot backing cache");
    UMA_COUNTER(hot_cache_peak_bytes, hotCachePeakBytes, "Peak bytes held by the hot backing cache");
    UMA_COUNTER(hot_cache_hits, hotCacheHits, "Unified backings reused from the hot cache");
    UMA_COUNTER(hot_cache_misses, hotCacheMisses, "Hot cache lookups that found no matching backing");
    UMA_COUNTER(hot_cache_stores, hotCacheStores, "Unified backings retained by the hot cache");
    UMA_COUNTER(hot_cache_evictions, hotCacheEvictions, "Hot cache entries evicted to make room");
    UMA_COUNTER(hot_cache_flushes, hotCacheFlushes, "Hot cache entries released with their shared task");
    UMA_COUNTER(hot_cache_skips, hotCacheSkips, "Backings not stored in the hot cache, by reason");
    UMA_COUNTER(hot_cache_entries, hotCacheEntries, "Entries currently held by the hot backing cache");
    UMA_COUNTER(hot_cache_peak_entries, hotCachePeakEntries, "Peak entries held by the hot backing cache");
    UMA_COUNTER(hot_cache_hit_bytes, hotCacheHitBytes, "Bytes reused from the hot backing cache");
    UMA_COUNTER(hot_cache_miss_bytes, hotCacheMissBytes, "Bytes requested from the hot backing cache but not found");
    UMA_COUNTER(hot_cache_store_bytes, hotCacheStoreBytes, "Bytes admitted to the hot backing cache");
    UMA_COUNTER(hot_cache_eviction_bytes, hotCacheEvictionBytes, "Bytes evicted from the hot backing cache");
    UMA_COUNTER(hot_cache_flush_bytes, hotCacheFlushBytes, "Bytes flushed from the hot backing cache");
    UMA_COUNTER(hot_cache_hit_age_ns, hotCacheHitAgeNs, "Cumulative age of hot cache entries at a hit in ns");
    UMA_COUNTER(hot_cache_hit_age_max_ns, hotCacheHitAgeMaxNs, "Maximum age of a hot cache entry at a hit in ns");
    UMA_COUNTER(hot_cache_lifetime_ns, hotCacheLifetimeNs,
                "Cumulative hot cache entry residence time in ns");
    UMA_COUNTER(hot_cache_lifetime_max_ns, hotCacheLifetimeMaxNs,
                "Maximum hot cache entry residence time in ns");
    UMA_COUNTER(hot_cache_skip_unmanaged, hotCacheSkipReasons[HotCacheSkipUnmanaged],
                "Hot cache stores skipped because the backing was not managed");
    UMA_COUNTER(hot_cache_skip_size, hotCacheSkipReasons[HotCacheSkipSize],
                "Hot cache stores skipped because the size was zero or above 96 MiB");
    UMA_COUNTER(hot_cache_skip_shared, hotCacheSkipReasons[HotCacheSkipShared],
                "Hot cache stores skipped because there was no shared object");
    UMA_COUNTER(hot_cache_skip_retain, hotCacheSkipReasons[HotCacheSkipRetain],
                "Hot cache stores skipped because the backing had extra references");
    UMA_COUNTER(hot_cache_skip_resource, hotCacheSkipReasons[HotCacheSkipResource],
                "Hot cache stores skipped because the backing still had a resource");
    UMA_COUNTER(hot_cache_skip_prepare, hotCacheSkipReasons[HotCacheSkipPrepare],
                "Hot cache stores skipped because the backing was prepared");
    UMA_COUNTER(hot_cache_skip_events, hotCacheSkipReasons[HotCacheSkipEvents],
                "Hot cache stores skipped because GPU events were pending");
    UMA_COUNTER(hot_cache_skip_backing, hotCacheSkipReasons[HotCacheSkipBacking],
                "Hot cache stores skipped because the backing state was not reusable");
    UMA_COUNTER(hot_cache_skip_other_task, hotCacheSkipReasons[HotCacheSkipOtherTask],
                "Hot cache stores skipped because another GPU task mapped the backing");
    UMA_COUNTER(hot_cache_skip_budget, hotCacheSkipReasons[HotCacheSkipBudget],
                "Hot cache stores skipped because the cache budget could not fit the backing");
    UMA_COUNTER(hot_cache_skip_slots, hotCacheSkipReasons[HotCacheSkipSlots],
                "Hot cache stores skipped because no slot could be reclaimed");
    UMA_COUNTER(alloc_factory_ns, allocFactoryNs, "Cumulative native system-memory factory time in ns");
    UMA_COUNTER(alloc_factory_max_ns, allocFactoryMaxNs, "Maximum native system-memory factory time in ns");
    UMA_COUNTER(alloc_factory_count, allocFactoryCount, "Timed native system-memory factory calls");
    UMA_COUNTER(backing_create_ns, backingCreateNs, "Cumulative unified backing creation time in ns");
    UMA_COUNTER(backing_create_max_ns, backingCreateMaxNs, "Maximum unified backing creation time in ns");
    UMA_COUNTER(backing_create_count, backingCreateCount, "Timed unified backing creations");
    UMA_COUNTER(mapping_commit_ns, mappingCommitNs, "Cumulative mapping commit time in ns");
    UMA_COUNTER(mapping_commit_max_ns, mappingCommitMaxNs, "Maximum mapping commit time in ns");
    UMA_COUNTER(mapping_commit_count, mappingCommitCount, "Timed mapping commits");
    UMA_COUNTER(mapping_release_ns, mappingReleaseNs, "Cumulative mapping release time in ns");
    UMA_COUNTER(mapping_release_max_ns, mappingReleaseMaxNs, "Maximum mapping release time in ns");
    UMA_COUNTER(mapping_release_count, mappingReleaseCount, "Timed mapping releases");
    UMA_COUNTER(backing_free_ns, backingFreeNs, "Cumulative backing free time in ns");
    UMA_COUNTER(backing_free_max_ns, backingFreeMaxNs, "Maximum backing free time in ns");
    UMA_COUNTER(backing_free_count, backingFreeCount, "Timed backing frees");
    UMA_COUNTER(map_va_ns, mapVaNs, "Cumulative mapVA time in ns");
    UMA_COUNTER(map_va_max_ns, mapVaMaxNs, "Maximum mapVA time in ns");
    UMA_COUNTER(map_va_count, mapVaCount, "Timed mapVA calls");
    UMA_COUNTER(unmap_va_ns, unmapVaNs, "Cumulative unmapVA time in ns");
    UMA_COUNTER(unmap_va_max_ns, unmapVaMaxNs, "Maximum unmapVA time in ns");
    UMA_COUNTER(unmap_va_count, unmapVaCount, "Timed unmapVA calls");
    UMA_COUNTER(pte_batches, pteBatches, "SDMA WRITE_LINEAR packets written for coalesced page-table entries");
    UMA_COUNTER(pte_batched_entries, pteBatchedEntries, "Page-table entries written through coalesced packets");
    UMA_COUNTER(pte_fallbacks, pteFallbacks, "Coalesced runs written entry by entry because the pool was full");
    UMA_COUNTER(pte_unmap_batches, pteUnmapBatches, "Coalesced page-table clear packets");
    UMA_COUNTER(pte_unmap_entries, pteUnmapEntries, "Page-table entries cleared through coalesced packets");
    UMA_COUNTER(pte_map_batches, pteMapBatches, "Coalesced page-table map packets");
    UMA_COUNTER(pte_map_entries, pteMapEntries, "Page-table entries written through coalesced map packets");
    UMA_COUNTER(pte_map_fallbacks, pteMapFallbacks, "Coalesced map runs that fell back to native writes");
    UMA_COUNTER(pte_unmap_fallbacks, pteUnmapFallbacks, "Coalesced unmap runs that fell back to native writes");
    UMA_COUNTER(pte_direct_writes, pteDirectWrites,
                "Non-coalescable page-table writes inside a managed coalescing scope");
    UMA_COUNTER(pte_direct_entries, pteDirectEntries, "Entries in those non-coalescable writes");
    UMA_COUNTER(pte_batch_peak, pteBatchPeak, "Largest coalesced map run in entries");
    UMA_COUNTER(pte_batches_full, pteBatchesFull, "Coalesced map runs that reached the 256-entry limit");
    UMA_COUNTER(pte_unmap_batch_peak, pteUnmapBatchPeak, "Largest coalesced unmap run in entries");
    UMA_COUNTER(pte_unmap_batches_full, pteUnmapBatchesFull,
                "Coalesced unmap runs that reached the 256-entry limit");
    UMA_COUNTER(map_va_managed_calls, mapVaManagedCalls, "mapVA calls for managed unified backings");
    UMA_COUNTER(map_va_owner_calls, mapVaOwnerCalls, "Managed mapVA calls that entered the coalescing scope");
    UMA_COUNTER(map_va_busy_skips, mapVaBusySkips, "Managed mapVA calls skipped because another thread owned it");
    UMA_COUNTER(unmap_va_managed_calls, unmapVaManagedCalls, "unmapVA calls whose range matched a managed mapping");
    UMA_COUNTER(unmap_va_owner_calls, unmapVaOwnerCalls, "Managed unmapVA calls that entered coalescing");
    UMA_COUNTER(unmap_va_range_skips, unmapVaRangeSkips, "unmapVA calls outside a complete managed mapping range");
    UMA_COUNTER(unmap_va_busy_skips, unmapVaBusySkips,
                "Managed unmapVA calls skipped because another thread owned coalescing");
    UMA_COUNTER(unmap_va_unavailable_skips, unmapVaUnavailableSkips,
                "unmapVA calls observed while coalescing was unavailable");
    UMA_COUNTER(pte_64k_runs, pte64KRuns, "Aligned 64 KiB physically contiguous runs in coalesced PTEs");
    UMA_COUNTER(pte_64k_pages, pte64KPages, "4 KiB pages in complete 64 KiB groups of those runs");

    UMA_HISTOGRAM(alloc_factory_hist, allocFactoryHistogram, latencyHistogramLabels,
                  "Native system-memory factory latency buckets");
    UMA_HISTOGRAM(backing_create_hist, backingCreateHistogram, latencyHistogramLabels,
                  "Unified backing creation latency buckets");
    UMA_HISTOGRAM(mapping_commit_hist, mappingCommitHistogram, latencyHistogramLabels,
                  "Mapping commit latency buckets");
    UMA_HISTOGRAM(mapping_release_hist, mappingReleaseHistogram, latencyHistogramLabels,
                  "Mapping release latency buckets");
    UMA_HISTOGRAM(backing_free_hist, backingFreeHistogram, latencyHistogramLabels,
                  "Backing free latency buckets");
    UMA_HISTOGRAM(map_va_hist, mapVaHistogram, latencyHistogramLabels, "mapVA latency buckets");
    UMA_HISTOGRAM(unmap_va_hist, unmapVaHistogram, latencyHistogramLabels, "unmapVA latency buckets");
    UMA_HISTOGRAM(native_small_sizes, nativeSmallSizeHistogram, sizeHistogramLabels,
                  "Admitted native-small allocation size buckets");
    UMA_HISTOGRAM(native_small_candidate_sizes, nativeSmallCandidateSizeHistogram, sizeHistogramLabels,
                  "Native-small candidate size buckets");
    UMA_HISTOGRAM(uma_sizes, umaSizeHistogram, sizeHistogramLabels, "Unified backing request size buckets");
    UMA_HISTOGRAM(native_small_lifetimes, nativeSmallLifetimeHistogram, lifetimeHistogramLabels,
                  "Native-small reservation lifetime buckets");
    UMA_HISTOGRAM(hot_cache_hit_ages, hotCacheHitAgeHistogram, lifetimeHistogramLabels,
                  "Hot cache entry age at hit buckets");
    UMA_HISTOGRAM(hot_cache_lifetimes, hotCacheLifetimeHistogram, lifetimeHistogramLabels,
                  "Hot cache entry residence time buckets");
    UMA_HISTOGRAM(pte_batch_sizes, pteBatchSizeHistogram, batchHistogramLabels,
                  "Coalesced map run size buckets");
    UMA_HISTOGRAM(pte_unmap_batch_sizes, pteUnmapBatchSizeHistogram, batchHistogramLabels,
                  "Coalesced unmap run size buckets");
#undef UMA_COUNTER
#undef UMA_HISTOGRAM

    // Bucket occupancy of the native pool (wired clean, purgeable clean, dirty per bucket), as last sampled under the
    // accelerator lock by a pooled allocation, a hand-back or a shared release.
    int handlePoolState(struct sysctl_oid* oidp, void*, int, struct sysctl_req* req)
    {
        char text[160] = "none";
        if (__atomic_load_n(&activePool, __ATOMIC_ACQUIRE) != nullptr) {
            size_t used = 0;
            for (size_t bucket = 0; bucket < poolBuckets && used < sizeof(text); bucket++) {
                const auto written = snprintf(text + used, sizeof(text) - used, "%s%u/%u/%u", bucket ? " " : "",
                                              __atomic_load_n(&poolSnapshot[bucket][0], __ATOMIC_RELAXED),
                                              __atomic_load_n(&poolSnapshot[bucket][1], __ATOMIC_RELAXED),
                                              __atomic_load_n(&poolSnapshot[bucket][2], __ATOMIC_RELAXED));
                if (written < 0) { break; }
                used += static_cast<size_t>(written);
            }
        }
        return sysctl_handle_string(oidp, text, sizeof(text), req);
    }
    SYSCTL_PROC(_debug_turboapu_uma, OID_AUTO, pool_state, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0,
                handlePoolState, "A", "Pool wired/purgeable/dirty descriptors per bucket");

    void activate()
    {
        if (!ioReady || !amdReady || ready()) { return; }
        struct sysctl_oid* const controls[] = {
            &sysctl__debug_turboapu_uma,
            &sysctl__debug_turboapu_uma_active,
            &sysctl__debug_turboapu_uma_telemetry_version,
            &sysctl__debug_turboapu_uma_feature_flags,
            &sysctl__debug_turboapu_uma_pool_allocations,
            &sysctl__debug_turboapu_uma_allocation_failures,
            &sysctl__debug_turboapu_uma_data_buffers,
            &sysctl__debug_turboapu_uma_textures,
            &sysctl__debug_turboapu_uma_surfaces,
            &sysctl__debug_turboapu_uma_bytes_live,
            &sysctl__debug_turboapu_uma_unwire_count,
            &sysctl__debug_turboapu_uma_rewire_count,
            &sysctl__debug_turboapu_uma_purge_unwires,
            &sysctl__debug_turboapu_uma_same_va_recommits,
            &sysctl__debug_turboapu_uma_shared_va_recommits,
            &sysctl__debug_turboapu_uma_mapping_va_changes,
            &sysctl__debug_turboapu_uma_mapping_tracking_failures,
            &sysctl__debug_turboapu_uma_mapping_init_calls,
            &sysctl__debug_turboapu_uma_mapping_tracked_total,
            &sysctl__debug_turboapu_uma_mapping_tracked_live,
            &sysctl__debug_turboapu_uma_mapping_tracked_peak,
            &sysctl__debug_turboapu_uma_mapping_free_calls,
            &sysctl__debug_turboapu_uma_mapping_tracked_frees,
            &sysctl__debug_turboapu_uma_mapping_new_addresses,
            &sysctl__debug_turboapu_uma_mapping_recommits,
            &sysctl__debug_turboapu_uma_mapping_orphaned,
            &sysctl__debug_turboapu_uma_mapping_prune_calls,
            &sysctl__debug_turboapu_uma_mapping_pruned_mappings,
            &sysctl__debug_turboapu_uma_mapping_orphan_calls,
            &sysctl__debug_turboapu_uma_mapping_orphan_with_mappings,
            &sysctl__debug_turboapu_uma_mapping_orphan_empty,
            &sysctl__debug_turboapu_uma_mapping_prune_from_release_calls,
            &sysctl__debug_turboapu_uma_task_commits,
            &sysctl__debug_turboapu_uma_bytes_total_wired,
            &sysctl__debug_turboapu_uma_scanout_denials,
            &sysctl__debug_turboapu_uma_wired_budget,
            &sysctl__debug_turboapu_uma_metal_working_set,
            &sysctl__debug_turboapu_uma_metal_budget_pages,
            &sysctl__debug_turboapu_uma_metal_budget_queries,
            &sysctl__debug_turboapu_uma_gl_command_budget_kib,
            &sysctl__debug_turboapu_uma_gl_budget_sites,
            &sysctl__debug_turboapu_uma_gl_budget_queries,
            &sysctl__debug_turboapu_uma_pool_returns,
            &sysctl__debug_turboapu_uma_pool_return_pieces,
            &sysctl__debug_turboapu_uma_pool_return_skips,
            &sysctl__debug_turboapu_uma_pool_large_requests,
            &sysctl__debug_turboapu_uma_pool_state,
            &sysctl__debug_turboapu_uma_pool_rekeyed,
            &sysctl__debug_turboapu_uma_pool_requests,
            &sysctl__debug_turboapu_uma_pool_hits,
            &sysctl__debug_turboapu_uma_pool_misses,
            &sysctl__debug_turboapu_uma_pool_request_bytes,
            &sysctl__debug_turboapu_uma_pool_req_64k,
            &sysctl__debug_turboapu_uma_pool_req_256k,
            &sysctl__debug_turboapu_uma_pool_req_1m,
            &sysctl__debug_turboapu_uma_pool_req_4m,
            &sysctl__debug_turboapu_uma_pool_req_24m,
            &sysctl__debug_turboapu_uma_pool_req_96m,
            &sysctl__debug_turboapu_uma_pool_req_over_96m,
            &sysctl__debug_turboapu_uma_native_small_reservations,
            &sysctl__debug_turboapu_uma_native_small_bytes,
            &sysctl__debug_turboapu_uma_native_small_live_bytes,
            &sysctl__debug_turboapu_uma_native_small_peak_bytes,
            &sysctl__debug_turboapu_uma_native_small_budget_bytes,
            &sysctl__debug_turboapu_uma_native_small_last_size,
            &sysctl__debug_turboapu_uma_uma_last_size,
            &sysctl__debug_turboapu_uma_uma_request_bytes,
            &sysctl__debug_turboapu_uma_uma_buffer_request_bytes,
            &sysctl__debug_turboapu_uma_uma_texture_request_bytes,
            &sysctl__debug_turboapu_uma_uma_surface_request_bytes,
            &sysctl__debug_turboapu_uma_native_small_releases,
            &sysctl__debug_turboapu_uma_native_small_release_bytes,
            &sysctl__debug_turboapu_uma_native_small_fallbacks,
            &sysctl__debug_turboapu_uma_native_small_candidates,
            &sysctl__debug_turboapu_uma_native_small_eligible,
            &sysctl__debug_turboapu_uma_native_small_fallback_budget,
            &sysctl__debug_turboapu_uma_native_small_fallback_tracking,
            &sysctl__debug_turboapu_uma_native_small_fallback_unavailable,
            &sysctl__debug_turboapu_uma_native_small_too_large,
            &sysctl__debug_turboapu_uma_native_small_disabled,
            &sysctl__debug_turboapu_uma_native_small_duplicate_reservations,
            &sysctl__debug_turboapu_uma_native_small_tracking_failures,
            &sysctl__debug_turboapu_uma_native_small_lifetime_ns,
            &sysctl__debug_turboapu_uma_native_small_lifetime_max_ns,
            &sysctl__debug_turboapu_uma_hot_cache_budget_bytes,
            &sysctl__debug_turboapu_uma_hot_cache_bytes,
            &sysctl__debug_turboapu_uma_hot_cache_peak_bytes,
            &sysctl__debug_turboapu_uma_hot_cache_hits,
            &sysctl__debug_turboapu_uma_hot_cache_misses,
            &sysctl__debug_turboapu_uma_hot_cache_stores,
            &sysctl__debug_turboapu_uma_hot_cache_evictions,
            &sysctl__debug_turboapu_uma_hot_cache_flushes,
            &sysctl__debug_turboapu_uma_hot_cache_skips,
            &sysctl__debug_turboapu_uma_hot_cache_entries,
            &sysctl__debug_turboapu_uma_hot_cache_peak_entries,
            &sysctl__debug_turboapu_uma_hot_cache_hit_bytes,
            &sysctl__debug_turboapu_uma_hot_cache_miss_bytes,
            &sysctl__debug_turboapu_uma_hot_cache_store_bytes,
            &sysctl__debug_turboapu_uma_hot_cache_eviction_bytes,
            &sysctl__debug_turboapu_uma_hot_cache_flush_bytes,
            &sysctl__debug_turboapu_uma_hot_cache_hit_age_ns,
            &sysctl__debug_turboapu_uma_hot_cache_hit_age_max_ns,
            &sysctl__debug_turboapu_uma_hot_cache_lifetime_ns,
            &sysctl__debug_turboapu_uma_hot_cache_lifetime_max_ns,
            &sysctl__debug_turboapu_uma_hot_cache_skip_unmanaged,
            &sysctl__debug_turboapu_uma_hot_cache_skip_size,
            &sysctl__debug_turboapu_uma_hot_cache_skip_shared,
            &sysctl__debug_turboapu_uma_hot_cache_skip_retain,
            &sysctl__debug_turboapu_uma_hot_cache_skip_resource,
            &sysctl__debug_turboapu_uma_hot_cache_skip_prepare,
            &sysctl__debug_turboapu_uma_hot_cache_skip_events,
            &sysctl__debug_turboapu_uma_hot_cache_skip_backing,
            &sysctl__debug_turboapu_uma_hot_cache_skip_other_task,
            &sysctl__debug_turboapu_uma_hot_cache_skip_budget,
            &sysctl__debug_turboapu_uma_hot_cache_skip_slots,
            &sysctl__debug_turboapu_uma_alloc_factory_ns,
            &sysctl__debug_turboapu_uma_alloc_factory_max_ns,
            &sysctl__debug_turboapu_uma_alloc_factory_count,
            &sysctl__debug_turboapu_uma_backing_create_ns,
            &sysctl__debug_turboapu_uma_backing_create_max_ns,
            &sysctl__debug_turboapu_uma_backing_create_count,
            &sysctl__debug_turboapu_uma_mapping_commit_ns,
            &sysctl__debug_turboapu_uma_mapping_commit_max_ns,
            &sysctl__debug_turboapu_uma_mapping_commit_count,
            &sysctl__debug_turboapu_uma_mapping_release_ns,
            &sysctl__debug_turboapu_uma_mapping_release_max_ns,
            &sysctl__debug_turboapu_uma_mapping_release_count,
            &sysctl__debug_turboapu_uma_backing_free_ns,
            &sysctl__debug_turboapu_uma_backing_free_max_ns,
            &sysctl__debug_turboapu_uma_backing_free_count,
            &sysctl__debug_turboapu_uma_map_va_ns,
            &sysctl__debug_turboapu_uma_map_va_max_ns,
            &sysctl__debug_turboapu_uma_map_va_count,
            &sysctl__debug_turboapu_uma_unmap_va_ns,
            &sysctl__debug_turboapu_uma_unmap_va_max_ns,
            &sysctl__debug_turboapu_uma_unmap_va_count,
            &sysctl__debug_turboapu_uma_pte_batches,
            &sysctl__debug_turboapu_uma_pte_batched_entries,
            &sysctl__debug_turboapu_uma_pte_fallbacks,
            &sysctl__debug_turboapu_uma_pte_unmap_batches,
            &sysctl__debug_turboapu_uma_pte_unmap_entries,
            &sysctl__debug_turboapu_uma_pte_map_batches,
            &sysctl__debug_turboapu_uma_pte_map_entries,
            &sysctl__debug_turboapu_uma_pte_map_fallbacks,
            &sysctl__debug_turboapu_uma_pte_unmap_fallbacks,
            &sysctl__debug_turboapu_uma_pte_direct_writes,
            &sysctl__debug_turboapu_uma_pte_direct_entries,
            &sysctl__debug_turboapu_uma_pte_batch_peak,
            &sysctl__debug_turboapu_uma_pte_batches_full,
            &sysctl__debug_turboapu_uma_pte_unmap_batch_peak,
            &sysctl__debug_turboapu_uma_pte_unmap_batches_full,
            &sysctl__debug_turboapu_uma_map_va_managed_calls,
            &sysctl__debug_turboapu_uma_map_va_owner_calls,
            &sysctl__debug_turboapu_uma_map_va_busy_skips,
            &sysctl__debug_turboapu_uma_unmap_va_managed_calls,
            &sysctl__debug_turboapu_uma_unmap_va_owner_calls,
            &sysctl__debug_turboapu_uma_unmap_va_range_skips,
            &sysctl__debug_turboapu_uma_unmap_va_busy_skips,
            &sysctl__debug_turboapu_uma_unmap_va_unavailable_skips,
            &sysctl__debug_turboapu_uma_pte_64k_runs,
            &sysctl__debug_turboapu_uma_pte_64k_pages,
            &sysctl__debug_turboapu_uma_alloc_factory_hist,
            &sysctl__debug_turboapu_uma_backing_create_hist,
            &sysctl__debug_turboapu_uma_mapping_commit_hist,
            &sysctl__debug_turboapu_uma_mapping_release_hist,
            &sysctl__debug_turboapu_uma_backing_free_hist,
            &sysctl__debug_turboapu_uma_map_va_hist,
            &sysctl__debug_turboapu_uma_unmap_va_hist,
            &sysctl__debug_turboapu_uma_native_small_sizes,
            &sysctl__debug_turboapu_uma_native_small_candidate_sizes,
            &sysctl__debug_turboapu_uma_uma_sizes,
            &sysctl__debug_turboapu_uma_native_small_lifetimes,
            &sysctl__debug_turboapu_uma_hot_cache_hit_ages,
            &sysctl__debug_turboapu_uma_hot_cache_lifetimes,
            &sysctl__debug_turboapu_uma_pte_batch_sizes,
            &sysctl__debug_turboapu_uma_pte_unmap_batch_sizes,
        };
        for (auto* const control : controls) { sysctl_register_oid(control); }
        __atomic_store_n(&active, 1, __ATOMIC_RELEASE);
        SYSLOG("TurboAPU", "UnifiedMemory: Installed X5000 pageable backing, residency budget, and display routes");
    }

    void refreshFeatureFlags()
    {
        UInt64 flags = 0;
        if (nativeSmallTracking) { flags |= 1ULL << 0; }
        if (nativeSmallBudgetBytes != 0) { flags |= 1ULL << 1; }
        if (hotCacheEnabled) { flags |= 1ULL << 2; }
        if (poolCommit != nullptr) { flags |= 1ULL << 3; }
        if (unmapCoalesceRequested) { flags |= 1ULL << 4; }
        if (unmapPTEReady) { flags |= 1ULL << 5; }
        if (pooledHandBack) { flags |= 1ULL << 6; }
        if (largeBuckets) { flags |= 1ULL << 7; }
        if (releasePTERouted) { flags |= 1ULL << 8; }
        __atomic_store_n(&featureFlags, flags, __ATOMIC_RELAXED);
    }

    // The state on the GPU's registry entry, so that an ioreg dump shows it (the SYSLOG lines may not reach the log).
    void publishState()
    {
        refreshFeatureFlags();
        auto* const gpu = TurboAPU::Controller::singleton().pci().igpu();
        if (gpu == nullptr) { return; }
        const char* state = "waiting for AMDRadeonX5000";
        if (ready()) { state = "active"; }
        else if (ioChecked && !ioReady) {
            state = "off: unsupported IOAcceleratorFamily2";
        }
        else if (amdChecked && !deviceAllowed()) {
            state = "off: device not supported";
        }
        else if (amdChecked && !amdReady) {
            state = "off: unsupported AMDRadeonX5000";
        }
        gpu->setProperty("TurboAPUUnifiedMemory", state);
        if (amdChecked) {
            const auto& profile = TurboAPU::Controller::singleton().profile();
            SYSLOG("TurboAPU",
                   "UnifiedMemory: Compat: feature=UnifiedMemory profile=\"%s\" state=\"%s\" buckets=%s "
                   "handBack=%u pteCoalescing=%u",
                   profile.name, state, largeBuckets ? "large" : "native", static_cast<unsigned>(pooledHandBack),
                   static_cast<unsigned>(poolCommit != nullptr));
        }
        if (!ready()) { return; }
        gpu->setProperty("TurboAPUUnifiedMemoryPoolBuckets", largeBuckets ? "large" : "native");
        gpu->setProperty("TurboAPUUnifiedMemoryHandBack", pooledHandBack);
        gpu->setProperty("TurboAPUUnifiedMemoryPTECoalescing", poolCommit != nullptr);
        gpu->setProperty("TurboAPUUnifiedMemoryNativeSmall", nativeSmallTracking && nativeSmallBudgetBytes != 0);
        gpu->setProperty("TurboAPUUnifiedMemoryNativeSmallBudgetMiB", nativeSmallBudgetMiB);
        gpu->setProperty("TurboAPUUnifiedMemoryUnmapCoalescing", unmapPTEReady);
        gpu->setProperty("TurboAPUUnifiedMemoryHotCache", hotCacheEnabled);
        gpu->setProperty("TurboAPUUnifiedMemoryHotCacheBudgetMiB", hotCacheBudgetMiB);
    }

    UInt32* poolWiredTable{nullptr};
    UInt32* poolPurgeableTable{nullptr};

    // Puts the native tables back if a later check fails before the pool exists.
    void restoreNativePoolBuckets()
    {
        if (poolWiredTable == nullptr || poolPurgeableTable == nullptr) { return; }
        if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS) {
            SYSLOG("TurboAPU", "UnifiedMemory: Could not restore the native buffer pool buckets");
            return;
        }
        memcpy(poolWiredTable, nativeWiredInfo, sizeof(nativeWiredInfo));
        memcpy(poolPurgeableTable, nativePurgeableInfo, sizeof(nativePurgeableInfo));
        MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
        SYSLOG("TurboAPU", "UnifiedMemory: Native buffer pool buckets restored");
    }

    void disablePooledPath(const char* const reason)
    {
        pooledHandBack = false;
        if (largeBuckets) {
            largeBuckets = false;
            restoreNativePoolBuckets();
        }
        SYSLOG("TurboAPU", "UnifiedMemory: %s", reason);
    }

    // The large buckets keep up to about 200 MiB wired; machines with less RAM, or a lowered residency budget, keep
    // the native buckets.
    bool wantsLargeBuckets(const Image& image)
    {
        const auto maxMem = image.patcher.solveSymbol(KernelPatcher::KernelID, "_max_mem");
        image.patcher.clearError();
        const uint64_t physical = maxMem != 0 ? *reinterpret_cast<const uint64_t*>(maxMem) : 0;
        const bool     wanted   = X5000Memory::largePoolBuckets(physical, requestedBudgetMiB);
        SYSLOG("TurboAPU", "UnifiedMemory: %llu MiB RAM, budget override %u MiB: %s buffer pool buckets", physical >> 20,
               requestedBudgetMiB, wanted ? "large" : "native");
        return wanted;
    }

    // Decodes `jcc rel8` (short8) or `jcc rel32` (0F near8) at address. The target must lie in the image.
    bool decodeBranch(const Image& image, const mach_vm_address_t address, const UInt8 short8, const UInt8 near8,
                      mach_vm_address_t& next, mach_vm_address_t& target)
    {
        if (!image.contains(address, 6)) { return false; }
        const auto* const bytes = reinterpret_cast<const UInt8*>(address);
        if (bytes[0] == short8) {
            next   = address + 2;
            target = next + static_cast<mach_vm_address_t>(static_cast<SInt64>(static_cast<SInt8>(bytes[1])));
        }
        else if (bytes[0] == 0x0F && bytes[1] == near8) {
            SInt32 relative{};
            memcpy(&relative, bytes + 2, sizeof(relative));
            next   = address + 6;
            target = next + static_cast<mach_vm_address_t>(static_cast<SInt64>(relative));
        }
        else {
            return false;
        }
        return image.contains(target, 16);
    }

    // The pool code the large buckets and the hand-back were written against: the prefill constant of 24, the stack
    // array of 64 descriptors and the shift of the first bucket size.
    bool poolCodeVerified(const Image& image)
    {
        const auto init    = image.resolve(poolInitSymbol);
        const auto request = image.resolve(poolFactorySymbol);
        return init != 0 && request != 0 && image.find(init, 0x200, poolPrefill) != 0
               && image.find(request, 0x100, poolStack) != 0
               && image.scan(request, 0x100,
                             [](const UInt8* bytes) { return bytes[0] == 0xD3 && (bytes[1] & 0xF8) == 0xE0; })
                      != 0;
    }

    // The bucket table that initWithAccelerator loads through `leaq disp(%rip), %reg`, found by its native content.
    UInt32* poolTable(const Image& image, const mach_vm_address_t init, const UInt32 (&native)[15])
    {
        const auto limit = image.span(init, 0x200);
        for (size_t index = 0; index + 8 <= limit; index++) {
            const auto* const bytes = reinterpret_cast<const UInt8*>(init + index);
            if (bytes[0] != 0x48 || bytes[1] != 0x8D || (bytes[2] & 0xC7) != 0x05) { continue; }
            SInt32 relative{};
            memcpy(&relative, bytes + 3, sizeof(relative));
            const auto target = init + index + 7 + static_cast<mach_vm_address_t>(static_cast<SInt64>(relative));
            if (image.contains(target, sizeof(native))
                && memcmp(reinterpret_cast<const void*>(target), native, sizeof(native)) == 0)
            {
                return reinterpret_cast<UInt32*>(target);
            }
        }
        return nullptr;
    }

    // Rewrites the pool bucket tables before IOGraphicsAccelerator2::start creates the pool. Returns false without
    // writing when a table is not in its native state.
    bool installLargePoolBuckets(const Image& image)
    {
        const auto init = image.resolve(poolInitSymbol);
        if (init == 0) { return false; }
        auto* const wired     = poolTable(image, init, nativeWiredInfo);
        auto* const purgeable = poolTable(image, init, nativePurgeableInfo);
        if (wired == nullptr || purgeable == nullptr
            || MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS)
        {
            return false;
        }
        memcpy(wired, largeWiredInfo, sizeof(largeWiredInfo));
        memcpy(purgeable, largePurgeableInfo, sizeof(largePurgeableInfo));
        const bool written = memcmp(wired, largeWiredInfo, sizeof(largeWiredInfo)) == 0
                             && memcmp(purgeable, largePurgeableInfo, sizeof(largePurgeableInfo)) == 0;
        if (!written) {
            memcpy(wired, nativeWiredInfo, sizeof(nativeWiredInfo));
            memcpy(purgeable, nativePurgeableInfo, sizeof(nativePurgeableInfo));
        }
        MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
        if (written) {
            poolWiredTable     = wired;
            poolPurgeableTable = purgeable;
        }
        return written;
    }

    // IOAccelBufferMemoryDescriptorPool2::newWiredDescriptorsWithLength. withOptions asks the pool of a pool-enabled
    // accelerator for wired descriptors on every system memory allocation; only requests made by newPageableBacking
    // (inside its scope) may use the pool. For everything else this reports "no descriptors", and withOptions
    // continues with its pageable path, as it does whenever the pool cannot serve a request.
    size_t poolRequestBucket(const UInt64 length)
    {
        for (size_t bucket = 0; bucket < poolRequestBuckets; bucket++) {
            if (length <= poolRequestLimits[bucket]) { return bucket; }
        }
        return poolRequestBuckets - 1;
    }

    void* newPoolDescriptors(void* const pool, const UInt64 length, UInt32* const count, void* const task,
                             void* const event, const bool wait, bool* const flag)
    {
        auto* const accelerator = __atomic_load_n(&activeAccelerator, __ATOMIC_ACQUIRE);
        const bool  activePoolRequest =
            accelerator != nullptr && pool != nullptr && pool == getMember<void*>(accelerator, acceleratorPool);
        if (activePoolRequest && !inScope(pooledScopes, accelerator)) { return nullptr; }
        auto* const result =
            FunctionCast(newPoolDescriptors, originalPoolFactory)(pool, length, count, task, event, wait, flag);
        if (activePoolRequest) {
            increment(poolRequests);
            increment(poolRequestBytes, length);
            increment(poolRequestSizes[poolRequestBucket(length)]);
            if (result != nullptr && count != nullptr && *count != 0) { increment(poolHits); }
            else {
                increment(poolMisses);
            }
        }
        return result;
    }

    bool installIOAccel(const Image& image)
    {
        const auto primary           = image.resolve(allocPrimarySymbol);
        const auto buffer            = image.resolve(allocDataSymbol);
        const auto clientBuffer      = image.resolve(clientBufferSymbol);
        const auto factory           = image.resolve(sysFactorySymbol);
        const auto pool              = image.resolve(poolFactorySymbol);
        const auto start             = image.resolve(acceleratorStartSymbol);
        const auto setFlags          = image.resolve(setFlagsSymbol);
        const auto mapRelease        = image.resolve(mapReleaseSymbol);
        const auto prune             = image.resolve(pruneSymbol);
        const auto poolNew           = image.resolve(poolNewSymbol);
        const auto limit             = image.resolve(wiredLimitSymbol);
        const auto singleLimit       = image.resolve(singleLimitSymbol);
        const auto task              = image.resolve(taskSymbol);
        const auto storage           = image.resolve(storageSymbol);
        const auto sharedInit        = image.resolve(sharedInitSymbol);
        const auto config            = image.resolve(configSymbol);
        const auto purgeRequest      = image.resolve(purgeRequestSymbol);
        const auto resourcePurgeable = image.resolve(resourcePurgeableSymbol);
        const auto memoryPurgeable   = image.resolve(memoryPurgeableSymbol);
        const auto prepareCount      = image.resolve(prepareCountSymbol);
        const auto testEvents        = image.resolve(testEventsSymbol);
        const auto unwire            = image.resolve(unwireSymbol);
        const auto commitPTE         = image.resolve(commitPTESymbol);
        const auto releasePTE        = image.resolve(releasePTEIOSymbol);

        const mach_vm_address_t required[] = {primary,           buffer,   clientBuffer, factory,     pool,
                                              start,             setFlags, mapRelease,   prune,       poolNew,
                                              limit,             singleLimit, task,      storage,     sharedInit,
                                              config,            purgeRequest, resourcePurgeable, memoryPurgeable,
                                              prepareCount,      testEvents, unwire,     commitPTE,   releasePTE};
        for (const auto address : required) {
            if (address == 0) { return false; }
        }

        // allocMemory: [movq %rsi, %r15][movq %rdi, %rbx|%r14] <primaryHead> jb <system memory>
        const auto gate = image.find(primary, 0x80, primaryHead);
        if (gate < primary + sizeof(movRsiR15) + sizeof(movRdiRbx)) { return false; }
        const bool viaRbx = image.matches(gate - sizeof(movRdiRbx), movRdiRbx);
        const bool viaR14 = image.matches(gate - sizeof(movRdiR14), movRdiR14);
        mach_vm_address_t primaryNext = 0, systemTarget = 0;
        if (!image.matches(gate - sizeof(movRdiRbx) - sizeof(movRsiR15), movRsiR15) || (!viaRbx && !viaR14)
            || !decodeBranch(image, gate + sizeof(primaryHead), 0x72, 0x82, primaryNext, systemTarget)
            || !(viaRbx ? image.matches(systemTarget, systemHeadRbx) : image.matches(systemTarget, systemHeadR14)))
        {
            return false;
        }
        const auto primaryCall = image.findCall(systemTarget, 0x200, factory);
        const auto bufferCall  = image.findCall(buffer, 0x180, factory);
        const auto purgeCall   = image.findCall(purgeRequest, 0x180, resourcePurgeable);
        if (primaryCall == 0 || bufferCall == 0 || purgeCall == 0
            || !image.matches(purgeCall - sizeof(purgeRequestArgs), purgeRequestArgs))
        {
            return false;
        }

        // The structure offsets and virtual slots the routes rely on, looked up inside the functions that use them.
        const auto cmpw5A = [](const UInt8* bytes)
        { return bytes[0] == 0x66 && bytes[1] == 0x83 && (bytes[2] & 0xF8) == 0x78 && bytes[3] == 0x5A && bytes[4] == 0; };
        const auto vcall = [](const UInt32 slot)
        {
            return [slot](const UInt8* bytes)
            {
                UInt32 word{};
                memcpy(&word, bytes + 2, sizeof(word));
                return bytes[0] == 0xFF && (bytes[1] & 0xF8) == 0x90 && word == slot;
            };
        };
        const bool operands =
            image.matches(limit, wiredLimitBody) && image.matches(singleLimit, singleLimitHead)
            && image.matches(task, taskHead) && image.matches(setFlags + 0x0E, setFlagsKeepMappings)
            && image.scan(mapRelease, 0x60,
                          [](const UInt8* bytes)
                          { return bytes[0] == 0xF6 && (bytes[1] & 0xF8) == 0x40 && bytes[2] == 0x0D && bytes[3] == 0x10; })
                   != 0
            && image.scan(prune, 0x40,
                          [](const UInt8* bytes)
                          {
                              return bytes[0] == 0x0F && (bytes[1] == 0xB7 || bytes[1] == 0xBF)
                                     && (bytes[2] & 0xC0) == 0x40 && bytes[3] == memoryMappingCount;
                          })
                   != 0
            && image.scan(prepareCount, 0x30, cmpw5A) != 0 && image.scan(testEvents, 0x30, cmpw5A) != 0
            && image.scan(unwire, 0x220,
                          [](const UInt8* bytes)
                          {
                              return (bytes[0] == 0x80 && (bytes[1] & 0xF8) == 0x60 && bytes[2] == 0x0C
                                      && bytes[3] == 0xFD)
                                     || (bytes[0] == 0x80 && bytes[1] == 0x64 && bytes[2] == 0x24 && bytes[3] == 0x0C
                                         && bytes[4] == 0xFD);
                          })
                   != 0
            && image.hasU32(resourcePurgeable, 0x100, 0x88)
            && image.scan(memoryPurgeable, 0x60,
                          [](const UInt8* bytes)
                          { return bytes[0] == 0x8B && (bytes[1] & 0xC0) == 0x40 && bytes[2] == 0x0C; })
                   != 0
            && image.hasU32(factory, 0x450, 0x9BC) && image.hasU32(factory, 0x450, 0xC30)
            && image.hasU32(factory, 0x450, 0xD8) && image.findCall(factory, 0x200, pool) != 0
            && image.hasU32(config, 0xD0, 0x108) && image.hasU32(config, 0xD0, 0x868)
            && image.hasU32(config, 0xD0, 0x990) && image.hasU32(config, 0xD0, 0xC90)
            && image.hasU32(sharedInit, 0x60, 0x80) && image.hasU32(sharedInit, 0x60, 0x88)
            && image.hasU32(storage, 0x120, 0xE0) && image.hasU32(buffer, 0x200, 0xF4)
            && image.hasU32(primary, 0x300, 0x363)
            && image.scan(commitPTE, 0x90, vcall(0x1D0)) != 0 && image.scan(releasePTE, 0x90, vcall(0x1D8)) != 0;
        if (!operands) { return false; }

        // Optional: the OpenGL client buffer flag. Without it OpenGL linear buffers stay in the carve-out.
        clientBufferVerified =
            image.scan(clientBuffer, 0x260,
                       [](const UInt8* bytes)
                       { return bytes[0] == 0x80 && (bytes[1] & 0xF8) == 0x48 && bytes[2] == 0x0C && bytes[3] == 0x40; })
            != 0;

        // IOGraphicsAccelerator2::start: testb $0x20, 0xc92(%rbx|%r14); je skip; movl $0x1b0, %edi; callq pool new.
        // Optional: without it no pool is created.
        mach_vm_address_t poolGate = 0, poolCall = 0, poolSkip = 0;
        bool              poolViaRbx = false;
        for (size_t from = 0;;) {
            const auto sizeArg = image.find(start, 0xD00, poolSizeArg, from);
            if (sizeArg == 0) { break; }
            from = static_cast<size_t>(sizeArg - start) + 1;
            if (!image.calls(sizeArg + sizeof(poolSizeArg), poolNew)) { continue; }
            const bool rbx = image.matches(sizeArg - 9, poolConfigTestRbx);
            const bool r14 = image.matches(sizeArg - 10, poolConfigTestR14);
            if (!rbx && !r14) { continue; }
            const auto relative = static_cast<SInt8>(*reinterpret_cast<const UInt8*>(sizeArg - 1));
            poolGate            = rbx ? sizeArg - 9 : sizeArg - 10;
            poolViaRbx          = rbx;
            poolCall            = sizeArg + sizeof(poolSizeArg);
            poolSkip            = sizeArg + static_cast<mach_vm_address_t>(static_cast<SInt64>(relative));
            break;
        }

        primaryFactoryReturn  = primaryCall + 5;
        bufferFactoryReturn   = bufferCall + 5;
        purgeRequestReturn    = purgeCall + 5;
        getGPUTask            = FunctionCast(getGPUTask, task);
        getPrepareCount       = FunctionCast(getPrepareCount, prepareCount);
        allEventsComplete     = FunctionCast(allEventsComplete, testEvents);
        unwireMemory          = FunctionCast(unwireMemory, unwire);
        setMemoryFlags        = FunctionCast(setMemoryFlags, setFlags);
        pruneOrphanedMappings = FunctionCast(pruneOrphanedMappings, prune);

        // The pooled path (native buffer pool, hand-back, re-keying) was written against the pool and release code of
        // macOS 15 and later; it stays off where any of that code differs.
        const auto poolRelease   = image.resolve(poolReleaseSymbol);
        const auto poolKick      = image.resolve(poolKickSymbol);
        const auto eventMachine  = image.resolve(eventMachineSymbol);
        const auto mergeEvents   = image.resolve(mergeEventsSymbol);
        const auto memoryRelease = image.resolve(memoryReleaseSymbol);
        const auto pruneCall     = memoryRelease != 0 ? image.findCall(memoryRelease, 0x120, prune) : 0;
        const bool releaseTail   = pruneCall != 0 && image.matches(pruneCall + 5, releasePruneTail);
        if (poolRelease != 0 && poolKick != 0 && eventMachine != 0 && mergeEvents != 0 && poolGate != 0 && releaseTail
            && poolCodeVerified(image) && image.scan(mergeEvents, 0x90, vcall(0x1B8)) != 0)
        {
            releasePoolDescriptors = FunctionCast(releasePoolDescriptors, poolRelease);
            kickPoolTimer          = FunctionCast(kickPoolTimer, poolKick);
            getEventMachine        = FunctionCast(getEventMachine, eventMachine);
            mergeMappingEvents     = FunctionCast(mergeMappingEvents, mergeEvents);
            pooledHandBack         = true;
            if (wantsLargeBuckets(image)) {
                // A mismatch in the pool code turns the whole pooled path off.
                largeBuckets   = installLargePoolBuckets(image);
                pooledHandBack = largeBuckets;
            }
        }
        SYSLOG("TurboAPU", "UnifiedMemory: Pooled hand-back %s, buffer pool buckets %s", pooledHandBack ? "on" : "off",
               largeBuckets ? "large" : "native");
        taUnifiedPrimaryNative = primaryNext;
        taUnifiedPrimarySystem = systemTarget;
        taBufferPoolCreate     = poolCall;
        taBufferPoolSkip       = poolSkip;

        KernelPatcher::RouteRequest routes[] = {
            {allocDataSymbol, allocateData, originalDataAllocator},
            {sysFactorySymbol, makeSystemMemory, taUnifiedOriginalFactory},
            {poolFactorySymbol, newPoolDescriptors, originalPoolFactory},
            {singleLimitSymbol, getSingleAllocationBudget, originalSingleLimit},
            {configSymbol, getConfig, originalGetConfig},
            {wiredSymbol, didWire, originalWired},
            {unwiredSymbol, didUnwire, originalUnwired},
            {resourcePurgeableSymbol, setResourcePurgeable, originalSetResourcePurgeable},
            {freeSymbol, freeBacking, originalFree},
            {orphanSymbol, orphanBacking, originalOrphan},
            {mapAtSymbol, mapAtAddress, originalMapAt},
        };
        const auto sharedHead = image.head(sharedReleaseSymbol);
        const auto pruneHead  = image.head(pruneSymbol);
        if (pooledHandBack && (sharedHead.address == 0 || pruneHead.address == 0)) {
            disablePooledPath("Shared release or prune entry not found; pooled hand-back disabled");
        }
        if (pooledHandBack) {
            releasePruneReturn                   = pruneCall + 5;
            KernelPatcher::RouteRequest shared[] = {
                {sharedReleaseSymbol, releaseShared, originalSharedRelease},
                {pruneSymbol, pruneFromRelease, originalPrune},
            };
            const bool installed =
                image.install(shared, arrsize(shared)) && originalSharedRelease != 0 && originalPrune != 0;
            // Lilu can report success after writing the trampoline without the jump; require both entries patched.
            if (!installed || !Image::patched(sharedHead) || !Image::patched(pruneHead)) {
                // Without the re-keying, the pool must not exist: native hand-back would key dirty slots by task.
                disablePooledPath("Shared release or prune route failed; pooled hand-back disabled");
            }
            // TurboAPU's own prune calls (orphanBacking, mapAtAddress) bypass the route.
            if (originalPrune != 0) { pruneOrphanedMappings = FunctionCast(pruneOrphanedMappings, originalPrune); }
        }
        bool installedAll = image.install(routes, arrsize(routes)) && image.branch(limit, getWiredBudget)
                            && image.branch(gate, viaRbx ? primaryBranchRbx : primaryBranchR14);
        if (installedAll && pooledHandBack) {
            installedAll = image.branch(poolGate, poolViaRbx ? poolCreateBranchRbx : poolCreateBranchR14);
        }
        if (installedAll) {
            const auto                  freeHead = image.head(resourceFreeSymbol);
            KernelPatcher::RouteRequest freeRoute{resourceFreeSymbol, freeResource, originalResourceFree};
            nativeSmallTracking = image.install(&freeRoute, 1) && originalResourceFree != 0 && Image::patched(freeHead);
            if (!nativeSmallTracking) {
                SYSLOG("TurboAPU", "UnifiedMemory: Native small-resource accounting unavailable; hybrid placement disabled");
            }
            if (hotCacheBudgetBytes != 0) {
                const auto                  releaseHead = image.head(memoryReleaseSymbol);
                KernelPatcher::RouteRequest releaseRoute{memoryReleaseSymbol, releaseMemory, originalMemoryRelease};
                hotCacheEnabled = memoryRelease != 0 && image.install(&releaseRoute, 1) && originalMemoryRelease != 0
                                  && Image::patched(releaseHead);
                if (!hotCacheEnabled) {
                    hotCacheBudgetBytes = 0;
                    SYSLOG("TurboAPU", "UnifiedMemory: Hot backing cache unavailable");
                }
            }
        }
        return installedAll;
    }

    bool installX5000(const Image& image)
    {
        const auto accelerator = image.resolve("__ZN43AMDRadeonX5000_AMDVega10GraphicsAccelerator10gMetaClassE");
        const auto sysMemory   = image.resolve("__ZN32AMDRadeonX5000_AMDAccelSysMemory10gMetaClassE");
        const auto parameters  = image.resolve(allocationParametersSymbol);
        const auto sysInit     = image.resolve(sysInitSymbol);
        const auto mapInit     = image.resolve(mapInitSymbol);
        const auto mapFree     = image.resolve(mapFreeSymbol);
        const auto flip        = image.resolve(flipSymbol);
        const auto commit      = image.resolve(commitSymbol);
        const auto releasePTE  = image.resolve(releasePTESymbol);
        const auto layout      = image.resolve(surfaceLayoutSymbol);
        if (parameters == 0 || sysInit == 0 || mapInit == 0 || mapFree == 0 || flip == 0 || commit == 0
            || releasePTE == 0 || layout == 0 || !image.contains(accelerator, sizeof(void*))
            || !image.contains(sysMemory, sizeof(void*)) || !image.matches(parameters + 0x1A, nativeAlignmentField)
            || !image.matches(sysInit + 0x12, sysAlignmentInit) || !image.hasU32(mapInit, 0x160, 0x1A0)
            || !image.matches(flip + 0x78, flipEligibility) || !image.hasU32(mapFree, 0x30, 0x118)
            || !image.hasU32(commit, 0x60, 0x90) || !image.hasU32(commit, 0x60, 0x268)
            || !image.hasU32(commit, 0x60, 0x260) || !image.hasU32(commit, 0x60, 0x98)
            || !image.hasU32(releasePTE, 0x50, 0x90) || !image.hasU32(releasePTE, 0x50, 0x268)
            || !image.hasU32(releasePTE, 0x50, 0x260) || !image.hasU32(layout, 0x50, 0x1B8)
            || !image.hasU32(layout, 0x50, 0x180))
        {
            return false;
        }
        acceleratorClass                        = reinterpret_cast<const OSMetaClass*>(accelerator);
        sysMemoryClass                          = reinterpret_cast<const OSMetaClass*>(sysMemory);
        getAllocationParameters                 = FunctionCast(getAllocationParameters, parameters);
        const auto                  releaseHead = image.head(releasePTESymbol);
        KernelPatcher::RouteRequest routes[]    = {
            {flipSymbol, getFlip, originalFlip},
            {mapInitSymbol, initMapping, originalMapInit},
            {mapFreeSymbol, freeMapping, originalMapFree},
            {commitSymbol, commitMapping, originalCommit},
            {releasePTESymbol, releaseMappingPTE, originalReleasePTE},
        };
        if (!image.install(routes, arrsize(routes))) { return false; }
        releasePTERouted = Image::patched(releaseHead) && originalReleasePTE != 0;

        // Optional: page-table write coalescing. A failure leaves it unavailable and changes nothing else.
        const auto      commitFn   = image.resolve(poolCommitSymbol);
        const auto      pteUpdate  = image.resolve(pteUpdateSymbol);
        const EntryHead pteHeads[] = {image.head(poolReserveSymbol), image.head(poolSubmitSymbol),
                                      image.head(pteUpdateSymbol), image.head(mapVMPTSymbol), image.head(mapVASymbol)};
        bool            pteReady   = false;
        // The command buffer pool is the AMDHWVMContext field at +0x30: mov 0x30(%reg), %reg inside the writer.
        const bool poolOffset =
            pteUpdate != 0
            && image.scan(pteUpdate, 0x100,
                          [](const UInt8* bytes)
                          {
                              return (bytes[0] == 0x48 || bytes[0] == 0x49 || bytes[0] == 0x4C || bytes[0] == 0x4D)
                                     && bytes[1] == 0x8B && (bytes[2] & 0xC0) == 0x40 && bytes[3] == 0x30;
                          })
                   != 0;
        if (commitFn != 0 && poolOffset) {
            poolCommit                              = reinterpret_cast<void (*)(void*, UInt32*)>(commitFn);
            KernelPatcher::RouteRequest pteRoutes[] = {
                {poolReserveSymbol, reservePoolHook, originalPoolReserve},
                {poolSubmitSymbol, submitPoolHook, originalPoolSubmit},
                {pteUpdateSymbol, updatePTEs, originalPTEUpdate},
                {mapVMPTSymbol, mapVMPT, originalMapVMPT},
                {mapVASymbol, mapVA, originalMapVA},
            };
            pteReady = image.install(pteRoutes, arrsize(pteRoutes)) && originalPoolReserve != 0
                       && originalPoolSubmit != 0 && originalPTEUpdate != 0 && originalMapVMPT != 0
                       && originalMapVA != 0;
            for (const auto& entry : pteHeads) { pteReady = pteReady && Image::patched(entry); }
        }
        if (!pteReady) {
            // Routes that did get installed pass everything through while coalescing is off.
            poolCommit = nullptr;
            SYSLOG("TurboAPU", "UnifiedMemory: Page-table write coalescing unavailable");
        }
        if (pteReady && unmapCoalesceRequested) {
            const auto                  unmap     = image.resolve(unmapVASymbol);
            const auto                  unmapHead = image.head(unmapVASymbol);
            KernelPatcher::RouteRequest unmapRoute{unmapVASymbol, unmapVA, originalUnmapVA};
            unmapPTEReady =
                unmap != 0 && image.install(&unmapRoute, 1) && originalUnmapVA != 0 && Image::patched(unmapHead);
            SYSLOG("TurboAPU", "UnifiedMemory: Page-table release coalescing %s", unmapPTEReady ? "on" : "unavailable");
        }
        if (!releasePTERouted && pooledHandBack) {
            // X5000 loads before its accelerator starts, so the pool does not exist yet.
            disablePooledPath("PTE release route not verified; pooled hand-back disabled");
        }
        return true;
    }

}    // namespace

} // namespace

namespace TurboAPU::VegaGfx9::X5000Memory {

void init()
{
    const auto& config = Config::current();
    enabledAtBoot = config.unifiedMemory;
    if (!enabledAtBoot) { return; }
    // -tauma enables the complete unified-memory path; all placement and
    // residency features run with their tuned defaults.
    requestedBudgetMiB    = 0;     // use the native residency budget
    nativeSmallBudgetMiB  = 96;    // reserve 96 MiB of the carve-out for small textures
    hotCacheBudgetMiB     = 256;   // same-task hot backing cache budget
    unmapCoalesceRequested = true; // coalesce PTE clears during unmap
    if (nativeSmallBudgetMiB > 512) { nativeSmallBudgetMiB = 512; }
    if (hotCacheBudgetMiB > 512) { hotCacheBudgetMiB = 512; }
    nativeSmallBudgetBytes = static_cast<UInt64>(nativeSmallBudgetMiB) * X5000Memory::MiB;
    hotCacheBudgetBytes    = static_cast<UInt64>(hotCacheBudgetMiB) * X5000Memory::MiB;
    backingLock = IOSimpleLockAlloc();
    if (backingLock == nullptr) {
        enabledAtBoot = false;
        SYSLOG("TurboAPU", "UnifiedMemory: Could not initialize the residency registry");
        return;
    }
    nativeSmallLock = IOSimpleLockAlloc();
    if (nativeSmallLock == nullptr) {
        nativeSmallBudgetBytes = 0;
        SYSLOG("TurboAPU", "UnifiedMemory: Could not initialize the native small-resource registry");
    }
    hotCacheLock = IOSimpleLockAlloc();
    if (hotCacheLock == nullptr) {
        hotCacheBudgetBytes = 0;
        SYSLOG("TurboAPU", "UnifiedMemory: Could not initialize the hot backing cache");
    }
    buildUserSites();
    userSitesBuilt = true;
}

bool requested() { return enabledAtBoot; }

bool managesX5000() { return requested() && ready(); }

bool userBudgetPending()
{
    if (!requested() || !deviceAllowed()) { return false; }
    return !ioChecked || !amdChecked;
}

const UserSite* userBudgetSites(size_t& count)
{
    // Only expose the Metal/OpenGL budget sites once the device profile is
    // allowed and both kernel ABI checks have installed the routes; otherwise
    // the native budgets stay in effect and no user-space pages are patched.
    count = managesX5000() && userSitesBuilt ? userSiteCount : 0;
    return userSites;
}

void userBudgetSiteApplied(const size_t index)
{
    switch (index) {
        case MetalWorkingSet: increment(metalBudgetPages); break;
        case MetalSegment:
            increment(metalBudgetPages);
            __atomic_store_n(&metalSegmentReady, true, __ATOMIC_RELEASE);
            break;
        case GLShareGroup  : __atomic_fetch_or(&glBudgetSites, 1ULL, __ATOMIC_RELAXED); break;
        case GLResourceList: __atomic_fetch_or(&glBudgetSites, 2ULL, __ATOMIC_RELAXED); break;
        default            : break;
    }
}

void processIOAccelerator(KernelPatcher& patcher, const size_t id, const mach_vm_address_t slide,
                                       const size_t size)
{
    if (!requested()) { return; }
    // processX5000() reports the unsupported profile through the registry
    // property; do not install IOAccelerator routes on such devices at all.
    if (!deviceAllowed()) { return; }

    const Image image{patcher, id, slide, size};
    ioChecked = true;
    ioReady   = installIOAccel(image);
    if (!ioReady) { SYSLOG("TurboAPU", "UnifiedMemory: Unsupported IOAcceleratorFamily2 residency ABI"); }
    activate();
    publishState();
}

void processX5000(KernelPatcher& patcher, const size_t id, const mach_vm_address_t slide,
                               const size_t size)
{
    if (!requested()) { return; }

    const Image image{patcher, id, slide, size};
    amdChecked = true;
    if (deviceAllowed()) {
        amdReady = installX5000(image);
        if (!amdReady) { SYSLOG("TurboAPU", "UnifiedMemory: Unsupported X5000 display ABI"); }
    }
    else {
        SYSLOG("TurboAPU", "UnifiedMemory: The device profile does not allow unified memory");
    }
    activate();
    publishState();
}

} // namespace TurboAPU::VegaGfx9::X5000Memory
