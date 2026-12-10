#include "virtual_machine/vm_configuration_builder.h"
#include "core/config_manager.h"
#include "core/logger.h"
#include <QCoreApplication>
#include <QDir>
#include <QProcessEnvironment>
#include <nlohmann/json.hpp>
#include <cstdio>
#include <fstream>

namespace {

bool hasQcow2Snapshot(const std::string& qcow2Path, const std::string& tag) {
    if (!std::filesystem::exists(qcow2Path)) return false;
#ifdef _WIN32
    std::string cmd = "\"C:\\msys64\\mingw64\\bin\\qemu-img.exe\" snapshot -l \"" + qcow2Path + "\" 2>nul";
    FILE* pipe = _popen(cmd.c_str(), "r");
    if (!pipe) return false;
    std::string out;
    char buf[512];
    while (fgets(buf, sizeof(buf), pipe)) out += buf;
    _pclose(pipe);
    return out.find(tag) != std::string::npos;
#else
    return std::filesystem::file_size(qcow2Path) > (1024ULL * 1024ULL * 1024ULL);
#endif
}

std::string firstExistingPath(const std::vector<std::string>& candidates, const std::string& fallback = "") {
    for (const auto& path : candidates) {
        if (!path.empty() && std::filesystem::exists(path)) {
            return path;
        }
    }
    return fallback;
}

} // namespace

VmLaunchOptions VmLaunchOptions::fromSettings() {
    VmLaunchOptions opts;
    opts.graphicsMode = core::ConfigManager::getGraphicsMode();
    opts.cpuCores = core::ConfigManager::getCpuCores();
    opts.enableMttcg = core::ConfigManager::getMttcgEnabled();
    opts.snapshotOverlayPath = core::ConfigManager::getSelectedSnapshotOverlay();
    opts.snapshotName = core::ConfigManager::getSelectedSnapshotName();
    opts.coldBoot = (opts.snapshotOverlayPath == "__cold_boot__");
    opts.persistentMode = true;
    const auto disposableEnv = QProcessEnvironment::systemEnvironment();
    const auto disposableSession = disposableEnv.value(
        "CUSTOM_ANDROID_EMULATOR_DISPOSABLE_SESSION");
    if (disposableSession == "1" || disposableSession == "2") {
        opts.persistentMode = false;
        const auto disposableBacking = disposableEnv.value(
            "CUSTOM_ANDROID_EMULATOR_DISPOSABLE_BACKING");
        if (disposableSession == "2" && !disposableBacking.isEmpty()) {
            opts.coldBoot = false;
            opts.snapshotOverlayPath = disposableBacking.toStdString();
        } else {
            // Development disposable sessions must branch from initialized
            // Android userdata, never from the raw, uninitialized eMMC image.
            opts.coldBoot = false;
            opts.snapshotOverlayPath = "__disposable_persistent__";
        }
        opts.snapshotName.clear();
    }
    opts.logging = core::ConfigManager::getLoggingSettings();
    return opts;
}

QemuConfigParameters VmConfigurationBuilder::build(
    const std::filesystem::path& romDir,
    const VmProfile& profile,
    const std::string& tempKernelPath,
    const std::string& tempRamdiskPath
) {
    return build(romDir, profile, tempKernelPath, tempRamdiskPath, VmLaunchOptions::fromSettings());
}

QemuConfigParameters VmConfigurationBuilder::build(
    const std::filesystem::path& romDir,
    const VmProfile& profile,
    const std::string& tempKernelPath,
    const std::string& tempRamdiskPath,
    const VmLaunchOptions& options
) {
    const std::string mode = core::ConfigManager::normalizeGraphicsMode(options.graphicsMode);
    const int cores = core::ConfigManager::normalizeCpuCores(options.cpuCores);

    QemuConfigParameters params;
    params.cpu = "cortex-a55";
    params.machine = "virt,gic-version=3";
    params.smp = std::to_string(cores);
    params.enableMttcg = options.enableMttcg && (cores > 1);
    params.memory = "4096";
    params.nographic = false;
    params.enableVnc = true;
    params.displayDevice = "ramfb";
    params.vncAddress = "127.0.0.1:0";
    params.enableMmioTrace = false;
    params.enableQmp = true;
    params.qmpPort = 4444;
    params.graphicsMode = mode;
    params.biosPath = "C:/Users/ABISIN RAJ/Desktop/Projects/CustomAndroidQEMU/pc-bios";

    if (options.nativeSdSharingEnabled) {
        params.removableSdImagePath = options.nativeSdImagePath;
    }

    const bool useVirtioGpu =
        (mode == "angle_d3d11" &&
         std::filesystem::exists("C:/qemu_work/kernel_virtio_gpu.img") &&
         std::filesystem::exists("C:/qemu_work/boot_ramdisk_virtio_gpu.gz") &&
         std::filesystem::exists("C:/qemu_work/virt_virtio_gpu_4core.dtb"));
    const bool isSwiftShaderLike = (mode == "swiftshader" || (mode == "angle_d3d11" && !useVirtioGpu));
    const bool isDrmMode = (useVirtioGpu || isSwiftShaderLike || mode == "adreno");
    if (useVirtioGpu) {
        params.displayDevice = "virtio-gpu-gl-pci";
    }
    params.enableGlesRemoting = (mode == "angle_d3d11" && !useVirtioGpu);
    params.glesRemotingPort = 7780;

    // Kernel selection by graphics mode
    if (useVirtioGpu) {
        params.kernelPath = "C:/qemu_work/kernel_virtio_gpu.img";
    } else if (isDrmMode) {
        params.kernelPath = firstExistingPath({
            "C:/qemu_work/kernel_kgsl_d8_8.img",
            "C:/qemu_work/kernel.img"
        }, tempKernelPath);
    } else {
        params.kernelPath = firstExistingPath({
            "C:/qemu_work/kernel.img"
        }, tempKernelPath);
    }

    // Ramdisk selection by graphics mode
    const bool preferFastSwiftShader =
        (isSwiftShaderLike &&
         (!options.coldBoot
              ? ((options.snapshotOverlayPath == "auto" && cores == 4 &&
                  (std::filesystem::exists("C:/qemu_work/emmc_overlay_angle_d3d11_fast.qcow2") ||
                   std::filesystem::exists("C:/qemu_work/emmc_overlay_swiftshader_fast.qcow2"))) ||
                 options.snapshotOverlayPath.find("fast") != std::string::npos)
              : std::filesystem::exists("C:/qemu_work/boot_ramdisk_swiftshader_fast.gz")));
    if (useVirtioGpu) {
        params.ramdiskPath = "C:/qemu_work/boot_ramdisk_virtio_gpu.gz";
    } else if (isSwiftShaderLike) {
        std::vector<std::string> ssRamdisks;
        if (preferFastSwiftShader) {
            ssRamdisks.push_back("C:/qemu_work/boot_ramdisk_swiftshader_fast.gz");
        }
        ssRamdisks.push_back("C:/qemu_work/boot_ramdisk_swiftshader.gz");
        ssRamdisks.push_back("C:/qemu_work/boot_ramdisk_dri.gz");
        ssRamdisks.push_back("C:/Users/ABISIN RAJ/Desktop/Projects/CustomAndroidEmulator/boot_ramdisk.gz");
        params.ramdiskPath = firstExistingPath(ssRamdisks, tempRamdiskPath);
    } else if (mode == "adreno") {
        params.ramdiskPath = firstExistingPath({
            "C:/qemu_work/boot_ramdisk_dri.gz",
            "C:/Users/ABISIN RAJ/Desktop/Projects/CustomAndroidEmulator/boot_ramdisk.gz"
        }, tempRamdiskPath);
    } else {
        params.ramdiskPath = firstExistingPath({
            "C:/Users/ABISIN RAJ/Desktop/Projects/CustomAndroidEmulator/boot_ramdisk.gz",
            "C:/Users/ABISIN RAJ/Desktop/Projects/CustomAndroidEmulator/recovery_ramdisk.gz"
        }, tempRamdiskPath);
    }

    // DTB selection matching graphics mode & CPU core count
    if (useVirtioGpu) {
        params.dtbPath = (cores >= 8 && std::filesystem::exists("C:/qemu_work/virt_virtio_gpu_8core.dtb"))
                           ? "C:/qemu_work/virt_virtio_gpu_8core.dtb"
                           : "C:/qemu_work/virt_virtio_gpu_4core.dtb";
    } else if (isDrmMode) {
        std::vector<std::string> dtbCandidates;
        if (cores >= 8) {
            dtbCandidates.push_back("C:/qemu_work/virt_hw442_8core.dtb");
            dtbCandidates.push_back("C:/qemu_work/virt_hw442_4core.dtb");
        } else if (cores >= 4) {
            dtbCandidates.push_back("C:/qemu_work/virt_hw442_4core.dtb");
        }
        dtbCandidates.push_back("C:/qemu_work/virt_hw442.dtb");
        dtbCandidates.push_back("C:/qemu_work/virt_spmi_compact_ion.dtb");
        params.dtbPath = firstExistingPath(dtbCandidates);
    } else {
        std::vector<std::string> dtbCandidates;
        if (cores >= 8) {
            dtbCandidates.push_back("C:/qemu_work/virt_spmi_compact_ion_8core.dtb");
            dtbCandidates.push_back("C:/qemu_work/virt_spmi_compact_ion_4core.dtb");
        } else if (cores >= 4) {
            dtbCandidates.push_back("C:/qemu_work/virt_spmi_compact_ion_4core.dtb");
        }
        dtbCandidates.push_back("C:/qemu_work/virt_spmi_compact_ion.dtb");
        dtbCandidates.push_back("C:/qemu_work/virt_spmi_compact.dtb");
        params.dtbPath = firstExistingPath(dtbCandidates);
    }

    // Native SD requires the corrected slot-2 alias. Apply it after the
    // graphics-mode DTB choice so the latter cannot replace this DTB.
    if (options.nativeSdSharingEnabled) {
        params.dtbPath = QDir::cleanPath(
            QCoreApplication::applicationDirPath() +
            "/native_sd/virt_native_sd_slot2.dtb").toStdString();
    }

    // Storage & Snapshot selection (master images remain read-only; VmManager creates ephemeral overlays)
    if (std::filesystem::exists("C:/qemu_work/emmc.img")) {
        params.baseDiskPath = "C:/qemu_work/emmc.img";
    }

    if (!options.coldBoot) {
        if (options.snapshotOverlayPath == "__disposable_persistent__") {
            params.diskImagePath =
                (romDir / ("persistent_overlay_" + options.graphicsMode + ".qcow2"))
                    .string();
            params.loadVmSnapshot.clear();
        } else if (!options.snapshotOverlayPath.empty() &&
            options.snapshotOverlayPath != "auto" &&
            options.snapshotOverlayPath != "__cold_boot__" &&
            std::filesystem::exists(options.snapshotOverlayPath)) {
            params.diskImagePath = options.snapshotOverlayPath;
            params.loadVmSnapshot = options.snapshotName;
        } else if (useVirtioGpu) {
            const std::string vgFastOverlay = "C:/qemu_work/persistantStorage.qcow2";
            if (std::filesystem::exists(vgFastOverlay)) {
                params.diskImagePath = vgFastOverlay;
                if (cores == 4 && hasQcow2Snapshot(vgFastOverlay, "cp_virtio_gpu_ready")) {
                    params.loadVmSnapshot = "cp_virtio_gpu_ready";
                }
            }
        } else if (isSwiftShaderLike) {
            const std::string angleFastOverlay = "C:/qemu_work/emmc_overlay_angle_d3d11_fast.qcow2";
            const std::string fastOverlay = "C:/qemu_work/emmc_overlay_swiftshader_fast.qcow2";
            const std::string ssOverlay = "C:/qemu_work/emmc_overlay_swiftshader_" + std::to_string(cores) + "core.qcow2";
            if (mode == "angle_d3d11" && cores == 4 && hasQcow2Snapshot(angleFastOverlay, "cp_angle_d3d11_ready")) {
                params.diskImagePath = angleFastOverlay;
                params.loadVmSnapshot = "cp_angle_d3d11_ready";
            } else if (cores == 4 && hasQcow2Snapshot(fastOverlay, "cp_swiftshader_ready")) {
                params.diskImagePath = fastOverlay;
                params.loadVmSnapshot = "cp_swiftshader_ready";
            } else if (hasQcow2Snapshot(ssOverlay, "cp_swiftshader_ready")) {
                params.diskImagePath = ssOverlay;
                params.loadVmSnapshot = "cp_swiftshader_ready";
            }
        } else if (mode == "adreno" && cores == 1 &&
                   std::filesystem::exists("C:/qemu_work/emmc_overlay_d8_9_baseline.qcow2")) {
            params.diskImagePath = "C:/qemu_work/emmc_overlay_d8_9_baseline.qcow2";
            params.loadVmSnapshot = "cp02_sf_stable";
        } else if (mode == "ramfb" && cores == 1 &&
                   std::filesystem::exists("C:/qemu_work/emmc_overlay.qcow2")) {
            params.diskImagePath = "C:/qemu_work/emmc_overlay.qcow2";
            params.loadVmSnapshot = "cp02_rtr_token";
        }
    }

    if (params.diskImagePath.empty() && params.baseDiskPath.empty()) {
        std::filesystem::path systemImg = romDir / "system.img";
        std::filesystem::path vendorImg = romDir / "vendor.img";
        if (std::filesystem::exists(systemImg)) {
            params.systemImagePath = systemImg.string();
        }
        if (std::filesystem::exists(vendorImg)) {
            params.vendorImagePath = vendorImg.string();
        }
    }

    params.enableQmp = isDrmMode;
    params.qmpPort = 4444;

    params.logging.mode = core::ConfigManager::normalizeLoggingMode(options.logging.mode);
    params.logging.sdhciLogLevel = core::ConfigManager::normalizeLogLevel(options.logging.sdhciLogLevel);
    params.logging.dispccLogLevel = core::ConfigManager::normalizeLogLevel(options.logging.dispccLogLevel);
    params.logging.gicLogLevel = core::ConfigManager::normalizeLogLevel(options.logging.gicLogLevel);
    params.logging.ufsLogLevel = core::ConfigManager::normalizeLogLevel(options.logging.ufsLogLevel);
    params.logging.enablePl011Capture = options.logging.pl011CaptureEnabled;
    params.logging.pl011CapturePath = options.logging.pl011CapturePath;

    if (isDrmMode) {
        params.cmdline = "rdinit=/init nokaslr norandmaps androidboot.bootdevice=7c4000.sdhci console=ttyAMA0,115200 earlycon=pl011,0x09000000 printk.devkmsg=on androidboot.mode=normal androidboot.bootmode=normal androidboot.force_normal_boot=1 androidboot.debug_level=0x4f4c androidboot.selinux=permissive enforcing=0 androidboot.crypto_state=unencrypted androidboot.hardware=qcom androidboot.hardware.platform=sm6150 ro.crypto.state=unencrypted";
    } else {
        params.cmdline = "init=/init nokaslr norandmaps androidboot.bootdevice=7c4000.sdhci console=ttyAMA0,115200 printk.devkmsg=on androidboot.debug_level=0x4f4c androidboot.selinux=permissive enforcing=0 androidboot.crypto_state=unencrypted androidboot.hardware=qcom androidboot.hardware.platform=sm6150 ro.crypto.state=unencrypted";
    }

    return params;
}
