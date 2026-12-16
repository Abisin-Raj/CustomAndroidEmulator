#include "windows_notification_bridge.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTimer>

WindowsNotificationBridge::WindowsNotificationBridge(QObject* parent)
    : QObject(parent) {
    m_mutedPackages = {
        QStringLiteral("android"),
        QStringLiteral("com.android.systemui"),
        QStringLiteral("com.android.providers.downloads")
    };

    m_socket = new QTcpSocket(this);
    m_retryTimer = new QTimer(this);
    m_retryTimer->setInterval(5000);

    connect(m_socket, &QTcpSocket::connected, this, &WindowsNotificationBridge::onSocketConnected);
    connect(m_socket, &QTcpSocket::disconnected, this, &WindowsNotificationBridge::onSocketDisconnected);
    connect(m_socket, &QTcpSocket::readyRead, this, &WindowsNotificationBridge::onSocketReadyRead);
    connect(m_retryTimer, &QTimer::timeout, this, &WindowsNotificationBridge::tryReconnect);
}

WindowsNotificationBridge::~WindowsNotificationBridge() {
    stop();
}

QString WindowsNotificationBridge::findAdbExecutable() {
    QString adb = QStandardPaths::findExecutable(QStringLiteral("adb.exe"));
    if (!adb.isEmpty()) return QDir::cleanPath(adb);
    adb = QStandardPaths::findExecutable(QStringLiteral("adb"));
    if (!adb.isEmpty()) return QDir::cleanPath(adb);
    const QString fallback = QDir::home().filePath(QStringLiteral("platform-tools/adb.exe"));
    if (QFileInfo::exists(fallback)) return QDir::cleanPath(fallback);
    return {};
}

void WindowsNotificationBridge::setEnabled(bool enabled) {
    m_enabled = enabled;
    if (!m_enabled) {
        stop();
    }
}

void WindowsNotificationBridge::setMutedPackages(const QStringList& packages) {
    m_mutedPackages = QSet<QString>(packages.begin(), packages.end());
}

QStringList WindowsNotificationBridge::mutedPackages() const {
    return m_mutedPackages.values();
}

void WindowsNotificationBridge::start(const QString& host, quint16 port) {
    m_host = host;
    m_port = port;
    m_readBuffer.clear();
    if (!m_enabled) return;
    tryReconnect();
    if (!m_retryTimer->isActive()) {
        m_retryTimer->start();
    }
}

void WindowsNotificationBridge::stop() {
    if (m_retryTimer) m_retryTimer->stop();
    if (m_socket && m_socket->isOpen()) {
        m_socket->disconnectFromHost();
    }
    m_readBuffer.clear();
    m_lastEmitByPackageMs.clear();
}

void WindowsNotificationBridge::tryReconnect() {
    if (!m_enabled || !m_socket) return;
    if (m_socket->state() == QAbstractSocket::UnconnectedState) {
        m_socket->connectToHost(m_host, m_port);
    }
}

void WindowsNotificationBridge::onSocketConnected() {
    m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    emit connectionStateChanged(true);
}

void WindowsNotificationBridge::onSocketDisconnected() {
    emit connectionStateChanged(false);
}

bool WindowsNotificationBridge::parseNotificationJsonLine(const QByteArray& jsonLine,
                                                          GuestNotification& outNotif) {
    const QByteArray trimmed = jsonLine.trimmed();
    if (trimmed.isEmpty()) return false;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    const QJsonObject obj = doc.object();
    outNotif.type = obj.value(QStringLiteral("type")).toString();
    outNotif.packageName = obj.value(QStringLiteral("pkg")).toString();
    outNotif.key = obj.value(QStringLiteral("key")).toString();
    outNotif.title = obj.value(QStringLiteral("title")).toString();
    outNotif.text = obj.value(QStringLiteral("text")).toString();
    outNotif.ongoing = obj.value(QStringLiteral("ongoing")).toBool(false);
    outNotif.timestampMs = static_cast<qint64>(obj.value(QStringLiteral("ts")).toDouble(0));
    return !outNotif.type.isEmpty();
}

bool WindowsNotificationBridge::shouldEmitNotification(const GuestNotification& notif, qint64 nowMs) {
    if (notif.type != QStringLiteral("posted")) return false;
    if (notif.ongoing) return false;
    if (notif.title.trimmed().isEmpty() && notif.text.trimmed().isEmpty()) return false;
    if (m_mutedPackages.contains(notif.packageName)) return false;

    const qint64 lastMs = m_lastEmitByPackageMs.value(notif.packageName, 0);
    if (lastMs > 0 && (nowMs - lastMs) < m_cooldownMs) {
        return false;
    }
    m_lastEmitByPackageMs.insert(notif.packageName, nowMs);
    return true;
}

void WindowsNotificationBridge::onSocketReadyRead() {
    m_readBuffer.append(m_socket->readAll());
    while (true) {
        const qsizetype nl = m_readBuffer.indexOf('\n');
        if (nl < 0) break;
        const QByteArray line = m_readBuffer.left(nl);
        m_readBuffer.remove(0, nl + 1);

        GuestNotification notif;
        if (parseNotificationJsonLine(line, notif) &&
            shouldEmitNotification(notif, QDateTime::currentMSecsSinceEpoch())) {
            emit notificationReceived(notif);
        }
    }
}

void WindowsNotificationBridge::deployAndStartGuestAgent(const QString& adbSerial) {
    if (!m_enabled) return;
    const QString adb = findAdbExecutable();
    if (adb.isEmpty()) return;

    const QString apkPath = QDir(QCoreApplication::applicationDirPath())
                                .filePath(QStringLiteral("notification_bridge/notif_bridge.apk"));
    if (QFileInfo::exists(apkPath)) {
        auto* checkProc = new QProcess(this);
        checkProc->setProcessChannelMode(QProcess::MergedChannels);
        connect(checkProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, [this, checkProc, adb, adbSerial, apkPath](int code, QProcess::ExitStatus) {
                    const QString pkgOut = QString::fromUtf8(checkProc->readAll()).trimmed();
                    checkProc->deleteLater();
                    auto grantListener = [adb, adbSerial]() {
                        QProcess::startDetached(
                            adb,
                            {QStringLiteral("-s"), adbSerial, QStringLiteral("shell"),
                             QStringLiteral("cmd notification allow_listener "
                                            "com.customemulator.notifbridge/"
                                            "com.customemulator.notifbridge.NotifListenerService")});
                    };
                    if (code == 0 && pkgOut.contains(QStringLiteral("package:"))) {
                        grantListener();
                        return;
                    }
                    auto* instProc = new QProcess(this);
                    connect(instProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                            this, [instProc, grantListener](int instCode, QProcess::ExitStatus) {
                                instProc->deleteLater();
                                if (instCode == 0) {
                                    grantListener();
                                }
                            });
                    instProc->start(adb, {QStringLiteral("-s"), adbSerial,
                                          QStringLiteral("install"), QStringLiteral("-r"), apkPath});
                });
        checkProc->start(adb, {QStringLiteral("-s"), adbSerial, QStringLiteral("shell"),
                               QStringLiteral("pm path com.customemulator.notifbridge")});
        return;
    }

    const QString jarPath = QDir(QCoreApplication::applicationDirPath())
                                .filePath(QStringLiteral("notification_bridge/notif_bridge.jar"));
    if (!QFileInfo::exists(jarPath)) {
        return;
    }

    auto* pushProc = new QProcess(this);
    connect(pushProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, pushProc, adb, adbSerial](int code, QProcess::ExitStatus) {
                pushProc->deleteLater();
                if (code != 0) return;
                QProcess::startDetached(
                    adb,
                    {QStringLiteral("-s"), adbSerial, QStringLiteral("shell"),
                     QStringLiteral("sh -c 'pgrep -f NotifBridge >/dev/null || "
                                    "(CLASSPATH=/data/local/tmp/notif_bridge.jar "
                                    "setsid app_process / NotifBridge 7779 </dev/null >/dev/null 2>&1 &)'")});
            });
    pushProc->start(adb, {QStringLiteral("-s"), adbSerial, QStringLiteral("push"),
                          jarPath, QStringLiteral("/data/local/tmp/notif_bridge.jar")});
}
