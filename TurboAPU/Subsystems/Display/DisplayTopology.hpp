//
//  DisplayTopology.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/HardwareProfile.hpp>
#include <stdint.h>

#ifdef KERNEL
#include <Headers/kern_patcher.hpp>
#endif

namespace TurboAPU::Subsystems::Display {

enum class ConnectorType : uint8_t {
    Unknown = 0,
    InternalEdp,
    DisplayPort,
    Hdmi,
    TypeC,
};

struct DisplayPortState {
    uint8_t fbIndex {0};
    ConnectorType type {ConnectorType::Unknown};
    bool connected {false};
    bool powered {false};
    bool wokeFromSleep {false};
};

struct TopologySnapshot {
    bool lidClosed {false};
    DisplayPortState ports[4] {};
    uint8_t portCount {0};
};

inline int selectPrimaryFramebuffer(const TopologySnapshot& snap) {
    const uint8_t count = snap.portCount <= 4 ? snap.portCount : 4;
    if (!snap.lidClosed) {
        for (uint8_t i = 0; i < count; ++i) {
            if (snap.ports[i].connected && snap.ports[i].type == ConnectorType::InternalEdp) {
                return snap.ports[i].fbIndex;
            }
        }
    }
    for (uint8_t i = 0; i < count; ++i) {
        if (snap.ports[i].connected && snap.ports[i].type != ConnectorType::InternalEdp) {
            return snap.ports[i].fbIndex;
        }
    }
    return -1;
}

inline bool needsWakeLinkRetrain(const DisplayPortState& port) {
    return port.type != ConnectorType::InternalEdp && port.connected && port.wokeFromSleep && !port.powered;
}

#ifdef KERNEL
class DisplayTopology {
public:
    static void processFramebuffer(KernelPatcher& patcher, size_t id, mach_vm_address_t slide, size_t size,
                                   const HardwareProfile& profile);
};
#endif

} // namespace TurboAPU::Subsystems::Display

namespace TurboAPU::VegaGfx9 {
using Subsystems::Display::ConnectorType;
using Subsystems::Display::DisplayPortState;
#ifdef KERNEL
using Subsystems::Display::DisplayTopology;
#endif
using Subsystems::Display::needsWakeLinkRetrain;
using Subsystems::Display::selectPrimaryFramebuffer;
using Subsystems::Display::TopologySnapshot;
} // namespace TurboAPU::VegaGfx9
