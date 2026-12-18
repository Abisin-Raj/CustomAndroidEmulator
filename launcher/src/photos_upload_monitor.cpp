#include "photos_upload_monitor.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>

namespace {

constexpr int kDefaultPollIntervalMs = 20000;
constexpr int kActivePollIntervalMs = 8000;
constexpr int kMaxTrayTooltipLength = 127;

bool isTransientAdbError(const QString& text) {
    const QString lower = text.toLower();
    return lower.contains(QStringLiteral("not found")) ||
           lower.contains(QStringLiteral("offline")) ||
           lower.contains(QStringLiteral("no devices")) ||
           lower.contains(QStringLiteral("closed")) ||
           lower.contains(QStringLiteral("cannot connect")) ||
           lower.contains(QStringLiteral("protocol fault")) ||
           lower.contains(QStringLiteral("connection reset")) ||
           lower.contains(QStringLiteral("unauthorized"));
}

} // namespace

QString PhotosUploadMonitor::Status::formatActivityText() const {
    if (total <= 0) {
        return QStringLiteral("Photos: 0 of 0 photos");
    }
    if (remaining <= 0) {
        return QStringLiteral("Photos: Synced (%1 of %1 photos)").arg(total);
    }
    if (unhashed > 0 && inFlight == 0) {
        const int hashed = qBound(0, total - unhashed, total);
        return QStringLiteral("Photos: Hashing %1 of %2 photos")
            .arg(hashed)
            .arg(total);
    }
    const int uploaded = qBound(0, total - remaining, total);
    return QStringLiteral("Photos: Uploading %1 of %2 photos")
        .arg(uploaded)
        .arg(total);
}

QString PhotosUploadMonitor::Status::formatSummary() const {
    switch (state) {
    case State::VmStopped:
        return QStringLiteral("Photos: VM stopped");
    case State::Checking:
        return QStringLiteral("Photos: Checking library...");
    case State::Available: {
        const QString base = formatActivityText();
        return stale ? QStringLiteral("%1 (stale)").arg(base) : base;
    }
    case State::WaitingForAdb:
        if (stale) {
            return QStringLiteral("%1 (offline)").arg(formatActivityText());
        }
        return QStringLiteral("Photos: Waiting for ADB...");
    case State::Unavailable:
        if (stale) {
            return QStringLiteral("%1 (stale)").arg(formatActivityText());
        }
        if (!detail.isEmpty()) {
            return QStringLiteral("Photos: unavailable (%1)").arg(detail);
        }
        return QStringLiteral("Photos: unavailable");
    }
    return QStringLiteral("Photos: unavailable");
}

QString PhotosUploadMonitor::Status::formatTrayTooltip() const {
    QString tip = QStringLiteral("Custom Android Emulator\n%1")
                      .arg(formatSummary());
    if (tip.size() > kMaxTrayTooltipLength) {
        tip.truncate(kMaxTrayTooltipLength - 3);
        tip.append(QStringLiteral("..."));
    }
    return tip;
}

PhotosUploadMonitor::PhotosUploadMonitor(QObject* parent)
    : QObject(parent), m_pollTimer(new QTimer(this)) {
    m_pollTimer->setInterval(kDefaultPollIntervalMs);
    connect(m_pollTimer, &QTimer::timeout, this, &PhotosUploadMonitor::pollNow);
}

PhotosUploadMonitor::~PhotosUploadMonitor() {
    ++m_generation;
    m_active = false;
    if (m_pollTimer) {
        m_pollTimer->stop();
    }
    cancelActiveProcess();
}

void PhotosUploadMonitor::setPollIntervalMs(int intervalMs) {
    if (m_pollTimer && intervalMs >= 1000) {
        m_pollTimer->setInterval(intervalMs);
    }
}

void PhotosUploadMonitor::start(const QString& adbSerial) {
    const QString trimmed = adbSerial.trimmed();
    if (trimmed.isEmpty()) {
        stop();
        return;
    }

    const bool serialChanged = (m_adbSerial != trimmed);
    m_adbSerial = trimmed;
    m_adbPath = findAdbExecutable();

    if (!m_active || serialChanged) {
        ++m_generation;
        cancelActiveProcess();
        m_active = true;
        m_hasValidCount = false;
        m_lastRemaining = 0;
        m_lastTotal = 0;
        m_lastUnhashed = 0;
        m_lastInFlight = 0;
        m_lastPhotosRunning = false;

        Status initial;
        initial.state = Status::State::Checking;
        setStatus(initial);
    }

    if (!m_pollTimer->isActive()) {
        m_pollTimer->start();
    }
    pollNow();
}

void PhotosUploadMonitor::stop() {
    ++m_generation;
    m_active = false;
    m_adbSerial.clear();
    m_hasValidCount = false;
    m_lastRemaining = 0;
    m_lastTotal = 0;
    m_lastUnhashed = 0;
    m_lastInFlight = 0;
    m_lastPhotosRunning = false;
    if (m_pollTimer) {
        m_pollTimer->stop();
        m_pollTimer->setInterval(kDefaultPollIntervalMs);
    }
    cancelActiveProcess();

    Status stopped;
    stopped.state = Status::State::VmStopped;
    setStatus(stopped);
}

void PhotosUploadMonitor::cancelActiveProcess() {
    if (!m_process) {
        return;
    }
    QProcess* proc = m_process.data();
    m_process.clear();
    proc->disconnect(this);
    if (proc->state() != QProcess::NotRunning) {
        proc->kill();
        proc->waitForFinished(1000);
    }
    proc->deleteLater();
}

void PhotosUploadMonitor::setStatus(const Status& status) {
    if (m_status == status) {
        return;
    }
    m_status = status;
    emit statusChanged(m_status);
}

QString PhotosUploadMonitor::findAdbExecutable() {
    QString adb = QStandardPaths::findExecutable(QStringLiteral("adb.exe"));
    if (!adb.isEmpty()) {
        return QDir::cleanPath(adb);
    }
    adb = QStandardPaths::findExecutable(QStringLiteral("adb"));
    if (!adb.isEmpty()) {
        return QDir::cleanPath(adb);
    }

    const QString localAppData = qEnvironmentVariable("LOCALAPPDATA").trimmed();
    QStringList fallbacks;
    if (!localAppData.isEmpty()) {
        fallbacks << QDir(localAppData)
                         .filePath(QStringLiteral("Android/Sdk/platform-tools/adb.exe"));
    }
    fallbacks << QDir::home().filePath(QStringLiteral("platform-tools/adb.exe"));

    for (const QString& candidate : fallbacks) {
        if (QFileInfo::exists(candidate)) {
            return QDir::cleanPath(candidate);
        }
    }
    return {};
}

QByteArray PhotosUploadMonitor::buildGuestQueryScript() {
    return QByteArrayLiteral(
        "if [ \"$(id -u)\" -ne 0 ]; then\n"
        "  echo 'ERR:NOT_ROOT'\n"
        "  exit 0\n"
        "fi\n"
        "prefs='/data/data/com.google.android.apps.photos/shared_prefs/photos.backup.backup_prefs.xml'\n"
        "dbdir='/data/data/com.google.android.apps.photos/databases'\n"
        "if [ ! -f \"$prefs\" ]; then\n"
        "  echo 'ERR:NO_PREFS'\n"
        "  exit 0\n"
        "fi\n"
        "acct=\"$(sed -n 's/.*name=\"backup_prefs_account_id\" value=\"\\([0-9][0-9]*\\)\".*/\\1/p' \"$prefs\" | head -n 1)\"\n"
        "case \"$acct\" in\n"
        "  ''|*[!0-9]*)\n"
        "    echo 'ERR:NO_ACCOUNT'\n"
        "    exit 0\n"
        "    ;;\n"
        "esac\n"
        "db=\"${dbdir}/gphotos${acct}.db\"\n"
        "msedb=\"${dbdir}/media_store_extras\"\n"
        "if [ ! -f \"$db\" ]; then\n"
        "  echo 'ERR:NO_DB'\n"
        "  exit 0\n"
        "fi\n"
        "if ! command -v sqlite3 >/dev/null 2>&1; then\n"
        "  echo 'ERR:NO_SQLITE3'\n"
        "  exit 0\n"
        "fi\n"
        "if [ -f \"$msedb\" ]; then\n"
        "  out=\"$(sqlite3 \"file:${db}?mode=ro\" <<SQL\n"
        ".timeout 2000\n"
        ".headers off\n"
        ".mode list\n"
        ".separator |\n"
        "ATTACH 'file:${msedb}?mode=ro' AS mse;\n"
        "SELECT\n"
        "  COALESCE(SUM(CASE WHEN NOT EXISTS (\n"
        "    SELECT 1 FROM remote_media r\n"
        "    WHERE r.dedup_key = l.dedup_key\n"
        "      AND r.state = 0\n"
        "      AND r.partial_backup = 0\n"
        "      AND r.upload_status = 100\n"
        "  ) THEN 1 ELSE 0 END), 0),\n"
        "  COUNT(*),\n"
        "  COALESCE(SUM(CASE WHEN (l.dedup_key IS NULL OR l.dedup_key = '' OR l.dedup_key LIKE 'fake:%')\n"
        "                     AND NOT EXISTS (\n"
        "                       SELECT 1 FROM mse.media_store_extension m\n"
        "                       WHERE m.id = l.media_store_id\n"
        "                         AND m.fingerprint IS NOT NULL\n"
        "                         AND m.fingerprint != ''\n"
        "                     ) THEN 1 ELSE 0 END), 0),\n"
        "  COALESCE(SUM(CASE WHEN l.dedup_key IS NOT NULL AND l.dedup_key != '' AND l.dedup_key NOT LIKE 'fake:%' AND EXISTS (\n"
        "    SELECT 1 FROM remote_media r\n"
        "    WHERE r.dedup_key = l.dedup_key\n"
        "      AND r.state = 0\n"
        "      AND (r.partial_backup != 0 OR (r.upload_status > 0 AND r.upload_status < 100))\n"
        "  ) THEN 1 ELSE 0 END), 0)\n"
        "FROM local_media l\n"
        "WHERE l.trash_timestamp IS NULL\n"
        "  AND (l.in_camera_folder = 1\n"
        "       OR EXISTS (SELECT 1 FROM backup_folders bf WHERE bf.bucket_id = l.bucket_id));\n"
        "SQL\n"
        ")\"\n"
        "else\n"
        "  out=\"$(sqlite3 \"file:${db}?mode=ro\" <<'SQL'\n"
        ".timeout 2000\n"
        ".headers off\n"
        ".mode list\n"
        ".separator |\n"
        "SELECT\n"
        "  COALESCE(SUM(CASE WHEN NOT EXISTS (\n"
        "    SELECT 1 FROM remote_media r\n"
        "    WHERE r.dedup_key = l.dedup_key\n"
        "      AND r.state = 0\n"
        "      AND r.partial_backup = 0\n"
        "      AND r.upload_status = 100\n"
        "  ) THEN 1 ELSE 0 END), 0),\n"
        "  COUNT(*),\n"
        "  COALESCE(SUM(CASE WHEN l.dedup_key IS NULL OR l.dedup_key = '' OR l.dedup_key LIKE 'fake:%' THEN 1 ELSE 0 END), 0),\n"
        "  COALESCE(SUM(CASE WHEN l.dedup_key IS NOT NULL AND l.dedup_key != '' AND l.dedup_key NOT LIKE 'fake:%' AND EXISTS (\n"
        "    SELECT 1 FROM remote_media r\n"
        "    WHERE r.dedup_key = l.dedup_key\n"
        "      AND r.state = 0\n"
        "      AND (r.partial_backup != 0 OR (r.upload_status > 0 AND r.upload_status < 100))\n"
        "  ) THEN 1 ELSE 0 END), 0)\n"
        "FROM local_media l\n"
        "WHERE l.trash_timestamp IS NULL\n"
        "  AND (l.in_camera_folder = 1\n"
        "       OR EXISTS (SELECT 1 FROM backup_folders bf WHERE bf.bucket_id = l.bucket_id));\n"
        "SQL\n"
        ")\"\n"
        "fi\n"
        "rc=$?\n"
        "if [ \"$rc\" -ne 0 ] || [ -z \"$out\" ]; then\n"
        "  echo 'ERR:QUERY_FAILED'\n"
        "  exit 0\n"
        "fi\n"
        "active=0\n"
        "if ps -A 2>/dev/null | grep -q 'com\\.google\\.android\\.apps\\.photos'; then\n"
        "  active=1\n"
        "fi\n"
        "echo \"OK:${out}|${active}\"\n");
}

PhotosUploadMonitor::Status PhotosUploadMonitor::parseQueryOutput(
    int exitCode, const QString& stdOut, const QString& stdErr) {
    Status result;
    const QString combined = stdOut + QLatin1Char('\n') + stdErr;
    if (exitCode != 0) {
        if (isTransientAdbError(combined)) {
            result.state = Status::State::WaitingForAdb;
            return result;
        }
        result.state = Status::State::Unavailable;
        result.detail = QStringLiteral("adb error");
        return result;
    }

    static const QRegularExpression okRegex(
        QStringLiteral("^OK:([0-9]+)\\|([0-9]+)(?:\\|([0-9]+)\\|([0-9]+)\\|([01]))?$"));
    const QStringList lines = stdOut.split(QRegularExpression(QStringLiteral("\\r?\\n")),
                                           Qt::SkipEmptyParts);
    for (const QString& rawLine : lines) {
        const QString line = rawLine.trimmed();
        const QRegularExpressionMatch match = okRegex.match(line);
        if (match.hasMatch()) {
            bool remOk = false;
            bool totOk = false;
            const int remaining = match.captured(1).toInt(&remOk);
            const int total = match.captured(2).toInt(&totOk);
            if (remOk && totOk && remaining >= 0 && total >= remaining) {
                result.state = Status::State::Available;
                result.remaining = remaining;
                result.total = total;
                if (!match.captured(3).isEmpty()) {
                    result.unhashed = qBound(0, match.captured(3).toInt(), total);
                    result.inFlight = qBound(0, match.captured(4).toInt(), remaining);
                    result.photosRunning = (match.captured(5) == QLatin1String("1"));
                } else {
                    result.photosRunning = true;
                }
                return result;
            }
            result.state = Status::State::Unavailable;
            result.detail = QStringLiteral("bad count");
            return result;
        }
        if (line == QStringLiteral("ERR:NOT_ROOT")) {
            result.state = Status::State::Unavailable;
            result.detail = QStringLiteral("root ADB required");
            return result;
        }
        if (line == QStringLiteral("ERR:NO_PREFS")) {
            result.state = Status::State::Unavailable;
            result.detail = QStringLiteral("backup prefs missing");
            return result;
        }
        if (line == QStringLiteral("ERR:NO_ACCOUNT")) {
            result.state = Status::State::Unavailable;
            result.detail = QStringLiteral("no backup account");
            return result;
        }
        if (line == QStringLiteral("ERR:NO_DB")) {
            result.state = Status::State::Unavailable;
            result.detail = QStringLiteral("Photos DB missing");
            return result;
        }
        if (line == QStringLiteral("ERR:NO_SQLITE3")) {
            result.state = Status::State::Unavailable;
            result.detail = QStringLiteral("sqlite3 missing");
            return result;
        }
        if (line == QStringLiteral("ERR:QUERY_FAILED")) {
            result.state = Status::State::Unavailable;
            result.detail = QStringLiteral("query failed");
            return result;
        }
    }

    if (isTransientAdbError(combined)) {
        result.state = Status::State::WaitingForAdb;
        return result;
    }
    result.state = Status::State::Unavailable;
    result.detail = QStringLiteral("unexpected output");
    return result;
}

void PhotosUploadMonitor::pollNow() {
    if (!m_active || m_adbSerial.isEmpty() || m_process) {
        return;
    }

    if (m_adbPath.isEmpty()) {
        m_adbPath = findAdbExecutable();
    }
    if (m_adbPath.isEmpty()) {
        Status missing;
        missing.state = Status::State::Unavailable;
        missing.detail = QStringLiteral("adb not found");
        setStatus(missing);
        return;
    }

    auto* process = new QProcess(this);
    m_process = process;
    const uint64_t generation = m_generation;
    const QByteArray script = buildGuestQueryScript();

    connect(process, &QProcess::started, this, [process, script]() {
        process->write(script);
        process->closeWriteChannel();
    });

    connect(process,
            qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this,
            [this, process, generation](int exitCode, QProcess::ExitStatus exitStatus) {
                const QString stdOut = QString::fromUtf8(process->readAllStandardOutput());
                const QString stdErr = QString::fromUtf8(process->readAllStandardError());
                if (m_process == process) {
                    m_process.clear();
                }
                process->deleteLater();

                if (!m_active || generation != m_generation) {
                    return;
                }

                Status parsed;
                if (exitStatus != QProcess::NormalExit) {
                    parsed.state = Status::State::WaitingForAdb;
                } else {
                    parsed = parseQueryOutput(exitCode, stdOut, stdErr);
                }

                if (parsed.state == Status::State::Available) {
                    m_hasValidCount = true;
                    m_lastRemaining = parsed.remaining;
                    m_lastTotal = parsed.total;
                    m_lastUnhashed = parsed.unhashed;
                    m_lastInFlight = parsed.inFlight;
                    m_lastPhotosRunning = parsed.photosRunning;
                    setPollIntervalMs(parsed.remaining > 0 ? kActivePollIntervalMs
                                                           : kDefaultPollIntervalMs);
                } else if (m_hasValidCount) {
                    parsed.remaining = m_lastRemaining;
                    parsed.total = m_lastTotal;
                    parsed.unhashed = m_lastUnhashed;
                    parsed.inFlight = m_lastInFlight;
                    parsed.photosRunning = m_lastPhotosRunning;
                    parsed.stale = true;
                }
                setStatus(parsed);
                if (exitStatus == QProcess::NormalExit &&
                    parsed.state == Status::State::WaitingForAdb) {
                    emit adbReconnectRequested();
                }
            });

    connect(process, &QProcess::errorOccurred, this,
            [this, process, generation](QProcess::ProcessError error) {
                if (error != QProcess::FailedToStart) {
                    return;
                }
                if (m_process == process) {
                    m_process.clear();
                }
                process->deleteLater();

                if (!m_active || generation != m_generation) {
                    return;
                }

                Status failed;
                failed.state = Status::State::Unavailable;
                failed.detail = QStringLiteral("adb launch failed");
                if (m_hasValidCount) {
                    failed.remaining = m_lastRemaining;
                    failed.total = m_lastTotal;
                    failed.unhashed = m_lastUnhashed;
                    failed.inFlight = m_lastInFlight;
                    failed.photosRunning = m_lastPhotosRunning;
                    failed.stale = true;
                }
                setStatus(failed);
            });

    QTimer::singleShot(m_timeoutMs, process, [process]() {
        if (process->state() != QProcess::NotRunning) {
            process->kill();
        }
    });

    process->start(m_adbPath, {QStringLiteral("-s"), m_adbSerial,
                               QStringLiteral("shell"), QStringLiteral("sh")});
}
