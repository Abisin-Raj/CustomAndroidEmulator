#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

namespace core {

struct AdbCommandEntry {
    int id = 0;
    QString name;
    QString category;
    QString commandTemplate;
    QString description;
    bool isBuiltin = false;
    bool pinned = false;
    int runCount = 0;
};

class AdbCommandDb {
public:
    explicit AdbCommandDb(const QString& dbPath = QString());

    bool initialize(QString* errorOut = nullptr);
    QList<AdbCommandEntry> allCommands() const;
    QList<AdbCommandEntry> search(const QString& query,
                                  const QString& category = QString()) const;
    QStringList categories() const;

    bool upsertCommand(AdbCommandEntry& entry, QString* errorOut = nullptr);
    bool removeCommand(int id, QString* errorOut = nullptr);
    bool recordUsage(int id);

    static QString defaultDatabasePath();
    static QStringList extractPlaceholders(const QString& commandTemplate);
    static QString substitutePlaceholders(const QString& commandTemplate,
                                          const QHash<QString, QString>& values);

private:
    bool seedBuiltinsIfEmpty(QString* errorOut = nullptr);
    QString connectionName() const;

    QString m_dbPath;
    QString m_connName;
};

} // namespace core
