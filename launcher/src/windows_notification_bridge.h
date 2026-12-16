#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>

class QTcpSocket;
class QTimer;

class WindowsNotificationBridge : public QObject {
    Q_OBJECT
public:
    struct GuestNotification {
        QString type; // "posted", "ready", "error"
        QString packageName;
        QString key;
        QString title;
        QString text;
        bool ongoing = false;
        qint64 timestampMs = 0;
    };

    explicit WindowsNotificationBridge(QObject* parent = nullptr);
    ~WindowsNotificationBridge() override;

    void setEnabled(bool enabled);
    bool isEnabled() const { return m_enabled; }
    void setMutedPackages(const QStringList& packages);
    QStringList mutedPackages() const;
    void setCooldownMs(int cooldownMs) { m_cooldownMs = cooldownMs; }

    void start(const QString& host = QStringLiteral("127.0.0.1"), quint16 port = 7779);
    void stop();
    void deployAndStartGuestAgent(const QString& adbSerial);

    static bool parseNotificationJsonLine(const QByteArray& jsonLine,
                                          GuestNotification& outNotif);
    bool shouldEmitNotification(const GuestNotification& notif, qint64 nowMs);

signals:
    void notificationReceived(const WindowsNotificationBridge::GuestNotification& notif);
    void connectionStateChanged(bool connected);

private slots:
    void onSocketConnected();
    void onSocketDisconnected();
    void onSocketReadyRead();
    void tryReconnect();

private:
    static QString findAdbExecutable();

    bool m_enabled = false;
    QString m_host = QStringLiteral("127.0.0.1");
    quint16 m_port = 7779;
    QTcpSocket* m_socket = nullptr;
    QTimer* m_retryTimer = nullptr;
    QByteArray m_readBuffer;
    QSet<QString> m_mutedPackages;
    QHash<QString, qint64> m_lastEmitByPackageMs;
    int m_cooldownMs = 1500;
};
