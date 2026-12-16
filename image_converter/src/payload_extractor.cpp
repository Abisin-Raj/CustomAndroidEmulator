#include "image_converter/payload_extractor.h"

#include <bzlib.h>
#include <lzma.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>

namespace {

uint64_t readBE64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | p[i];
    }
    return v;
}

uint32_t readBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

bool readVarint(const uint8_t* buf, size_t len, size_t& pos, uint64_t& valOut) {
    valOut = 0;
    int shift = 0;
    while (pos < len && shift < 64) {
        const uint8_t b = buf[pos++];
        valOut |= static_cast<uint64_t>(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0) return true;
        shift += 7;
    }
    return false;
}

bool skipWireField(const uint8_t* buf, size_t len, size_t& pos, uint8_t wireType) {
    uint64_t tmp = 0;
    switch (wireType) {
        case 0: return readVarint(buf, len, pos, tmp);
        case 1: if (pos + 8 > len) return false; pos += 8; return true;
        case 2: {
            if (!readVarint(buf, len, pos, tmp) || pos + tmp > len) return false;
            pos += static_cast<size_t>(tmp);
            return true;
        }
        case 5: if (pos + 4 > len) return false; pos += 4; return true;
        default: return false;
    }
}

struct Extent {
    uint64_t startBlock = 0;
    uint64_t numBlocks = 0;
};

struct InstallOp {
    uint64_t type = 0; // 0=REPLACE, 1=REPLACE_BZ, 6=ZERO, 8=REPLACE_XZ
    uint64_t dataOffset = 0;
    uint64_t dataLength = 0;
    std::vector<Extent> dstExtents;
};

struct PartitionSpec {
    std::string name;
    std::vector<InstallOp> ops;
};

Extent parseExtent(const uint8_t* buf, size_t len) {
    Extent ext;
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!readVarint(buf, len, pos, tag)) break;
        const uint32_t field = static_cast<uint32_t>(tag >> 3);
        const uint8_t wire = static_cast<uint8_t>(tag & 7);
        if (field == 1 && wire == 0) readVarint(buf, len, pos, ext.startBlock);
        else if (field == 2 && wire == 0) readVarint(buf, len, pos, ext.numBlocks);
        else if (!skipWireField(buf, len, pos, wire)) break;
    }
    return ext;
}

InstallOp parseInstallOp(const uint8_t* buf, size_t len) {
    InstallOp op;
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!readVarint(buf, len, pos, tag)) break;
        const uint32_t field = static_cast<uint32_t>(tag >> 3);
        const uint8_t wire = static_cast<uint8_t>(tag & 7);
        if (field == 1 && wire == 0) readVarint(buf, len, pos, op.type);
        else if (field == 2 && wire == 0) readVarint(buf, len, pos, op.dataOffset);
        else if (field == 3 && wire == 0) readVarint(buf, len, pos, op.dataLength);
        else if (field == 6 && wire == 2) {
            uint64_t subLen = 0;
            if (!readVarint(buf, len, pos, subLen) || pos + subLen > len) break;
            op.dstExtents.push_back(parseExtent(buf + pos, static_cast<size_t>(subLen)));
            pos += static_cast<size_t>(subLen);
        } else if (!skipWireField(buf, len, pos, wire)) {
            break;
        }
    }
    return op;
}

PartitionSpec parsePartitionUpdate(const uint8_t* buf, size_t len) {
    PartitionSpec spec;
    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!readVarint(buf, len, pos, tag)) break;
        const uint32_t field = static_cast<uint32_t>(tag >> 3);
        const uint8_t wire = static_cast<uint8_t>(tag & 7);
        if (field == 1 && wire == 2) {
            uint64_t slen = 0;
            if (!readVarint(buf, len, pos, slen) || pos + slen > len) break;
            spec.name.assign(reinterpret_cast<const char*>(buf + pos), static_cast<size_t>(slen));
            pos += static_cast<size_t>(slen);
        } else if (field == 8 && wire == 2) {
            uint64_t olen = 0;
            if (!readVarint(buf, len, pos, olen) || pos + olen > len) break;
            spec.ops.push_back(parseInstallOp(buf + pos, static_cast<size_t>(olen)));
            pos += static_cast<size_t>(olen);
        } else if (!skipWireField(buf, len, pos, wire)) {
            break;
        }
    }
    return spec;
}

bool decompressBzip2(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, size_t expectedHint) {
    out.resize(std::max<size_t>(expectedHint, 65536));
    unsigned int destLen = static_cast<unsigned int>(out.size());
    while (true) {
        const int rc = BZ2_bzBuffToBuffDecompress(
            reinterpret_cast<char*>(out.data()), &destLen,
            const_cast<char*>(reinterpret_cast<const char*>(in.data())),
            static_cast<unsigned int>(in.size()), 0, 0);
        if (rc == BZ_OK) {
            out.resize(destLen);
            return true;
        }
        if (rc == BZ_OUTBUFF_FULL && out.size() < 64 * 1024 * 1024) {
            out.resize(out.size() * 2);
            destLen = static_cast<unsigned int>(out.size());
            continue;
        }
        return false;
    }
}

bool decompressXz(const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
    lzma_stream strm = LZMA_STREAM_INIT;
    if (lzma_stream_decoder(&strm, UINT64_MAX, 0) != LZMA_OK) {
        return false;
    }
    strm.next_in = in.data();
    strm.avail_in = in.size();
    uint8_t chunk[65536];
    lzma_ret ret = LZMA_OK;
    do {
        strm.next_out = chunk;
        strm.avail_out = sizeof(chunk);
        ret = lzma_code(&strm, LZMA_FINISH);
        const size_t have = sizeof(chunk) - strm.avail_out;
        out.insert(out.end(), chunk, chunk + have);
    } while (ret == LZMA_OK);
    lzma_end(&strm);
    return ret == LZMA_STREAM_END;
}

} // namespace

PayloadExtractor::Result PayloadExtractor::extract(
    const std::filesystem::path& payloadBinPath,
    const std::filesystem::path& outputDir,
    const std::vector<std::string>& targetPartitions,
    const std::function<void(const std::string&, float)>& progressCb) {
    Result res;
    std::ifstream in(payloadBinPath, std::ios::binary);
    if (!in) {
        res.error = "Cannot open payload.bin: " + payloadBinPath.string();
        return res;
    }

    uint8_t hdr[24] = {};
    in.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
    if (in.gcount() != sizeof(hdr) || std::memcmp(hdr, "CrAU", 4) != 0) {
        res.error = "Invalid payload.bin CrAU magic.";
        return res;
    }

    const uint64_t version = readBE64(hdr + 4);
    const uint64_t manifestSize = readBE64(hdr + 12);
    uint32_t metadataSigSize = 0;
    uint64_t dataOffsetBase = 20 + manifestSize;
    if (version >= 2) {
        metadataSigSize = readBE32(hdr + 20);
        dataOffsetBase = 24 + manifestSize + metadataSigSize;
    } else {
        in.seekg(20, std::ios::beg);
    }

    if (manifestSize == 0 || manifestSize > 100 * 1024 * 1024) {
        res.error = "Invalid payload.bin manifest size.";
        return res;
    }

    std::vector<uint8_t> manifest(static_cast<size_t>(manifestSize));
    in.read(reinterpret_cast<char*>(manifest.data()), static_cast<std::streamsize>(manifestSize));
    if (static_cast<uint64_t>(in.gcount()) != manifestSize) {
        res.error = "Failed to read complete payload.bin manifest.";
        return res;
    }

    uint64_t blockSize = 4096;
    std::vector<PartitionSpec> partitions;
    size_t pos = 0;
    while (pos < manifest.size()) {
        uint64_t tag = 0;
        if (!readVarint(manifest.data(), manifest.size(), pos, tag)) break;
        const uint32_t field = static_cast<uint32_t>(tag >> 3);
        const uint8_t wire = static_cast<uint8_t>(tag & 7);
        if (field == 3 && wire == 0) {
            readVarint(manifest.data(), manifest.size(), pos, blockSize);
        } else if (field == 13 && wire == 2) {
            uint64_t plen = 0;
            if (!readVarint(manifest.data(), manifest.size(), pos, plen) || pos + plen > manifest.size()) break;
            partitions.push_back(parsePartitionUpdate(manifest.data() + pos, static_cast<size_t>(plen)));
            pos += static_cast<size_t>(plen);
        } else if (!skipWireField(manifest.data(), manifest.size(), pos, wire)) {
            break;
        }
    }

    std::filesystem::create_directories(outputDir);
    for (size_t i = 0; i < partitions.size(); ++i) {
        const auto& part = partitions[i];
        if (part.name.empty() || part.ops.empty()) continue;
        if (!targetPartitions.empty() &&
            std::find(targetPartitions.begin(), targetPartitions.end(), part.name) == targetPartitions.end()) {
            continue;
        }

        const std::filesystem::path outPath = outputDir / (part.name + ".img");
        if (progressCb) {
            progressCb("Extracting payload partition " + part.name + ".img...",
                       static_cast<float>(i) / static_cast<float>(std::max<size_t>(1, partitions.size())));
        }

        std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            res.error = "Failed to create output partition: " + outPath.string();
            return res;
        }

        for (const auto& op : part.ops) {
            std::vector<uint8_t> rawData;
            if (op.type == 6) {
                uint64_t totalBlocks = 0;
                for (const auto& ext : op.dstExtents) totalBlocks += ext.numBlocks;
                rawData.assign(static_cast<size_t>(totalBlocks * blockSize), 0);
            } else {
                std::vector<uint8_t> blob(static_cast<size_t>(op.dataLength));
                in.seekg(static_cast<std::streamoff>(dataOffsetBase + op.dataOffset), std::ios::beg);
                if (!blob.empty()) {
                    in.read(reinterpret_cast<char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
                }
                if (op.type == 0) {
                    rawData = std::move(blob);
                } else if (op.type == 1) {
                    uint64_t totalBlocks = 0;
                    for (const auto& ext : op.dstExtents) totalBlocks += ext.numBlocks;
                    if (!decompressBzip2(blob, rawData, static_cast<size_t>(totalBlocks * blockSize))) {
                        res.error = "bzip2 decompression failed in partition " + part.name;
                        return res;
                    }
                } else if (op.type == 8) {
                    if (!decompressXz(blob, rawData)) {
                        res.error = "xz decompression failed in partition " + part.name;
                        return res;
                    }
                } else {
                    res.error = "Unsupported delta/compression InstallOperation type " +
                                std::to_string(op.type) + " in partition " + part.name;
                    return res;
                }
            }

            size_t dataPos = 0;
            for (const auto& ext : op.dstExtents) {
                const uint64_t writeLen = ext.numBlocks * blockSize;
                out.seekp(static_cast<std::streamoff>(ext.startBlock * blockSize), std::ios::beg);
                const size_t avail = dataPos < rawData.size()
                    ? std::min<size_t>(static_cast<size_t>(writeLen), rawData.size() - dataPos)
                    : 0;
                if (avail > 0) {
                    out.write(reinterpret_cast<const char*>(rawData.data() + dataPos),
                              static_cast<std::streamsize>(avail));
                    dataPos += avail;
                }
                if (avail < writeLen) {
                    std::vector<char> pad(static_cast<size_t>(writeLen - avail), 0);
                    out.write(pad.data(), static_cast<std::streamsize>(pad.size()));
                }
            }
        }
        res.extractedPartitions.push_back(outPath.filename().string());
    }

    res.success = !res.extractedPartitions.empty();
    if (!res.success && res.error.empty()) {
        res.error = "No matching partitions were extracted from payload.bin.";
    }
    return res;
}
