//
//  DisplayPatches.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Subsystems/UserSpace/DisplayPatches.hpp>
#include <Subsystems/UserSpace/UserPatchesGfx9.generated.hpp>
#include <string.h>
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
                           const GlBlendCapabilityParams& glParams, const Vcn1PatchParams& vcn1Params) {
    resetForArchitecture(ApuArchitecture::VegaGfx9, flags, darwinMajor, metalParams, glParams, vcn1Params);
}

void DisplayPatches::resetForArchitecture(ApuArchitecture arch, const UserPatchFlags& flags, uint32_t darwinMajor,
                                          const MetalTopologyParams& metalParams,
                                          const GlBlendCapabilityParams& glParams, const Vcn1PatchParams& vcn1Params) {
    if (arch == ApuArchitecture::VegaGfx9) {
        resetFromSpecs(kGfx9PatchRules, sizeof(kGfx9PatchRules) / sizeof(kGfx9PatchRules[0]), flags, darwinMajor,
                       metalParams, glParams, vcn1Params);
        return;
    }
    resetFromSpecs(nullptr, 0, flags, darwinMajor, metalParams, glParams, vcn1Params);}

void DisplayPatches::resetFromSpecs(const PatchRuleSpec* specs, size_t specCount, const UserPatchFlags& flags,
                                    uint32_t darwinMajor, const MetalTopologyParams& metalParams,
                                    const GlBlendCapabilityParams& glParams, const Vcn1PatchParams& vcn1Params) {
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
        dst.param                 = spec.param;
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
        dst.patchBytes     = v->patch;
        dst.patchLen       = v->patchLen;
        dst.filePageOffset = v->filePageOffset;

        bool paramGate = true;
        if (spec.param == PatchParamKind::ShaderEngines) {
            dst.useParamByte = true;
            dst.paramByte    = metalParams.shaderEngines;
        } else if (spec.param == PatchParamKind::AddrLibCs2) {
            dst.useParamByte = true;
            dst.paramByte    = metalParams.addrLibCs2;
            paramGate        = (metalParams.addrLibCs2 != 0x03U);
        } else if (spec.param == PatchParamKind::Vcn1DecodeGate) {
            paramGate = vcn1Params.decodeEnabled;
        } else if (spec.param == PatchParamKind::Vcn1EncodeGate) {
            paramGate = vcn1Params.encodeEnabled;
        } else if (spec.param == PatchParamKind::Vcn1HevcEncodeGate) {
            paramGate = vcn1Params.hevcEncodeEnabled;
        } else if (spec.param == PatchParamKind::Vcn1AvcEncodeGate) {
            paramGate = vcn1Params.avcEncodeEnabled;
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
        if (rule.filePageOffset != 0 && rule.filePageOffset != baseFileOffset) {
            continue;
        }
        const uint8_t* patchSrc = rule.useParamByte ? &rule.paramByte : rule.patchBytes;
        size_t searchPos = 0;
        uint32_t appliedHere = 0;
        while (!rule.completed() && searchPos + rule.patternLen <= size) {            const uint8_t* hit =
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

            uint8_t original[CachedSite::kMaxPatchLen] {};
            const bool canCapture = static_cast<size_t>(rule.patchLen) <= sizeof(original);
            if (canCapture) {
                for (uint8_t i = 0; i < rule.patchLen; ++i) {
                    original[i] = data[writeOff + i];
                }
            }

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
            ++appliedHere;
            ++appliedCount;            searchPos = matchOff + rule.patternLen;
        }

        // Idempotent re-apply: if a previous boot already patched this page and the
        // modified bytes were persisted back to the shared cache, the original
        // pattern is gone. Accept the post-patch form as a completed hit so gated
        // features (VCN1 encoder rules above all) stay enabled on that system.
        if (appliedHere == 0U && !rule.completed() && patchSrc != nullptr && rule.patchLen > 0U &&
            rule.patternLen <= 512U && rule.patchOffset + rule.patchLen <= rule.patternLen) {
            uint8_t patchedPattern[512];
            uint8_t patchedMask[512];
            memcpy(patchedPattern, rule.pattern, rule.patternLen);
            memcpy(patchedPattern + rule.patchOffset, patchSrc, rule.patchLen);
            for (size_t i = 0; i < rule.patternLen; ++i) {
                patchedMask[i] = rule.mask != nullptr ? rule.mask[i] : 0xFFU;
            }
            for (size_t i = 0; i < rule.patchLen; ++i) {
                patchedMask[rule.patchOffset + i] = 0xFFU;
            }
            if (memcmp(patchedPattern, rule.pattern, rule.patternLen) != 0) {
                size_t pos = 0;
                while (!rule.completed() && pos + rule.patternLen <= size) {
                    const uint8_t* hit =
                        PatternMatch::findAnchored(data + pos, size - pos, patchedPattern, patchedMask,
                                                   rule.patternLen, rule.anchorOffset);
                    if (hit == nullptr) {
                        break;
                    }
                    ++rule.hits;
                    ++appliedCount;
                    pos = static_cast<size_t>(hit - data) + rule.patternLen;
                }
            }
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

uint32_t DisplayPatches::debugRuleState(const char* label) const {
    if (label == nullptr) return 0;
    for (size_t i = 0; i < ruleCount; ++i) {
        if (rules[i].label != nullptr && strcmp(rules[i].label, label) == 0) {
            return static_cast<uint32_t>(rules[i].hits) | (rules[i].enabled ? 0x100U : 0U);
        }
    }
    return 0xFFFFU;
}

uint32_t DisplayPatches::debugCompletedRuleCount() const {
    uint32_t n = 0;
    for (size_t i = 0; i < ruleCount; ++i) if (rules[i].hits > 0) ++n;
    return n;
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

void DisplayPatches::vcn1EncoderRuleStats(bool hevc, uint32_t& applied, uint32_t& total) const {
    applied = 0;
    total   = 0;
    for (size_t i = 0; i < ruleCount; ++i) {
        const auto& rule = rules[i];
        if (!rule.enabled) {
            continue;
        }
        // Vcn1AvcEncodeGate (H.264 rate-control stub on addPacket + cave pages) is intentionally
        // excluded: it is optional hardening that lives on lazily validated pages, so it must not
        // decide whether a VCN1 encode context is accepted. The optional HEVC slice-delta
        // capability rules (widened VA1/VA2 pages) are likewise excluded from the required set.
        const bool optionalSliceDelta =
            rule.param == PatchParamKind::Vcn1HevcEncodeGate && rule.label != nullptr &&
            strstr(rule.label, "hevc-slice-delta") != nullptr;
        const bool required = !optionalSliceDelta &&
                              (rule.param == PatchParamKind::Vcn1EncodeGate ||
                               (hevc && rule.param == PatchParamKind::Vcn1HevcEncodeGate));
        if (!required) {
            continue;
        }
        ++total;
        if (__atomic_load_n(const_cast<uint8_t*>(&rule.hits), __ATOMIC_ACQUIRE) > 0) {
            ++applied;
        }
    }
}

bool DisplayPatches::vcn1EncoderPatchesReady(bool hevc) const {
    uint32_t applied = 0;
    uint32_t total   = 0;
    vcn1EncoderRuleStats(hevc, applied, total);
    return total > 0 && applied == total;
}

} // namespace TurboAPU::Subsystems::UserSpace
