#pragma once

#include <QLockFile>
#include <QString>
#include <memory>

class AndroidStorageManager {
public:
    static QString defaultDataDirectory();
    static QString configuredDataDirectory();
    static QString overlayDirectory();
    static QString snapshotDirectory();
    static QString sessionDirectory();
    static void setConfiguredDataDirectory(const QString& path,
                                           bool useCustomPath);
    static QString defaultMainOverlayPath();
    static QString configuredMainOverlayPath();
    static QString developmentOverlayPath(const QString& romDirectory,
                                         const QString& graphicsMode);
    static bool validateMainOverlay(const QString& path,
                                    const QString& qemuImgPath,
                                    QString* error);
    static std::unique_ptr<QLockFile> acquireExclusiveLock(
        const QString& imagePath, QString* error);
};
