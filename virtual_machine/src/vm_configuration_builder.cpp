#include "virtual_machine/vm_configuration_builder.h"
#include "core/config_manager.h"
#include "core/logger.h"
#include "core/runtime_asset_manifest.h"
#include "virtual_machine/android_storage_manager.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QProcessEnvironment>
#include <nlohmann/json.hpp>
#include <cstdio>
#include <fstream>

namespace {

QString findQemuImgPath() {
    const QString overridePath =
        qEnvironmentVariable("CUSTOM_ANDROID_QEMU_IMG").trimmed();
    if (!overridePath.isEmpty() && QFileInfo::exists(overridePath))
        return QDir::cleanPath(overridePath);

    const QString configuredQemu = QString::fromStdString(
        core::ConfigManager::getQemuPath());
    if (!configuredQemu.isEmpty()) {
        const QString sibling =
            QFileInfo(configuredQemu).dir().filePath("qemu-img.exe");
        if (QFileInfo::exists(sibling)) return QDir::cleanPath(sibling);
    }

    QString fromPath = QStandardPaths::findExecutable("qemu-img.exe");
    if (fromPath.isEmpty()) fromPath = QStandardPaths::findExecutable("qemu-img");
    if (!fromPath.isEmpty()) return fromPath;

    const QStringList fallbacks = {
        "C:/msys64/mingw64/bin/qemu-img.exe",
        "C:/Program Files/qemu/qemu-img.exe"};
    for (const QString &candidate : fallbacks) {
        if (QFileInfo::exists(candidate)) return QDir::cleanPath(candidate);
    }
    return {};
}

bool hasQcow2Snapshot(const std::string& qcow2Path, const std::string& tag) {
    if (!std::filesystem::exists(qcow2Path)) return false;
    const QString qemuImg = findQemuImgPath();
    if (qemuImg.isEmpty()) return false;

    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(qemuImg, {"snapshot", "-l", QString::fromStdString(qcow2Path)});
    if (!process.waitForStarted(3000) || !process.waitForFinished(10000)) {
        process.kill();
        process.waitForFinished(1000);
        return false;
    }
    return process.exitStatus() == QProcess::NormalExit &&
           process.exitCode() == 0 &&
           process.readAllStandardOutput().contains(QByteArray::fromStdString(tag));
}

std::string firstExistingPath(const std::vector<std::string>& candidates, const std::string& fallback = "") {
    for (const auto& path : candidates) {
        if (!path.empty() && std::filesystem::exists(path)) {
            return path;
        }
    }
    return fallback;
}

int environmentPort(const char* name, int fallback, int minimum = 1024,
                    int maximum = 65535) {
    bool ok = false;
    const int value = qEnvironmentVariable(name).toInt(&ok);
    return ok && value >= minimum && value <= maximum ? value : fallback;
}

std::string environmentPath(const char* name, const std::string& fallback) {
    const QString value = qEnvironmentVariable(name).trimmed();
    return !value.isEmpty() && QFileInfo(value).isFile()
               ? QDir::cleanPath(value).toStdString()
               : fallback;
}

} // namespace

VmLaunchOptions VmLaunchOptions::fromSettings() {
    VmLaunchOptions opts;
    opts.graphicsMode = core::ConfigManager::getGraphicsMode();
    opts.cpuCores = core::ConfigManager::getCpuCores();
    core::ConfigManager::parseDisplayResolution(
        core::ConfigManager::getDisplayResolution(),
        opts.displayWidth, opts.displayHeight, opts.displayDensity);
    opts.disableAnimations = core::ConfigManager::getDisableAnimations();
    opts.memoryMb = core::ConfigManager::getMemoryMb();
    opts.networkBackend = core::ConfigManager::getNetworkBackend();
    opts.tapAdapterName = core::ConfigManager::getTapAdapterName();
    opts.enableMttcg = core::ConfigManager::getMttcgEnabled();
    opts.splitDisplayCore = core::ConfigManager::getSplitDisplayCore();
    opts.tcgTbSizeMb = core::ConfigManager::getTcgTbSizeMb();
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

    // Inspect per-ROM boot_config.json for dual-mode routing and explicit asset overrides
    std::string romExecMode = options.executionMode;
    std::string romKernelOverride;
    std::string romRamdiskOverride;
    std::string romDtbOverride;
    std::string romBaseDiskOverride;
    {
        const std::filesystem::path bootCfgPath = romDir / "boot_config.json";
        if (std::filesystem::exists(bootCfgPath)) {
            std::ifstream bcin(bootCfgPath);
            if (bcin) {
                try {
                    nlohmann::json bcj;
                    bcin >> bcj;
                    if (romExecMode == "auto") {
                        romExecMode = bcj.value("execution_mode", std::string("auto"));
                    }
                    romKernelOverride = bcj.value("kernel_override", std::string());
                    romRamdiskOverride = bcj.value("ramdisk_override", std::string());
                    romDtbOverride = bcj.value("dtb_override", std::string());
                    romBaseDiskOverride = bcj.value("base_disk_override", std::string());
                } catch (...) {}
            }
        }
    }
    if (romExecMode == "auto") {
        romExecMode = (profile.name == "generic_arm64") ? "virtio_universal" : "soc_emulated";
    }

    QemuConfigParameters params;
    params.executionMode = romExecMode;
    params.notificationHostPort = environmentPort("CUSTOM_ANDROID_NOTIFICATION_PORT", 7779);
    params.cpu = "cortex-a55";
    params.machine = "virt,gic-version=3";
    params.smp = std::to_string(cores);
    params.enableMttcg = options.enableMttcg && (cores > 1);
    params.tcgTbSizeMb = (options.tcgTbSizeMb >= 256 && options.tcgTbSizeMb <= 4096)
                             ? options.tcgTbSizeMb
                             : 1024;
    params.memory = std::to_string(options.memoryMb);
    params.enableBalloon = (options.memoryMb >= 2048);
    params.nographic = false;
    params.enableVnc = true;
    params.displayDevice = "ramfb";
    params.displayWidth = options.displayWidth > 0 ? options.displayWidth : 720;
    params.displayHeight = options.displayHeight > 0 ? options.displayHeight : 1560;
    const int vncTcpPort = environmentPort("CUSTOM_ANDROID_VNC_TCP_PORT", 5900,
                                           5900, 5999);
    params.vncAddress = "127.0.0.1:" + std::to_string(vncTcpPort - 5900);
    params.enableMmioTrace = false;
    params.networkBackend = options.networkBackend;
    params.tapAdapterName = options.tapAdapterName;
    params.enableQmp = true;
    params.qmpPort = environmentPort("CUSTOM_ANDROID_QMP_PORT", 4444);
    params.inputBridgeHostPort = environmentPort(
        "CUSTOM_ANDROID_INPUT_BRIDGE_HOST_PORT", 7777);
    params.inputSyncHostPort = environmentPort(
        "CUSTOM_ANDROID_INPUT_SYNC_HOST_PORT", 7778);
    params.graphicsMode = mode;
    params.biosPath = core::RuntimeAssetManifest::path(
        QStringLiteral("qemu_bios"),
        QStringLiteral("Z:/Projects/CustomAndroidQEMU/pc-bios")).toStdString();

    if (options.nativeSdSharingEnabled) {
        params.removableSdImagePath = options.nativeSdImagePath;
    }

    const std::string virtioKernel = core::RuntimeAssetManifest::path(
        QStringLiteral("virtio_gpu_kernel"),
        QStringLiteral("Z:/Projects/qemu_work/kernel_virtio_gpu.img")).toStdString();
    const std::string virtioRamdisk = core::RuntimeAssetManifest::path(
        QStringLiteral("virtio_gpu_ramdisk"),
        QStringLiteral("Z:/Projects/qemu_work/boot_ramdisk_virtio_gpu.gz")).toStdString();
    const std::string virtioDtb = core::RuntimeAssetManifest::path(
        QStringLiteral("virtio_gpu_dtb"),
        QStringLiteral("Z:/Projects/qemu_work/virt_virtio_gpu_4core.dtb")).toStdString();
    const bool useVirtioGpu =
        (mode == "angle_d3d11" &&
         std::filesystem::exists(virtioKernel) &&
         std::filesystem::exists(virtioRamdisk) &&
         std::filesystem::exists(virtioDtb));
    const bool isSwiftShaderLike = (mode == "swiftshader" || (mode == "angle_d3d11" && !useVirtioGpu));
    const bool isDrmMode = (useVirtioGpu || isSwiftShaderLike || mode == "adreno");
    if (useVirtioGpu) {
        params.displayDevice = "virtio-gpu-gl-pci";
    }
    params.enableGlesRemoting = (mode == "angle_d3d11" && !useVirtioGpu);
    params.glesRemotingPort = 7780;

    // Kernel selection by graphics mode
    if (useVirtioGpu) {
        params.kernelPath = environmentPath(
            "CUSTOM_ANDROID_VIRTIO_GPU_KERNEL",
            virtioKernel);
    } else if (isDrmMode) {
        params.kernelPath = firstExistingPath({
            "Z:/Projects/qemu_work/kernel_kgsl_d8_8.img",
            "Z:/Projects/qemu_work/kernel.img"
        }, tempKernelPath);
    } else {
        params.kernelPath = firstExistingPath({
            "Z:/Projects/qemu_work/kernel.img"
        }, tempKernelPath);
    }

    // Ramdisk selection by graphics mode
    const bool preferFastSwiftShader =
        (isSwiftShaderLike &&
         (!options.coldBoot
              ? ((options.snapshotOverlayPath == "auto" && cores == 4 &&
                  (QFileInfo(QDir(AndroidStorageManager::snapshotDirectory()).filePath("emmc_overlay_angle_d3d11_fast.qcow2")).isFile() ||
                   QFileInfo(QDir(AndroidStorageManager::snapshotDirectory()).filePath("emmc_overlay_swiftshader_fast.qcow2")).isFile())) ||
                 options.snapshotOverlayPath.find("fast") != std::string::npos)
              : std::filesystem::exists("Z:/Projects/qemu_work/boot_ramdisk_swiftshader_fast.gz")));
    if (useVirtioGpu) {
        params.ramdiskPath = environmentPath(
            "CUSTOM_ANDROID_VIRTIO_GPU_RAMDISK",
            virtioRamdisk);
    } else if (isSwiftShaderLike) {
        std::vector<std::string> ssRamdisks;
        if (preferFastSwiftShader) {
            ssRamdisks.push_back("Z:/Projects/qemu_work/boot_ramdisk_swiftshader_fast.gz");
        }
        ssRamdisks.push_back("Z:/Projects/qemu_work/boot_ramdisk_swiftshader.gz");
        ssRamdisks.push_back("Z:/Projects/qemu_work/boot_ramdisk_dri.gz");
        ssRamdisks.push_back("Z:/Projects/CustomAndroidEmulator/boot_ramdisk.gz");
        params.ramdiskPath = firstExistingPath(ssRamdisks, tempRamdiskPath);
    } else if (mode == "adreno") {
        params.ramdiskPath = firstExistingPath({
            "Z:/Projects/qemu_work/boot_ramdisk_dri.gz",
            "Z:/Projects/CustomAndroidEmulator/boot_ramdisk.gz"
        }, tempRamdiskPath);
    } else {
        params.ramdiskPath = firstExistingPath({
            "Z:/Projects/CustomAndroidEmulator/boot_ramdisk.gz",
            "Z:/Projects/CustomAndroidEmulator/recovery_ramdisk.gz"
        }, tempRamdiskPath);
    }

    // DTB selection matching graphics mode & CPU core count
    if (useVirtioGpu) {
        if (cores >= 8) {
            const std::string virtioDtb8Sibling =
                QDir(QFileInfo(QString::fromStdString(virtioDtb)).dir())
                    .filePath(QStringLiteral("virt_virtio_gpu_8core.dtb"))
                    .toStdString();
            const std::string selected8 = firstExistingPath({
                virtioDtb8Sibling,
                "Z:/Projects/qemu_work/virt_virtio_gpu_8core.dtb"
            });
            if (!selected8.empty()) {
                params.dtbPath = selected8;
            } else {
                LOG_QEMU_WARN("VmConfigurationBuilder: Requested {} vCPUs but virt_virtio_gpu_8core.dtb was not found; falling back to {}",
                              cores, virtioDtb);
                params.dtbPath = virtioDtb;
            }
        } else if (cores == 7) {
            const std::string virtioDtb7Sibling =
                QDir(QFileInfo(QString::fromStdString(virtioDtb)).dir())
                    .filePath(QStringLiteral("virt_virtio_gpu_7core.dtb"))
                    .toStdString();
            const std::string selected7 = firstExistingPath({
                virtioDtb7Sibling,
                "Z:/Projects/qemu_work/virt_virtio_gpu_7core.dtb"
            });
            if (!selected7.empty()) {
                params.dtbPath = selected7;
            } else {
                LOG_QEMU_WARN("VmConfigurationBuilder: Requested {} vCPUs but virt_virtio_gpu_7core.dtb was not found; falling back to {}",
                              cores, virtioDtb);
                params.dtbPath = virtioDtb;
            }
        } else if (cores >= 6) {
            const std::string virtioDtb6Sibling =
                QDir(QFileInfo(QString::fromStdString(virtioDtb)).dir())
                    .filePath(QStringLiteral("virt_virtio_gpu_6core.dtb"))
                    .toStdString();
            const std::string selected6 = firstExistingPath({
                virtioDtb6Sibling,
                "Z:/Projects/qemu_work/virt_virtio_gpu_6core.dtb"
            });
            if (!selected6.empty()) {
                params.dtbPath = selected6;
            } else {
                LOG_QEMU_WARN("VmConfigurationBuilder: Requested {} vCPUs but virt_virtio_gpu_6core.dtb was not found; falling back to {}",
                              cores, virtioDtb);
                params.dtbPath = virtioDtb;
            }
        } else {
            params.dtbPath = virtioDtb;
        }
        params.dtbPath = environmentPath("CUSTOM_ANDROID_VIRTIO_GPU_DTB",
                                         params.dtbPath);
    } else if (isDrmMode) {
        std::vector<std::string> dtbCandidates;
        if (cores >= 8) {
            dtbCandidates.push_back("Z:/Projects/qemu_work/virt_hw442_8core.dtb");
            dtbCandidates.push_back("Z:/Projects/qemu_work/virt_hw442_4core.dtb");
        } else if (cores >= 4) {
            dtbCandidates.push_back("Z:/Projects/qemu_work/virt_hw442_4core.dtb");
        }
        dtbCandidates.push_back("Z:/Projects/qemu_work/virt_hw442.dtb");
        dtbCandidates.push_back("Z:/Projects/qemu_work/virt_spmi_compact_ion.dtb");
        params.dtbPath = firstExistingPath(dtbCandidates);
    } else {
        std::vector<std::string> dtbCandidates;
        if (cores >= 8) {
            dtbCandidates.push_back("Z:/Projects/qemu_work/virt_spmi_compact_ion_8core.dtb");
            dtbCandidates.push_back("Z:/Projects/qemu_work/virt_spmi_compact_ion_4core.dtb");
        } else if (cores >= 4) {
            dtbCandidates.push_back("Z:/Projects/qemu_work/virt_spmi_compact_ion_4core.dtb");
        }
        dtbCandidates.push_back("Z:/Projects/qemu_work/virt_spmi_compact_ion.dtb");
        dtbCandidates.push_back("Z:/Projects/qemu_work/virt_spmi_compact.dtb");
        params.dtbPath = firstExistingPath(dtbCandidates);
    }

    // Native SD requires the corrected slot-2 alias. Apply it after the
    // graphics-mode DTB choice so the latter cannot replace this DTB.
    if (options.nativeSdSharingEnabled) {
        params.dtbPath = QDir::cleanPath(
            core::RuntimeAssetManifest::runtimeDirectory() +
            "/native_sd/virt_native_sd_slot2.dtb").toStdString();
    }

    // Storage & Snapshot selection (master images remain read-only; VmManager creates ephemeral overlays)
    const std::filesystem::path perRomBaseDisk = romDir / "base_emmc.img";
    if (!romBaseDiskOverride.empty() && std::filesystem::exists(romBaseDiskOverride)) {
        params.baseDiskPath = romBaseDiskOverride;
    } else if (std::filesystem::exists(perRomBaseDisk)) {
        params.baseDiskPath = perRomBaseDisk.string();
    } else if (std::filesystem::exists("Z:/Projects/qemu_work/emmc.img")) {
        params.baseDiskPath = "Z:/Projects/qemu_work/emmc.img";
    }
    if (romExecMode == "virtio_universal" && std::filesystem::exists(perRomBaseDisk)) {
        params.useVirtioBlk = true;
    }

    if (!romKernelOverride.empty() && std::filesystem::exists(romKernelOverride)) {
        params.kernelPath = romKernelOverride;
    }
    if (!romRamdiskOverride.empty() && std::filesystem::exists(romRamdiskOverride)) {
        params.ramdiskPath = romRamdiskOverride;
    }
    if (!romDtbOverride.empty() && std::filesystem::exists(romDtbOverride)) {
        params.dtbPath = romDtbOverride;
    }

    if (!options.mainStorageOverlayPath.empty()) {
        params.diskImagePath = options.mainStorageOverlayPath;
        params.baseDiskPath.clear();
        params.loadVmSnapshot.clear();
    } else if (!options.coldBoot) {
        if (options.snapshotOverlayPath == "__disposable_persistent__") {
            params.diskImagePath = AndroidStorageManager::developmentOverlayPath(
                QString::fromStdString(romDir.string()),
                QString::fromStdString(options.graphicsMode)).toStdString();
            params.loadVmSnapshot.clear();
        } else if (!options.snapshotOverlayPath.empty() &&
            options.snapshotOverlayPath != "auto" &&
            options.snapshotOverlayPath != "__cold_boot__" &&
            std::filesystem::exists(options.snapshotOverlayPath)) {
            params.diskImagePath = options.snapshotOverlayPath;
            params.loadVmSnapshot = options.snapshotName;
        } else if (isSwiftShaderLike) {
            const QString snapshotDir = AndroidStorageManager::snapshotDirectory();
            const std::string angleFastOverlay = QDir(snapshotDir).filePath("emmc_overlay_angle_d3d11_fast.qcow2").toStdString();
            const std::string fastOverlay = QDir(snapshotDir).filePath("emmc_overlay_swiftshader_fast.qcow2").toStdString();
            const std::string ssOverlay = QDir(snapshotDir).filePath(QString("emmc_overlay_swiftshader_%1core.qcow2").arg(cores)).toStdString();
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
                   std::filesystem::exists(QDir(AndroidStorageManager::snapshotDirectory()).filePath("emmc_overlay_d8_9_baseline.qcow2").toStdString())) {
            params.diskImagePath = QDir(AndroidStorageManager::snapshotDirectory()).filePath("emmc_overlay_d8_9_baseline.qcow2").toStdString();
            params.loadVmSnapshot = "cp02_sf_stable";
        } else if (mode == "ramfb" && cores == 1 &&
                   std::filesystem::exists(QDir(AndroidStorageManager::snapshotDirectory()).filePath("emmc_overlay.qcow2").toStdString())) {
            params.diskImagePath = QDir(AndroidStorageManager::snapshotDirectory()).filePath("emmc_overlay.qcow2").toStdString();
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

    params.enableQmp = true;
    params.qmpPort = environmentPort("CUSTOM_ANDROID_QMP_PORT", 4444);

    params.logging.mode = core::ConfigManager::normalizeLoggingMode(options.logging.mode);
    params.logging.sdhciLogLevel = core::ConfigManager::normalizeLogLevel(options.logging.sdhciLogLevel);
    params.logging.dispccLogLevel = core::ConfigManager::normalizeLogLevel(options.logging.dispccLogLevel);
    params.logging.gicLogLevel = core::ConfigManager::normalizeLogLevel(options.logging.gicLogLevel);
    params.logging.ufsLogLevel = core::ConfigManager::normalizeLogLevel(options.logging.ufsLogLevel);
    params.logging.enablePl011Capture = options.logging.pl011CaptureEnabled;
    params.logging.pl011CapturePath = options.logging.pl011CapturePath;

    if (isDrmMode) {
        params.cmdline = "rdinit=/init nokaslr norandmaps androidboot.bootdevice=7c4000.sdhci console=ttyAMA0,115200 earlycon=pl011,0x09000000 printk.devkmsg=on androidboot.mode=normal androidboot.bootmode=normal androidboot.force_normal_boot=1 androidboot.debug_level=0x4f4c androidboot.selinux=permissive enforcing=0 androidboot.crypto_state=unencrypted androidboot.hardware=qcom androidboot.hardware.platform=sm6150 ro.crypto.state=unencrypted audit=0";
    } else {
        params.cmdline = "init=/init nokaslr norandmaps androidboot.bootdevice=7c4000.sdhci console=ttyAMA0,115200 printk.devkmsg=on androidboot.debug_level=0x4f4c androidboot.selinux=permissive enforcing=0 androidboot.crypto_state=unencrypted androidboot.hardware=qcom androidboot.hardware.platform=sm6150 ro.crypto.state=unencrypted audit=0";
    }

    return params;
}
