#include "core/config_manager.h"
#include "core/utils.h"
#include "core/logger.h"
#include <nlohmann/json.hpp>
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
    return 8;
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
    return normalizeCpuCores(j.value("cpu_cores", 4));
}

void ConfigManager::setCpuCores(int cores) {
    auto filepath = getSettingsFilePath();
    auto j = readJsonOrEmpty(filepath);
    j["cpu_cores"] = normalizeCpuCores(cores);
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
        settingsJson["cpu_cores"] = 4;
        settingsDirty = true;
    }
    if (!settingsJson.contains("mttcg_enabled")) {
        settingsJson["mttcg_enabled"] = true;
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
