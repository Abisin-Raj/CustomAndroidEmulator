#include "core/runtime_asset_manifest.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>

namespace core {

QString RuntimeAssetManifest::manifestPath() {
    const QString overridePath =
        qEnvironmentVariable("CUSTOM_ANDROID_RUNTIME_ASSET_MANIFEST").trimmed();
    if (!overridePath.isEmpty()) return QDir::cleanPath(overridePath);
    return QDir(QCoreApplication::applicationDirPath())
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
        QDir(QCoreApplication::applicationDirPath()).filePath(configured));
}

} // namespace core
