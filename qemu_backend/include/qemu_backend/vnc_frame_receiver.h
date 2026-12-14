#pragma once

#include <QObject>
#include <QTcpSocket>
#include <QByteArray>
#include <QMutex>
#include <QTimer>
#include <QElapsedTimer>
#include <vector>
#include <cstdint>

namespace qemu_backend {

enum class VncState {
    Disconnected,
    Connecting,
    WaitingProtocolVersion,
    WaitingSecurityTypes,
    WaitingSecurityResult,
    WaitingServerInit,
    Connected
};

class VncFrameReceiver : public QObject {
    Q_OBJECT
public:
    explicit VncFrameReceiver(QObject* parent = nullptr);
    ~VncFrameReceiver() override;

    /**
     * @brief Initializes socket & timers on the receiver's own QThread.
     */
    Q_INVOKABLE void initInThread();

    /**
     * @brief Connects to the QEMU VNC server on the specified host and port.
     */
    Q_INVOKABLE void connectToServer(const QString& host = "127.0.0.1", quint16 port = 5900);

    /**
     * @brief Disconnects from the VNC server.
     */
    Q_INVOKABLE void disconnectFromServer();

    /**
     * @brief Checks if actively connected and receiving frames.
     */
    bool isConnected() const;

    /**
     * @brief Pauses or resumes framebuffer polling (keeps TCP stream connected).
     */
    Q_INVOKABLE void setPaused(bool paused);
    bool isPaused() const { return m_paused; }

    // Returns the newest completed framebuffer and clears the one-shot
    // notification state. Intermediate frames are intentionally coalesced.
    bool takeLatestFrame(int& width, int& height, int& stride,
                         QByteArray& pixels);

    /**
     * @brief Dispatches pointer (touch/mouse) events to the guest.
     */
    Q_INVOKABLE void sendPointerEvent(int x, int y, uint8_t buttonMask);

    /**
     * @brief Dispatches key events to the guest.
     */
    Q_INVOKABLE void sendKeyEvent(uint32_t keysym, bool down);

signals:
    void frameAvailable();
    void connectionStateChanged(bool connected);

private slots:
    void onSocketConnected();
    void onSocketDisconnected();
    void onSocketReadyRead();
    void onSocketError(QAbstractSocket::SocketError error);
    void requestFramebufferUpdate(bool incremental = true);

private:
    void processProtocolVersion();
    void processSecurityTypes();
    void processSecurityResult();
    void processServerInit();
    void processServerMessages();

    void sendPixelFormat();
    void sendEncodings();

    QTcpSocket* m_socket = nullptr;
    VncState m_state = VncState::Disconnected;

    QByteArray m_readBuffer;
    int m_fbWidth = 1080;
    int m_fbHeight = 1920;
    int m_stride = 4320;
    std::vector<uint8_t> m_framebuffer;

    int m_pendingRects = 0;
    bool m_updatePending = false;
    QTimer* m_retryTimer = nullptr;
    QTimer* m_pollTimer = nullptr;
    QString m_host = "127.0.0.1";
    quint16 m_port = 5900;
    bool m_reconnectEnabled = false;
    bool m_paused = false;
    QElapsedTimer m_connectionClock;
    quint64 m_frameCount = 0;
    QMutex m_latestFrameMutex;
    QByteArray m_latestFrame;
    int m_latestFrameWidth = 0;
    int m_latestFrameHeight = 0;
    int m_latestFrameStride = 0;
    bool m_frameNotificationPending = false;
};

} // namespace qemu_backend
