//
//  X5000Memory.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_patcher.hpp>
#endif

namespace TurboAPU::VegaGfx9::X5000Memory {

struct UserPatchSignature {
    const uint8_t* context {nullptr};
    const uint8_t* mask {nullptr};
    size_t contextSize {0};
    size_t patchOffset {0};
    const uint8_t* replace {nullptr};
    size_t replaceSize {0};
    bool   required {true};
    uint64_t pageOffset {0};
};

struct UserSite {
    bool sharedCache {false};
    UserPatchSignature patch {};
};

void init();
bool requested();

// True once the optional unified-memory path has installed its IOAcceleratorFamily2
// and X5000 routes. AccelX5000 uses this to keep its native carve-out allocator
// policy in sync with the new pageable backing path.
bool managesX5000();
// True while -tauma is requested and IOAcceleratorFamily2 / AMDRadeonX5000
// compatibility checks have not both finished yet.
bool userBudgetPending();

#ifdef KERNEL
void processIOAccelerator(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size);
void processX5000(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size);
#endif

// Dynamic Metal/OpenGL budget sites. UserPatchEngine applies these with its
// standard UBC signature/cache path.
const UserSite* userBudgetSites(size_t& count);
void userBudgetSiteApplied(size_t index);

} // namespace TurboAPU::VegaGfx9::X5000Memory
