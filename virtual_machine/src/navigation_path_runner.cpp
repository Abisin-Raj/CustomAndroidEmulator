#include "virtual_machine/navigation_path_runner.h"
#include "virtual_machine/vm_manager.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <QXmlStreamReader>
#include <algorithm>
#include <cmath>

NavigationPathRunner::NavigationPathRunner(VmManager* vmManager, QObject* parent)
    : QObject(parent), m_vmManager(vmManager) {
    m_stepTimer = new QTimer(this);
    m_stepTimer->setSingleShot(true);
}

NavigationPathRunner::~NavigationPathRunner() {
    stop();
}

QString NavigationPathRunner::defaultPathsDirectory() {
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::currentPath();
    return QDir(base).filePath(QStringLiteral("nav_paths"));
}

QString NavigationPathRunner::findAdbExecutable() {
    QString adb = QStandardPaths::findExecutable(QStringLiteral("adb.exe"));
    if (!adb.isEmpty()) return QDir::cleanPath(adb);
    adb = QStandardPaths::findExecutable(QStringLiteral("adb"));
    if (!adb.isEmpty()) return QDir::cleanPath(adb);
    const QString fallback = QDir::home().filePath(QStringLiteral("platform-tools/adb.exe"));
    if (QFileInfo::exists(fallback)) return QDir::cleanPath(fallback);
    return {};
}

QString NavigationPathRunner::stepTypeToString(StepType t) {
    switch (t) {
        case StepType::LaunchActivity: return QStringLiteral("launch_activity");
        case StepType::WaitMs: return QStringLiteral("wait_ms");
        case StepType::WaitFocus: return QStringLiteral("wait_focus");
        case StepType::KeyEvent: return QStringLiteral("key_event");
        case StepType::NormalizedTap: return QStringLiteral("normalized_tap");
        case StepType::NormalizedSwipe: return QStringLiteral("normalized_swipe");
        case StepType::UiNodeTap: return QStringLiteral("ui_node_tap");
        case StepType::ShellCommand: return QStringLiteral("shell_command");
    }
    return QStringLiteral("wait_ms");
}

NavigationPathRunner::StepType NavigationPathRunner::stringToStepType(const QString& s) {
    const QString k = s.trimmed().toLower();
    if (k == QStringLiteral("launch_activity")) return StepType::LaunchActivity;
    if (k == QStringLiteral("wait_focus")) return StepType::WaitFocus;
    if (k == QStringLiteral("key_event")) return StepType::KeyEvent;
    if (k == QStringLiteral("normalized_tap")) return StepType::NormalizedTap;
    if (k == QStringLiteral("normalized_swipe")) return StepType::NormalizedSwipe;
    if (k == QStringLiteral("ui_node_tap")) return StepType::UiNodeTap;
    if (k == QStringLiteral("shell_command")) return StepType::ShellCommand;
    return StepType::WaitMs;
}

QPoint NavigationPathRunner::scaleNormalizedPoint(double xNorm, double yNorm, int fbWidth, int fbHeight) {
    const double cx = std::clamp(xNorm, 0.0, 1.0);
    const double cy = std::clamp(yNorm, 0.0, 1.0);
    const int w = std::max(1, fbWidth);
    const int h = std::max(1, fbHeight);
    return QPoint(
        std::clamp(static_cast<int>(std::llround(cx * static_cast<double>(w - 1))), 0, w - 1),
        std::clamp(static_cast<int>(std::llround(cy * static_cast<double>(h - 1))), 0, h - 1));
}

bool NavigationPathRunner::findUiNodeCenterInXml(const QString& xmlText,
                                                 const QString& query,
                                                 QPoint& outCenter) {
    if (xmlText.trimmed().isEmpty() || query.trimmed().isEmpty()) {
        return false;
    }
    static const QRegularExpression boundsRe(
        QStringLiteral("\\[(\\d+),(\\d+)\\]\\[(\\d+),(\\d+)\\]"));
    QXmlStreamReader xml(xmlText);
    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement() || xml.name() != QLatin1String("node")) {
            continue;
        }
        const auto attrs = xml.attributes();
        const QString resId = attrs.value(QStringLiteral("resource-id")).toString();
        const QString text = attrs.value(QStringLiteral("text")).toString();
        const QString desc = attrs.value(QStringLiteral("content-desc")).toString();
        const bool matched =
            resId.contains(query, Qt::CaseInsensitive) ||
            text.contains(query, Qt::CaseInsensitive) ||
            desc.contains(query, Qt::CaseInsensitive);
        if (!matched) continue;

        const QString bounds = attrs.value(QStringLiteral("bounds")).toString();
        const auto m = boundsRe.match(bounds);
        if (m.hasMatch()) {
            const int x1 = m.captured(1).toInt();
            const int y1 = m.captured(2).toInt();
            const int x2 = m.captured(3).toInt();
            const int y2 = m.captured(4).toInt();
            outCenter = QPoint((x1 + x2) / 2, (y1 + y2) / 2);
            return true;
        }
    }
    return false;
}

QByteArray NavigationPathRunner::serializePathJson(const NavigationPath& path) {
    QJsonObject obj;
    obj[QStringLiteral("id")] = path.id;
    obj[QStringLiteral("name")] = path.name;
    obj[QStringLiteral("trigger")] = path.trigger;
    QJsonArray arr;
    for (const auto& s : path.steps) {
        QJsonObject so;
        so[QStringLiteral("type")] = stepTypeToString(s.type);
        so[QStringLiteral("target")] = s.target;
        so[QStringLiteral("x1")] = s.x1;
        so[QStringLiteral("y1")] = s.y1;
        so[QStringLiteral("x2")] = s.x2;
        so[QStringLiteral("y2")] = s.y2;
        so[QStringLiteral("duration_ms")] = s.durationMs;
        so[QStringLiteral("timeout_ms")] = s.timeoutMs;
        arr.append(so);
    }
    obj[QStringLiteral("steps")] = arr;
    return QJsonDocument(obj).toJson(QJsonDocument::Indented);
}

bool NavigationPathRunner::parsePathJson(const QByteArray& json, NavigationPath& outPath) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    const QJsonObject obj = doc.object();
    outPath.id = obj.value(QStringLiteral("id")).toString();
    outPath.name = obj.value(QStringLiteral("name")).toString();
    outPath.trigger = obj.value(QStringLiteral("trigger")).toString(QStringLiteral("manual"));
    outPath.steps.clear();
    const QJsonArray arr = obj.value(QStringLiteral("steps")).toArray();
    for (const QJsonValue& v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject so = v.toObject();
        NavigationStep s;
        s.type = stringToStepType(so.value(QStringLiteral("type")).toString());
        s.target = so.value(QStringLiteral("target")).toString();
        s.x1 = so.value(QStringLiteral("x1")).toDouble(0.5);
        s.y1 = so.value(QStringLiteral("y1")).toDouble(0.5);
        s.x2 = so.value(QStringLiteral("x2")).toDouble(0.5);
        s.y2 = so.value(QStringLiteral("y2")).toDouble(0.5);
        s.durationMs = so.value(QStringLiteral("duration_ms")).toInt(200);
        s.timeoutMs = so.value(QStringLiteral("timeout_ms")).toInt(5000);
        outPath.steps.append(s);
    }
    return !outPath.id.isEmpty() && !outPath.name.isEmpty();
}

QList<NavigationPathRunner::NavigationPath> NavigationPathRunner::builtinPresets() {
    NavigationPath unlockHome;
    unlockHome.id = QStringLiteral("preset_unlock_home");
    unlockHome.name = QStringLiteral("Headless Unlock & Home");
    unlockHome.trigger = QStringLiteral("manual");
    unlockHome.steps = {
        {StepType::KeyEvent, QStringLiteral("HOME"), 0.5, 0.5, 0.5, 0.5, 100, 3000},
        {StepType::NormalizedSwipe, QString(), 0.5, 0.80, 0.5, 0.25, 250, 3000},
        {StepType::KeyEvent, QStringLiteral("HOME"), 0.5, 0.5, 0.5, 0.5, 100, 3000}
    };

    NavigationPath photosHeadless;
    photosHeadless.id = QStringLiteral("preset_photos_headless");
    photosHeadless.name = QStringLiteral("Launch Google Photos (Headless Sync)");
    photosHeadless.trigger = QStringLiteral("on_tray_enter");
    photosHeadless.steps = {
        {StepType::LaunchActivity, QStringLiteral("com.google.android.apps.photos/.home.HomeActivity"), 0.5, 0.5, 0.5, 0.5, 200, 5000},
        {StepType::WaitFocus, QStringLiteral("com.google.android.apps.photos"), 0.5, 0.5, 0.5, 0.5, 500, 8000}
    };

    NavigationPath settingsStorage;
    settingsStorage.id = QStringLiteral("preset_settings_storage");
    settingsStorage.name = QStringLiteral("Open Android Storage Settings");
    settingsStorage.trigger = QStringLiteral("manual");
    settingsStorage.steps = {
        {StepType::ShellCommand, QStringLiteral("am start -a android.settings.INTERNAL_STORAGE_SETTINGS"), 0.5, 0.5, 0.5, 0.5, 200, 5000}
    };

    return {unlockHome, photosHeadless, settingsStorage};
}

QList<NavigationPathRunner::NavigationPath> NavigationPathRunner::loadAllPaths(const QString& directory) {
    const QString dirPath = directory.trimmed().isEmpty() ? defaultPathsDirectory() : directory;
    QDir dir(dirPath);
    if (!dir.exists()) {
        QDir().mkpath(dirPath);
        for (const auto& preset : builtinPresets()) {
            savePath(preset, dirPath);
        }
    }

    QList<NavigationPath> list;
    const QFileInfoList files = dir.entryInfoList(
        {QStringLiteral("*.json")}, QDir::Files | QDir::Readable, QDir::Name);
    for (const QFileInfo& fi : files) {
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly)) continue;
        NavigationPath p;
        if (parsePathJson(f.readAll(), p)) {
            list.append(p);
        }
    }
    return list;
}

bool NavigationPathRunner::savePath(const NavigationPath& path, const QString& directory) {
    if (path.id.trimmed().isEmpty()) return false;
    const QString dirPath = directory.trimmed().isEmpty() ? defaultPathsDirectory() : directory;
    if (!QDir().mkpath(dirPath)) return false;
    QFile f(QDir(dirPath).filePath(path.id + QStringLiteral(".json")));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(serializePathJson(path));
    return true;
}

bool NavigationPathRunner::deletePath(const QString& id, const QString& directory) {
    const QString dirPath = directory.trimmed().isEmpty() ? defaultPathsDirectory() : directory;
    return QFile::remove(QDir(dirPath).filePath(id + QStringLiteral(".json")));
}

void NavigationPathRunner::startPath(const NavigationPath& path) {
    stop();
    if (path.steps.isEmpty()) {
        emit pathFinished(false, QStringLiteral("Navigation path has no steps."));
        return;
    }
    m_activePath = path;
    m_stepIndex = 0;
    m_running = true;
    emit pathStarted(path.name, path.steps.size());
    executeCurrentStep();
}

void NavigationPathRunner::stop() {
    m_running = false;
    if (m_stepTimer) {
        m_stepTimer->stop();
        m_stepTimer->disconnect(this);
    }
    if (m_activeProcess) {
        m_activeProcess->kill();
        m_activeProcess->deleteLater();
        m_activeProcess.clear();
    }
}

void NavigationPathRunner::finish(bool success, const QString& summary) {
    m_running = false;
    emit pathFinished(success, summary);
}

void NavigationPathRunner::advanceStep() {
    if (!m_running) return;
    m_stepIndex++;
    if (m_stepIndex >= m_activePath.steps.size()) {
        finish(true, QStringLiteral("Completed '%1' (%2 steps).")
                         .arg(m_activePath.name)
                         .arg(m_activePath.steps.size()));
        return;
    }
    executeCurrentStep();
}

void NavigationPathRunner::runAdbShellAsync(const QString& shellCmd,
                                           int timeoutMs,
                                           std::function<void(int, const QString&)> callback) {
    const QString adb = findAdbExecutable();
    if (adb.isEmpty() || !m_vmManager) {
        callback(-1, QStringLiteral("adb or VM manager unavailable"));
        return;
    }
    if (m_activeProcess) {
        m_activeProcess->kill();
        m_activeProcess->deleteLater();
    }
    auto* proc = new QProcess(this);
    m_activeProcess = proc;
    proc->setProcessChannelMode(QProcess::MergedChannels);

    auto* watchdog = new QTimer(proc);
    watchdog->setSingleShot(true);
    connect(watchdog, &QTimer::timeout, proc, [proc]() {
        proc->kill();
    });
    watchdog->start(qMax(1000, timeoutMs));

    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [proc, callback](int code, QProcess::ExitStatus) {
                const QString out = QString::fromUtf8(proc->readAll());
                proc->deleteLater();
                callback(code, out);
            });
    proc->start(adb, {QStringLiteral("-s"), m_vmManager->guestAdbSerial(),
                      QStringLiteral("shell"), shellCmd});
}

void NavigationPathRunner::executeCurrentStep() {
    if (!m_running || m_stepIndex >= m_activePath.steps.size()) return;
    const NavigationStep& step = m_activePath.steps[m_stepIndex];
    emit stepProgress(m_stepIndex + 1, m_activePath.steps.size(),
                      QStringLiteral("%1: %2").arg(stepTypeToString(step.type), step.target));

    switch (step.type) {
        case StepType::WaitMs: {
            m_stepTimer->disconnect(this);
            connect(m_stepTimer, &QTimer::timeout, this, &NavigationPathRunner::advanceStep);
            m_stepTimer->start(qMax(50, step.durationMs));
            break;
        }
        case StepType::KeyEvent: {
            if (m_vmManager) {
                const QString t = step.target.trimmed().toUpper();
                if (t == QStringLiteral("BACK")) {
                    m_vmManager->sendHardwareKey(HardwareKey::Back, true);
                    m_vmManager->sendHardwareKey(HardwareKey::Back, false);
                } else if (t == QStringLiteral("HOME")) {
                    m_vmManager->sendHardwareKey(HardwareKey::Home, true);
                    m_vmManager->sendHardwareKey(HardwareKey::Home, false);
                } else if (t == QStringLiteral("RECENTS")) {
                    m_vmManager->sendHardwareKey(HardwareKey::Recents, true);
                    m_vmManager->sendHardwareKey(HardwareKey::Recents, false);
                } else if (t == QStringLiteral("POWER")) {
                    m_vmManager->sendHardwareKey(HardwareKey::Power, true);
                    m_vmManager->sendHardwareKey(HardwareKey::Power, false);
                } else {
                    runAdbShellAsync(QStringLiteral("input keyevent ") + step.target, step.timeoutMs,
                                     [this](int, const QString&) { advanceStep(); });
                    return;
                }
            }
            m_stepTimer->disconnect(this);
            connect(m_stepTimer, &QTimer::timeout, this, &NavigationPathRunner::advanceStep);
            m_stepTimer->start(120);
            break;
        }
        case StepType::NormalizedTap: {
            if (m_vmManager) {
                const QPoint pt = scaleNormalizedPoint(
                    step.x1, step.y1, m_vmManager->guestDisplayWidth(), m_vmManager->guestDisplayHeight());
                m_vmManager->sendPointerEvent(pt.x(), pt.y(), 1);
                m_stepTimer->disconnect(this);
                connect(m_stepTimer, &QTimer::timeout, this, [this, pt]() {
                    if (m_vmManager) m_vmManager->sendPointerEvent(pt.x(), pt.y(), 0);
                    advanceStep();
                });
                m_stepTimer->start(60);
            } else {
                advanceStep();
            }
            break;
        }
        case StepType::NormalizedSwipe: {
            if (m_vmManager) {
                const int w = m_vmManager->guestDisplayWidth();
                const int h = m_vmManager->guestDisplayHeight();
                const QPoint p1 = scaleNormalizedPoint(step.x1, step.y1, w, h);
                const QPoint p2 = scaleNormalizedPoint(step.x2, step.y2, w, h);
                const int dur = qMax(50, step.durationMs);
                runAdbShellAsync(
                    QStringLiteral("input swipe %1 %2 %3 %4 %5")
                        .arg(p1.x()).arg(p1.y()).arg(p2.x()).arg(p2.y()).arg(dur),
                    step.timeoutMs,
                    [this](int, const QString&) { advanceStep(); });
            } else {
                advanceStep();
            }
            break;
        }
        case StepType::LaunchActivity: {
            runAdbShellAsync(QStringLiteral("am start -n ") + step.target, step.timeoutMs,
                             [this](int code, const QString& out) {
                                 if (code != 0) {
                                     finish(false, QStringLiteral("LaunchActivity failed: %1").arg(out.trimmed()));
                                     return;
                                 }
                                 advanceStep();
                             });
            break;
        }
        case StepType::ShellCommand: {
            runAdbShellAsync(step.target, step.timeoutMs,
                             [this](int code, const QString& out) {
                                 if (code != 0) {
                                     finish(false, QStringLiteral("Shell step failed: %1").arg(out.trimmed()));
                                     return;
                                 }
                                 advanceStep();
                             });
            break;
        }
        case StepType::WaitFocus: {
            auto* timer = new QElapsedTimer();
            timer->start();
            std::function<void()> pollFocus;
            pollFocus = [this, step, timer]() {
                if (!m_running) { delete timer; return; }
                runAdbShellAsync(
                    QStringLiteral("dumpsys window windows | grep -E 'mCurrentFocus|mFocusedApp'"),
                    2500,
                    [this, step, timer](int, const QString& out) {
                        if (!m_running) { delete timer; return; }
                        if (out.contains(step.target, Qt::CaseInsensitive)) {
                            delete timer;
                            advanceStep();
                            return;
                        }
                        if (timer->elapsed() >= step.timeoutMs) {
                            delete timer;
                            finish(false, QStringLiteral("Timed out waiting for focus '%1'.").arg(step.target));
                            return;
                        }
                        m_stepTimer->disconnect(this);
                        connect(m_stepTimer, &QTimer::timeout, this, [this]() { executeCurrentStep(); });
                        m_stepTimer->start(400);
                    });
            };
            pollFocus();
            break;
        }
        case StepType::UiNodeTap: {
            runAdbShellAsync(
                QStringLiteral("uiautomator dump /data/local/tmp/_nav_ui.xml >/dev/null 2>&1 && cat /data/local/tmp/_nav_ui.xml"),
                step.timeoutMs,
                [this, step](int, const QString& xmlOut) {
                    QPoint center;
                    if (!findUiNodeCenterInXml(xmlOut, step.target, center)) {
                        finish(false, QStringLiteral("UI node '%1' not found.").arg(step.target));
                        return;
                    }
                    if (m_vmManager) {
                        m_vmManager->sendPointerEvent(center.x(), center.y(), 1);
                        m_stepTimer->disconnect(this);
                        connect(m_stepTimer, &QTimer::timeout, this, [this, center]() {
                            if (m_vmManager) m_vmManager->sendPointerEvent(center.x(), center.y(), 0);
                            advanceStep();
                        });
                        m_stepTimer->start(60);
                    } else {
                        advanceStep();
                    }
                });
            break;
        }
    }
}
