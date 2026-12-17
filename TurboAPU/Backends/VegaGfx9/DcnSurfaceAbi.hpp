//
//  DcnSurfaceAbi.hpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#pragma once

#include <IOKit/IOTypes.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <stdint.h>

namespace TurboAPU::VegaGfx9::DcnDisplayDetail {

enum class DcnFlipOption : uint8_t {
    Registers = 0,
    Dcn2      = 1,
    Dcn3      = 2,
};

enum class DcnSurfaceFlipType : uint32_t {
    VSync     = 0,
    Immediate = 1,
    HSync     = 2,
};

enum class DcnSwapInterval : uint32_t {
    Immediate = 0,
    VSync     = 1,
};

enum class DcnSurfacePixelFormat : uint32_t {
    ARGB1555      = 0,
    ABGR1555      = 1,
    RGB565        = 2,
    BGR565        = 3,
    ARGB8888      = 4,
    ABGRA8888     = 5,
    ARGB2101010   = 6,
    ABGR2101010   = 7,
    BGRA1010102   = 8,
    RGBA1010102   = 9,
    ARGB16161616  = 10,
    BGRA16161616  = 11,
    RGBA16161616  = 12,
    ARGB16161616F = 13,
    ABGR16161616F = 14,
};

enum class DcnRotationAngle : uint32_t {
    Deg0      = 0,
    Deg90     = 1,
    Deg180    = 2,
    Deg270    = 3,
    Undefined = 0xFFU,
};

enum class DcnCrtDepth : uint32_t {
    Depth8  = 0,
    Depth16 = 1,
    Depth32 = 2,
    Depth64 = 3,
};

enum class DcnCrtFormat : uint32_t {
    Format8  = 0,
    Format10 = 1,
    Format12 = 2,
};

enum class DcnPixelMode : uint8_t {
    Invalid      = 0,
    C8           = 1,
    C2_10_10_10  = 9,
    C8_8_8_8     = 10,
    C16_16_16_16 = 12,
    C5_6_5       = 16,
    C1_5_5_5     = 17,
    C4_4_4_4     = 19,
    HwDefined    = 0xFFU,
};

enum class DcnAtiFormat : uint8_t {
    Luminance8  = 1,
    RGB565      = 5,
    BGR565      = 6,
    ARGB1555    = 11,
    ABGR1555    = 12,
    BGRA8       = 15,
    RGBA8       = 16,
    RGBA16F     = 36,
    BGRA16      = 37,
    ABGR2101010 = 48,
    ARGB2101010 = 49,
    RGBA1010102 = 50,
    BGRA1010102 = 51,
};

struct DcnPipeRect {
    float x;
    float y;
    float width;
    float height;
};

struct DcnTilingParams2 {
    uint32_t numPipes;
    uint32_t numBanks;
    uint32_t pipeInter;
    uint32_t numShaderEngines;
    uint32_t numRbPerSe;
    uint32_t maxFrags;
    uint32_t swizzleMode;
    uint32_t resourceType;
    uint32_t shaderEn;
};

struct DcnSurfaceDccParams {
    uint64_t metaAddress;
    uint64_t constantColor;
    uint32_t metaPitch;
    bool     enabled;
    uint8_t  indBlockSize;
};

struct DcnFlipDcnParams {
    uint64_t              surfaceAddr;
    DcnSurfaceFlipType    flipType;
    uint32_t              surfacePitch;
    DcnSurfacePixelFormat surfaceFormat;
    DcnRotationAngle      surfaceRotation;
    DcnPipeRect           surfaceRect;
    union {
        DcnTilingParams2 dcn2;
        uint32_t         raw[9];
    } tilingParams;
    DcnSurfaceDccParams dccParams;
};

union DcnFlipParam {
    uint32_t         regWords[24];
    DcnFlipDcnParams dcn;
};

struct DcnPipeFlip {
    uint32_t      pixelFormat;
    uint8_t       rotation;
    DcnFlipOption flipOption;
    uint16_t      protectionOption;
    DcnFlipParam  flipParam;
    uint8_t       tail[0x1B0];
};

struct DcnTilingInfo {
    uint32_t tilingConfig;
    uint32_t reserved[6];
};

union DcnAddr2SurfaceFlags {
    struct {
        uint32_t color             : 1;
        uint32_t depth             : 1;
        uint32_t stencil           : 1;
        uint32_t fmask             : 1;
        uint32_t overlay           : 1;
        uint32_t display           : 1;
        uint32_t prt               : 1;
        uint32_t qbStereo          : 1;
        uint32_t interleaved       : 1;
        uint32_t texture           : 1;
        uint32_t unordered         : 1;
        uint32_t rotated           : 1;
        uint32_t needEquation      : 1;
        uint32_t opt4space         : 1;
        uint32_t minimizeAlign     : 1;
        uint32_t noMetadata        : 1;
        uint32_t metaRbUnaligned   : 1;
        uint32_t metaPipeUnaligned : 1;
        uint32_t view3dAs2dArray   : 1;
        uint32_t reserved          : 13;
    };
    uint32_t value {0};
};

struct DcnAddr2ComputeSurfInfoIn {
    uint32_t             size {sizeof(DcnAddr2ComputeSurfInfoIn)};
    DcnAddr2SurfaceFlags flags;
    uint32_t             swizzleMode {0};
    uint32_t             resourceType {1}; // TEX_2D
    uint32_t             format {0};
    uint32_t             bpp {0};
    uint32_t             width {0};
    uint32_t             height {0};
    uint32_t             numSlices {0};
    uint32_t             numMipLevels {0};
    uint32_t             numSamples {0};
    uint32_t             numFrags {0};
    uint32_t             pitchInElement {0};
    uint32_t             sliceAlign {0};
};

struct DcnAddr2ComputeSurfInfoOut {
    uint32_t size {sizeof(DcnAddr2ComputeSurfInfoOut)};
    uint32_t pitch {0};
    uint32_t height {0};
    uint32_t numSlices {0};
    uint32_t mipChainPitch {0};
    uint32_t mipChainHeight {0};
    uint32_t mipChainSlice {0};
    uint64_t sliceSize {0};
    uint64_t surfSize {0};
    uint32_t baseAlign {0};
    uint32_t bpp {0};
    uint32_t pixelMipChainPitch {0};
    uint32_t pixelMipChainHeight {0};
    uint32_t pixelPitch {0};
    uint32_t pixelHeight {0};
    uint32_t pixelBits {0};
    uint32_t blockWidth {0};
    uint32_t blockHeight {0};
    uint32_t blockSlices {0};
    uint32_t epitchIsHeight {0};
    void*    pStereoInfo {nullptr};
    void*    pMipInfo {nullptr};
    uint32_t equationIndex {0};
    uint32_t mipChainInTail {0};
    uint32_t firstMipIdInTail {0};
};

union DcnAddr2BlockSet {
    struct {
        uint32_t micro          : 1;
        uint32_t macroThin4KB   : 1;
        uint32_t macroThick4KB  : 1;
        uint32_t macroThin64KB  : 1;
        uint32_t macroThick64KB : 1;
        uint32_t var            : 1;
        uint32_t rsvd6          : 1;
        uint32_t linear         : 1;
        uint32_t reserved       : 24;
    };
    uint32_t value {0};
};

struct DcnAddr2PrefSurfIn44 {
    uint32_t             size {0x44U};
    DcnAddr2SurfaceFlags flags;
    uint32_t             resourceType {1};
    uint32_t             format {0};
    uint32_t             resourceLocation {0};
    DcnAddr2BlockSet     forbiddenBlock;
    uint32_t             preferredSwSet {0};
    boolean_t            noXor {FALSE};
    uint32_t             bpp {0};
    uint32_t             width {0};
    uint32_t             height {0};
    uint32_t             numSlices {0};
    uint32_t             numMipLevels {0};
    uint32_t             numSamples {0};
    uint32_t             numFrags {0};
    uint32_t             maxAlign {0};
    uint32_t             minSizeAlign {0};
};
static_assert(sizeof(DcnAddr2PrefSurfIn44) == 0x44U, "DcnAddr2PrefSurfIn44 ABI drift");

struct DcnAddr2PrefSurfIn50 {
    uint32_t             size {sizeof(DcnAddr2PrefSurfIn50)};
    DcnAddr2SurfaceFlags flags;
    uint32_t             resourceType {1};
    uint32_t             format {0};
    uint32_t             resourceLocation {0};
    DcnAddr2BlockSet     forbiddenBlock;
    uint32_t             preferredSwSet {0};
    boolean_t            noXor {FALSE};
    uint32_t             bpp {0};
    uint32_t             width {0};
    uint32_t             height {0};
    uint32_t             numSlices {0};
    uint32_t             numMipLevels {0};
    uint32_t             numSamples {0};
    uint32_t             numFrags {0};
    uint32_t             maxAlign {0};
    uint32_t             minSizeAlign {0};
    double               memoryBudget {0.0};
};
static_assert(sizeof(DcnAddr2PrefSurfIn50) == 0x50U, "DcnAddr2PrefSurfIn50 ABI drift");

struct DcnAddr2PrefSurfOut {
    uint32_t         size {sizeof(DcnAddr2PrefSurfOut)};
    uint32_t         swizzleMode {0};
    uint32_t         resourceType {0};
    DcnAddr2BlockSet validBlockSet;
    boolean_t        canXor {FALSE};
    uint32_t         validSwTypeSet {0};
    uint32_t         clientPreferredSwSet {0};
    uint32_t         validSwModeSet {0};
};
static_assert(sizeof(DcnAddr2PrefSurfOut) == 0x20U, "DcnAddr2PrefSurfOut ABI drift");

struct DcnSurfaceInfoStruct {
    uint16_t version;
    uint16_t revision;
    uint16_t sizeOf;
    uint16_t bytesPerPixel;
    uint16_t inWidth;
    uint16_t inHeight;
    uint16_t outWidth;
    uint16_t outHeight;
    uint32_t outTilingMode;
};
static_assert(sizeof(DcnSurfaceInfoStruct) == 20U, "DcnSurfaceInfoStruct ABI drift");

struct DcnFramebufferInfo {
    uint64_t crtOffset;
    uint32_t size;
    uint32_t crtSize;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    bool     isMirrored;
    bool     isEnabled;
    bool     isMapped;
    bool     isOnline;
    uint64_t savedSize;
    uint64_t pageCount;
};

struct DcnVrrTimestampInfo13 {
    uint64_t lastTransactionTimestamp;
    uint64_t currentFrameStartTimestamp;
    uint64_t lastTransactionStartTime;
    uint64_t currentFrameVTotal;
    uint64_t horizontalLineTime;
    uint64_t currentFrameTime;
    uint64_t vTotalMin;
    uint64_t vTotalMax;
    uint64_t transactionOnGlassTime;
};

struct DcnDisplayState {
    uint32_t           status;
    uint32_t           pad4;
    void*              resource;
    void*              field10;
    IOFramebuffer*     framebuffer;
    IOPixelInformation pixelInfo;
};

struct DcnFedsParamInfo {
    uint32_t crtIndex;
    uint32_t scaledW;
    uint32_t scaledH;
    uint32_t srcW;
    uint32_t srcH;
    uint32_t scaledFlags;
    uint32_t scaledRot;
    uint32_t field1c;
};

struct DcnCrtHwSpecificInfo {
    DcnCrtDepth  graphDepth;
    DcnCrtFormat graphFormat;
    uint32_t     bytesPerPixel;
    DcnPixelMode pixelMode;
    DcnAtiFormat format;
    bool         isInterlaced;
};

struct DcnPipeRegOffsets {
    uint32_t hubpPriViewportStart {0};
    uint32_t hubpPriViewportDimension {0};
    uint32_t otgControl {0};
    uint32_t otgInterlaceControl {0};
};

} // namespace TurboAPU::VegaGfx9::DcnDisplayDetail
