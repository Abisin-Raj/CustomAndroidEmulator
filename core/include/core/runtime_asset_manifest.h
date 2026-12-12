#pragma once

#include <QJsonObject>
#include <QString>

namespace core {

class RuntimeAssetManifest {
public:
    static QString runtimeDirectory();
    static QString manifestPath();
    static QJsonObject asset(const QString& name);
    static QString path(const QString& name, const QString& fallback = {});
};

} // namespace core
