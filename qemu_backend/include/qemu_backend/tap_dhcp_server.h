#pragma once

#include <QElapsedTimer>
#include <QHostAddress>
#include <QObject>
#include <QString>
#include <QUdpSocket>

namespace qemu_backend {

/**
 * @brief Lightweight RFC 2131 DHCPv4 responder for QEMU TAP guest NICs.
 *
 * When Windows ICS (SharedAccess) fails to bind UDP/67 on the TAP adapter,
 * this server answers DHCPDISCOVER/DHCPREQUEST packets from QEMU's TAP MAC
 * (52:54:00:12:34:56) so Android eth0 receives an IPv4 address, gateway, and DNS.
 */
class TapDhcpServer final : public QObject {
    Q_OBJECT
public:
    explicit TapDhcpServer(QObject* parent = nullptr);
    ~TapDhcpServer() override;

    bool start(const QString& tapAdapterName);
    void stop();
    bool isRunning() const { return m_running; }

    QHostAddress gatewayIp() const { return m_gatewayIp; }
    QHostAddress clientIp() const { return m_clientIp; }

    static bool resolveAdapterNetwork(const QString& tapAdapterName,
                                      QHostAddress& gatewayOut,
                                      QHostAddress& netmaskOut,
                                      QHostAddress& clientOut);
    static QByteArray buildReplyPacket(const QByteArray& request,
                                       const QHostAddress& serverIp,
                                       const QHostAddress& netmask,
                                       const QHostAddress& clientIp,
                                       uint8_t* outRequestMsgType = nullptr,
                                       uint8_t* outReplyMsgType = nullptr);

signals:
    void dhcpAckSent(const QHostAddress& clientIp);

private slots:
    void onReadyRead();

private:
    QUdpSocket* m_recvSocket = nullptr;
    QUdpSocket* m_sendSocket = nullptr;
    QHostAddress m_gatewayIp{QStringLiteral("192.168.137.1")};
    QHostAddress m_netmask{QStringLiteral("255.255.255.0")};
    QHostAddress m_clientIp{QStringLiteral("192.168.137.10")};
    quint32 m_lastXid = 0;
    uint8_t m_lastReqType = 0;
    QElapsedTimer m_lastReplyTimer;
    bool m_running = false;
};

} // namespace qemu_backend
