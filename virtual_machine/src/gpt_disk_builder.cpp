#include "virtual_machine/gpt_disk_builder.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>

namespace {

constexpr uint64_t kSectorBytes = 512;
constexpr uint64_t kAlignSectors = 2048; // 1 MiB alignment
constexpr uint32_t kNumGptEntries = 128;
constexpr uint32_t kGptEntrySize = 128;

uint32_t crc32Ieee(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

uint64_t alignUp(uint64_t val, uint64_t align) {
    return ((val + align - 1) / align) * align;
}

std::array<uint8_t, 16> makeGuid(uint32_t seed) {
    std::array<uint8_t, 16> g{};
    // Linux filesystem data GUID base: 0FC63DAF-8483-4772-8E79-3D69D8477DE4
    static const uint8_t kLinuxFsGuid[16] = {
        0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
        0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4
    };
    std::memcpy(g.data(), kLinuxFsGuid, 16);
    if (seed != 0) {
        g[0] ^= static_cast<uint8_t>(seed & 0xFF);
        g[1] ^= static_cast<uint8_t>((seed >> 8) & 0xFF);
        g[2] ^= static_cast<uint8_t>((seed >> 16) & 0xFF);
    }
    return g;
}

} // namespace

bool GptDiskBuilder::buildRawGptDisk(const std::filesystem::path& outputRawPath,
                                     const std::vector<PartitionSpec>& partitions,
                                     std::string* errorOut) {
    if (partitions.empty() || partitions.size() > kNumGptEntries) {
        if (errorOut) *errorOut = "Invalid partition count for GPT image.";
        return false;
    }

    struct ResolvedPart {
        std::string name;
        std::filesystem::path src;
        uint64_t fileBytes = 0;
        uint64_t startLba = 0;
        uint64_t endLba = 0;
    };

    std::vector<ResolvedPart> resolved;
    uint64_t nextLba = kAlignSectors; // Start first partition at 1 MiB

    for (const auto& spec : partitions) {
        ResolvedPart rp;
        rp.name = spec.name;
        rp.src = spec.sourceImage;
        if (!spec.sourceImage.empty()) {
            if (!std::filesystem::exists(spec.sourceImage)) {
                if (errorOut) *errorOut = "Source partition image missing: " + spec.sourceImage.string();
                return false;
            }
            rp.fileBytes = std::filesystem::file_size(spec.sourceImage);
        }
        const uint64_t minBytes = spec.minSizeMb * 1024ULL * 1024ULL;
        const uint64_t partBytes = std::max(rp.fileBytes, minBytes);
        const uint64_t sectors = alignUp(std::max<uint64_t>(partBytes, kSectorBytes), kSectorBytes) / kSectorBytes;
        const uint64_t alignedSectors = alignUp(sectors, kAlignSectors);
        rp.startLba = nextLba;
        rp.endLba = nextLba + alignedSectors - 1;
        nextLba += alignedSectors;
        resolved.push_back(std::move(rp));
    }

    const uint64_t backupEntriesLba = nextLba;
    const uint64_t entriesSectors = (kNumGptEntries * kGptEntrySize) / kSectorBytes; // 32 sectors
    const uint64_t backupHeaderLba = backupEntriesLba + entriesSectors;
    const uint64_t totalSectors = backupHeaderLba + 1;

    std::filesystem::create_directories(outputRawPath.parent_path());
    std::ofstream out(outputRawPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (errorOut) *errorOut = "Failed to open GPT output file: " + outputRawPath.string();
        return false;
    }

    // 1. Pre-size file cleanly via sparse seek + final byte write
    out.seekp(static_cast<std::streamoff>(totalSectors * kSectorBytes - 1), std::ios::beg);
    char zero = 0;
    out.write(&zero, 1);
    if (!out) {
        if (errorOut) *errorOut = "Failed to pre-allocate GPT raw image.";
        return false;
    }

    // 2. Protective MBR at LBA 0
    uint8_t mbr[512] = {};
    mbr[446 + 4] = 0xEE; // GPT protective partition type
    const uint32_t mbrStart = 1;
    const uint32_t mbrSize = static_cast<uint32_t>(std::min<uint64_t>(totalSectors - 1, 0xFFFFFFFFULL));
    std::memcpy(mbr + 446 + 8, &mbrStart, 4);
    std::memcpy(mbr + 446 + 12, &mbrSize, 4);
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    out.seekp(0, std::ios::beg);
    out.write(reinterpret_cast<const char*>(mbr), sizeof(mbr));

    // 3. GPT Partition Entry Array
    std::vector<uint8_t> entriesBuf(kNumGptEntries * kGptEntrySize, 0);
    const auto typeGuid = makeGuid(0);
    for (size_t i = 0; i < resolved.size(); ++i) {
        uint8_t* ent = entriesBuf.data() + i * kGptEntrySize;
        const auto partGuid = makeGuid(static_cast<uint32_t>(i + 1));
        std::memcpy(ent + 0, typeGuid.data(), 16);
        std::memcpy(ent + 16, partGuid.data(), 16);
        std::memcpy(ent + 32, &resolved[i].startLba, 8);
        std::memcpy(ent + 40, &resolved[i].endLba, 8);
        for (size_t c = 0; c < resolved[i].name.size() && c < 35; ++c) {
            ent[56 + c * 2] = static_cast<uint8_t>(resolved[i].name[c]);
            ent[56 + c * 2 + 1] = 0;
        }
    }
    const uint32_t entriesCrc = crc32Ieee(entriesBuf.data(), entriesBuf.size());

    auto writeGptHeader = [&](uint64_t myLba, uint64_t altLba, uint64_t entriesStartLba) {
        uint8_t hdr[512] = {};
        std::memcpy(hdr + 0, "EFI PART", 8);
        const uint32_t rev = 0x00010000u;
        const uint32_t hdrSz = 92u;
        const uint64_t firstUsable = 34u;
        const uint64_t lastUsable = backupEntriesLba - 1;
        const auto diskGuid = makeGuid(0xABCDu);
        std::memcpy(hdr + 8, &rev, 4);
        std::memcpy(hdr + 12, &hdrSz, 4);
        std::memcpy(hdr + 24, &myLba, 8);
        std::memcpy(hdr + 32, &altLba, 8);
        std::memcpy(hdr + 40, &firstUsable, 8);
        std::memcpy(hdr + 48, &lastUsable, 8);
        std::memcpy(hdr + 56, diskGuid.data(), 16);
        std::memcpy(hdr + 72, &entriesStartLba, 8);
        std::memcpy(hdr + 80, &kNumGptEntries, 4);
        std::memcpy(hdr + 84, &kGptEntrySize, 4);
        std::memcpy(hdr + 88, &entriesCrc, 4);
        const uint32_t hdrCrc = crc32Ieee(hdr, hdrSz);
        std::memcpy(hdr + 16, &hdrCrc, 4);
        out.seekp(static_cast<std::streamoff>(myLba * kSectorBytes), std::ios::beg);
        out.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    };

    // Primary GPT header & entries
    writeGptHeader(1, backupHeaderLba, 2);
    out.seekp(static_cast<std::streamoff>(2 * kSectorBytes), std::ios::beg);
    out.write(reinterpret_cast<const char*>(entriesBuf.data()),
              static_cast<std::streamsize>(entriesBuf.size()));

    // Backup GPT entries & header
    out.seekp(static_cast<std::streamoff>(backupEntriesLba * kSectorBytes), std::ios::beg);
    out.write(reinterpret_cast<const char*>(entriesBuf.data()),
              static_cast<std::streamsize>(entriesBuf.size()));
    writeGptHeader(backupHeaderLba, 1, backupEntriesLba);

    // 4. Copy partition image payloads
    std::vector<char> copyBuf(1024 * 1024);
    for (const auto& rp : resolved) {
        if (rp.src.empty() || rp.fileBytes == 0) continue;
        std::ifstream pin(rp.src, std::ios::binary);
        if (!pin) {
            if (errorOut) *errorOut = "Failed to open partition payload: " + rp.src.string();
            return false;
        }
        out.seekp(static_cast<std::streamoff>(rp.startLba * kSectorBytes), std::ios::beg);
        uint64_t rem = rp.fileBytes;
        while (rem > 0) {
            const size_t want = static_cast<size_t>(std::min<uint64_t>(rem, copyBuf.size()));
            pin.read(copyBuf.data(), static_cast<std::streamsize>(want));
            const size_t got = static_cast<size_t>(pin.gcount());
            if (got == 0) break;
            out.write(copyBuf.data(), static_cast<std::streamsize>(got));
            rem -= got;
        }
    }

    return static_cast<bool>(out);
}

bool GptDiskBuilder::createQcow2Overlay(const std::filesystem::path& baseRawPath,
                                        const std::filesystem::path& overlayQcow2Path,
                                        const QString& qemuImgPath,
                                        std::string* errorOut) {
    if (qemuImgPath.isEmpty() || !QFileInfo::exists(qemuImgPath)) {
        if (errorOut) *errorOut = "qemu-img executable not found.";
        return false;
    }
    if (!std::filesystem::exists(baseRawPath)) {
        if (errorOut) *errorOut = "Base disk image missing: " + baseRawPath.string();
        return false;
    }
    std::filesystem::create_directories(overlayQcow2Path.parent_path());

    QProcess proc;
    proc.start(qemuImgPath, {
        QStringLiteral("create"), QStringLiteral("-f"), QStringLiteral("qcow2"),
        QStringLiteral("-b"), QDir::cleanPath(QString::fromStdString(baseRawPath.string())),
        QStringLiteral("-F"), QStringLiteral("raw"),
        QDir::cleanPath(QString::fromStdString(overlayQcow2Path.string()))
    });
    if (!proc.waitForStarted(3000) || !proc.waitForFinished(30000) ||
        proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (errorOut) {
            *errorOut = QString::fromLocal8Bit(proc.readAllStandardError()).trimmed().toStdString();
            if (errorOut->empty()) *errorOut = "qemu-img create failed.";
        }
        return false;
    }
    return true;
}

bool GptDiskBuilder::ensurePerRomStorage(const std::filesystem::path& romDir,
                                         const std::filesystem::path& overlayPath,
                                         const QString& qemuImgPath,
                                         std::string* errorOut) {
    if (std::filesystem::exists(overlayPath)) {
        return true;
    }
    const std::filesystem::path baseDisk = romDir / "base_emmc.img";
    if (!std::filesystem::exists(baseDisk)) {
        std::vector<PartitionSpec> specs;
        auto addIfExists = [&](const char* partName, const char* fileName, uint64_t minMb) {
            const std::filesystem::path p = romDir / fileName;
            if (std::filesystem::exists(p)) {
                specs.push_back({partName, p, minMb});
            }
        };
        addIfExists("system", "system.img", 256);
        addIfExists("vendor", "vendor.img", 128);
        addIfExists("product", "product.img", 64);
        addIfExists("system_ext", "system_ext.img", 64);
        addIfExists("odm", "odm.img", 32);
        if (specs.empty()) {
            if (errorOut) *errorOut = "No partition images (system.img/vendor.img) found in ROM directory.";
            return false;
        }
        specs.push_back({"metadata", {}, 16});
        specs.push_back({"cache", {}, 64});
        specs.push_back({"userdata", {}, 2048});
        if (!buildRawGptDisk(baseDisk, specs, errorOut)) {
            return false;
        }
    }
    return createQcow2Overlay(baseDisk, overlayPath, qemuImgPath, errorOut);
}
