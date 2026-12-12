#include "virtual_machine/android_storage_manager.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>

namespace {
constexpr auto kSettingsApp = "Launcher";
constexpr auto kStorageDirectoryKey = "androidStorageDirectory";
constexpr auto kUseCustomStorageDirectoryKey = "useCustomAndroidStorageDirectory";
constexpr auto kDefaultDataDirectory = "Z:/AndroidEmulator/data";

QString settingsOrganization() {
    const QString overrideName =
        qEnvironmentVariable("CUSTOM_ANDROID_EMULATOR_QSETTINGS_ORG").trimmed();
    return overrideName.isEmpty() ? QStringLiteral("CustomAndroidEmulator")
                                  : overrideName;
}

QString normalizedPath(const QString& path) {
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}
} // namespace

QString AndroidStorageManager::defaultDataDirectory() {
    return QDir::cleanPath(QString::fromLatin1(kDefaultDataDirectory));
}

QString AndroidStorageManager::configuredDataDirectory() {
    QSettings settings(settingsOrganization(), kSettingsApp);
    if (settings.value(kUseCustomStorageDirectoryKey, false).toBool()) {
        const QString custom = settings.value(kStorageDirectoryKey).toString().trimmed();
        if (!custom.isEmpty()) return normalizedPath(custom);
    }
    return defaultDataDirectory();
}

QString AndroidStorageManager::overlayDirectory() {
    return QDir(configuredDataDirectory()).filePath(QStringLiteral("overlays"));
}

QString AndroidStorageManager::snapshotDirectory() {
    return QDir(configuredDataDirectory()).filePath(QStringLiteral("snapshots"));
}

QString AndroidStorageManager::sessionDirectory() {
    return QDir(configuredDataDirectory()).filePath(QStringLiteral("sessions"));
}

void AndroidStorageManager::setConfiguredDataDirectory(const QString& path,
                                                        bool useCustomPath) {
    QSettings settings(settingsOrganization(), kSettingsApp);
    settings.setValue(kStorageDirectoryKey, normalizedPath(path));
    settings.setValue(kUseCustomStorageDirectoryKey, useCustomPath);
    settings.sync();
}

QString AndroidStorageManager::defaultMainOverlayPath() {
    return QDir(overlayDirectory()).filePath(QStringLiteral("persistantStorage.qcow2"));
}

QString AndroidStorageManager::configuredMainOverlayPath() {
    const QString developmentOverride =
        qEnvironmentVariable("CUSTOM_ANDROID_EMULATOR_MAIN_STORAGE_PATH").trimmed();
    if (!developmentOverride.isEmpty()) return normalizedPath(developmentOverride);
    return normalizedPath(defaultMainOverlayPath());
}

QString AndroidStorageManager::developmentOverlayPath(
    const QString& romDirectory, const QString& graphicsMode) {
    const QString romName = QFileInfo(romDirectory).fileName();
    return QDir(overlayDirectory()).filePath(
        QStringLiteral("persistent_overlay_%1_%2.qcow2").arg(romName, graphicsMode));
}

bool AndroidStorageManager::validateMainOverlay(const QString& path,
                                               const QString& qemuImgPath,
                                               QString* error) {
    const QString resolvedPath = normalizedPath(path);
    const QFileInfo image(resolvedPath);
    if (!image.exists() || !image.isFile()) {
        if (error) *error = QStringLiteral("Normal Android storage image is missing: %1")
                                .arg(resolvedPath);
        return false;
    }
    if (!image.isReadable() || !image.isWritable()) {
        if (error) *error = QStringLiteral("Normal Android storage image is not readable and writable: %1")
                                .arg(resolvedPath);
        return false;
    }
    if (qemuImgPath.isEmpty() || !QFileInfo::exists(qemuImgPath)) {
        if (error) *error = QStringLiteral("Cannot verify the normal Android storage image because qemu-img was not found.");
        return false;
    }

    QProcess process;
    process.start(qemuImgPath, {QStringLiteral("info"),
                                QStringLiteral("--backing-chain"),
                                QStringLiteral("--output=json"), resolvedPath});
    if (!process.waitForStarted(3000) || !process.waitForFinished(30000) ||
        process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        const QString detail = QString::fromLocal8Bit(process.readAllStandardError()).trimmed();
        if (error) *error = QStringLiteral("qemu-img could not validate the normal Android storage image '%1': %2")
                                .arg(resolvedPath, detail.isEmpty() ? process.errorString() : detail);
        return false;
    }

    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(
        process.readAllStandardOutput(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isArray() ||
        document.array().isEmpty()) {
        if (error) *error = QStringLiteral("qemu-img returned invalid backing-chain data for '%1'.")
                                .arg(resolvedPath);
        return false;
    }

    const QJsonArray chain = document.array();
    const QJsonObject top = chain.first().toObject();
    if (top.value(QStringLiteral("format")).toString() != QStringLiteral("qcow2") ||
        normalizedPath(top.value(QStringLiteral("filename")).toString()).compare(
            resolvedPath, Qt::CaseInsensitive) != 0) {
        if (error) *error = QStringLiteral("Configured main storage must be a QCOW2 image; qemu-img reported an unexpected top image for '%1'.")
                                .arg(resolvedPath);
        return false;
    }

    for (const QJsonValue& item : chain) {
        const QJsonObject entry = item.toObject();
        const QString filename = entry.value(QStringLiteral("filename")).toString();
        if (filename.isEmpty() || !QFileInfo(filename).isFile()) {
            if (error) *error = QStringLiteral("The QCOW2 backing chain contains a missing image: %1")
                                    .arg(filename);
            return false;
        }
        const QJsonObject formatSpecific = entry.value(QStringLiteral("format-specific")).toObject();
        if (formatSpecific.value(QStringLiteral("data")).toObject()
                .value(QStringLiteral("corrupt")).toBool(false)) {
            if (error) *error = QStringLiteral("The QCOW2 image is marked corrupt: %1")
                                    .arg(filename);
            return false;
        }
    }
    return true;
}

std::unique_ptr<QLockFile> AndroidStorageManager::acquireExclusiveLock(
    const QString& imagePath, QString* error) {
    const QString canonical = QFileInfo(imagePath).canonicalFilePath();
    const QString identity = canonical.isEmpty() ? normalizedPath(imagePath) : canonical;
    const QByteArray digest = QCryptographicHash::hash(
        identity.toCaseFolded().toUtf8(), QCryptographicHash::Sha256).toHex();
    QString lockDirectory =
        qEnvironmentVariable("CUSTOM_ANDROID_EMULATOR_STORAGE_LOCK_DIR").trimmed();
    if (lockDirectory.isEmpty()) {
        const QString sharedData =
            QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
        if (sharedData.isEmpty()) {
            if (error) *error = QStringLiteral("The launcher has no writable per-user data directory for storage locks.");
            return {};
        }
        lockDirectory = QDir(sharedData).filePath(
            QStringLiteral("CustomAndroidEmulator/storage-locks"));
    }
    if (lockDirectory.isEmpty()) {
        if (error) *error = QStringLiteral("The launcher has no writable per-user data directory for storage locks.");
        return {};
    }
    if (!QDir().mkpath(lockDirectory)) {
        if (error) *error = QStringLiteral("Cannot create the launcher storage-lock directory: %1")
                                .arg(lockDirectory);
        return {};
    }

    auto lock = std::make_unique<QLockFile>(
        QDir(lockDirectory).filePath(QString::fromLatin1(digest) + QStringLiteral(".lock")));
    lock->setStaleLockTime(0);
    if (!lock->tryLock(0)) {
        if (error) *error = QStringLiteral("This Android storage image is already in use by another launcher process: %1")
                                .arg(identity);
        return {};
    }
    return lock;
}
