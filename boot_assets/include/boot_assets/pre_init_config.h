#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace boot_assets {

struct PreInitConfig {
    std::string executionMode = "virtio_universal"; // "soc_emulated" or "virtio_universal"
    std::string graphicsProfile = "virgl";          // "virgl", "swiftshader", "adreno", "ramfb"
    bool fastBoot = true;
    bool disableModemBtHals = true;
    bool debloatApks = true;
    std::vector<std::string> disabledRcPaths;
    std::vector<std::string> hiddenApkDirs;
    std::map<std::string, std::string> propOverrides;
    std::string customEarlyInitScript;

    std::string toPreInitConfText() const;
    static PreInitConfig fromPreInitConfText(const std::string& text);
    static std::string applyPropertyOverridesToBuildProp(
        const std::string& buildPropText,
        const std::map<std::string, std::string>& overrides);

    bool saveJsonFile(const std::filesystem::path& path, std::string* errorOut = nullptr) const;
    static bool loadJsonFile(const std::filesystem::path& path,
                             PreInitConfig& outConfig,
                             std::string* errorOut = nullptr);

    static std::vector<std::string> scanVendorInitForHardwareHals(
        const std::filesystem::path& vendorDirOrImg);
};

} // namespace boot_assets
