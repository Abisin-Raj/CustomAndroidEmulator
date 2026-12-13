#pragma once
#include "virtual_machine/vm_profile.h"
#include "qemu_backend/qemu_arguments.h"
#include "core/config_manager.h"
#include <string>
#include <filesystem>

struct VmLaunchOptions {
    std::string graphicsMode = "angle_d3d11"; // "angle_d3d11", "swiftshader", "adreno", "ramfb"
    int cpuCores = 4;                         // 1, 2, 4, 8
    int memoryMb = 2048;                      // Guest RAM in MiB
    std::string networkBackend = "user";
    std::string tapAdapterName = "OpenVPN TAP-Windows6";
    bool enableMttcg = true;                  // -accel tcg,thread=multi when cpuCores > 1
    bool coldBoot = false;                    // Force cold boot instead of -loadvm
    bool persistentMode = true;               // Use the configured storage directory across runs
    bool nativeSdSharingEnabled = false;
    std::string nativeSdImagePath;
    std::string mainStorageOverlayPath;
    std::string snapshotOverlayPath = "auto"; // "auto", "__cold_boot__", or explicit .qcow2 path
    std::string snapshotName;                 // Snapshot tag for -loadvm
    core::LoggingSettings logging;            // Stage 5 runtime logging configuration

    static VmLaunchOptions fromSettings();
};

class VmConfigurationBuilder {
public:
    /**
     * @brief Transforms boot_config.json offsets and dynamic profiles into QEMU configuration parameters.
     */
    static QemuConfigParameters build(
        const std::filesystem::path& romDir, 
        const VmProfile& profile,
        const std::string& tempKernelPath,
        const std::string& tempRamdiskPath
    );

    static QemuConfigParameters build(
        const std::filesystem::path& romDir,
        const VmProfile& profile,
        const std::string& tempKernelPath,
        const std::string& tempRamdiskPath,
        const VmLaunchOptions& options
    );
};
