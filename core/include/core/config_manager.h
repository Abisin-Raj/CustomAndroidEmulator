#pragma once
#include <string>
#include <vector>
#include <filesystem>

namespace core {

struct LoggingSettings {
    std::string mode = "normal"; // "normal" or "diagnostic"
    int sdhciLogLevel = 0;
    int dispccLogLevel = 0;
    int gicLogLevel = 0;
    int ufsLogLevel = 0;
    bool pl011CaptureEnabled = false;
    std::string pl011CapturePath = "Z:/Projects/qemu_work/kernel_dmesg.log";
};

struct VmProfileData {
    std::string name;
    std::string cpu = "cortex-a53";
    std::string machine = "virt";
    std::string memory = "1024M";
    bool nographic = true;
    std::string graphicsMode = "swiftshader";
    int cpuCores = 4;
    bool mttcgEnabled = true;
};

class ConfigManager {
public:
    static std::filesystem::path getSettingsFilePath();
    static std::filesystem::path getProfilesFilePath();

    // Settings
    static std::string getQemuPath();
    static void setQemuPath(const std::string& path);

    static std::string getGraphicsMode();
    static void setGraphicsMode(const std::string& mode);

    static int getCpuCores();
    static void setCpuCores(int cores);

    static std::string getDisplayResolution();
    static void setDisplayResolution(const std::string& resolution);
    static std::string normalizeDisplayResolution(const std::string& resolution);
    static void parseDisplayResolution(const std::string& resolution,
                                       int& widthOut, int& heightOut,
                                       int& densityOut);

    static bool getDisableAnimations();
    static void setDisableAnimations(bool disabled);

    static int getMemoryMb();
    static void setMemoryMb(int memoryMb);

    static bool getMttcgEnabled();
    static void setMttcgEnabled(bool enabled);
    static bool getSplitDisplayCore();
    static void setSplitDisplayCore(bool enabled);
    static int getTcgTbSizeMb();
    static void setTcgTbSizeMb(int tbSizeMb);
    static int getFrameGenMode();
    static void setFrameGenMode(int mode);
    static std::string getNetworkBackend();
    static void setNetworkBackend(const std::string& backend);
    static std::string getTapAdapterName();
    static void setTapAdapterName(const std::string& name);

    static std::string getSelectedSnapshotOverlay();
    static void setSelectedSnapshotOverlay(const std::string& overlayPath);

    static std::string getSelectedMainStorageOverlay();
    static void setSelectedMainStorageOverlay(const std::string& overlayPath);

    static std::string getSelectedSnapshotName();
    static void setSelectedSnapshotName(const std::string& snapshotName);

    static std::string normalizeGraphicsMode(const std::string& mode);
    static int normalizeCpuCores(int cores);
    static std::string normalizeLoggingMode(const std::string& mode);
    static int normalizeLogLevel(int level);

    static LoggingSettings getLoggingSettings();
    static void setLoggingSettings(const LoggingSettings& settings);

    // VM Profiles
    static std::vector<VmProfileData> loadProfiles();
    static VmProfileData getProfile(const std::string& name);

    // Initializer
    static void initializeDefaultConfigs();
};

} // namespace core
