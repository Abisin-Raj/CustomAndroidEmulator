#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

class PayloadExtractor {
public:
    struct Result {
        bool success = false;
        std::vector<std::string> extractedPartitions;
        std::string error;
    };

    static Result extract(const std::filesystem::path& payloadBinPath,
                          const std::filesystem::path& outputDir,
                          const std::vector<std::string>& targetPartitions = {},
                          const std::function<void(const std::string&, float)>& progressCb = {});
};
