#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

class SuperUnpacker {
public:
    struct Result {
        bool success = false;
        std::vector<std::string> extractedPartitions;
        std::string error;
    };

    static bool isSparseImage(const std::filesystem::path& path);
    static bool unsparseToRaw(const std::filesystem::path& sparsePath,
                              const std::filesystem::path& rawOutPath,
                              std::string* errorOut = nullptr);

    static Result unpack(const std::filesystem::path& superImagePath,
                         const std::filesystem::path& outputDir,
                         const std::function<void(const std::string&, float)>& progressCb = {});
};
