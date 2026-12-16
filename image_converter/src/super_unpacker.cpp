#include "image_converter/super_unpacker.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>

namespace {

constexpr uint32_t kSparseMagic = 0xED26FF3Au;
constexpr uint16_t kChunkRaw = 0xCAC1u;
constexpr uint16_t kChunkFill = 0xCAC2u;
constexpr uint16_t kChunkDontCare = 0xCAC3u;
constexpr uint16_t kChunkCrc32 = 0xCAC4u;

constexpr uint32_t kLpGeometryMagic = 0x616c4467u;
constexpr uint32_t kLpMetadataHeaderMagic = 0x414C5030u;
constexpr uint64_t kSectorSize = 512;

#pragma pack(push, 1)
struct SparseHeader {
    uint32_t magic;
    uint16_t majorVersion;
    uint16_t minorVersion;
    uint16_t fileHdrSz;
    uint16_t chunkHdrSz;
    uint32_t blkSz;
    uint32_t totalBlks;
    uint32_t totalChunks;
    uint32_t imageChecksum;
};

struct ChunkHeader {
    uint16_t chunkType;
    uint16_t reserved1;
    uint32_t chunkSz;
    uint32_t totalSz;
};

struct LpMetadataGeometry {
    uint32_t magic;
    uint32_t structSize;
    uint8_t checksum[32];
    uint32_t metadataMaxSize;
    uint32_t metadataSlotCount;
    uint32_t logicalBlockSize;
};

struct LpMetadataTableDescriptor {
    uint32_t offset;
    uint32_t numEntries;
    uint32_t entrySize;
};

struct LpMetadataHeader {
    uint32_t magic;
    uint16_t majorVersion;
    uint16_t minorVersion;
    uint32_t headerSize;
    uint8_t headerChecksum[32];
    uint32_t tablesSize;
    uint8_t tablesChecksum[32];
    LpMetadataTableDescriptor partitions;
    LpMetadataTableDescriptor extents;
    LpMetadataTableDescriptor groups;
    LpMetadataTableDescriptor blockDevices;
};

struct LpMetadataPartition {
    char name[36];
    uint32_t attributes;
    uint32_t firstExtentIndex;
    uint32_t numExtents;
    uint32_t groupIndex;
};

struct LpMetadataExtent {
    uint64_t numSectors;
    uint32_t targetType;
    uint64_t targetData;
    uint32_t targetSource;
};
#pragma pack(pop)

std::string stripSlotSuffix(std::string name) {
    if (name.size() > 2 &&
        (name.compare(name.size() - 2, 2, "_a") == 0 ||
         name.compare(name.size() - 2, 2, "_b") == 0)) {
        name.resize(name.size() - 2);
    }
    return name;
}

} // namespace

bool SuperUnpacker::isSparseImage(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    uint32_t magic = 0;
    in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    return in.gcount() == sizeof(magic) && magic == kSparseMagic;
}

bool SuperUnpacker::unsparseToRaw(const std::filesystem::path& sparsePath,
                                  const std::filesystem::path& rawOutPath,
                                  std::string* errorOut) {
    std::ifstream in(sparsePath, std::ios::binary);
    if (!in) {
        if (errorOut) *errorOut = "Cannot open sparse image: " + sparsePath.string();
        return false;
    }

    SparseHeader hdr{};
    in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (in.gcount() != sizeof(hdr) || hdr.magic != kSparseMagic || hdr.blkSz == 0) {
        if (errorOut) *errorOut = "Invalid Android sparse header.";
        return false;
    }

    if (hdr.fileHdrSz > sizeof(SparseHeader)) {
        in.seekg(hdr.fileHdrSz, std::ios::beg);
    }

    std::ofstream out(rawOutPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (errorOut) *errorOut = "Cannot open raw output image: " + rawOutPath.string();
        return false;
    }

    std::vector<char> ioBuf(1024 * 1024);
    std::vector<char> zeroBlk(hdr.blkSz, 0);

    for (uint32_t c = 0; c < hdr.totalChunks; ++c) {
        ChunkHeader ch{};
        in.read(reinterpret_cast<char*>(&ch), sizeof(ch));
        if (in.gcount() != sizeof(ch)) {
            if (errorOut) *errorOut = "Truncated sparse chunk header.";
            return false;
        }
        if (hdr.chunkHdrSz > sizeof(ChunkHeader)) {
            in.seekg(hdr.chunkHdrSz - sizeof(ChunkHeader), std::ios::cur);
        }

        const uint64_t outBytes = static_cast<uint64_t>(ch.chunkSz) * hdr.blkSz;
        if (ch.chunkType == kChunkRaw) {
            uint64_t remaining = outBytes;
            while (remaining > 0) {
                const size_t want = static_cast<size_t>(std::min<uint64_t>(remaining, ioBuf.size()));
                in.read(ioBuf.data(), static_cast<std::streamsize>(want));
                if (static_cast<size_t>(in.gcount()) != want) {
                    if (errorOut) *errorOut = "Truncated raw sparse chunk payload.";
                    return false;
                }
                out.write(ioBuf.data(), static_cast<std::streamsize>(want));
                remaining -= want;
            }
        } else if (ch.chunkType == kChunkFill) {
            uint32_t fillVal = 0;
            in.read(reinterpret_cast<char*>(&fillVal), sizeof(fillVal));
            std::vector<char> fillBlk(hdr.blkSz);
            for (size_t i = 0; i + 4 <= fillBlk.size(); i += 4) {
                std::memcpy(fillBlk.data() + i, &fillVal, 4);
            }
            for (uint32_t b = 0; b < ch.chunkSz; ++b) {
                out.write(fillBlk.data(), static_cast<std::streamsize>(fillBlk.size()));
            }
        } else if (ch.chunkType == kChunkDontCare) {
            for (uint32_t b = 0; b < ch.chunkSz; ++b) {
                out.write(zeroBlk.data(), static_cast<std::streamsize>(zeroBlk.size()));
            }
        } else if (ch.chunkType == kChunkCrc32) {
            uint32_t crc = 0;
            in.read(reinterpret_cast<char*>(&crc), sizeof(crc));
        } else {
            if (errorOut) *errorOut = "Unknown sparse chunk type.";
            return false;
        }
        if (!out) {
            if (errorOut) *errorOut = "Write error while unsparsing image.";
            return false;
        }
    }

    return true;
}

SuperUnpacker::Result SuperUnpacker::unpack(
    const std::filesystem::path& superImagePath,
    const std::filesystem::path& outputDir,
    const std::function<void(const std::string&, float)>& progressCb) {
    Result res;
    std::filesystem::path rawSuperPath = superImagePath;
    std::filesystem::path tempUnsparsed;

    if (isSparseImage(superImagePath)) {
        if (progressCb) progressCb("Unsparsing super.img...", 0.05f);
        tempUnsparsed = outputDir / "_super_raw.tmp.img";
        std::string err;
        if (!unsparseToRaw(superImagePath, tempUnsparsed, &err)) {
            res.error = err;
            return res;
        }
        rawSuperPath = tempUnsparsed;
    }

    std::ifstream in(rawSuperPath, std::ios::binary);
    if (!in) {
        res.error = "Failed to open super image: " + rawSuperPath.string();
        if (!tempUnsparsed.empty()) std::filesystem::remove(tempUnsparsed);
        return res;
    }

    // LP geometry starts at 4096 bytes (primary)
    LpMetadataGeometry geom{};
    in.seekg(4096, std::ios::beg);
    in.read(reinterpret_cast<char*>(&geom), sizeof(geom));
    if (in.gcount() != sizeof(geom) || geom.magic != kLpGeometryMagic) {
        res.error = "Valid LP geometry magic not found at offset 4096.";
        if (!tempUnsparsed.empty()) std::filesystem::remove(tempUnsparsed);
        return res;
    }

    // Primary LP metadata header follows geometry block (4096 + 4096 = 8192 or 4096 + 8192)
    LpMetadataHeader hdr{};
    uint64_t metadataOffset = 8192;
    in.seekg(static_cast<std::streamoff>(metadataOffset), std::ios::beg);
    in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (in.gcount() != sizeof(hdr) || hdr.magic != kLpMetadataHeaderMagic) {
        metadataOffset = 12288;
        in.seekg(static_cast<std::streamoff>(metadataOffset), std::ios::beg);
        in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    }
    if (hdr.magic != kLpMetadataHeaderMagic) {
        res.error = "Valid LP metadata header not found in super image.";
        if (!tempUnsparsed.empty()) std::filesystem::remove(tempUnsparsed);
        return res;
    }

    const uint64_t tablesBase = metadataOffset + hdr.headerSize;
    std::vector<LpMetadataPartition> partitions(hdr.partitions.numEntries);
    for (uint32_t i = 0; i < hdr.partitions.numEntries; ++i) {
        in.seekg(static_cast<std::streamoff>(tablesBase + hdr.partitions.offset + i * hdr.partitions.entrySize), std::ios::beg);
        in.read(reinterpret_cast<char*>(&partitions[i]), sizeof(LpMetadataPartition));
    }

    std::vector<LpMetadataExtent> extents(hdr.extents.numEntries);
    for (uint32_t i = 0; i < hdr.extents.numEntries; ++i) {
        in.seekg(static_cast<std::streamoff>(tablesBase + hdr.extents.offset + i * hdr.extents.entrySize), std::ios::beg);
        in.read(reinterpret_cast<char*>(&extents[i]), sizeof(LpMetadataExtent));
    }

    std::filesystem::create_directories(outputDir);
    std::vector<char> copyBuf(1024 * 1024);

    for (size_t idx = 0; idx < partitions.size(); ++idx) {
        const auto& p = partitions[idx];
        if (p.numExtents == 0) continue;
        std::string rawName(p.name, strnlen(p.name, sizeof(p.name)));
        const std::string outName = stripSlotSuffix(rawName);
        if (outName.empty()) continue;

        const std::filesystem::path outImg = outputDir / (outName + ".img");
        if (std::filesystem::exists(outImg)) {
            res.extractedPartitions.push_back(outImg.filename().string());
            continue;
        }

        if (progressCb) {
            progressCb("Extracting " + outName + ".img...",
                       0.15f + 0.85f * (static_cast<float>(idx) / static_cast<float>(std::max<size_t>(1, partitions.size()))));
        }

        std::ofstream out(outImg, std::ios::binary | std::ios::trunc);
        if (!out) {
            res.error = "Failed to create extracted partition file: " + outImg.string();
            if (!tempUnsparsed.empty()) std::filesystem::remove(tempUnsparsed);
            return res;
        }

        for (uint32_t ei = 0; ei < p.numExtents; ++ei) {
            const uint32_t extIdx = p.firstExtentIndex + ei;
            if (extIdx >= extents.size()) break;
            const auto& ext = extents[extIdx];
            const uint64_t byteLen = ext.numSectors * kSectorSize;
            if (ext.targetType == 0) {
                in.seekg(static_cast<std::streamoff>(ext.targetData * kSectorSize), std::ios::beg);
                uint64_t rem = byteLen;
                while (rem > 0) {
                    const size_t chunk = static_cast<size_t>(std::min<uint64_t>(rem, copyBuf.size()));
                    in.read(copyBuf.data(), static_cast<std::streamsize>(chunk));
                    const size_t got = static_cast<size_t>(in.gcount());
                    if (got == 0) break;
                    out.write(copyBuf.data(), static_cast<std::streamsize>(got));
                    rem -= got;
                }
            } else {
                // Zero extent
                std::fill(copyBuf.begin(), copyBuf.end(), 0);
                uint64_t rem = byteLen;
                while (rem > 0) {
                    const size_t chunk = static_cast<size_t>(std::min<uint64_t>(rem, copyBuf.size()));
                    out.write(copyBuf.data(), static_cast<std::streamsize>(chunk));
                    rem -= chunk;
                }
            }
        }
        res.extractedPartitions.push_back(outImg.filename().string());
    }

    if (!tempUnsparsed.empty()) {
        std::error_code ec;
        std::filesystem::remove(tempUnsparsed, ec);
    }

    res.success = !res.extractedPartitions.empty();
    if (!res.success && res.error.empty()) {
        res.error = "No non-empty partitions found in super image.";
    }
    return res;
}
