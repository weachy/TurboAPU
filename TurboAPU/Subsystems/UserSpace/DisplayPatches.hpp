//
//  DisplayPatches.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <Core/PatternMatch.hpp>
#include <Subsystems/UserSpace/UserPatchEngine.hpp>
#include <stddef.h>
#include <stdint.h>

namespace TurboAPU::Subsystems::UserSpace {

struct MetalTopologyParams {
    uint8_t shaderEngines {1};
    bool enableComputeTopologyFix {true};
    uint8_t addrLibCs2 {0x03};
};

struct GlBlendCapabilityParams {
    bool enableNativeDualSource {true};
    bool enableResourceBudgetSync {true};
};

/**
 * Runtime gates for the VCN 1.0 media patch rules:
 *  - decodeEnabled:     VCN2->VCN1 decoder register remap rules (-tavcn1)
 *  - encodeEnabled:     VCN1 encoder command packet / pitch rules (-tavcn1avcenc or -tavcn1hevcenc)
 *  - hevcEncodeEnabled: VCN1 HEVC-specific encoder rules (-tavcn1hevcenc)
 *  - avcEncodeEnabled:  VCN 1.0 H.264/AVC hardware rate-control stub rules
 *                       (only -tavcn1 + -tavcn1avcenc on a VCN 1.0 APU; never active on VCN 2.x)
 */
struct Vcn1PatchParams {
    bool decodeEnabled {false};
    bool encodeEnabled {false};
    bool hevcEncodeEnabled {false};
    bool avcEncodeEnabled {false};
};

struct ActivePatchRule {
    const char* label {nullptr};
    PatchTargetKind target {PatchTargetKind::SharedCache};
    PatchParamKind param {PatchParamKind::None};
    uint32_t filePageOffset {0};
    const uint8_t* pattern {nullptr};
    const uint8_t* mask {nullptr};
    size_t patternLen {0};
    size_t anchorOffset {0};
    uint16_t patchOffset {0};
    uint8_t patchLen {0};
    const uint8_t* patchBytes {nullptr};
    uint8_t paramByte {0};
    bool useParamByte {false};
    uint8_t maxHits {1};
    uint8_t coreMinHits {0};
    uint8_t hits {0};
    bool enabled {false};

    bool completed() const { return !enabled || hits >= maxHits; }
    bool coreCompleted() const { return !enabled || hits >= (coreMinHits > 0 ? coreMinHits : maxHits); }
};

/**
 * Spec-driven UBC page patch evaluator for user-space graphics and media
 * drivers (Metal, OpenGL/OpenCL, VDA/VideoToolbox) across macOS 13-26.
 */
class DisplayPatches {
public:
    static constexpr size_t kMaxRules = 80;

    /**
     * Loads the default Vega (GFX9) rule table generated from Specs/user_patches_gfx9.json.
     * darwinMajor: 22=macOS 13, 23=macOS 14, 24=macOS 15, 25=macOS 26+; 0=enable all.
     */
    void reset(const UserPatchFlags& flags, uint32_t darwinMajor = 0, const MetalTopologyParams& metalParams = {},
               const GlBlendCapabilityParams& glParams = {}, const Vcn1PatchParams& vcn1Params = {});

    /**
     * Loads the rule table matching `arch` (VegaGfx9 -> Specs/user_patches_gfx9.json).
     * darwinMajor: 22=macOS 13, 23=macOS 14, 24=macOS 15, 25=macOS 26+; 0=enable all.
     */
    void resetForArchitecture(ApuArchitecture arch, const UserPatchFlags& flags, uint32_t darwinMajor = 0,
                              const MetalTopologyParams& metalParams = {}, const GlBlendCapabilityParams& glParams = {},
                              const Vcn1PatchParams& vcn1Params = {});

    /**
     * Generic spec loader supporting per-architecture rule tables (e.g. GFX9 or future RDNA2).
     */
    void resetFromSpecs(const PatchRuleSpec* specs, size_t specCount, const UserPatchFlags& flags,
                        uint32_t darwinMajor = 0, const MetalTopologyParams& metalParams = {},
                        const GlBlendCapabilityParams& glParams = {}, const Vcn1PatchParams& vcn1Params = {});

    /**
     * Scans a 4KB page belonging to `target` using anchor-prescreened matching,
     * applies all matching enabled patches in-place, and records each site in PagePatchCache.
     */
    uint32_t scanAndPatchPage(PatchTargetKind target, uint64_t pageTag, uint8_t* pageData, size_t pageSize,
                              PagePatchCache& cache, uint64_t vnodeKey = 0, uint64_t filePageOffset = 0);

    /**
     * Scans a contiguous multi-page span `[0, size)` belonging to `target`.
     * Patterns and patch bytes that straddle a 4KB page boundary are matched
     * seamlessly and split into per-page PagePatchCache entries so eviction
     * re-apply and APFS verify-restore remain exact.
     */
    uint32_t scanAndPatchSpan(PatchTargetKind target, uint8_t* data, size_t size, PagePatchCache& cache,
                              uint64_t vnodeKey = 0, uint64_t baseFileOffset = 0, uint64_t singlePageTag = 0);

    bool allCompleted() const;
    bool allCoreCompleted() const;
    bool targetCompleted(PatchTargetKind target) const;
    uint32_t totalHits() const;
    uint32_t debugRuleState(const char* label) const;
    uint32_t debugCompletedRuleCount() const;
    void logRuleState(const char* why) const;
    bool hasEnabledTarget(PatchTargetKind target) const;
    /// True when every enabled VCN1 encoder rule required for `hevc` has hit at least once.
    bool vcn1EncoderPatchesReady(bool hevc) const;
    void vcn1EncoderRuleStats(bool hevc, uint32_t& applied, uint32_t& total) const;

private:
    ActivePatchRule rules[kMaxRules] {};
    size_t ruleCount {0};
};

} // namespace TurboAPU::Subsystems::UserSpace
