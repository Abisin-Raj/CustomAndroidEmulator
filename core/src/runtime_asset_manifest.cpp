#include "core/runtime_asset_manifest.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>

namespace core {

QString RuntimeAssetManifest::runtimeDirectory() {
    const QString overrideDirectory =
        qEnvironmentVariable("CUSTOM_ANDROID_EMULATOR_RUNTIME_ROOT").trimmed();
    if (!overrideDirectory.isEmpty() &&
        QFileInfo(QDir(overrideDirectory).filePath("runtime_assets.json")).isFile()) {
        return QDir::cleanPath(overrideDirectory);
    }

    const QString executableDirectory = QCoreApplication::applicationDirPath();
    if (QFileInfo(QDir(executableDirectory).filePath("runtime_assets.json")).isFile() &&
        QFileInfo(QDir(executableDirectory).filePath("roms")).isDir()) {
        return QDir::cleanPath(executableDirectory);
    }

    // Stable/test executables are kept separately from the full runtime package.
    const QString deployedRuntime =
        QStringLiteral("Z:/Projects/CustomAndroidEmulator/dist/CustomAndroidEmulator");
    if (QFileInfo(QDir(deployedRuntime).filePath("runtime_assets.json")).isFile()) {
        return QDir::cleanPath(deployedRuntime);
    }
    return QDir::cleanPath(executableDirectory);
}

QString RuntimeAssetManifest::manifestPath() {
    const QString overridePath =
        qEnvironmentVariable("CUSTOM_ANDROID_RUNTIME_ASSET_MANIFEST").trimmed();
    if (!overridePath.isEmpty()) return QDir::cleanPath(overridePath);
    const QString executableManifest =
        QDir(QCoreApplication::applicationDirPath())
            .filePath(QStringLiteral("runtime_assets.json"));
    if (QFileInfo(executableManifest).isFile())
        return QDir::cleanPath(executableManifest);
    return QDir(runtimeDirectory())
        .filePath(QStringLiteral("runtime_assets.json"));
}

QJsonObject RuntimeAssetManifest::asset(const QString& name) {
    QFile manifest(manifestPath());
    if (!manifest.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument document = QJsonDocument::fromJson(manifest.readAll());
    if (!document.isObject()) return {};
    return document.object().value(QStringLiteral("assets")).toObject()
        .value(name).toObject();
}

QString RuntimeAssetManifest::path(const QString& name,
                                   const QString& fallback) {
    const QString configured = asset(name).value(QStringLiteral("path"))
                                   .toString().trimmed();
    if (configured.isEmpty()) return fallback;
    if (QDir::isAbsolutePath(configured)) return QDir::cleanPath(configured);
    return QDir::cleanPath(
        QDir(runtimeDirectory()).filePath(configured));
}

} // namespace core
