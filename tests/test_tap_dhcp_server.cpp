#include "qemu_backend/tap_dhcp_server.h"

#include <QCoreApplication>
#include <QtEndian>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

QByteArray makeRequest(const uint8_t mac[6], uint8_t msgType, uint32_t xid) {
    QByteArray pkt(300, '\0');
    auto* p = reinterpret_cast<uint8_t*>(pkt.data());
    p[0] = 1; // BOOTREQUEST
    p[1] = 1; // Ethernet
    p[2] = 6; // HLEN
    const quint32 beXid = qToBigEndian(xid);
    std::memcpy(p + 4, &beXid, 4);
    std::memcpy(p + 28, mac, 6);
    p[236] = 0x63;
    p[237] = 0x82;
    p[238] = 0x53;
    p[239] = 0x63;
    p[240] = 53;
    p[241] = 1;
    p[242] = msgType;
    p[243] = 255;
    return pkt;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try {
        const QHostAddress serverIp(QStringLiteral("192.168.137.1"));
        const QHostAddress mask(QStringLiteral("255.255.255.0"));
        const QHostAddress clientIp(QStringLiteral("192.168.137.10"));
        const uint8_t tapMac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
        const uint8_t otherMac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x57};

        uint8_t reqType = 0;
        uint8_t repType = 0;

        const QByteArray discover = makeRequest(tapMac, 1, 0x12345678);
        const QByteArray offer = qemu_backend::TapDhcpServer::buildReplyPacket(
            discover, serverIp, mask, clientIp, &reqType, &repType);
        require(offer.size() >= 300, "DHCPOFFER reply too short");
        require(reqType == 1 && repType == 2, "DISCOVER did not produce OFFER");
        const auto* op = reinterpret_cast<const uint8_t*>(offer.constData());
        require(op[0] == 2, "BOOTREPLY op byte mismatch");
        require(qFromBigEndian<quint32>(op + 4) == 0x12345678, "xid mismatch");
        require(qFromBigEndian<quint32>(op + 16) == clientIp.toIPv4Address(), "yiaddr mismatch");
        require(qFromBigEndian<quint32>(op + 20) == serverIp.toIPv4Address(), "siaddr mismatch");

        const QByteArray req = makeRequest(tapMac, 3, 0x89abcdef);
        const QByteArray ack = qemu_backend::TapDhcpServer::buildReplyPacket(
            req, serverIp, mask, clientIp, &reqType, &repType);
        require(ack.size() >= 300 && reqType == 3 && repType == 5,
                "REQUEST did not produce ACK");

        const QByteArray foreign = makeRequest(otherMac, 1, 0x11112222);
        const QByteArray ignored = qemu_backend::TapDhcpServer::buildReplyPacket(
            foreign, serverIp, mask, clientIp);
        require(ignored.isEmpty(), "Foreign MAC was not ignored");

        QHostAddress outGw, outMask, outCli;
        qemu_backend::TapDhcpServer::resolveAdapterNetwork(
            QStringLiteral("__nonexistent_tap_adapter__"), outGw, outMask, outCli);
        require(outGw == QHostAddress(QStringLiteral("192.168.137.1")) &&
                    outMask == QHostAddress(QStringLiteral("255.255.255.0")) &&
                    outCli == QHostAddress(QStringLiteral("192.168.137.10")),
                "Fallback network resolution mismatch");

        std::cout << "PASS: TapDhcpServer packet, MAC filtering, and fallback address tests.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
