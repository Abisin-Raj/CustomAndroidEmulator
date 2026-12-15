#include "qemu_backend/tap_dhcp_server.h"
#include "core/logger.h"

#include <QNetworkAddressEntry>
#include <QNetworkInterface>
#include <QtEndian>
#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#endif

namespace qemu_backend {
namespace {

constexpr uint8_t kTapMac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
constexpr uint8_t kDhcpMagicCookie[4] = {0x63, 0x82, 0x53, 0x63};
constexpr uint8_t kBootRequest = 1;
constexpr uint8_t kBootReply = 2;
constexpr uint8_t kDhcpDiscover = 1;
constexpr uint8_t kDhcpOffer = 2;
constexpr uint8_t kDhcpRequest = 3;
constexpr uint8_t kDhcpAck = 5;

void appendIpOption(QByteArray& out, uint8_t code, const QHostAddress& ip) {
    const quint32 beIp = qToBigEndian(ip.toIPv4Address());
    out.append(static_cast<char>(code));
    out.append(static_cast<char>(4));
    out.append(reinterpret_cast<const char*>(&beIp), 4);
}

void enableBroadcastOption(QUdpSocket* sock) {
#ifdef _WIN32
    if (!sock) return;
    const qintptr sd = sock->socketDescriptor();
    if (sd != -1) {
        BOOL opt = TRUE;
        ::setsockopt(static_cast<SOCKET>(sd), SOL_SOCKET, SO_BROADCAST,
                     reinterpret_cast<const char*>(&opt), sizeof(opt));
    }
#else
    Q_UNUSED(sock);
#endif
}

} // namespace

TapDhcpServer::TapDhcpServer(QObject* parent) : QObject(parent) {}

TapDhcpServer::~TapDhcpServer() {
    stop();
}

bool TapDhcpServer::resolveAdapterNetwork(const QString& tapAdapterName,
                                          QHostAddress& gatewayOut,
                                          QHostAddress& netmaskOut,
                                          QHostAddress& clientOut) {
    gatewayOut = QHostAddress(QStringLiteral("192.168.137.1"));
    netmaskOut = QHostAddress(QStringLiteral("255.255.255.0"));
    bool found = false;

    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        if (iface.humanReadableName().compare(tapAdapterName, Qt::CaseInsensitive) != 0) {
            continue;
        }
        for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
            if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol &&
                !entry.ip().isLoopback()) {
                gatewayOut = entry.ip();
                if (!entry.netmask().isNull() &&
                    entry.netmask().protocol() == QAbstractSocket::IPv4Protocol) {
                    netmaskOut = entry.netmask();
                }
                found = true;
                break;
            }
        }
        if (found) break;
    }

    const quint32 gw = gatewayOut.toIPv4Address();
    const quint32 mask = netmaskOut.toIPv4Address();
    const quint32 base = gw & mask;
    quint32 hostPart = 10;
    if ((base | hostPart) == gw) {
        hostPart = 11;
    }
    clientOut = QHostAddress(base | hostPart);
    return found;
}

QByteArray TapDhcpServer::buildReplyPacket(const QByteArray& request,
                                           const QHostAddress& serverIp,
                                           const QHostAddress& netmask,
                                           const QHostAddress& clientIp,
                                           uint8_t* outRequestMsgType,
                                           uint8_t* outReplyMsgType) {
    if (request.size() < 240) {
        return {};
    }
    const auto* raw = reinterpret_cast<const uint8_t*>(request.constData());
    if (raw[0] != kBootRequest || raw[1] != 1 || raw[2] != 6) {
        return {};
    }
    if (std::memcmp(raw + 236, kDhcpMagicCookie, sizeof(kDhcpMagicCookie)) != 0) {
        return {};
    }
    if (std::memcmp(raw + 28, kTapMac, sizeof(kTapMac)) != 0) {
        return {};
    }

    uint8_t msgType = 0;
    int i = 240;
    while (i < request.size()) {
        const uint8_t opt = raw[i];
        if (opt == 255) break;
        if (opt == 0) {
            ++i;
            continue;
        }
        if (i + 1 >= request.size()) break;
        const uint8_t len = raw[i + 1];
        if (i + 2 + len > request.size()) break;
        if (opt == 53 && len >= 1) {
            msgType = raw[i + 2];
        }
        i += 2 + len;
    }

    uint8_t replyType = 0;
    if (msgType == kDhcpDiscover) {
        replyType = kDhcpOffer;
    } else if (msgType == kDhcpRequest) {
        replyType = kDhcpAck;
    } else {
        return {};
    }

    if (outRequestMsgType) *outRequestMsgType = msgType;
    if (outReplyMsgType) *outReplyMsgType = replyType;

    QByteArray reply(240, '\0');
    auto* out = reinterpret_cast<uint8_t*>(reply.data());
    out[0] = kBootReply;
    out[1] = 1; // Ethernet
    out[2] = 6; // MAC len
    std::memcpy(out + 4, raw + 4, 4);   // xid
    std::memcpy(out + 10, raw + 10, 2); // flags

    const quint32 beClient = qToBigEndian(clientIp.toIPv4Address());
    const quint32 beServer = qToBigEndian(serverIp.toIPv4Address());
    std::memcpy(out + 16, &beClient, 4); // yiaddr
    std::memcpy(out + 20, &beServer, 4); // siaddr
    std::memcpy(out + 28, raw + 28, 16); // chaddr
    std::memcpy(out + 236, kDhcpMagicCookie, sizeof(kDhcpMagicCookie));

    reply.append(static_cast<char>(53));
    reply.append(static_cast<char>(1));
    reply.append(static_cast<char>(replyType));

    appendIpOption(reply, 54, serverIp); // Server identifier

    const quint32 leaseSec = qToBigEndian<quint32>(86400);
    reply.append(static_cast<char>(51));
    reply.append(static_cast<char>(4));
    reply.append(reinterpret_cast<const char*>(&leaseSec), 4);

    appendIpOption(reply, 1, netmask);  // Subnet mask
    appendIpOption(reply, 3, serverIp); // Default router

    // Option 6: DNS servers (Google + Cloudflare)
    const quint32 dns1 = qToBigEndian(QHostAddress(QStringLiteral("8.8.8.8")).toIPv4Address());
    const quint32 dns2 = qToBigEndian(QHostAddress(QStringLiteral("1.1.1.1")).toIPv4Address());
    reply.append(static_cast<char>(6));
    reply.append(static_cast<char>(8));
    reply.append(reinterpret_cast<const char*>(&dns1), 4);
    reply.append(reinterpret_cast<const char*>(&dns2), 4);

    reply.append(static_cast<char>(255)); // End option
    if (reply.size() < 300) {
        reply.append(QByteArray(300 - reply.size(), '\0'));
    }
    return reply;
}

bool TapDhcpServer::start(const QString& tapAdapterName) {
    stop();

    const bool foundAdapter = resolveAdapterNetwork(
        tapAdapterName, m_gatewayIp, m_netmask, m_clientIp);
    if (!foundAdapter) {
        LOG_QEMU_WARN("TapDhcpServer: Adapter '{}' has no active IPv4 address; using fallback gateway {}.",
                      tapAdapterName.toStdString(),
                      m_gatewayIp.toString().toStdString());
    }

    m_recvSocket = new QUdpSocket(this);
    if (!m_recvSocket->bind(QHostAddress::AnyIPv4, 67,
                            QAbstractSocket::ShareAddress |
                                QAbstractSocket::ReuseAddressHint)) {
        LOG_QEMU_INFO("TapDhcpServer: UDP/67 already bound ({}); relying on host DHCP service.",
                      m_recvSocket->errorString().toStdString());
        delete m_recvSocket;
        m_recvSocket = nullptr;
        return false;
    }
    enableBroadcastOption(m_recvSocket);

    m_sendSocket = new QUdpSocket(this);
    if (!m_sendSocket->bind(m_gatewayIp, 67,
                            QAbstractSocket::ShareAddress |
                                QAbstractSocket::ReuseAddressHint)) {
        LOG_QEMU_WARN("TapDhcpServer: Failed to bind transmit socket on {}: {}; using the UDP/67 receive socket.",
                      m_gatewayIp.toString().toStdString(),
                      m_sendSocket->errorString().toStdString());
        delete m_sendSocket;
        m_sendSocket = nullptr;
    } else {
        enableBroadcastOption(m_sendSocket);
        connect(m_sendSocket, &QUdpSocket::readyRead, this, &TapDhcpServer::onReadyRead);
    }

    m_lastXid = 0;
    m_lastReqType = 0;
    m_lastReplyTimer.invalidate();
    connect(m_recvSocket, &QUdpSocket::readyRead, this, &TapDhcpServer::onReadyRead);
    m_running = true;
    LOG_QEMU_INFO("TapDhcpServer: Serving DHCP (gateway={}, lease={}, mask={}) for adapter '{}'.",
                  m_gatewayIp.toString().toStdString(),
                  m_clientIp.toString().toStdString(),
                  m_netmask.toString().toStdString(),
                  tapAdapterName.toStdString());
    return true;
}

void TapDhcpServer::stop() {
    m_running = false;
    if (m_recvSocket) {
        m_recvSocket->disconnect(this);
        m_recvSocket->close();
        delete m_recvSocket;
        m_recvSocket = nullptr;
    }
    if (m_sendSocket) {
        m_sendSocket->disconnect(this);
        m_sendSocket->close();
        delete m_sendSocket;
        m_sendSocket = nullptr;
    }
}

void TapDhcpServer::onReadyRead() {
    QUdpSocket* const sockets[2] = {m_recvSocket, m_sendSocket};
    for (QUdpSocket* rx : sockets) {
        while (rx && rx->hasPendingDatagrams()) {
            const qint64 sz = rx->pendingDatagramSize();
            if (sz <= 0 || sz > 4096) {
                rx->readDatagram(nullptr, 0);
                continue;
            }
            QByteArray datagram(static_cast<qsizetype>(sz), '\0');
            QHostAddress senderIp;
            quint16 senderPort = 0;
            const qint64 readBytes = rx->readDatagram(
                datagram.data(), datagram.size(), &senderIp, &senderPort);
            if (readBytes <= 0) {
                continue;
            }
            datagram.resize(static_cast<qsizetype>(readBytes));

            uint8_t reqType = 0;
            uint8_t replyType = 0;
            const QByteArray reply = buildReplyPacket(
                datagram, m_gatewayIp, m_netmask, m_clientIp, &reqType, &replyType);
            if (reply.isEmpty()) {
                continue;
            }

            const quint32 xid = qFromBigEndian<quint32>(
                reinterpret_cast<const uint8_t*>(datagram.constData()) + 4);
            if (m_lastReplyTimer.isValid() && m_lastReplyTimer.elapsed() < 250 &&
                xid == m_lastXid && reqType == m_lastReqType) {
                continue;
            }
            m_lastXid = xid;
            m_lastReqType = reqType;
            m_lastReplyTimer.restart();

            QUdpSocket* tx = m_sendSocket ? m_sendSocket : m_recvSocket;
            const qint64 sent = tx->writeDatagram(reply, QHostAddress::Broadcast, 68);
            LOG_QEMU_INFO("TapDhcpServer: DHCP msg={} -> sent {} ({} bytes) for {} (gateway {}).",
                          reqType,
                          replyType == kDhcpOffer ? "DHCPOFFER" : "DHCPACK",
                          sent,
                          m_clientIp.toString().toStdString(),
                          m_gatewayIp.toString().toStdString());
            if (replyType == kDhcpAck && sent > 0) {
                emit dhcpAckSent(m_clientIp);
            }
        }
    }
}

} // namespace qemu_backend
