#pragma once

#include <QString>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

class GptDiskBuilder {
public:
    struct PartitionSpec {
        std::string name;
        std::filesystem::path sourceImage; // Optional; if empty, creates zeroed region of minSizeMb
        uint64_t minSizeMb = 64;
    };

    static bool buildRawGptDisk(const std::filesystem::path& outputRawPath,
                                const std::vector<PartitionSpec>& partitions,
                                std::string* errorOut = nullptr);

    static bool createQcow2Overlay(const std::filesystem::path& baseRawPath,
                                   const std::filesystem::path& overlayQcow2Path,
                                   const QString& qemuImgPath,
                                   std::string* errorOut = nullptr);

    static bool ensurePerRomStorage(const std::filesystem::path& romDir,
                                    const std::filesystem::path& overlayPath,
                                    const QString& qemuImgPath,
                                    std::string* errorOut = nullptr);
};
