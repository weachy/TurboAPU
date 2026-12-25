//
//  AgdpPolicy.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Subsystems/Display/AgdpPolicy.hpp>
#include <Headers/kern_util.hpp>

namespace TurboAPU::Subsystems::Display {

void AgdpPolicy::processKext(KernelPatcher& patcher, KernelPatcher::KextInfo* kext) {
    if (kext == nullptr || kext->loadIndex == KernelPatcher::KextInfo::Unloaded) {
        return;
    }

    static const uint8_t kBoardIdFind[]    = {'b', 'o', 'a', 'r', 'd', '-', 'i', 'd', '\0'};
    static const uint8_t kBoardIdReplace[] = {'b', 'o', 'a', 'r', 'd', '-', 'i', 'x', '\0'};

    KernelPatcher::LookupPatch patch {
        kext,
        kBoardIdFind,
        kBoardIdReplace,
        sizeof(kBoardIdFind),
        1,
    };

    patcher.applyLookupPatch(&patch);
    if (patcher.getError() != KernelPatcher::Error::NoError) {
        DBGLOG("TurboAPU", "AgdpPolicy: lookup patch skipped (%d)", static_cast<int>(patcher.getError()));
        patcher.clearError();
    } else {
        DBGLOG("TurboAPU", "AgdpPolicy: AppleGraphicsDevicePolicy processed");
    }

    if (getKernelVersion() >= KernelVersion::Sonoma) {
        // Relax AGDP's minimum framebuffer count check (cmp eax, 2 -> cmp eax, 1) for single-FB laptops.
        static const uint8_t kFbCheckFind[]    = {0x02, 0x00, 0x00, 0x83, 0xF8, 0x02};
        static const uint8_t kFbCheckReplace[] = {0x02, 0x00, 0x00, 0x83, 0xF8, 0x01};

        KernelPatcher::LookupPatch fbPatch {
            kext,
            kFbCheckFind,
            kFbCheckReplace,
            sizeof(kFbCheckFind),
            1,
        };

        patcher.applyLookupPatch(&fbPatch);
        if (patcher.getError() != KernelPatcher::Error::NoError) {
            DBGLOG("TurboAPU", "AgdpPolicy: single-FB patch skipped (%d)", static_cast<int>(patcher.getError()));
            patcher.clearError();
        } else {
            DBGLOG("TurboAPU", "AgdpPolicy: single-FB check relaxed");
        }
    }
}

} // namespace TurboAPU::Subsystems::Display
