#include "virtual_machine/shared_folder_server.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QMetaObject>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <cstring>
#include <iostream>

using virtual_machine::SharedFolderServer;

namespace {

int g_failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
    }
}

void appendBe32(QByteArray& out, quint32 v) {
    quint32 be = qToBigEndian(v);
    out.append(reinterpret_cast<const char*>(&be), 4);
}

void appendBe64(QByteArray& out, quint64 v) {
    quint64 be = qToBigEndian(v);
    out.append(reinterpret_cast<const char*>(&be), 8);
}

quint32 readBe32(const char* p) {
    quint32 be = 0;
    std::memcpy(&be, p, 4);
    return qFromBigEndian(be);
}

qint32 readBeI32(const char* p) {
    return static_cast<qint32>(readBe32(p));
}

quint64 readBe64(const char* p) {
    quint64 be = 0;
    std::memcpy(&be, p, 8);
    return qFromBigEndian(be);
}

QByteArray recvExact(QTcpSocket& sock, int n) {
    QByteArray buf;
    buf.reserve(n);
    while (buf.size() < n) {
        if (sock.bytesAvailable() == 0 && !sock.waitForReadyRead(3000)) {
            return {};
        }
        buf.append(sock.read(n - buf.size()));
    }
    return buf;
}

void sendReq(QTcpSocket& sock, quint8 op, const QByteArray& path,
             quint64 offset = 0, quint32 length = 0, const QByteArray& extra = {}) {
    QByteArray pkt;
    pkt.reserve(17 + path.size() + extra.size());
    pkt.append(static_cast<char>(op));
    appendBe32(pkt, static_cast<quint32>(path.size()));
    appendBe64(pkt, offset);
    appendBe32(pkt, length);
    pkt.append(path);
    pkt.append(extra);
    sock.write(pkt);
    sock.flush();
    sock.waitForBytesWritten(3000);
}

qint32 readStatus(QTcpSocket& sock) {
    const QByteArray b = recvExact(sock, 4);
    if (b.size() != 4) return -9999;
    return readBeI32(b.constData());
}

struct ServerHandle {
    QThread thread;
    SharedFolderServer* server = nullptr;
    quint16 port = 0;
    QString token;

    bool start(const QString& root, bool writable) {
        server = new SharedFolderServer();
        server->moveToThread(&thread);
        QObject::connect(&thread, &QThread::finished, server, &QObject::deleteLater);
        thread.start();
        bool ok = false;
        QString err;
        QMetaObject::invokeMethod(server, [this, root, writable, &ok, &err]() {
            ok = server->start(root, QHostAddress::LocalHost, 0,
                               QHostAddress::LocalHost, writable, &err);
            if (ok) {
                port = server->serverPort();
                token = server->authToken();
            }
        }, Qt::BlockingQueuedConnection);
        if (!ok) {
            std::cerr << "server start error: " << err.toStdString() << '\n';
        }
        return ok;
    }

    void stop() {
        if (server && thread.isRunning()) {
            QMetaObject::invokeMethod(server, [this]() {
                server->stop();
            }, Qt::BlockingQueuedConnection);
            server = nullptr;
        }
        thread.quit();
        thread.wait(3000);
    }

    ~ServerHandle() { stop(); }
};

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    QTemporaryDir temp;
    expect(temp.isValid(), "temp dir valid");
    const QString root = temp.path();

    // Path safety checks
    {
        QString full, norm;
        expect(SharedFolderServer::resolveSafePath(root, "", &full, &norm, true),
               "root allowed when allowRoot=true");
        expect(!SharedFolderServer::resolveSafePath(root, "", &full, &norm, false),
               "root rejected when allowRoot=false");
        expect(!SharedFolderServer::resolveSafePath(root, "../evil", &full, &norm, true),
               "parent traversal rejected");
        expect(!SharedFolderServer::resolveSafePath(root, "a\\b", &full, &norm, true),
               "backslash rejected");
        expect(!SharedFolderServer::resolveSafePath(root, "photo.jpg:stream", &full, &norm, true),
               "NTFS ADS colon rejected");
        expect(!SharedFolderServer::resolveSafePath(root, "bad. ", &full, &norm, true),
               "trailing space rejected");
        expect(!SharedFolderServer::resolveSafePath(root, "bad.", &full, &norm, true),
               "trailing dot rejected");
        expect(!SharedFolderServer::resolveSafePath(root, "CON.txt", &full, &norm, true),
               "Windows reserved name rejected");
        expect(SharedFolderServer::resolveSafePath(root, "sub/photo.jpg", &full, &norm, false),
               "normal relative path allowed");
        expect(norm == QStringLiteral("sub/photo.jpg"), "normalized relative path matches");
        expect(SharedFolderServer::stableInode("") == 1, "root inode is 1");
        expect(SharedFolderServer::stableInode("a.jpg") == SharedFolderServer::stableInode("a.jpg"),
               "stable inode deterministic");
        expect(SharedFolderServer::stableInode("a.jpg") > 1, "file inode > 1");
    }

    // Seed file
    {
        QFile f(QDir(root).filePath("hello.bin"));
        expect(f.open(QIODevice::WriteOnly), "seed file open");
        f.write("0123456789abcdef");
        f.close();
    }

    // Read-only server checks
    {
        ServerHandle ro;
        expect(ro.start(root, false), "ro server started");

        QTcpSocket bad;
        bad.connectToHost(QHostAddress::LocalHost, ro.port);
        expect(bad.waitForConnected(2000), "unauth client connected");
        sendReq(bad, SharedFolderServer::OpStat, "hello.bin");
        expect(readStatus(bad) == -13, "unauthenticated op rejected with -EACCES");
        bad.disconnectFromHost();

        QTcpSocket s;
        s.connectToHost(QHostAddress::LocalHost, ro.port);
        expect(s.waitForConnected(2000), "ro client connected");
        sendReq(s, SharedFolderServer::OpAuth, ro.token.toLatin1());
        expect(readStatus(s) == 0, "ro auth ok");
        sendReq(s, SharedFolderServer::OpUnlink, "hello.bin");
        expect(readStatus(s) == -30, "ro unlink rejected with -EROFS");
        ro.stop();
    }

    // Read-write server full cycle
    {
        ServerHandle rw;
        expect(rw.start(root, true), "rw server started");

        QTcpSocket s;
        s.connectToHost(QHostAddress::LocalHost, rw.port);
        expect(s.waitForConnected(2000), "rw client connected");
        sendReq(s, SharedFolderServer::OpAuth, "wrongtoken0000000000000000000000");
        expect(readStatus(s) == -13, "wrong token rejected");
        s.waitForDisconnected(1000);

        QTcpSocket c;
        c.connectToHost(QHostAddress::LocalHost, rw.port);
        expect(c.waitForConnected(2000), "rw authed client connected");
        sendReq(c, SharedFolderServer::OpAuth, rw.token.toLatin1());
        expect(readStatus(c) == 0, "rw auth ok");

        sendReq(c, SharedFolderServer::OpStatfs, "");
        expect(readStatus(c) == 0, "statfs ok");
        const QByteArray sf = recvExact(c, 32);
        expect(sf.size() == 32 && readBe64(sf.constData()) == 4096 && readBe64(sf.constData() + 8) > 0,
               "statfs payload valid");

        sendReq(c, SharedFolderServer::OpCreate, "new.jpg", 0, SharedFolderServer::kCreateFlagExcl);
        expect(readStatus(c) == 0, "create new.jpg ok");
        const QByteArray payload("ABCDEFGH12345678");
        sendReq(c, SharedFolderServer::OpWrite, "new.jpg", 0,
                static_cast<quint32>(payload.size()), payload);
        expect(readStatus(c) == 0, "write ok");
        const QByteArray wlen = recvExact(c, 4);
        expect(wlen.size() == 4 && readBe32(wlen.constData()) == static_cast<quint32>(payload.size()),
               "write byte count matches");

        sendReq(c, SharedFolderServer::OpRead, "new.jpg", 4, 8);
        expect(readStatus(c) == 0, "read ok");
        const QByteArray rlen = recvExact(c, 4);
        expect(rlen.size() == 4 && readBe32(rlen.constData()) == 8, "read len matches");
        const QByteArray rdata = recvExact(c, 8);
        expect(rdata == QByteArray("EFGH1234"), "read bytes match");

        // Second sequential read hits the cached open read handle fast path
        sendReq(c, SharedFolderServer::OpRead, "new.jpg", 0, 4);
        expect(readStatus(c) == 0, "cached read ok");
        const QByteArray rlen2 = recvExact(c, 4);
        expect(rlen2.size() == 4 && readBe32(rlen2.constData()) == 4, "cached read len matches");
        const QByteArray rdata2 = recvExact(c, 4);
        expect(rdata2 == QByteArray("ABCD"), "cached read bytes match");

        // Traversal attempt must still be rejected even with a cached handle open
        sendReq(c, SharedFolderServer::OpRead, "../new.jpg", 0, 4);
        expect(readStatus(c) == -13, "traversal read rejected with cached handle open");

        // OpList inode matches OpStat inode (via cachedStableInode)
        sendReq(c, SharedFolderServer::OpStat, "new.jpg");
        expect(readStatus(c) == 0, "stat before list ok");
        const QByteArray stBeforeList = recvExact(c, 25);
        const quint64 statIno = readBe64(stBeforeList.constData() + 17);
        sendReq(c, SharedFolderServer::OpList, "");
        expect(readStatus(c) == 0, "list ok");
        const QByteArray cntBuf = recvExact(c, 4);
        const quint32 listCount = cntBuf.size() == 4 ? readBe32(cntBuf.constData()) : 0;
        bool matchedIno = false;
        for (quint32 i = 0; i < listCount; ++i) {
            const QByteArray meta = recvExact(c, 29);
            const quint32 nlen = readBe32(meta.constData() + 25);
            const QByteArray name = recvExact(c, static_cast<int>(nlen));
            if (name == QByteArray("new.jpg")) {
                matchedIno = (readBe64(meta.constData() + 17) == statIno);
            }
        }
        expect(matchedIno, "list inode matches stat inode");

        sendReq(c, SharedFolderServer::OpTruncate, "new.jpg", 4, 0);
        expect(readStatus(c) == 0, "truncate ok");
        sendReq(c, SharedFolderServer::OpStat, "new.jpg");
        expect(readStatus(c) == 0, "stat ok");
        const QByteArray st = recvExact(c, 25);
        expect(st.size() == 25 && readBe64(st.constData() + 1) == 4, "truncated size == 4");

        sendReq(c, SharedFolderServer::OpMkdir, "sub");
        expect(readStatus(c) == 0, "mkdir ok");
        const QByteArray dst("hello.bin");
        sendReq(c, SharedFolderServer::OpRename, "new.jpg", 0,
                static_cast<quint32>(dst.size()), dst);
        expect(readStatus(c) == 0, "rename overwrite ok");
        expect(!QFileInfo::exists(QDir(root).filePath("new.jpg")), "old name gone");

        sendReq(c, SharedFolderServer::OpUnlink, "hello.bin");
        expect(readStatus(c) == 0, "unlink ok");
        expect(!QFileInfo::exists(QDir(root).filePath("hello.bin")), "deleted from host folder");
        sendReq(c, SharedFolderServer::OpRmdir, "sub");
        expect(readStatus(c) == 0, "rmdir ok");
        expect(!QFileInfo::exists(QDir(root).filePath("sub")), "dir removed from host folder");

        sendReq(c, SharedFolderServer::OpUnlink, "");
        expect(readStatus(c) == -13, "unlink root denied");

        rw.stop();
    }

    if (g_failures != 0) {
        std::cerr << g_failures << " test assertion(s) failed.\n";
        return 1;
    }
    std::cout << "All SharedFolderServer tests passed.\n";
    return 0;
}
