//
//  test_topology_vrr_dualgpu.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Backends/VegaGfx9/DisplayPipeVrr.hpp>
#include <Subsystems/Display/DisplayTopology.hpp>
#include <Core/HardwareProfile.hpp>
#include <cassert>
#include <cstdio>

using namespace TurboAPU;
using namespace TurboAPU::VegaGfx9;

int main() {
    // 1. Desktop / Mini PC (no internal eDP; external display on FB0, FB1, or FB2)
    {
        TopologySnapshot miniPc {};
        miniPc.lidClosed = false;
        miniPc.portCount = 3;
        miniPc.ports[0]  = {0, ConnectorType::Hdmi, false, false, false};
        miniPc.ports[1]  = {1, ConnectorType::DisplayPort, true, true, false};
        miniPc.ports[2]  = {2, ConnectorType::TypeC, false, false, false};
        assert(selectPrimaryFramebuffer(miniPc) == 1);

        miniPc.ports[1].connected = false;
        miniPc.ports[2].connected = true;
        assert(selectPrimaryFramebuffer(miniPc) == 2);
    }

    // 2. Laptop lid-open vs Clamshell Mode (lid closed -> external promoted to primary)
    {
        TopologySnapshot laptop {};
        laptop.lidClosed = false;
        laptop.portCount = 2;
        laptop.ports[0]  = {0, ConnectorType::InternalEdp, true, true, false};
        laptop.ports[1]  = {1, ConnectorType::Hdmi, true, true, false};
        assert(selectPrimaryFramebuffer(laptop) == 0);

        laptop.lidClosed = true;
        assert(selectPrimaryFramebuffer(laptop) == 1);
    }

    // 3. External display wake link retrain
    {
        DisplayPortState extWoke {1, ConnectorType::DisplayPort, true, false, true};
        DisplayPortState extPowered {1, ConnectorType::DisplayPort, true, true, true};
        DisplayPortState edpWoke {0, ConnectorType::InternalEdp, true, false, true};
        assert(needsWakeLinkRetrain(extWoke));
        assert(!needsWakeLinkRetrain(extPowered));
        assert(!needsWakeLinkRetrain(edpWoke));
    }

    // 4. VRR range & vblank guard
    {
        assert(isValidVrrRange({48, 144, true}));
        assert(isValidVrrRange({60, 240, true}));
        assert(!isValidVrrRange({120, 60, true}));
        assert(!isValidVrrRange({48, 144, false}));
        assert(computeVBlankGuardUsec(144) >= 100);
        assert(computeVBlankGuardUsec(60) <= 2000);
    }

    // 5. Dual-GPU matrix (AMD X6000 dGPU & NVIDIA dGPU / nullmoth nvidia-macos-driver)
    {
        assert(evaluateDualGpuPolicy(ExternalDgpuKind::None, false) == DualGpuDecision::DriveIgpu);
        assert(evaluateDualGpuPolicy(ExternalDgpuKind::AmdX6000, false) == DualGpuDecision::YieldToAmdX6000);
        assert(evaluateDualGpuPolicy(ExternalDgpuKind::NvidiaActive, false) == DualGpuDecision::YieldToNvidiaDriver);
        assert(evaluateDualGpuPolicy(ExternalDgpuKind::NvidiaInactive, false) == DualGpuDecision::DriveIgpu);

        // -taforceigpu override
        assert(evaluateDualGpuPolicy(ExternalDgpuKind::AmdX6000, true) == DualGpuDecision::DriveIgpu);
        assert(evaluateDualGpuPolicy(ExternalDgpuKind::NvidiaActive, true) == DualGpuDecision::DriveIgpu);
    }

    std::printf("All TurboAPU Topology, VRR & Dual-GPU simulation tests passed.\n");
    return 0;
}
