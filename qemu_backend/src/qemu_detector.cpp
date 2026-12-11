#include "qemu_backend/qemu_detector.h"
#include "core/config_manager.h"
#include "core/logger.h"
#include "core/runtime_asset_manifest.h"
#include <QStandardPaths>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <vector>

std::string QemuDetector::detectQemuPath() {
    // 1. Check custom path in settings
    std::string configPath = core::ConfigManager::getQemuPath();
    if (!configPath.empty() && QFileInfo(QString::fromStdString(configPath)).exists()) {
        LOG_QEMU_DEBUG("QemuDetector: Found custom QEMU path in settings: {}", configPath);
        return configPath;
    }

    const QString manifestQemu = core::RuntimeAssetManifest::path(
        QStringLiteral("qemu"));
    if (!manifestQemu.isEmpty() && QFileInfo::exists(manifestQemu)) {
        LOG_QEMU_INFO("QemuDetector: Using QEMU from runtime manifest: {}",
                      manifestQemu.toStdString());
        return manifestQemu.toStdString();
    }

    // 2. Check custom compiled QEMU binary
    std::string customQemuPath = "Z:\\Projects\\CustomAndroidQEMU\\build\\qemu-system-aarch64.exe";
    if (std::filesystem::exists(customQemuPath)) {
        LOG_QEMU_INFO("QemuDetector: Prioritizing CustomAndroidQEMU: {}", customQemuPath);
        return customQemuPath;
    }
    std::string customBuildPath = "C:\\qemu_source\\build\\qemu-system-aarch64.exe";
    if (std::filesystem::exists(customBuildPath)) {
        LOG_QEMU_INFO("QemuDetector: Prioritizing custom compiled QEMU: {}", customBuildPath);
        return customBuildPath;
    }

    // 3. Search executable in system PATH
    QString envPath = QStandardPaths::findExecutable("qemu-system-aarch64");
    if (!envPath.isEmpty()) {
        std::string pathStr = envPath.toStdString();
        LOG_QEMU_DEBUG("QemuDetector: Found QEMU in system PATH: {}", pathStr);
        return pathStr;
    }

    // 4. Scan common fallback paths on Windows
    std::vector<std::string> candidates = {
        "C:\\Program Files\\qemu\\qemu-system-aarch64.exe",
        "C:\\Program Files (x86)\\qemu\\qemu-system-aarch64.exe",
        "C:\\msys64\\mingw64\\bin\\qemu-system-aarch64.exe",
        "C:\\msys64\\usr\\bin\\qemu-system-aarch64.exe"
    };


    for (const auto& path : candidates) {
        if (std::filesystem::exists(path)) {
            LOG_QEMU_DEBUG("QemuDetector: Detected standard QEMU path: {}", path);
            return path;
        }
    }

    LOG_QEMU_WARN("QemuDetector: Could not detect qemu-system-aarch64.exe on system.");
    return "";
}

std::string QemuDetector::detectNativeSdQemuPath() {
    const QString developmentOverride =
        qEnvironmentVariable("CUSTOM_ANDROID_NATIVE_SD_QEMU").trimmed();
    if (!developmentOverride.isEmpty() && QFileInfo::exists(developmentOverride)) {
        LOG_QEMU_INFO("QemuDetector: Selecting process-scoped native-SD override: {}",
                      developmentOverride.toStdString());
        return developmentOverride.toStdString();
    }
    const QString candidate = QDir::cleanPath(
        QCoreApplication::applicationDirPath() +
        "/../../../CustomAndroidQEMU/build/qemu-system-aarch64-phase712x-writable-final.exe");
    if (QFileInfo::exists(candidate)) {
        LOG_QEMU_INFO("QemuDetector: Selecting verified writable native-SD QEMU candidate: {}",
                      candidate.toStdString());
        return candidate.toStdString();
    }
    LOG_QEMU_ERROR("QemuDetector: Verified writable native-SD QEMU candidate is missing at '{}'",
                   candidate.toStdString());
    return "";
}

bool QemuDetector::supportsDeviceLogging(const std::string& qemuPath) {
    if (qemuPath.empty() || !std::filesystem::exists(qemuPath)) {
        return false;
    }

    static std::mutex cacheMutex;
    static std::unordered_map<std::string, bool> cache;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(qemuPath);
        if (it != cache.end()) {
            return it->second;
        }
    }

    auto probeDevice = [&qemuPath](const QString& device) -> bool {
        QProcess proc;
        proc.setProcessChannelMode(QProcess::MergedChannels);
        proc.start(QString::fromStdString(qemuPath),
                   QStringList() << "-M" << "virt" << "-device" << (device + ",help"));
        if (!proc.waitForStarted(2000)) {
            return false;
        }
        if (!proc.waitForFinished(3000)) {
            proc.kill();
            return false;
        }
        const QByteArray out = proc.readAllStandardOutput();
        return out.contains("log-level=");
    };

    const bool supported = probeDevice("qcom-sdhci-msm") &&
                           probeDevice("qcom-dispcc-sm6150") &&
                           probeDevice("arm-gicv3") &&
                           probeDevice("qcom-ufshc");

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        cache[qemuPath] = supported;
    }
    return supported;
}
