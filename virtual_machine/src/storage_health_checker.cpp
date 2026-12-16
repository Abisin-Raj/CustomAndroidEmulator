#include "virtual_machine/storage_health_checker.h"
#include "virtual_machine/android_storage_manager.h"
#include "core/config_manager.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>

namespace {

QString normalizedCleanPath(const QString& path) {
    if (path.trimmed().isEmpty()) {
        return {};
    }
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

void addIssue(QList<StorageHealthChecker::StorageIssue>* out,
              StorageHealthChecker::Severity sev,
              StorageHealthChecker::Category cat,
              const QString& target,
              const QString& summary,
              const QString& detail,
              bool autoRepairable = false,
              const QString& suggestedAction = {}) {
    if (!out) {
        return;
    }
    StorageHealthChecker::StorageIssue issue;
    issue.severity = sev;
    issue.category = cat;
    issue.targetPath = target;
    issue.summary = summary;
    issue.detail = detail;
    issue.autoRepairable = autoRepairable;
    issue.suggestedAction = suggestedAction;
    out->append(issue);
}

bool runProcessWithOutput(const QString& exe,
                          const QStringList& args,
                          int timeoutMs,
                          int* exitCodeOut,
                          QString* stdOutOut,
                          QString* stdErrOut) {
    if (exe.isEmpty() || !QFileInfo::exists(exe)) {
        if (stdErrOut) *stdErrOut = QStringLiteral("Executable not found: %1").arg(exe);
        return false;
    }
    QProcess proc;
    proc.start(exe, args);
    if (!proc.waitForStarted(3000)) {
        if (stdErrOut) *stdErrOut = proc.errorString();
        return false;
    }
    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        proc.waitForFinished(1000);
        if (stdErrOut) *stdErrOut = QStringLiteral("Command timed out after %1 ms").arg(timeoutMs);
        return false;
    }
    if (exitCodeOut) *exitCodeOut = proc.exitCode();
    if (stdOutOut) *stdOutOut = QString::fromLocal8Bit(proc.readAllStandardOutput());
    if (stdErrOut) *stdErrOut = QString::fromLocal8Bit(proc.readAllStandardError());
    return proc.exitStatus() == QProcess::NormalExit;
}

} // namespace

QString StorageHealthChecker::storageLockDirectory() {
    const QString overrideDir =
        qEnvironmentVariable("CUSTOM_ANDROID_EMULATOR_STORAGE_LOCK_DIR").trimmed();
    if (!overrideDir.isEmpty()) {
        return QDir::cleanPath(overrideDir);
    }
    const QString sharedData =
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (sharedData.isEmpty()) {
        return {};
    }
    return QDir(sharedData).filePath(QStringLiteral("CustomAndroidEmulator/storage-locks"));
}

StorageHealthChecker::Qcow2ImageHealth StorageHealthChecker::inspectQcow2(
    const QString& imagePath,
    const QString& qemuImgPath,
    QList<StorageIssue>* issuesOut) {
    Qcow2ImageHealth health;
    health.path = normalizedCleanPath(imagePath);
    QFileInfo info(health.path);
    health.exists = info.exists() && info.isFile();
    if (!health.exists) {
        addIssue(issuesOut, Severity::Error, Category::MissingFile, health.path,
                 QStringLiteral("QCOW2 image missing"),
                 QStringLiteral("Expected storage image does not exist on disk."),
                 false, QStringLiteral("Create or restore the storage overlay from backup."));
        return health;
    }

    health.actualSizeBytes = info.size();

    if (qemuImgPath.isEmpty() || !QFileInfo::exists(qemuImgPath)) {
        addIssue(issuesOut, Severity::Warning, Category::MissingFile, health.path,
                 QStringLiteral("qemu-img unavailable for deep inspection"),
                 QStringLiteral("Could not run qemu-img info/check because qemu-img was not found."));
        return health;
    }

    int infoExit = -1;
    QString infoOut, infoErr;
    const bool infoRan = runProcessWithOutput(
        qemuImgPath,
        {QStringLiteral("info"), QStringLiteral("--backing-chain"),
         QStringLiteral("--output=json"), health.path},
        30000, &infoExit, &infoOut, &infoErr);

    if (!infoRan || infoExit != 0) {
        health.missingBackingFile =
            infoErr.contains(QStringLiteral("Could not open"), Qt::CaseInsensitive) ||
            infoErr.contains(QStringLiteral("backing"), Qt::CaseInsensitive) ||
            infoErr.contains(QStringLiteral("No such file"), Qt::CaseInsensitive);
        health.rawSummary = infoErr.trimmed();
        addIssue(issuesOut,
                 Severity::Error,
                 health.missingBackingFile ? Category::MissingBackingFile : Category::Qcow2Corruption,
                 health.path,
                 health.missingBackingFile
                     ? QStringLiteral("Broken QCOW2 backing chain")
                     : QStringLiteral("qemu-img info failed"),
                 infoErr.trimmed().isEmpty()
                     ? QStringLiteral("Failed to read QCOW2 metadata.")
                     : infoErr.trimmed(),
                 health.missingBackingFile,
                 health.missingBackingFile
                     ? QStringLiteral("Rebase backing file path with qemu-img rebase -u.")
                     : QStringLiteral("Backup and inspect image with qemu-img check."));
        return health;
    }

    QJsonParseError parseErr{};
    const QJsonDocument infoDoc = QJsonDocument::fromJson(infoOut.toUtf8(), &parseErr);
    if (parseErr.error == QJsonParseError::NoError && infoDoc.isArray()) {
        const QJsonArray chain = infoDoc.array();
        if (!chain.isEmpty()) {
            const QJsonObject top = chain.first().toObject();
            health.format = top.value(QStringLiteral("format")).toString();
            health.virtualSizeBytes = static_cast<qint64>(top.value(QStringLiteral("virtual-size")).toDouble(0));
            const qint64 jsonActual = static_cast<qint64>(top.value(QStringLiteral("actual-size")).toDouble(0));
            if (jsonActual > 0) {
                health.actualSizeBytes = jsonActual;
            }
        }
        for (const QJsonValue& val : chain) {
            const QJsonObject obj = val.toObject();
            const QString memberPath = obj.value(QStringLiteral("filename")).toString();
            health.backingChain.append(memberPath);
            if (memberPath.isEmpty() || !QFileInfo(memberPath).isFile()) {
                health.missingBackingFile = true;
                addIssue(issuesOut, Severity::Error, Category::MissingBackingFile, health.path,
                         QStringLiteral("Missing backing file in QCOW2 chain"),
                         QStringLiteral("Referenced backing image is missing: %1").arg(memberPath),
                         true,
                         QStringLiteral("Rebase this overlay to a valid backing image."));
            }
            const QJsonObject fmtData =
                obj.value(QStringLiteral("format-specific")).toObject().value(QStringLiteral("data")).toObject();
            if (fmtData.value(QStringLiteral("corrupt")).toBool(false)) {
                health.markedCorrupt = true;
                addIssue(issuesOut, Severity::Error, Category::Qcow2Corruption, memberPath,
                         QStringLiteral("QCOW2 header marked corrupt"),
                         QStringLiteral("Image '%1' has the QCOW2 corrupt bit set.").arg(memberPath),
                         true,
                         QStringLiteral("Backup and run Repair All Errors."));
            }
        }
    }

    // Run qemu-img check --output=json on QCOW2 images
    if (health.format.isEmpty() || health.format == QStringLiteral("qcow2")) {
        int checkExit = -1;
        QString checkOut, checkErr;
        const bool checkRan = runProcessWithOutput(
            qemuImgPath,
            {QStringLiteral("check"), QStringLiteral("--output=json"), health.path},
            60000, &checkExit, &checkOut, &checkErr);
        health.checkExitCode = checkExit;

        QJsonParseError checkParseErr{};
        const QJsonDocument checkDoc = QJsonDocument::fromJson(checkOut.toUtf8(), &checkParseErr);
        if (checkRan && checkParseErr.error == QJsonParseError::NoError && checkDoc.isObject()) {
            const QJsonObject obj = checkDoc.object();
            health.leakedClusters = obj.value(QStringLiteral("leaks")).toInt(0);
            health.corruptions = obj.value(QStringLiteral("corruptions")).toInt(0);
            const int checkErrors = obj.value(QStringLiteral("check-errors")).toInt(0);
            health.rawSummary = QStringLiteral("leaks=%1, corruptions=%2, check-errors=%3")
                                    .arg(health.leakedClusters)
                                    .arg(health.corruptions)
                                    .arg(checkErrors);

            if (health.corruptions > 0 || checkErrors > 0 || checkExit == 2) {
                addIssue(issuesOut, Severity::Error, Category::Qcow2Corruption, health.path,
                         QStringLiteral("QCOW2 structural corruptions detected"),
                         QStringLiteral("qemu-img check reported %1 corruptions and %2 check errors.")
                             .arg(health.corruptions)
                             .arg(checkErrors),
                         true,
                         QStringLiteral("Backup image and run qemu-img check -r all."));
            } else if (health.leakedClusters > 0 || checkExit == 3) {
                addIssue(issuesOut, Severity::Warning, Category::ClusterLeaks, health.path,
                         QStringLiteral("Leaked QCOW2 clusters (%1)").arg(health.leakedClusters),
                         QStringLiteral("Image has %1 leaked clusters wasting disk space (usually from an unclean QEMU exit).")
                             .arg(health.leakedClusters),
                         true,
                         QStringLiteral("Backup image and run Repair Leaks (-r leaks)."));
            }
        } else if (checkExit != 0) {
            health.rawSummary = checkErr.trimmed();
            addIssue(issuesOut, Severity::Error, Category::Qcow2Corruption, health.path,
                     QStringLiteral("qemu-img check failed (exit %1)").arg(checkExit),
                     checkErr.trimmed().isEmpty() ? checkOut.trimmed() : checkErr.trimmed(),
                     true,
                     QStringLiteral("Backup image and run Repair All Errors."));
        } else {
            health.rawSummary = QStringLiteral("Clean (0 leaks, 0 corruptions)");
        }
    }

    return health;
}

bool StorageHealthChecker::inspectRawDiskImage(const QString& rawPath,
                                               QList<StorageIssue>* issuesOut) {
    const QString clean = normalizedCleanPath(rawPath);
    QFile file(clean);
    if (!file.exists()) {
        addIssue(issuesOut, Severity::Warning, Category::MissingFile, clean,
                 QStringLiteral("Raw disk image not found"),
                 QStringLiteral("Expected raw/ext4/GPT image '%1' does not exist.").arg(clean));
        return false;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        addIssue(issuesOut, Severity::Error, Category::Ext4OrGpt, clean,
                 QStringLiteral("Cannot open raw disk image"),
                 file.errorString());
        return false;
    }

    const qint64 sz = file.size();
    bool hasGpt = false;
    if (sz >= 1024) {
        file.seek(512);
        const QByteArray lba1 = file.read(8);
        hasGpt = (lba1 == "EFI PART");
    }

    bool hasExt4 = false;
    if (sz >= 2048) {
        file.seek(1024 + 0x38);
        const QByteArray magic = file.read(2);
        if (magic.size() == 2) {
            const quint8 lo = static_cast<quint8>(magic[0]);
            const quint8 hi = static_cast<quint8>(magic[1]);
            hasExt4 = (lo == 0x53 && hi == 0xEF);
        }
    }

    if (!hasGpt && !hasExt4) {
        addIssue(issuesOut, Severity::Warning, Category::Ext4OrGpt, clean,
                 QStringLiteral("Unrecognized raw partition header"),
                 QStringLiteral("Neither a GPT header ('EFI PART') nor an ext4 superblock magic (0xEF53) was detected at standard offsets."));
        return false;
    }

    return true;
}

bool StorageHealthChecker::inspectFat16SdImage(const QString& sdImagePath,
                                                const QString& mdirPath,
                                                QList<StorageIssue>* issuesOut) {
    const QString clean = normalizedCleanPath(sdImagePath);
    if (clean.isEmpty()) {
        return true;
    }
    QFileInfo fi(clean);
    if (!fi.exists() || !fi.isFile()) {
        addIssue(issuesOut, Severity::Warning, Category::Fat16SdCard, clean,
                 QStringLiteral("Native SD card image missing"),
                 QStringLiteral("Configured FAT16 SD card image does not exist yet: %1").arg(clean),
                 false,
                 QStringLiteral("Recreate SD card image from Settings."));
        return false;
    }
    if (fi.size() < 64 * 1024) {
        addIssue(issuesOut, Severity::Error, Category::Fat16SdCard, clean,
                 QStringLiteral("FAT16 SD card image truncated"),
                 QStringLiteral("SD card image size (%1 bytes) is too small to hold a valid FAT16 filesystem.").arg(fi.size()),
                 false,
                 QStringLiteral("Recreate SD card image from Settings."));
        return false;
    }

    if (!mdirPath.isEmpty() && QFileInfo::exists(mdirPath)) {
        int code = -1;
        QString out, err;
        const bool ran = runProcessWithOutput(
            mdirPath, {QStringLiteral("-i"), clean, QStringLiteral("::/")},
            10000, &code, &out, &err);
        if (!ran || code != 0) {
            addIssue(issuesOut, Severity::Error, Category::Fat16SdCard, clean,
                     QStringLiteral("FAT16 directory verification failed"),
                     err.trimmed().isEmpty() ? out.trimmed() : err.trimmed(),
                     false,
                     QStringLiteral("Recreate SD card image from Settings."));
            return false;
        }
    }
    return true;
}

StorageHealthChecker::StorageHealthReport StorageHealthChecker::inspectAll(
    const QString& qemuImgPath,
    const QString& sdImagePath,
    const QString& sharedFolderPath,
    const QString& mdirPath,
    const QStringList& extraImagePaths) {
    StorageHealthReport report;

    QSet<QString> seenImages;
    auto inspectUniqueQcow2 = [&](const QString& candidate) {
        const QString clean = normalizedCleanPath(candidate);
        if (clean.isEmpty() || seenImages.contains(clean)) {
            return;
        }
        seenImages.insert(clean);
        report.images.append(inspectQcow2(clean, qemuImgPath, &report.issues));
    };

    const QString configuredMain = AndroidStorageManager::configuredMainOverlayPath();
    if (!configuredMain.isEmpty() && QFileInfo::exists(configuredMain)) {
        inspectUniqueQcow2(configuredMain);
    }
    const QString selectedMain =
        QString::fromStdString(core::ConfigManager::getSelectedMainStorageOverlay());
    if (!selectedMain.isEmpty()) {
        inspectUniqueQcow2(selectedMain);
    }

    const QStringList scanDirs = {
        AndroidStorageManager::overlayDirectory(),
        AndroidStorageManager::snapshotDirectory()
    };
    for (const QString& dirPath : scanDirs) {
        QDir dir(dirPath);
        if (!dir.exists()) {
            continue;
        }
        const QFileInfoList files = dir.entryInfoList(
            {QStringLiteral("*.qcow2")}, QDir::Files | QDir::Readable, QDir::Name);
        for (const QFileInfo& fi : files) {
            inspectUniqueQcow2(fi.absoluteFilePath());
        }
    }

    for (const QString& extra : extraImagePaths) {
        const QString clean = normalizedCleanPath(extra);
        if (clean.endsWith(QStringLiteral(".qcow2"), Qt::CaseInsensitive)) {
            inspectUniqueQcow2(clean);
        } else if (!clean.isEmpty()) {
            inspectRawDiskImage(clean, &report.issues);
        }
    }

    // Scan ephemeral session overlays
    const QString sessionDirPath = AndroidStorageManager::sessionDirectory();
    QDir sessionDir(sessionDirPath);
    if (sessionDir.exists()) {
        const QFileInfoList sessionFiles = sessionDir.entryInfoList(
            {QStringLiteral("session_overlay_*.qcow2")}, QDir::Files, QDir::Time);
        for (const QFileInfo& fi : sessionFiles) {
            report.orphanSessionOverlays.append(fi.absoluteFilePath());
            report.orphanSessionBytes += fi.size();
        }
        if (!report.orphanSessionOverlays.isEmpty()) {
            addIssue(&report.issues, Severity::Warning, Category::OrphanSession, sessionDirPath,
                     QStringLiteral("%1 leftover session overlay(s) (%2 MB)")
                         .arg(report.orphanSessionOverlays.size())
                         .arg(report.orphanSessionBytes / (1024.0 * 1024.0), 0, 'f', 1),
                     QStringLiteral("Abandoned disposable overlays remain in %1.").arg(sessionDirPath),
                     true,
                     QStringLiteral("Clean Orphan Sessions to reclaim disk space."));
        }
    }

    // Check storage lockfiles
    const QString lockDirPath = storageLockDirectory();
    QDir lockDir(lockDirPath);
    if (lockDir.exists()) {
        const QFileInfoList locks = lockDir.entryInfoList(
            {QStringLiteral("*.lock")}, QDir::Files, QDir::Name);
        for (const QFileInfo& fi : locks) {
            QLockFile probe(fi.absoluteFilePath());
            probe.setStaleLockTime(0);
            if (probe.tryLock(0)) {
                probe.unlock();
                report.staleLockFiles.append(fi.absoluteFilePath());
            }
        }
        if (!report.staleLockFiles.isEmpty()) {
            addIssue(&report.issues, Severity::Warning, Category::StaleLock, lockDirPath,
                     QStringLiteral("%1 stale storage lockfile(s)").arg(report.staleLockFiles.size()),
                     QStringLiteral("Lockfiles left behind by crashed processes can be safely removed."),
                     true,
                     QStringLiteral("Clear Stale Locks."));
        }
    }

    // Check shared folder if provided
    if (!sharedFolderPath.trimmed().isEmpty()) {
        QFileInfo sf(sharedFolderPath);
        if (!sf.exists() || !sf.isDir()) {
            addIssue(&report.issues, Severity::Warning, Category::SharedFolder, sharedFolderPath,
                     QStringLiteral("Shared folder path does not exist"),
                     QStringLiteral("Configured host shared folder '%1' is missing.").arg(sharedFolderPath));
        }
    }

    // Check SD card image if provided
    if (!sdImagePath.trimmed().isEmpty()) {
        inspectFat16SdImage(sdImagePath, mdirPath, &report.issues);
    }

    for (const StorageIssue& issue : report.issues) {
        if (issue.severity == Severity::Error) {
            report.errorCount++;
        } else if (issue.severity == Severity::Warning) {
            report.warningCount++;
        }
    }
    report.healthy = (report.errorCount == 0);
    return report;
}

StorageHealthChecker::StorageRepairResult StorageHealthChecker::backupImage(
    const QString& imagePath) {
    StorageRepairResult result;
    const QString clean = normalizedCleanPath(imagePath);
    QFileInfo srcInfo(clean);
    if (!srcInfo.exists() || !srcInfo.isFile()) {
        result.message = QStringLiteral("Cannot backup missing image: %1").arg(clean);
        return result;
    }

    const QString backupDirPath = srcInfo.dir().filePath(QStringLiteral("backups"));
    if (!QDir().mkpath(backupDirPath)) {
        result.message = QStringLiteral("Failed to create backup directory: %1").arg(backupDirPath);
        return result;
    }

    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    QString destPath = QDir(backupDirPath).filePath(
        QStringLiteral("%1.%2.bak").arg(srcInfo.fileName(), stamp));
    int suffix = 1;
    while (QFileInfo::exists(destPath)) {
        destPath = QDir(backupDirPath).filePath(
            QStringLiteral("%1.%2_%3.bak").arg(srcInfo.fileName(), stamp).arg(suffix++));
    }

    if (!QFile::copy(clean, destPath)) {
        result.message = QStringLiteral("Failed to copy '%1' to backup '%2'.").arg(clean, destPath);
        return result;
    }

    result.success = true;
    result.backupPath = QDir::cleanPath(destPath);
    result.message = QStringLiteral("Backup created at %1").arg(result.backupPath);
    return result;
}

StorageHealthChecker::StorageRepairResult StorageHealthChecker::repairQcow2(
    const QString& imagePath,
    const QString& qemuImgPath,
    bool repairAllErrors) {
    StorageRepairResult result;
    const QString clean = normalizedCleanPath(imagePath);

    QString lockError;
    auto lock = AndroidStorageManager::acquireExclusiveLock(clean, &lockError);
    if (!lock) {
        result.message = lockError.isEmpty()
            ? QStringLiteral("Cannot repair image while it is locked by another process.")
            : lockError;
        return result;
    }

    const StorageRepairResult backup = backupImage(clean);
    if (!backup.success) {
        return backup;
    }
    result.backupPath = backup.backupPath;

    const QString modeArg = repairAllErrors ? QStringLiteral("all") : QStringLiteral("leaks");
    int exitCode = -1;
    QString stdOut, stdErr;
    const bool ran = runProcessWithOutput(
        qemuImgPath,
        {QStringLiteral("check"), QStringLiteral("-r"), modeArg, clean},
        120000, &exitCode, &stdOut, &stdErr);

    result.commandOutput = (stdOut + QStringLiteral("\n") + stdErr).trimmed();
    // qemu-img check -r leaks returns 0 if clean/fixed, 2 if corruptions remain, 3 if leaks fixed/remain
    if (!ran || (exitCode != 0 && !(exitCode == 3 && !repairAllErrors))) {
        result.success = false;
        result.message = QStringLiteral("qemu-img check -r %1 returned exit %2. Backup preserved at %3.")
                             .arg(modeArg)
                             .arg(exitCode)
                             .arg(result.backupPath);
        return result;
    }

    result.success = true;
    result.message = QStringLiteral("Repair (%1) completed cleanly. Backup saved to %2.")
                         .arg(modeArg, result.backupPath);
    return result;
}

StorageHealthChecker::StorageRepairResult StorageHealthChecker::rebaseQcow2Backing(
    const QString& imagePath,
    const QString& newBackingPath,
    const QString& backingFormat,
    const QString& qemuImgPath) {
    StorageRepairResult result;
    const QString clean = normalizedCleanPath(imagePath);
    const QString cleanBacking = normalizedCleanPath(newBackingPath);

    if (cleanBacking.isEmpty() || !QFileInfo::exists(cleanBacking)) {
        result.message = QStringLiteral("Target backing image does not exist: %1").arg(cleanBacking);
        return result;
    }

    QString lockError;
    auto lock = AndroidStorageManager::acquireExclusiveLock(clean, &lockError);
    if (!lock) {
        result.message = lockError;
        return result;
    }

    const StorageRepairResult backup = backupImage(clean);
    if (!backup.success) {
        return backup;
    }
    result.backupPath = backup.backupPath;

    int exitCode = -1;
    QString stdOut, stdErr;
    const QString fmt = backingFormat.trimmed().isEmpty() ? QStringLiteral("raw") : backingFormat.trimmed();
    const bool ran = runProcessWithOutput(
        qemuImgPath,
        {QStringLiteral("rebase"), QStringLiteral("-u"),
         QStringLiteral("-b"), cleanBacking,
         QStringLiteral("-F"), fmt, clean},
        30000, &exitCode, &stdOut, &stdErr);

    result.commandOutput = (stdOut + QStringLiteral("\n") + stdErr).trimmed();
    if (!ran || exitCode != 0) {
        result.success = false;
        result.message = QStringLiteral("qemu-img rebase failed (exit %1). Backup preserved at %2.")
                             .arg(exitCode)
                             .arg(result.backupPath);
        return result;
    }

    result.success = true;
    result.message = QStringLiteral("Backing chain updated to %1. Backup saved to %2.")
                         .arg(cleanBacking, result.backupPath);
    return result;
}

int StorageHealthChecker::cleanOrphanSessions(const QStringList& orphanPaths,
                                              qint64* bytesFreedOut) {
    int removed = 0;
    qint64 freed = 0;
    for (const QString& path : orphanPaths) {
        QFileInfo fi(path);
        const qint64 sz = fi.exists() ? fi.size() : 0;
        QString lockErr;
        auto lock = AndroidStorageManager::acquireExclusiveLock(path, &lockErr);
        if (!lock) {
            continue;
        }
        lock.reset();
        if (QFile::remove(path)) {
            removed++;
            freed += sz;
        }
    }
    if (bytesFreedOut) {
        *bytesFreedOut = freed;
    }
    return removed;
}

int StorageHealthChecker::clearStaleLocks(const QStringList& lockPaths) {
    int removed = 0;
    for (const QString& path : lockPaths) {
        if (QFile::remove(path)) {
            removed++;
        }
    }
    return removed;
}
