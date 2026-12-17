//
//  DisplayPatches.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Subsystems/UserSpace/DisplayPatches.hpp>
#include <Subsystems/UserSpace/UserPatchesGfx9.generated.hpp>
#ifdef KERNEL
#include <Headers/kern_mach.hpp>
#include <Headers/kern_patcher.hpp>
#include <Headers/kern_util.hpp>
#endif

namespace TurboAPU::Subsystems::UserSpace {

namespace {

bool isGroupEnabled(PatchGroupKind group, const UserPatchFlags& flags, const MetalTopologyParams& metalParams,
                    const GlBlendCapabilityParams& glParams) {
    const bool mtlEnabled = flags.enableMetalSeFix && metalParams.enableComputeTopologyFix;
    const bool glEnabled  = flags.enableGlDualSource && glParams.enableNativeDualSource;
    const bool vdaEnabled = flags.enableVda;

    switch (group) {
    case PatchGroupKind::AnyUser:
        return mtlEnabled || glEnabled || vdaEnabled;
    case PatchGroupKind::Metal:
        return mtlEnabled;
    case PatchGroupKind::OpenGL:
        return glEnabled;
    case PatchGroupKind::Vda:
        return vdaEnabled;
    }
    return false;
}

const PatchVariantSpec* selectVariant(const PatchRuleSpec& spec, uint32_t darwinMajor) {
    if (spec.variants == nullptr || spec.variantCount == 0) {
        return nullptr;
    }
    if (darwinMajor == 0) {
        return &spec.variants[spec.variantCount - 1];
    }
    for (size_t i = 0; i < spec.variantCount; ++i) {
        const auto& v = spec.variants[i];
        if (darwinMajor >= v.darwinMin && darwinMajor <= v.darwinMax) {
            return &v;
        }
    }
    return nullptr;
}

} // namespace

void DisplayPatches::reset(const UserPatchFlags& flags, uint32_t darwinMajor, const MetalTopologyParams& metalParams,
                           const GlBlendCapabilityParams& glParams) {
    resetFromSpecs(kGfx9PatchRules, sizeof(kGfx9PatchRules) / sizeof(kGfx9PatchRules[0]), flags, darwinMajor,
                   metalParams, glParams);
}

void DisplayPatches::resetFromSpecs(const PatchRuleSpec* specs, size_t specCount, const UserPatchFlags& flags,
                                    uint32_t darwinMajor, const MetalTopologyParams& metalParams,
                                    const GlBlendCapabilityParams& glParams) {
    for (size_t i = 0; i < kMaxRules; ++i) {
        rules[i] = {};
    }
    ruleCount = (specs != nullptr && specCount <= kMaxRules) ? specCount : (specs != nullptr ? kMaxRules : 0);

    for (size_t i = 0; i < ruleCount; ++i) {
        const auto& spec          = specs[i];
        const PatchVariantSpec* v = selectVariant(spec, darwinMajor);
        auto& dst                 = rules[i];
        dst.label                 = spec.id;
        dst.target                = spec.target;
        dst.maxHits               = spec.maxHits;
        dst.coreMinHits           = spec.coreMinHits;

        if (v == nullptr) {
            dst.enabled = false;
            continue;
        }

        dst.pattern      = v->pattern;
        dst.mask         = v->mask;
        dst.patternLen   = v->patternLen;
        dst.anchorOffset = v->anchorOffset;
        dst.patchOffset  = v->patchOffset;
        dst.patchBytes   = v->patch;
        dst.patchLen     = v->patchLen;

        bool paramGate = true;
        if (spec.param == PatchParamKind::ShaderEngines) {
            dst.useParamByte = true;
            dst.paramByte    = metalParams.shaderEngines;
        } else if (spec.param == PatchParamKind::AddrLibCs2) {
            dst.useParamByte = true;
            dst.paramByte    = metalParams.addrLibCs2;
            paramGate        = (metalParams.addrLibCs2 != 0x03U);
        }

        dst.enabled = isGroupEnabled(spec.group, flags, metalParams, glParams) && paramGate;
    }
}

uint32_t DisplayPatches::scanAndPatchPage(PatchTargetKind target, uint64_t pageTag, uint8_t* pageData, size_t pageSize,
                                          PagePatchCache& cache, uint64_t vnodeKey, uint64_t filePageOffset) {
    if (pageData == nullptr || pageSize == 0) {
        return 0;
    }

    uint32_t appliedThisPage = 0;
    for (size_t r = 0; r < ruleCount; ++r) {
        auto& rule = rules[r];
        if (rule.target != target || rule.completed() || rule.pattern == nullptr) {
            continue;
        }
        size_t searchPos = 0;
        while (!rule.completed() && searchPos + rule.patternLen <= pageSize) {
            const uint8_t* hit =
                PatternMatch::findAnchored(pageData + searchPos, pageSize - searchPos, rule.pattern, rule.mask,
                                           rule.patternLen, rule.anchorOffset);
            if (hit == nullptr) {
                break;
            }
            const size_t matchOff = static_cast<size_t>(hit - pageData);
            const size_t writeOff = matchOff + rule.patchOffset;
            if (writeOff + rule.patchLen > pageSize) {
                break;
            }

            uint8_t original[112] {};
            const bool canCapture = rule.patchLen <= sizeof(original);
            if (canCapture) {
                for (uint8_t i = 0; i < rule.patchLen; ++i) {
                    original[i] = pageData[writeOff + i];
                }
            }

            const uint8_t* patchSrc = rule.useParamByte ? &rule.paramByte : rule.patchBytes;
#ifdef KERNEL
            MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock);
#endif
            for (uint8_t i = 0; i < rule.patchLen; ++i) {
                pageData[writeOff + i] = patchSrc[i];
            }
#ifdef KERNEL
            MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
#endif
            if (canCapture) {
                cache.recordCachedSite(pageTag, static_cast<uint16_t>(writeOff), patchSrc, rule.patchLen, original,
                                       vnodeKey, filePageOffset);
            }
            ++rule.hits;
            ++appliedThisPage;
            searchPos = matchOff + rule.patternLen;
        }
    }
    return appliedThisPage;
}

bool DisplayPatches::allCompleted() const {
    for (size_t i = 0; i < ruleCount; ++i) {
        if (!rules[i].completed()) {
            return false;
        }
    }
    return true;
}

bool DisplayPatches::allCoreCompleted() const {
    for (size_t i = 0; i < ruleCount; ++i) {
        if (!rules[i].coreCompleted()) {
            return false;
        }
    }
    return true;
}

bool DisplayPatches::targetCompleted(PatchTargetKind target) const {
    for (size_t i = 0; i < ruleCount; ++i) {
        if (rules[i].target == target && !rules[i].completed()) {
            return false;
        }
    }
    return true;
}

uint32_t DisplayPatches::totalHits() const {
    uint32_t sum = 0;
    for (size_t i = 0; i < ruleCount; ++i) {
        sum += rules[i].hits;
    }
    return sum;
}

void DisplayPatches::logRuleState(const char* why) const {
#ifdef KERNEL
    for (size_t i = 0; i < ruleCount; ++i) {
        const auto& rule = rules[i];
        if (!rule.enabled) {
            continue;
        }
        SYSLOG("TurboAPU", "DisplayPatches[%s] rule %zu '%s' target=%u hits=%u/%u done=%d",
               why != nullptr ? why : "-", i, rule.label != nullptr ? rule.label : "?",
               static_cast<uint32_t>(rule.target), rule.hits, rule.maxHits, rule.completed() ? 1 : 0);
    }
#else
    (void)why;
#endif
}

bool DisplayPatches::hasEnabledTarget(PatchTargetKind target) const {
    for (size_t i = 0; i < ruleCount; ++i) {
        if (rules[i].enabled && rules[i].target == target) {
            return true;
        }
    }
    return false;
}

} // namespace TurboAPU::Subsystems::UserSpace
