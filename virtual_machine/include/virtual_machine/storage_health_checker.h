#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include <QtGlobal>

class StorageHealthChecker {
public:
    enum class Severity {
        Info,
        Warning,
        Error
    };

    enum class Category {
        MissingFile,
        Qcow2Corruption,
        MissingBackingFile,
        ClusterLeaks,
        StaleLock,
        OrphanSession,
        Fat16SdCard,
        Ext4OrGpt,
        SharedFolder
    };

    struct StorageIssue {
        Severity severity = Severity::Info;
        Category category = Category::MissingFile;
        QString targetPath;
        QString summary;
        QString detail;
        bool autoRepairable = false;
        QString suggestedAction;
    };

    struct Qcow2ImageHealth {
        QString path;
        QString format;
        qint64 virtualSizeBytes = 0;
        qint64 actualSizeBytes = 0;
        QStringList backingChain;
        bool exists = false;
        bool missingBackingFile = false;
        bool markedCorrupt = false;
        int leakedClusters = 0;
        int corruptions = 0;
        int checkExitCode = -1;
        QString rawSummary;
    };

    struct StorageHealthReport {
        bool healthy = true;
        int errorCount = 0;
        int warningCount = 0;
        QList<Qcow2ImageHealth> images;
        QStringList orphanSessionOverlays;
        qint64 orphanSessionBytes = 0;
        QStringList staleLockFiles;
        QList<StorageIssue> issues;
    };

    struct StorageRepairResult {
        bool success = false;
        QString backupPath;
        QString message;
        QString commandOutput;
    };

    static StorageHealthReport inspectAll(const QString& qemuImgPath,
                                          const QString& sdImagePath = QString(),
                                          const QString& sharedFolderPath = QString(),
                                          const QString& mdirPath = QString(),
                                          const QStringList& extraImagePaths = {});

    static Qcow2ImageHealth inspectQcow2(const QString& imagePath,
                                         const QString& qemuImgPath,
                                         QList<StorageIssue>* issuesOut = nullptr);

    static bool inspectRawDiskImage(const QString& rawPath,
                                    QList<StorageIssue>* issuesOut = nullptr);

    static bool inspectFat16SdImage(const QString& sdImagePath,
                                    const QString& mdirPath,
                                    QList<StorageIssue>* issuesOut = nullptr);

    static StorageRepairResult backupImage(const QString& imagePath);

    static StorageRepairResult repairQcow2(const QString& imagePath,
                                           const QString& qemuImgPath,
                                           bool repairAllErrors = false);

    static StorageRepairResult rebaseQcow2Backing(const QString& imagePath,
                                                  const QString& newBackingPath,
                                                  const QString& backingFormat,
                                                  const QString& qemuImgPath);

    static int cleanOrphanSessions(const QStringList& orphanPaths,
                                   qint64* bytesFreedOut = nullptr);

    static int clearStaleLocks(const QStringList& lockPaths);

    static QString storageLockDirectory();
};
