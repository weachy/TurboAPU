//
//  FirmwareStore.cpp
//  TurboAPU
//
//  Copyright (c) 2026 weachy.
//  SPDX-License-Identifier: BSD-3-Clause
//

#include <Firmware/FirmwareStore.hpp>

#ifdef KERNEL
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#else
#include <stdlib.h>
#endif

#if defined(__has_include) && __has_include(<Firmware/generated/FirmwareBundle.inc>)
#include <Firmware/generated/FirmwareBundle.inc>
#else
struct EmbeddedFirmwareEntry {
    const char* name;
    const uint8_t* data;
    size_t compressedSize;
    size_t rawSize;
    size_t blobIndex;
};
static constexpr size_t kEmbeddedFirmwareBlobCount = 0u;
static const EmbeddedFirmwareEntry kEmbeddedFirmwareTable[] = {{nullptr, nullptr, 0, 0, 0}};
#endif

namespace TurboAPU::Firmware {

namespace {

bool strEqual(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

struct BitReader {
    const uint8_t* src;
    size_t size;
    size_t pos;
    uint64_t buf;
    uint32_t bits;

    bool need(uint32_t n) {
        while (bits < n) {
            if (pos >= size) {
                return false;
            }
            buf |= static_cast<uint64_t>(src[pos++]) << bits;
            bits += 8u;
        }
        return true;
    }

    bool read(uint32_t n, uint32_t& out) {
        if (n == 0u) {
            out = 0u;
            return true;
        }
        if (!need(n)) {
            return false;
        }
        out = static_cast<uint32_t>(buf & ((1ULL << n) - 1ULL));
        buf >>= n;
        bits -= n;
        return true;
    }

    void alignByte() {
        const uint32_t drop = bits & 7u;
        buf >>= drop;
        bits -= drop;
    }

    bool readBytes(uint8_t* dst, size_t n) {
        alignByte();
        for (size_t i = 0; i < n; ++i) {
            uint32_t b = 0u;
            if (!read(8u, b)) {
                return false;
            }
            if (dst != nullptr) {
                dst[i] = static_cast<uint8_t>(b);
            }
        }
        return true;
    }
};

struct HuffTable {
    static constexpr uint32_t kMaxBits = 15u;
    uint16_t counts[kMaxBits + 1u];
    uint16_t symbols[288];
};

bool buildHuffTable(const uint8_t* lengths, uint32_t numSyms, HuffTable& table) {
    if (numSyms > 288u) {
        return false;
    }
    for (uint32_t i = 0; i <= HuffTable::kMaxBits; ++i) {
        table.counts[i] = 0u;
    }
    for (uint32_t i = 0; i < numSyms; ++i) {
        if (lengths[i] > HuffTable::kMaxBits) {
            return false;
        }
        ++table.counts[lengths[i]];
    }
    int32_t left = 1;
    for (uint32_t len = 1u; len <= HuffTable::kMaxBits; ++len) {
        left <<= 1;
        left -= static_cast<int32_t>(table.counts[len]);
        if (left < 0) {
            return false;
        }
    }
    uint16_t offsets[HuffTable::kMaxBits + 1u];
    offsets[1] = 0u;
    for (uint32_t len = 1u; len < HuffTable::kMaxBits; ++len) {
        offsets[len + 1u] = static_cast<uint16_t>(offsets[len] + table.counts[len]);
    }
    for (uint32_t sym = 0u; sym < numSyms; ++sym) {
        const uint8_t len = lengths[sym];
        if (len != 0u) {
            table.symbols[offsets[len]++] = static_cast<uint16_t>(sym);
        }
    }
    return true;
}

bool decodeSymbol(BitReader& br, const HuffTable& table, uint32_t& outSym) {
    uint32_t code = 0u;
    uint32_t first = 0u;
    uint32_t index = 0u;
    for (uint32_t len = 1u; len <= HuffTable::kMaxBits; ++len) {
        uint32_t bit = 0u;
        if (!br.read(1u, bit)) {
            return false;
        }
        code |= bit;
        const uint32_t count = table.counts[len];
        if (code < first + count) {
            outSym = table.symbols[index + (code - first)];
            return true;
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return false;
}

bool decodeCodes(BitReader& br,
                 const HuffTable& litLenTable,
                 const HuffTable& distTable,
                 uint8_t* dst,
                 size_t dstCap,
                 size_t& outPos) {
    static constexpr uint16_t kLenBase[29] = {
        3,  4,  5,  6,  7,  8,  9,  10, 11, 13, 15, 17, 19, 23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258,
    };
    static constexpr uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0,
    };
    static constexpr uint16_t kDistBase[30] = {
        1,    2,    3,    4,    5,    7,    9,    13,   17,   25,
        33,   49,   65,   97,   129,  193,  257,  385,  513,  769,
        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577,
    };
    static constexpr uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13,
    };

    for (;;) {
        uint32_t sym = 0u;
        if (!decodeSymbol(br, litLenTable, sym)) {
            return false;
        }
        if (sym < 256u) {
            if (outPos >= dstCap) {
                return false;
            }
            dst[outPos++] = static_cast<uint8_t>(sym);
        } else if (sym == 256u) {
            return true;
        } else {
            const uint32_t lenIdx = sym - 257u;
            if (lenIdx >= 29u) {
                return false;
            }
            uint32_t extra = 0u;
            if (!br.read(kLenExtra[lenIdx], extra)) {
                return false;
            }
            const size_t copyLen = static_cast<size_t>(kLenBase[lenIdx] + extra);

            uint32_t distSym = 0u;
            if (!decodeSymbol(br, distTable, distSym) || distSym >= 30u) {
                return false;
            }
            uint32_t distExtra = 0u;
            if (!br.read(kDistExtra[distSym], distExtra)) {
                return false;
            }
            const size_t dist = static_cast<size_t>(kDistBase[distSym] + distExtra);
            if (dist == 0u || dist > outPos || outPos + copyLen > dstCap) {
                return false;
            }
            for (size_t i = 0; i < copyLen; ++i) {
                dst[outPos] = dst[outPos - dist];
                ++outPos;
            }
        }
    }
}

bool inflateRawDeflate(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstCap, size_t& outLen) {
    BitReader br {src, srcLen, 0u, 0u, 0u};
    size_t outPos = 0u;
    uint32_t isLast = 0u;

    // Kept small (~1.6 KB total) for kernel stack safety.
    HuffTable litLenTable {};
    HuffTable distTable {};
    uint8_t lengths[320] {};

    do {
        uint32_t btype = 0u;
        if (!br.read(1u, isLast) || !br.read(2u, btype)) {
            return false;
        }
        if (btype == 0u) {
            uint8_t hdr[4] {};
            if (!br.readBytes(hdr, 4u)) {
                return false;
            }
            const uint16_t len = static_cast<uint16_t>(hdr[0] | (static_cast<uint16_t>(hdr[1]) << 8));
            const uint16_t nlen = static_cast<uint16_t>(hdr[2] | (static_cast<uint16_t>(hdr[3]) << 8));
            if ((len ^ 0xFFFFu) != nlen || outPos + len > dstCap) {
                return false;
            }
            if (!br.readBytes(dst + outPos, len)) {
                return false;
            }
            outPos += len;
        } else if (btype == 1u) {
            uint32_t sym = 0u;
            for (; sym <= 143u; ++sym) lengths[sym] = 8u;
            for (; sym <= 255u; ++sym) lengths[sym] = 9u;
            for (; sym <= 279u; ++sym) lengths[sym] = 7u;
            for (; sym <= 287u; ++sym) lengths[sym] = 8u;
            if (!buildHuffTable(lengths, 288u, litLenTable)) {
                return false;
            }
            for (sym = 0u; sym < 32u; ++sym) lengths[sym] = 5u;
            if (!buildHuffTable(lengths, 32u, distTable)) {
                return false;
            }
            if (!decodeCodes(br, litLenTable, distTable, dst, dstCap, outPos)) {
                return false;
            }
        } else if (btype == 2u) {
            static constexpr uint8_t kCodeLenOrder[19] = {
                16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15,
            };
            uint32_t hlitRaw = 0u;
            uint32_t hdistRaw = 0u;
            uint32_t hclenRaw = 0u;
            if (!br.read(5u, hlitRaw) || !br.read(5u, hdistRaw) || !br.read(4u, hclenRaw)) {
                return false;
            }
            const uint32_t nlen = hlitRaw + 257u;
            const uint32_t ndist = hdistRaw + 1u;
            const uint32_t ncode = hclenRaw + 4u;
            if (nlen > 286u || ndist > 30u || ncode > 19u) {
                return false;
            }
            for (uint32_t i = 0u; i < 19u; ++i) {
                lengths[i] = 0u;
            }
            for (uint32_t i = 0u; i < ncode; ++i) {
                uint32_t val = 0u;
                if (!br.read(3u, val)) {
                    return false;
                }
                lengths[kCodeLenOrder[i]] = static_cast<uint8_t>(val);
            }
            if (!buildHuffTable(lengths, 19u, litLenTable)) {
                return false;
            }
            uint32_t idx = 0u;
            const uint32_t total = nlen + ndist;
            while (idx < total) {
                uint32_t sym = 0u;
                if (!decodeSymbol(br, litLenTable, sym)) {
                    return false;
                }
                if (sym < 16u) {
                    lengths[idx++] = static_cast<uint8_t>(sym);
                } else {
                    uint8_t repeatVal = 0u;
                    uint32_t repeatCnt = 0u;
                    uint32_t extra = 0u;
                    if (sym == 16u) {
                        if (idx == 0u || !br.read(2u, extra)) {
                            return false;
                        }
                        repeatVal = lengths[idx - 1u];
                        repeatCnt = 3u + extra;
                    } else if (sym == 17u) {
                        if (!br.read(3u, extra)) {
                            return false;
                        }
                        repeatVal = 0u;
                        repeatCnt = 3u + extra;
                    } else if (sym == 18u) {
                        if (!br.read(7u, extra)) {
                            return false;
                        }
                        repeatVal = 0u;
                        repeatCnt = 11u + extra;
                    } else {
                        return false;
                    }
                    if (idx + repeatCnt > total) {
                        return false;
                    }
                    for (uint32_t r = 0u; r < repeatCnt; ++r) {
                        lengths[idx++] = repeatVal;
                    }
                }
            }
            if (!buildHuffTable(lengths, nlen, litLenTable) ||
                !buildHuffTable(lengths + nlen, ndist, distTable)) {
                return false;
            }
            if (!decodeCodes(br, litLenTable, distTable, dst, dstCap, outPos)) {
                return false;
            }
        } else {
            return false;
        }
    } while (isLast == 0u);

    outLen = outPos;
    return true;
}

uint8_t* allocBlob(size_t size) {
#ifdef KERNEL
    return static_cast<uint8_t*>(IOMalloc(size));
#else
    return static_cast<uint8_t*>(malloc(size));
#endif
}

void freeBlob(uint8_t* ptr, size_t size) {
#ifdef KERNEL
    IOFree(ptr, size);
#else
    (void)size;
    free(ptr);
#endif
}

uint8_t* gDecompressedCache[kEmbeddedFirmwareBlobCount > 0u ? kEmbeddedFirmwareBlobCount : 1u] {};

#ifdef KERNEL
IOLock* gCacheLock = nullptr;

void lockCache() {
    IOLock* lock = __atomic_load_n(&gCacheLock, __ATOMIC_ACQUIRE);
    if (lock == nullptr) {
        IOLock* created = IOLockAlloc();
        if (created == nullptr) {
            return;
        }
        IOLock* expected = nullptr;
        if (!__atomic_compare_exchange_n(&gCacheLock, &expected, created, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            IOLockFree(created);
            lock = expected;
        } else {
            lock = created;
        }
    }
    IOLockLock(lock);
}

void unlockCache() {
    IOLock* lock = __atomic_load_n(&gCacheLock, __ATOMIC_ACQUIRE);
    if (lock != nullptr) {
        IOLockUnlock(lock);
    }
}
#endif

const uint8_t* resolveEntry(const EmbeddedFirmwareEntry& entry, size_t& outSize) {
    if (entry.data == nullptr || entry.rawSize == 0u) {
        outSize = 0u;
        return nullptr;
    }
    if (entry.compressedSize == entry.rawSize) {
        outSize = entry.rawSize;
        return entry.data;
    }
    if (entry.blobIndex >= kEmbeddedFirmwareBlobCount) {
        outSize = 0u;
        return nullptr;
    }

    uint8_t* cached = __atomic_load_n(&gDecompressedCache[entry.blobIndex], __ATOMIC_ACQUIRE);
    if (cached != nullptr) {
        outSize = entry.rawSize;
        return cached;
    }

#ifdef KERNEL
    lockCache();
#endif
    cached = gDecompressedCache[entry.blobIndex];
    if (cached == nullptr) {
        uint8_t* buf = allocBlob(entry.rawSize);
        if (buf != nullptr) {
            size_t outLen = 0u;
            if (inflateRawDeflate(entry.data, entry.compressedSize, buf, entry.rawSize, outLen) &&
                outLen == entry.rawSize) {
                __atomic_store_n(&gDecompressedCache[entry.blobIndex], buf, __ATOMIC_RELEASE);
                cached = buf;
            } else {
                freeBlob(buf, entry.rawSize);
            }
        }
    }
#ifdef KERNEL
    unlockCache();
#endif

    if (cached == nullptr) {
        outSize = 0u;
        return nullptr;
    }
    outSize = entry.rawSize;
    return cached;
}

} // namespace

FirmwareSet FirmwareStore::requiredFirmware(const HardwareProfile& profile) {
    switch (profile.family) {
        case ApuFamily::Raven:
            return {"raven_gpu_info.bin", "raven_dmcu.bin"};
        case ApuFamily::Picasso:
            return {"picasso_gpu_info.bin", "raven_dmcu.bin"};
        case ApuFamily::Raven2:
            return {"raven2_gpu_info.bin", "raven_dmcu.bin"};
        case ApuFamily::Renoir:
        case ApuFamily::Lucienne:
            return {"renoir_gpu_info.bin", "renoir_dmcub.bin"};
        case ApuFamily::Cezanne:
        case ApuFamily::Barcelo:
            return {"renoir_gpu_info.bin", "green_sardine_dmcub.bin"};
        default:
            return {nullptr, nullptr};
    }
}

const char* FirmwareStore::firmwareNameForRole(const HardwareProfile& profile, FirmwareRole role) {
    switch (profile.family) {
        case ApuFamily::Raven:
            switch (role) {
                case FirmwareRole::GpuInfo: return "raven_gpu_info.bin";
                case FirmwareRole::Dmcu: return "raven_dmcu.bin";
                case FirmwareRole::Ce: return "raven_ce.bin";
                case FirmwareRole::Me: return "raven_me.bin";
                case FirmwareRole::Mec: return "raven_mec.bin";
                case FirmwareRole::Mec2: return "raven_mec2.bin";
                case FirmwareRole::Pfp: return "raven_pfp.bin";
                case FirmwareRole::Rlc: return "raven_rlc.bin";
                case FirmwareRole::Sdma: return "raven_sdma.bin";
                case FirmwareRole::Vcn: return "raven_vcn.bin";
                case FirmwareRole::Asd: return "raven_asd.bin";
                case FirmwareRole::Ta: return "raven_ta.bin";
                case FirmwareRole::Toc: return nullptr;
            }
            break;
        case ApuFamily::Picasso:
            switch (role) {
                case FirmwareRole::GpuInfo: return "picasso_gpu_info.bin";
                case FirmwareRole::Dmcu: return "raven_dmcu.bin";
                case FirmwareRole::Ce: return "picasso_ce.bin";
                case FirmwareRole::Me: return "picasso_me.bin";
                case FirmwareRole::Mec: return "picasso_mec.bin";
                case FirmwareRole::Mec2: return "picasso_mec2.bin";
                case FirmwareRole::Pfp: return "picasso_pfp.bin";
                case FirmwareRole::Rlc: return "picasso_rlc.bin";
                case FirmwareRole::Sdma: return "picasso_sdma.bin";
                case FirmwareRole::Vcn: return "picasso_vcn.bin";
                case FirmwareRole::Asd: return "picasso_asd.bin";
                case FirmwareRole::Ta: return "picasso_ta.bin";
                case FirmwareRole::Toc: return nullptr;
            }
            break;
        case ApuFamily::Raven2:
            switch (role) {
                case FirmwareRole::GpuInfo: return "raven2_gpu_info.bin";
                case FirmwareRole::Dmcu: return "raven_dmcu.bin";
                case FirmwareRole::Ce: return "raven2_ce.bin";
                case FirmwareRole::Me: return "raven2_me.bin";
                case FirmwareRole::Mec: return "raven2_mec.bin";
                case FirmwareRole::Mec2: return "raven2_mec2.bin";
                case FirmwareRole::Pfp: return "raven2_pfp.bin";
                case FirmwareRole::Rlc: return "raven2_rlc.bin";
                case FirmwareRole::Sdma: return "raven2_sdma.bin";
                case FirmwareRole::Vcn: return "raven2_vcn.bin";
                case FirmwareRole::Asd: return "raven2_asd.bin";
                case FirmwareRole::Ta: return "raven2_ta.bin";
                case FirmwareRole::Toc: return nullptr;
            }
            break;
        case ApuFamily::Renoir:
        case ApuFamily::Lucienne:
            switch (role) {
                case FirmwareRole::GpuInfo: return "renoir_gpu_info.bin";
                case FirmwareRole::Dmcu: return "renoir_dmcub.bin";
                case FirmwareRole::Ce: return "renoir_ce.bin";
                case FirmwareRole::Me: return "renoir_me.bin";
                case FirmwareRole::Mec: return "renoir_mec.bin";
                case FirmwareRole::Mec2: return "renoir_mec2.bin";
                case FirmwareRole::Pfp: return "renoir_pfp.bin";
                case FirmwareRole::Rlc: return "renoir_rlc.bin";
                case FirmwareRole::Sdma: return "renoir_sdma.bin";
                case FirmwareRole::Vcn: return "renoir_vcn.bin";
                case FirmwareRole::Asd: return "renoir_asd.bin";
                case FirmwareRole::Ta: return "renoir_ta.bin";
                case FirmwareRole::Toc: return nullptr;
            }
            break;
        case ApuFamily::Cezanne:
        case ApuFamily::Barcelo:
            switch (role) {
                case FirmwareRole::GpuInfo: return "renoir_gpu_info.bin";
                case FirmwareRole::Dmcu: return "green_sardine_dmcub.bin";
                case FirmwareRole::Ce: return "green_sardine_ce.bin";
                case FirmwareRole::Me: return "green_sardine_me.bin";
                case FirmwareRole::Mec: return "green_sardine_mec.bin";
                case FirmwareRole::Mec2: return "green_sardine_mec2.bin";
                case FirmwareRole::Pfp: return "green_sardine_pfp.bin";
                case FirmwareRole::Rlc: return "green_sardine_rlc.bin";
                case FirmwareRole::Sdma: return "green_sardine_sdma.bin";
                case FirmwareRole::Vcn: return "green_sardine_vcn.bin";
                case FirmwareRole::Asd: return "green_sardine_asd.bin";
                case FirmwareRole::Ta: return "green_sardine_ta.bin";
                case FirmwareRole::Toc: return nullptr;
            }
            break;
        default:
            break;
    }
    return nullptr;
}

const uint8_t* FirmwareStore::getFirmwareForRole(const HardwareProfile& profile, FirmwareRole role, size_t& outSize) {
    const char* fwName = firmwareNameForRole(profile, role);
    if (fwName == nullptr) {
        outSize = 0;
        return nullptr;
    }
    return findEmbedded(fwName, outSize);
}

const uint8_t* FirmwareStore::findEmbedded(const char* name, size_t& outSize) {
    outSize = 0;
    for (size_t i = 0; kEmbeddedFirmwareTable[i].name != nullptr; ++i) {
        if (strEqual(kEmbeddedFirmwareTable[i].name, name)) {
            return resolveEntry(kEmbeddedFirmwareTable[i], outSize);
        }
    }
    return nullptr;
}

size_t FirmwareStore::preloadForProfile(const HardwareProfile& profile) {
    static constexpr FirmwareRole kAllRoles[] = {
        FirmwareRole::GpuInfo, FirmwareRole::Dmcu, FirmwareRole::Ce,   FirmwareRole::Me,
        FirmwareRole::Mec,     FirmwareRole::Mec2, FirmwareRole::Pfp,  FirmwareRole::Rlc,
        FirmwareRole::Sdma,    FirmwareRole::Vcn,  FirmwareRole::Asd,  FirmwareRole::Ta,
    };
    size_t loaded = 0u;
    for (size_t i = 0; i < sizeof(kAllRoles) / sizeof(kAllRoles[0]); ++i) {
        size_t sz = 0u;
        if (getFirmwareForRole(profile, kAllRoles[i], sz) != nullptr && sz > 0u) {
            ++loaded;
        }
    }
    return loaded;
}

size_t FirmwareStore::embeddedCount() {
    size_t count = 0;
    while (kEmbeddedFirmwareTable[count].name != nullptr) {
        ++count;
    }
    return count;
}

} // namespace TurboAPU::Firmware
