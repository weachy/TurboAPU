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
    resetForArchitecture(ApuArchitecture::VegaGfx9, flags, darwinMajor, metalParams, glParams);
}

void DisplayPatches::resetForArchitecture(ApuArchitecture arch, const UserPatchFlags& flags, uint32_t darwinMajor,
                                          const MetalTopologyParams& metalParams,
                                          const GlBlendCapabilityParams& glParams) {
    if (arch == ApuArchitecture::VegaGfx9) {
        resetFromSpecs(kGfx9PatchRules, sizeof(kGfx9PatchRules) / sizeof(kGfx9PatchRules[0]), flags, darwinMajor,
                       metalParams, glParams);
        return;
    }
    resetFromSpecs(nullptr, 0, flags, darwinMajor, metalParams, glParams);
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
    return scanAndPatchSpan(target, pageData, pageSize, cache, vnodeKey, filePageOffset, pageTag);
}

uint32_t DisplayPatches::scanAndPatchSpan(PatchTargetKind target, uint8_t* data, size_t size, PagePatchCache& cache,
                                          uint64_t vnodeKey, uint64_t baseFileOffset, uint64_t singlePageTag) {
    if (data == nullptr || size == 0) {
        return 0;
    }

    constexpr size_t kPageSize = 4096U;
    uint32_t appliedCount = 0;
    for (size_t r = 0; r < ruleCount; ++r) {
        auto& rule = rules[r];
        if (rule.target != target || rule.completed() || rule.pattern == nullptr) {
            continue;
        }
        size_t searchPos = 0;
        while (!rule.completed() && searchPos + rule.patternLen <= size) {
            const uint8_t* hit =
                PatternMatch::findAnchored(data + searchPos, size - searchPos, rule.pattern, rule.mask,
                                           rule.patternLen, rule.anchorOffset);
            if (hit == nullptr) {
                break;
            }
            const size_t matchOff = static_cast<size_t>(hit - data);
            const size_t writeOff = matchOff + rule.patchOffset;
            if (writeOff + rule.patchLen > size) {
                break;
            }

            uint8_t original[112] {};
            const bool canCapture = rule.patchLen <= sizeof(original);
            if (canCapture) {
                for (uint8_t i = 0; i < rule.patchLen; ++i) {
                    original[i] = data[writeOff + i];
                }
            }

            const uint8_t* patchSrc = rule.useParamByte ? &rule.paramByte : rule.patchBytes;
#ifdef KERNEL
            MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock);
#endif
            for (uint8_t i = 0; i < rule.patchLen; ++i) {
                data[writeOff + i] = patchSrc[i];
            }
#ifdef KERNEL
            MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
#endif
            if (canCapture) {
                size_t curOff   = writeOff;
                size_t patchPos = 0;
                while (patchPos < rule.patchLen) {
                    const size_t pageIdx      = curOff / kPageSize;
                    const size_t inPageOff    = curOff % kPageSize;
                    const size_t remaining    = rule.patchLen - patchPos;
                    const size_t roomInPage   = kPageSize - inPageOff;
                    const size_t chunkLen     = remaining < roomInPage ? remaining : roomInPage;
                    const uint64_t pageFileOff = baseFileOffset + static_cast<uint64_t>(pageIdx) * kPageSize;
                    const uint64_t tag = (size <= kPageSize && singlePageTag != 0)
                                             ? singlePageTag
                                             : PagePatchCache::makePageTag(vnodeKey, pageFileOff);
                    cache.recordCachedSite(tag, static_cast<uint16_t>(inPageOff), patchSrc + patchPos,
                                           static_cast<uint8_t>(chunkLen), original + patchPos, vnodeKey, pageFileOff);
                    curOff += chunkLen;
                    patchPos += chunkLen;
                }
            }
            ++rule.hits;
            ++appliedCount;
            searchPos = matchOff + rule.patternLen;
        }
    }
    return appliedCount;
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
