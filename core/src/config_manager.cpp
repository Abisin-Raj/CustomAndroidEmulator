#include "core/config_manager.h"
#include "core/utils.h"
#include "core/logger.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <fstream>

namespace core {

namespace {

nlohmann::json readJsonOrEmpty(const std::filesystem::path& filepath) {
    nlohmann::json j = nlohmann::json::object();
    if (!std::filesystem::exists(filepath)) return j;
    try {
        std::ifstream in(filepath);
        in >> j;
        if (!j.is_object()) j = nlohmann::json::object();
    } catch (...) {
        j = nlohmann::json::object();
    }
    return j;
}

void writeJson(const std::filesystem::path& filepath, const nlohmann::json& j) {
    try {
        std::ofstream out(filepath);
        if (out) {
            out << j.dump(4);
        }
    } catch (...) {}
}

} // namespace

std::filesystem::path ConfigManager::getSettingsFilePath() {
    return getExecutableDir() / "settings.json";
}

std::filesystem::path ConfigManager::getProfilesFilePath() {
    return getExecutableDir() / "vm_profiles.json";
}

std::string ConfigManager::normalizeGraphicsMode(const std::string& mode) {
    if (mode == "adreno" || mode == "kgsl") return "adreno";
    if (mode == "ramfb" || mode == "legacy") return "ramfb";
    if (mode == "swiftshader") return "swiftshader";
    return "angle_d3d11";
}

int ConfigManager::normalizeCpuCores(int cores) {
    if (cores <= 1) return 1;
    if (cores == 2) return 2;
    if (cores <= 4) return 4;
    if (cores <= 6) return 6;
    if (cores == 7) return 7;
    return 8;
}

std::string ConfigManager::normalizeDisplayResolution(const std::string& resolution) {
    if (resolution == "540x1170") return "540x1170";
    if (resolution == "480x1040") return "480x1040";
    if (resolution == "360x780") return "360x780";
    return "720x1560";
}

void ConfigManager::parseDisplayResolution(const std::string& resolution,
                                           int& widthOut, int& heightOut,
                                           int& densityOut) {
    const std::string norm = normalizeDisplayResolution(resolution);
    if (norm == "540x1170") {
        widthOut = 540;
        heightOut = 1170;
        densityOut = 220;
    } else if (norm == "480x1040") {
        widthOut = 480;
        heightOut = 1040;
        densityOut = 195;
    } else if (norm == "360x780") {
        widthOut = 360;
        heightOut = 780;
        densityOut = 160;
    } else {
        widthOut = 720;
        heightOut = 1560;
        densityOut = 293;
    }
}

std::string ConfigManager::normalizeLoggingMode(const std::string& mode) {
    std::string lower = mode;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "diagnostic") {
        return "diagnostic";
    }
    return "normal";
}

int ConfigManager::normalizeLogLevel(int level) {
    return std::clamp(level, 0, 2);
}

LoggingSettings ConfigManager::getLoggingSettings() {
    LoggingSettings s;
    auto j = readJsonOrEmpty(getSettingsFilePath());
    if (!j.contains("logging") || !j["logging"].is_object()) {
        return s; // Backward compatible: old settings.json defaults to NORMAL
    }
    const auto& lj = j["logging"];
    try {
        s.mode = normalizeLoggingMode(lj.value("mode", "normal"));
        s.sdhciLogLevel = normalizeLogLevel(lj.value("sdhci_log_level", 0));
        s.dispccLogLevel = normalizeLogLevel(lj.value("dispcc_log_level", 0));
        s.gicLogLevel = normalizeLogLevel(lj.value("gic_log_level", 0));
        s.ufsLogLevel = normalizeLogLevel(lj.value("ufs_log_level", 0));
        s.pl011CaptureEnabled = lj.value("pl011_capture_enabled", false);
        s.pl011CapturePath = lj.value("pl011_capture_path", "Z:/Projects/qemu_work/kernel_dmesg.log");
    } catch (...) {
        return LoggingSettings{};
    }
    return s;
}

void ConfigManager::setLoggingSettings(const LoggingSettings& settings) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["logging"] = {
        {"mode", normalizeLoggingMode(settings.mode)},
        {"sdhci_log_level", normalizeLogLevel(settings.sdhciLogLevel)},
        {"dispcc_log_level", normalizeLogLevel(settings.dispccLogLevel)},
        {"gic_log_level", normalizeLogLevel(settings.gicLogLevel)},
        {"ufs_log_level", normalizeLogLevel(settings.ufsLogLevel)},
        {"pl011_capture_enabled", settings.pl011CaptureEnabled},
        {"pl011_capture_path", settings.pl011CapturePath.empty()
                                   ? "Z:/Projects/qemu_work/kernel_dmesg.log"
                                   : settings.pl011CapturePath}
    };
    writeJson(filepath, j);
}

std::string ConfigManager::getQemuPath() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    return j.value("qemu_path", "");
}

void ConfigManager::setQemuPath(const std::string& path) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["qemu_path"] = path;
    writeJson(filepath, j);
}

std::string ConfigManager::getGraphicsMode() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    return normalizeGraphicsMode(j.value("graphics_mode", "angle_d3d11"));
}

void ConfigManager::setGraphicsMode(const std::string& mode) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["graphics_mode"] = normalizeGraphicsMode(mode);
    writeJson(filepath, j);
}

int ConfigManager::getCpuCores() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    return normalizeCpuCores(j.value("cpu_cores", 7));
}

void ConfigManager::setCpuCores(int cores) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["cpu_cores"] = normalizeCpuCores(cores);
    writeJson(filepath, j);
}

std::string ConfigManager::getDisplayResolution() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    return normalizeDisplayResolution(j.value("display_resolution", std::string("720x1560")));
}

void ConfigManager::setDisplayResolution(const std::string& resolution) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["display_resolution"] = normalizeDisplayResolution(resolution);
    writeJson(filepath, j);
}

bool ConfigManager::getDisableAnimations() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    return j.value("disable_animations", true);
}

void ConfigManager::setDisableAnimations(bool disabled) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["disable_animations"] = disabled;
    writeJson(filepath, j);
}

int ConfigManager::getMemoryMb() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    const int value = j.value("memory_mb", 4096);
    switch (value) {
    case 1024:
    case 2048:
    case 3072:
    case 4096:
        return value;
    default:
        return 4096;
    }
}

void ConfigManager::setMemoryMb(int memoryMb) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    switch (memoryMb) {
    case 1024:
    case 2048:
    case 3072:
    case 4096:
        j["memory_mb"] = memoryMb;
        break;
    default:
        j["memory_mb"] = 2048;
        break;
    }
    writeJson(filepath, j);
}

bool ConfigManager::getMttcgEnabled() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    return j.value("mttcg_enabled", true);
}

void ConfigManager::setMttcgEnabled(bool enabled) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["mttcg_enabled"] = enabled;
    writeJson(filepath, j);
}

bool ConfigManager::getSplitDisplayCore() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    return j.value("split_display_core", true);
}

void ConfigManager::setSplitDisplayCore(bool enabled) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["split_display_core"] = enabled;
    writeJson(filepath, j);
}

int ConfigManager::getTcgTbSizeMb() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    const int value = j.contains("tb_size")
                          ? j.value("tb_size", 1024)
                          : j.value("tcg_tb_size_mb", 1024);
    if (value == 512 || value == 1024 || value == 2048) {
        return value;
    }
    return 1024;
}

void ConfigManager::setTcgTbSizeMb(int tbSizeMb) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    const int norm = (tbSizeMb == 512 || tbSizeMb == 1024 || tbSizeMb == 2048)
                         ? tbSizeMb
                         : 1024;
    j["tb_size"] = norm;
    j.erase("tcg_tb_size_mb");
    writeJson(filepath, j);
}

int ConfigManager::getFrameGenMode() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    const int mode = j.value("frame_gen_mode", 0);
    return (mode >= 0 && mode <= 2) ? mode : 0;
}

void ConfigManager::setFrameGenMode(int mode) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["frame_gen_mode"] = (mode >= 0 && mode <= 2) ? mode : 0;
    writeJson(filepath, j);
}

std::string ConfigManager::getNetworkBackend() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    const auto backend = j.value("network_backend", std::string("user"));
    return backend == "tap" ? "tap" : "user";
}

void ConfigManager::setNetworkBackend(const std::string& backend) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["network_backend"] = backend == "tap" ? "tap" : "user";
    writeJson(filepath, j);
}

std::string ConfigManager::getTapAdapterName() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    const auto name = j.value("tap_adapter_name", std::string("OpenVPN TAP-Windows6"));
    return !name.empty() && name.find_first_of(",\r\n") == std::string::npos
               ? name
               : "OpenVPN TAP-Windows6";
}

void ConfigManager::setTapAdapterName(const std::string& name) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    const bool valid = !name.empty() &&
                       name.find_first_of(",\r\n") == std::string::npos;
    j["tap_adapter_name"] = valid ? name : "OpenVPN TAP-Windows6";
    writeJson(filepath, j);
}

std::string ConfigManager::getSelectedSnapshotOverlay() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    return j.value("selected_snapshot_overlay", "auto");
}

void ConfigManager::setSelectedSnapshotOverlay(const std::string& overlayPath) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["selected_snapshot_overlay"] = overlayPath.empty() ? "auto" : overlayPath;
    writeJson(filepath, j);
}

std::string ConfigManager::getSelectedMainStorageOverlay() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    return j.value("selected_main_storage_overlay", "");
}

void ConfigManager::setSelectedMainStorageOverlay(
    const std::string& overlayPath) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["selected_main_storage_overlay"] = overlayPath;
    writeJson(filepath, j);
}

std::string ConfigManager::getSelectedSnapshotName() {
    auto j = readJsonOrEmpty(getSettingsFilePath());
    return j.value("selected_snapshot_name", "");
}

void ConfigManager::setSelectedSnapshotName(const std::string& snapshotName) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["selected_snapshot_name"] = snapshotName;
    writeJson(filepath, j);
}

std::vector<VmProfileData> ConfigManager::loadProfiles() {
    initializeDefaultConfigs();

    std::vector<VmProfileData> list;
    auto filepath = getProfilesFilePath();
    
    try {
        std::ifstream in(filepath);
        nlohmann::json j;
        in >> j;

        if (j.contains("profiles")) {
            for (auto& [name, data] : j["profiles"].items()) {
                VmProfileData p;
                p.name = name;
                p.cpu = data.value("cpu", "cortex-a53");
                p.machine = data.value("machine", "virt");
                p.memory = data.value("memory", "1024M");
                p.nographic = data.value("nographic", true);
                p.graphicsMode = normalizeGraphicsMode(data.value("graphics_mode", "swiftshader"));
                p.cpuCores = normalizeCpuCores(data.value("cpu_cores", 4));
                p.mttcgEnabled = data.value("mttcg_enabled", true);
                list.push_back(p);
            }
        }
    } catch (const std::exception& e) {
        LOG_BOOT_ERROR("Failed to load vm_profiles.json: {}", e.what());
    }

    return list;
}

VmProfileData ConfigManager::getProfile(const std::string& name) {
    auto list = loadProfiles();
    for (const auto& p : list) {
        if (p.name == name) return p;
    }
    
    // Return default fallback
    VmProfileData p;
    p.name = name;
    return p;
}

void ConfigManager::initializeDefaultConfigs() {
    // 1. settings.json default (also backfill new keys non-destructively)
    auto settingsPath = getSettingsFilePath();
    auto settingsJson = readJsonOrEmpty(settingsPath);
    bool settingsDirty = !std::filesystem::exists(settingsPath);
    if (!settingsJson.contains("qemu_path")) {
        settingsJson["qemu_path"] = "";
        settingsDirty = true;
    }
    if (!settingsJson.contains("graphics_mode")) {
        settingsJson["graphics_mode"] = "angle_d3d11";
        settingsDirty = true;
    }
    if (!settingsJson.contains("cpu_cores")) {
        settingsJson["cpu_cores"] = 7;
        settingsDirty = true;
    }
    if (!settingsJson.contains("split_display_core")) {
        settingsJson["split_display_core"] = true;
        settingsDirty = true;
    }
    if (!settingsJson.contains("memory_mb")) {
        settingsJson["memory_mb"] = 4096;
        settingsDirty = true;
    }
    if (!settingsJson.contains("display_resolution")) {
        settingsJson["display_resolution"] = "720x1560";
        settingsDirty = true;
    }
    if (!settingsJson.contains("disable_animations")) {
        settingsJson["disable_animations"] = true;
        settingsDirty = true;
    }
    if (!settingsJson.contains("mttcg_enabled")) {
        settingsJson["mttcg_enabled"] = true;
        settingsDirty = true;
    }
    if (!settingsJson.contains("tb_size") && !settingsJson.contains("tcg_tb_size_mb")) {
        settingsJson["tb_size"] = 1024;
        settingsDirty = true;
    }
    if (!settingsJson.contains("frame_gen_mode")) {
        settingsJson["frame_gen_mode"] = 0;
        settingsDirty = true;
    }
    if (!settingsJson.contains("logging") || !settingsJson["logging"].is_object()) {
        settingsJson["logging"] = {
            {"mode", "normal"},
            {"sdhci_log_level", 0},
            {"dispcc_log_level", 0},
            {"gic_log_level", 0},
            {"ufs_log_level", 0},
            {"pl011_capture_enabled", false},
            {"pl011_capture_path", "Z:/Projects/qemu_work/kernel_dmesg.log"}
        };
        settingsDirty = true;
    }
    if (settingsDirty) {
        writeJson(settingsPath, settingsJson);
    }

    // 2. vm_profiles.json default
    auto profilesPath = getProfilesFilePath();
    if (!std::filesystem::exists(profilesPath)) {
        nlohmann::json j;
        j["profiles"]["generic_arm64"] = {
            {"cpu", "cortex-a53"},
            {"machine", "virt"},
            {"memory", "1024M"},
            {"nographic", true},
            {"graphics_mode", "angle_d3d11"},
            {"cpu_cores", 4},
            {"mttcg_enabled", true}
        };
        // Add another profile for device targets
        j["profiles"]["violet"] = {
            {"cpu", "cortex-a76"},
            {"machine", "virt"},
            {"memory", "2048M"},
            {"nographic", true},
            {"graphics_mode", "angle_d3d11"},
            {"cpu_cores", 4},
            {"mttcg_enabled", true}
        };
        std::ofstream out(profilesPath);
        if (out) {
            out << j.dump(4);
            LOG_BOOT_INFO("Created default vm_profiles.json at: {}", profilesPath.string());
        }
    }
}

} // namespace core
