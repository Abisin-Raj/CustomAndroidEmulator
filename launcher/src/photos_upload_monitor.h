#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <cstdint>

class QProcess;
class QTimer;

class PhotosUploadMonitor : public QObject {
    Q_OBJECT
public:
    struct Status {
        enum class State {
            VmStopped,
            Checking,
            Available,
            WaitingForAdb,
            Unavailable
        };

        State state = State::VmStopped;
        int remaining = 0;
        int total = 0;
        int unhashed = 0;
        int inFlight = 0;
        bool photosRunning = false;
        bool stale = false;
        QString detail;

        bool operator==(const Status& other) const {
            return state == other.state &&
                   remaining == other.remaining &&
                   total == other.total &&
                   unhashed == other.unhashed &&
                   inFlight == other.inFlight &&
                   photosRunning == other.photosRunning &&
                   stale == other.stale &&
                   detail == other.detail;
        }
        bool operator!=(const Status& other) const { return !(*this == other); }

        QString formatActivityText() const;
        QString formatSummary() const;
        QString formatTrayTooltip() const;
    };

    explicit PhotosUploadMonitor(QObject* parent = nullptr);
    ~PhotosUploadMonitor() override;

    void start(const QString& adbSerial);
    void stop();
    void pollNow();
    void setPollIntervalMs(int intervalMs);

    Status currentStatus() const { return m_status; }

    static QString findAdbExecutable();
    static QByteArray buildGuestQueryScript();
    static Status parseQueryOutput(int exitCode, const QString& stdOut,
                                   const QString& stdErr);

signals:
    void statusChanged(const PhotosUploadMonitor::Status& status);
    void adbReconnectRequested();

private:
    void setStatus(const Status& status);
    void cancelActiveProcess();

    QTimer* m_pollTimer = nullptr;
    QPointer<QProcess> m_process;
    QString m_adbSerial;
    QString m_adbPath;
    Status m_status;
    bool m_active = false;
    bool m_hasValidCount = false;
    int m_lastRemaining = 0;
    int m_lastTotal = 0;
    int m_lastUnhashed = 0;
    int m_lastInFlight = 0;
    bool m_lastPhotosRunning = false;
    uint64_t m_generation = 0;
    int m_timeoutMs = 15000;
};
