#include "virtual_machine/shared_folder_server.h"
#include "core/logger.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QTimeZone>
#include <QtEndian>
#include <cerrno>
#include <cstring>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace virtual_machine {
namespace {

constexpr int kHeaderBytes = 17;
constexpr quint32 kMaxPathBytes = 4096;
constexpr quint32 kMaxPayloadBytes = 4U * 1024U * 1024U;
constexpr qint32 kLinuxEnoent     = -2;
constexpr qint32 kLinuxEio        = -5;
constexpr qint32 kLinuxEacces     = -13;
constexpr qint32 kLinuxEexist     = -17;
constexpr qint32 kLinuxEnotdir    = -20;
constexpr qint32 kLinuxEisdir     = -21;
constexpr qint32 kLinuxEinval     = -22;
constexpr qint32 kLinuxErofs      = -30;
constexpr qint32 kLinuxEnametoolong = -36;
constexpr qint32 kLinuxEnosys     = -38;
constexpr qint32 kLinuxEnotempty  = -39;

void appendU8(QByteArray& out, quint8 v) {
    out.append(static_cast<char>(v));
}

void appendBe32(QByteArray& out, quint32 v) {
    quint32 be = qToBigEndian(v);
    out.append(reinterpret_cast<const char*>(&be), sizeof(be));
}

void appendBeI32(QByteArray& out, qint32 v) {
    appendBe32(out, static_cast<quint32>(v));
}

void appendBe64(QByteArray& out, quint64 v) {
    quint64 be = qToBigEndian(v);
    out.append(reinterpret_cast<const char*>(&be), sizeof(be));
}

quint32 readBe32(const char* p) {
    quint32 be = 0;
    std::memcpy(&be, p, sizeof(be));
    return qFromBigEndian(be);
}

quint64 readBe64(const char* p) {
    quint64 be = 0;
    std::memcpy(&be, p, sizeof(be));
    return qFromBigEndian(be);
}

bool constantTimeEquals(const QByteArray& a, const QByteArray& b) {
    if (a.size() != b.size()) {
        return false;
    }
    unsigned char diff = 0;
    for (qsizetype i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

QByteArray generateRandomHexToken() {
    QByteArray raw(32, Qt::Uninitialized);
    auto* rng = QRandomGenerator::system();
    for (int i = 0; i < raw.size(); i += 4) {
        const quint32 word = rng->generate();
        std::memcpy(raw.data() + i, &word, 4);
    }
    return raw.toHex();
}

QHostAddress normalizeIpv4(const QHostAddress& addr) {
    bool ok = false;
    const quint32 v4 = addr.toIPv4Address(&ok);
    return ok ? QHostAddress(v4) : addr;
}

bool isReparsePointOrSymlink(const QString& path, bool* outExists = nullptr) {
#ifdef Q_OS_WIN
    const QString nativePath = QDir::toNativeSeparators(path);
    const DWORD attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(nativePath.utf16()));
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        if (outExists) *outExists = false;
        return false;
    }
    if (outExists) *outExists = true;
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    QFileInfo fi(path);
    const bool exists = fi.exists();
    if (outExists) *outExists = exists;
    return exists && fi.isSymLink();
#endif
}

bool hasReservedWindowsName(const QString& segment) {
    static const QRegularExpression kReserved(
        QStringLiteral("^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\\..*)?$"),
        QRegularExpression::CaseInsensitiveOption);
    return kReserved.match(segment).hasMatch();
}

bool normalizeLexicalRel(const QString& relPosix, QString* outNormalizedRel, bool allowRoot) {
    if (relPosix.contains(QChar('\0')) ||
        relPosix.contains(QLatin1Char('\\')) || relPosix.contains(QLatin1Char(':'))) {
        return false;
    }
    QString trimmed = relPosix;
    while (trimmed.startsWith(QLatin1Char('/'))) {
        trimmed.remove(0, 1);
    }
    if (trimmed.isEmpty()) {
        if (!allowRoot) return false;
        if (outNormalizedRel) outNormalizedRel->clear();
        return true;
    }
    const QStringList rawParts = trimmed.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList parts;
    parts.reserve(rawParts.size());
    for (const QString& part : rawParts) {
        if (part == QLatin1String(".")) {
            continue;
        }
        if (part == QLatin1String("..")) {
            return false;
        }
        if (part.endsWith(QLatin1Char(' ')) || part.endsWith(QLatin1Char('.'))) {
            return false;
        }
#ifdef Q_OS_WIN
        if (hasReservedWindowsName(part)) {
            return false;
        }
#endif
        parts.append(part);
    }
    if (parts.isEmpty()) {
        if (!allowRoot) return false;
        if (outNormalizedRel) outNormalizedRel->clear();
        return true;
    }
    if (outNormalizedRel) *outNormalizedRel = parts.join(QLatin1Char('/'));
    return true;
}

bool isInsideRoot(const QString& canonicalRoot, const QString& candidate) {
    const Qt::CaseSensitivity cs =
#ifdef Q_OS_WIN
        Qt::CaseInsensitive;
#else
        Qt::CaseSensitive;
#endif
    if (candidate.compare(canonicalRoot, cs) == 0) {
        return true;
    }
    const QString prefix = canonicalRoot.endsWith('/')
                               ? canonicalRoot
                               : canonicalRoot + QLatin1Char('/');
    return candidate.startsWith(prefix, cs);
}

quint64 fileMtimeSecs(const QFileInfo& fi) {
    const qint64 secs = fi.lastModified().toSecsSinceEpoch();
    return secs > 0 ? static_cast<quint64>(secs) : 0;
}

} // namespace

SharedFolderServer::SharedFolderServer(QObject* parent)
    : QObject(parent) {}

SharedFolderServer::~SharedFolderServer() {
    stop();
}

bool SharedFolderServer::start(const QString& rootDirectory,
                               const QHostAddress& bindAddress,
                               quint16 port,
                               const QHostAddress& allowedClientIp,
                               bool writable,
                               QString* errorOut) {
    stop();

    const QFileInfo rootInfo(rootDirectory.trimmed());
    if (!rootInfo.exists() || !rootInfo.isDir() || isReparsePointOrSymlink(rootInfo.absoluteFilePath())) {
        if (errorOut) {
            *errorOut = QStringLiteral("Shared folder does not exist or is not a regular directory: %1")
                            .arg(rootDirectory);
        }
        return false;
    }
    QString canonicalRoot = QDir::fromNativeSeparators(rootInfo.canonicalFilePath());
    while (canonicalRoot.size() > 3 && canonicalRoot.endsWith('/')) {
        canonicalRoot.chop(1);
    }
    if (canonicalRoot.isEmpty()) {
        if (errorOut) {
            *errorOut = QStringLiteral("Could not resolve canonical path for shared folder.");
        }
        return false;
    }

    m_server = new QTcpServer(this);
    connect(m_server, &QTcpServer::newConnection,
            this, &SharedFolderServer::onNewConnection);

    if (!m_server->listen(bindAddress, port)) {
        const QString err = m_server->errorString();
        delete m_server;
        m_server = nullptr;
        if (errorOut) {
            *errorOut = QStringLiteral("Could not listen on %1:%2: %3")
                            .arg(bindAddress.toString())
                            .arg(port)
                            .arg(err);
        }
        return false;
    }

    m_canonicalRoot = canonicalRoot;
    m_bindAddress = bindAddress;
    m_allowedClientIp = allowedClientIp.isNull() ? QHostAddress() : normalizeIpv4(allowedClientIp);
    m_writable = writable;
    m_authToken = QString::fromLatin1(generateRandomHexToken());
    if (!m_cacheIdleTimer) {
        m_cacheIdleTimer = new QTimer(this);
        m_cacheIdleTimer->setSingleShot(true);
        m_cacheIdleTimer->setInterval(2000);
        connect(m_cacheIdleTimer, &QTimer::timeout, this, &SharedFolderServer::closeCachedFiles);
    }

    LOG_QEMU_INFO("SharedFolderServer: Serving '{}' ({}) on {}:{} (allowed client: {}).",
                  m_canonicalRoot.toStdString(),
                  m_writable ? "read-write" : "read-only",
                  m_bindAddress.toString().toStdString(),
                  m_server->serverPort(),
                  m_allowedClientIp.isNull() ? "any-with-token"
                                             : m_allowedClientIp.toString().toStdString());
    return true;
}

void SharedFolderServer::closeCachedReadFile() {
    for (CachedReadEntry& entry : m_readCache) {
        if (entry.file) {
            entry.file->close();
            delete entry.file;
        }
    }
    m_readCache.clear();
}

void SharedFolderServer::closeCachedWriteFile() {
    if (m_cachedWriteFile) {
        m_cachedWriteFile->flush();
        m_cachedWriteFile->close();
        delete m_cachedWriteFile;
        m_cachedWriteFile = nullptr;
    }
    m_cachedWritePath.clear();
    m_cachedWriteRel.clear();
}

void SharedFolderServer::closeCachedFiles() {
    closeCachedReadFile();
    closeCachedWriteFile();
}

void SharedFolderServer::stop() {
    if (m_cacheIdleTimer) {
        m_cacheIdleTimer->stop();
    }
    closeCachedFiles();
    for (ClientState* state : m_clients) {
        if (state->socket) {
            state->socket->disconnect(this);
            state->socket->abort();
            state->socket->deleteLater();
        }
        delete state;
    }
    m_clients.clear();

    if (m_server) {
        m_server->close();
        delete m_server;
        m_server = nullptr;
    }
    m_canonicalRoot.clear();
    m_authToken.clear();
    m_inodeCache.clear();
}

bool SharedFolderServer::isRunning() const {
    return m_server && m_server->isListening();
}

quint16 SharedFolderServer::serverPort() const {
    return m_server ? m_server->serverPort() : 0;
}

quint64 SharedFolderServer::stableInode(const QString& normalizedRel) {
    if (normalizedRel.isEmpty()) {
        return 1;
    }
    const QByteArray hash = QCryptographicHash::hash(
        normalizedRel.toUtf8(), QCryptographicHash::Sha256);
    const quint64 value = readBe64(hash.constData()) & 0x7FFFFFFFFFFFFFFFULL;
    return value > 1 ? value : 2;
}

quint64 SharedFolderServer::cachedStableInode(const QString& normalizedRel) {
    if (normalizedRel.isEmpty()) {
        return 1;
    }
    auto it = m_inodeCache.constFind(normalizedRel);
    if (it != m_inodeCache.constEnd()) {
        return it.value();
    }
    if (m_inodeCache.size() >= 16384) {
        m_inodeCache.clear();
    }
    const quint64 ino = stableInode(normalizedRel);
    m_inodeCache.insert(normalizedRel, ino);
    return ino;
}

bool SharedFolderServer::resolveSafePath(const QString& canonicalRoot,
                                         const QString& relPosix,
                                         QString* outFullPath,
                                         QString* outNormalizedRel,
                                         bool allowRoot) {
    if (canonicalRoot.isEmpty() || relPosix.contains(QChar('\0')) ||
        relPosix.contains(QLatin1Char('\\')) || relPosix.contains(QLatin1Char(':'))) {
        return false;
    }

    QString trimmed = relPosix;
    while (trimmed.startsWith(QLatin1Char('/'))) {
        trimmed.remove(0, 1);
    }
    if (trimmed.isEmpty()) {
        if (!allowRoot) {
            return false;
        }
        if (outFullPath) *outFullPath = canonicalRoot;
        if (outNormalizedRel) outNormalizedRel->clear();
        return true;
    }

    const QStringList rawParts = trimmed.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList parts;
    parts.reserve(rawParts.size());
    for (const QString& part : rawParts) {
        if (part == QLatin1String(".")) {
            continue;
        }
        if (part == QLatin1String("..")) {
            return false;
        }
        if (part.endsWith(QLatin1Char(' ')) || part.endsWith(QLatin1Char('.'))) {
            return false;
        }
#ifdef Q_OS_WIN
        if (hasReservedWindowsName(part)) {
            return false;
        }
#endif
        parts.append(part);
    }
    if (parts.isEmpty()) {
        if (!allowRoot) {
            return false;
        }
        if (outFullPath) *outFullPath = canonicalRoot;
        if (outNormalizedRel) outNormalizedRel->clear();
        return true;
    }

    QString normalizedRoot = QDir::fromNativeSeparators(canonicalRoot);
    while (normalizedRoot.size() > 3 && normalizedRoot.endsWith(QLatin1Char('/'))) {
        normalizedRoot.chop(1);
    }

    QString cur = normalizedRoot;
    for (int i = 0; i < parts.size(); ++i) {
        cur = cur.endsWith(QLatin1Char('/'))
                  ? (cur + parts.at(i))
                  : (cur + QLatin1Char('/') + parts.at(i));
        bool segExists = false;
        if (isReparsePointOrSymlink(cur, &segExists) && segExists) {
            return false;
        }
    }

    const QString cleaned = QDir::cleanPath(cur);
    if (!isInsideRoot(normalizedRoot, cleaned)) {
        return false;
    }
    const QFileInfo fi(cleaned);
    if (fi.exists()) {
        const QString canon = QDir::fromNativeSeparators(fi.canonicalFilePath());
        if (canon.isEmpty() || !isInsideRoot(normalizedRoot, canon)) {
            return false;
        }
    } else {
        const QFileInfo parentInfo(fi.absolutePath());
        if (parentInfo.exists()) {
            const QString parentCanon = QDir::fromNativeSeparators(parentInfo.canonicalFilePath());
            if (parentCanon.isEmpty() || !isInsideRoot(normalizedRoot, parentCanon)) {
                return false;
            }
        }
    }

    if (outFullPath) *outFullPath = cleaned;
    if (outNormalizedRel) *outNormalizedRel = parts.join(QLatin1Char('/'));
    return true;
}

void SharedFolderServer::onNewConnection() {
    while (m_server && m_server->hasPendingConnections()) {
        QTcpSocket* sock = m_server->nextPendingConnection();
        if (!sock) {
            continue;
        }
        const QHostAddress peer = normalizeIpv4(sock->peerAddress());
        if (!m_allowedClientIp.isNull() && peer != m_allowedClientIp) {
            LOG_QEMU_WARN("SharedFolderServer: Rejecting unexpected peer {}.",
                          peer.toString().toStdString());
            sock->abort();
            sock->deleteLater();
            continue;
        }
        sock->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        auto* state = new ClientState();
        state->socket = sock;
        m_clients.append(state);

        connect(sock, &QTcpSocket::readyRead, this, [this, state]() {
            handleClientData(state);
        });
        connect(sock, &QTcpSocket::disconnected, this, [this, sock]() {
            removeClient(sock);
        });
    }
}

void SharedFolderServer::removeClient(QTcpSocket* socket) {
    closeCachedFiles();
    for (int i = 0; i < m_clients.size(); ++i) {
        if (m_clients[i]->socket == socket) {
            ClientState* state = m_clients.takeAt(i);
            socket->deleteLater();
            delete state;
            return;
        }
    }
}

void SharedFolderServer::sendStatus(QTcpSocket* socket, qint32 status) {
    QByteArray out;
    out.reserve(4);
    appendBeI32(out, status);
    socket->write(out);
    socket->flush();
}

void SharedFolderServer::handleClientData(ClientState* state) {
    if (!state || !state->socket) {
        return;
    }
    state->buffer.append(state->socket->readAll());

    while (state->buffer.size() >= kHeaderBytes) {
        const char* hdr = state->buffer.constData();
        const quint8 op = static_cast<quint8>(hdr[0]);
        const quint32 pathLen = readBe32(hdr + 1);
        const quint64 offset = readBe64(hdr + 5);
        const quint32 length = readBe32(hdr + 13);

        if (pathLen > kMaxPathBytes) {
            sendStatus(state->socket, kLinuxEnametoolong);
            state->socket->disconnectFromHost();
            return;
        }

        quint32 extraLen = 0;
        if (op == OpWrite || op == OpRename) {
            if (length > kMaxPayloadBytes) {
                sendStatus(state->socket, kLinuxEinval);
                state->socket->disconnectFromHost();
                return;
            }
            extraLen = length;
        }

        const qsizetype frameBytes =
            static_cast<qsizetype>(kHeaderBytes) + static_cast<qsizetype>(pathLen) +
            static_cast<qsizetype>(extraLen);
        if (state->buffer.size() < frameBytes) {
            return;
        }

        const QByteArray pathBytes =
            state->buffer.mid(kHeaderBytes, static_cast<qsizetype>(pathLen));
        const QByteArray extraBytes =
            extraLen ? state->buffer.mid(kHeaderBytes + static_cast<qsizetype>(pathLen),
                                         static_cast<qsizetype>(extraLen))
                     : QByteArray();
        state->buffer.remove(0, frameBytes);

        QTcpSocket* sock = state->socket;
        dispatchRequest(state, op, offset, length, pathBytes, extraBytes);
        if (!m_clients.contains(state) || sock->state() != QAbstractSocket::ConnectedState) {
            return;
        }
    }
}

void SharedFolderServer::dispatchRequest(ClientState* state, quint8 op,
                                         quint64 offset, quint32 length,
                                         const QByteArray& pathBytes,
                                         const QByteArray& extraBytes) {
    QTcpSocket* sock = state->socket;
    if (op == OpAuth) {
        if (constantTimeEquals(pathBytes, m_authToken.toLatin1())) {
            state->authenticated = true;
            sendStatus(sock, 0);
        } else {
            LOG_QEMU_WARN("SharedFolderServer: Invalid auth token from {}.",
                          normalizeIpv4(sock->peerAddress()).toString().toStdString());
            sendStatus(sock, kLinuxEacces);
            sock->disconnectFromHost();
        }
        return;
    }

    if (!state->authenticated) {
        sendStatus(sock, kLinuxEacces);
        sock->disconnectFromHost();
        return;
    }

    if (op == OpStatfs) {
        const QStorageInfo storage(m_canonicalRoot);
        const quint64 bsize = 4096;
        const quint64 totalBytes = storage.isValid() && storage.bytesTotal() > 0
                                       ? static_cast<quint64>(storage.bytesTotal())
                                       : 64ULL * 1024 * 1024 * 1024;
        const quint64 availBytes = storage.isValid() && storage.bytesAvailable() >= 0
                                       ? static_cast<quint64>(storage.bytesAvailable())
                                       : totalBytes / 2;
        const quint64 freeBytes = storage.isValid() && storage.bytesFree() >= 0
                                      ? static_cast<quint64>(storage.bytesFree())
                                      : availBytes;
        QByteArray out;
        out.reserve(36);
        appendBeI32(out, 0);
        appendBe64(out, bsize);
        appendBe64(out, totalBytes / bsize);
        appendBe64(out, freeBytes / bsize);
        appendBe64(out, availBytes / bsize);
        sock->write(out);
        sock->flush();
        return;
    }

    const QString relRaw = QString::fromUtf8(pathBytes);
    const bool allowRoot = (op == OpList || op == OpStat);
    QString fullPath;
    QString normRel;
    bool fastCachedHit = false;
    if ((op == OpRead || op == OpWrite) &&
        normalizeLexicalRel(relRaw, &normRel, false)) {
        if (op == OpRead) {
            for (const CachedReadEntry& entry : m_readCache) {
                if (entry.file && entry.file->isOpen() && !entry.normRel.isEmpty() &&
                    normRel == entry.normRel) {
                    fullPath = entry.fullPath;
                    fastCachedHit = true;
                    break;
                }
            }
        } else if (op == OpWrite && m_writable && m_cachedWriteFile && m_cachedWriteFile->isOpen() &&
                   !m_cachedWriteRel.isEmpty() && normRel == m_cachedWriteRel) {
            fullPath = m_cachedWritePath;
            fastCachedHit = true;
        }
    }
    if (!fastCachedHit &&
        !resolveSafePath(m_canonicalRoot, relRaw, &fullPath, &normRel, allowRoot)) {
        sendStatus(sock, kLinuxEacces);
        return;
    }

    switch (op) {
    case OpStat: {
        if (m_cachedWriteFile && m_cachedWritePath == fullPath) {
            m_cachedWriteFile->flush();
        }
        QFileInfo fi(fullPath);
        if (!fi.exists()) {
            sendStatus(sock, kLinuxEnoent);
            return;
        }
        const quint8 isDir = fi.isDir() ? 1 : 0;
        const quint64 size = isDir ? 0 : static_cast<quint64>(qMax<qint64>(0, fi.size()));
        const quint64 mtime = fileMtimeSecs(fi);
        const quint64 ino = cachedStableInode(normRel);
        QByteArray out;
        out.reserve(29);
        appendBeI32(out, 0);
        appendU8(out, isDir);
        appendBe64(out, size);
        appendBe64(out, mtime);
        appendBe64(out, ino);
        sock->write(out);
        sock->flush();
        return;
    }
    case OpList: {
        QFileInfo fi(fullPath);
        if (!fi.exists()) {
            sendStatus(sock, kLinuxEnoent);
            return;
        }
        if (!fi.isDir()) {
            sendStatus(sock, kLinuxEnotdir);
            return;
        }
        struct ListItem {
            QString name;
            quint8 isDir;
            quint64 size;
            quint64 mtime;
        };
        QVector<ListItem> items;
#ifdef Q_OS_WIN
        const QString searchPattern = QDir::toNativeSeparators(fullPath) + QStringLiteral("\\*");
        WIN32_FIND_DATAW fd;
        HANDLE hFind = FindFirstFileW(reinterpret_cast<LPCWSTR>(searchPattern.utf16()), &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
                    continue;
                }
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                    continue;
                }
                ListItem item;
                item.name = QString::fromWCharArray(fd.cFileName);
                item.isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ? 1 : 0;
                item.size = item.isDir
                                ? 0
                                : ((static_cast<quint64>(fd.nFileSizeHigh) << 32) |
                                   static_cast<quint64>(fd.nFileSizeLow));
                const quint64 ft = (static_cast<quint64>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                                   static_cast<quint64>(fd.ftLastWriteTime.dwLowDateTime);
                constexpr quint64 kWinToUnixEpoch100ns = 116444736000000000ULL;
                item.mtime = (ft > kWinToUnixEpoch100ns)
                                 ? ((ft - kWinToUnixEpoch100ns) / 10000000ULL)
                                 : 0;
                items.append(std::move(item));
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
        std::sort(items.begin(), items.end(), [](const ListItem& a, const ListItem& b) {
            return a.name < b.name;
        });
#else
        QDir dir(fullPath);
        const QFileInfoList entries = dir.entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
            QDir::Name);
        items.reserve(entries.size());
        for (const QFileInfo& entry : entries) {
            if (isReparsePointOrSymlink(entry.absoluteFilePath())) {
                continue;
            }
            ListItem item;
            item.name = entry.fileName();
            item.isDir = entry.isDir() ? 1 : 0;
            item.size = item.isDir ? 0 : static_cast<quint64>(qMax<qint64>(0, entry.size()));
            item.mtime = fileMtimeSecs(entry);
            items.append(std::move(item));
        }
#endif
        QByteArray payload;
        payload.reserve(items.size() * 64);
        quint32 count = 0;
        for (const ListItem& item : items) {
            const QString childNorm = normRel.isEmpty()
                                          ? item.name
                                          : (normRel + QLatin1Char('/') + item.name);
            const quint64 ino = cachedStableInode(childNorm);
            const QByteArray nameBytes = item.name.toUtf8();
            appendU8(payload, item.isDir);
            appendBe64(payload, item.size);
            appendBe64(payload, item.mtime);
            appendBe64(payload, ino);
            appendBe32(payload, static_cast<quint32>(nameBytes.size()));
            payload.append(nameBytes);
            ++count;
        }
        QByteArray out;
        out.reserve(8 + payload.size());
        appendBeI32(out, 0);
        appendBe32(out, count);
        out.append(payload);
        sock->write(out);
        sock->flush();
        return;
    }
    case OpRead: {
        if (m_cachedWriteFile && m_cachedWritePath == fullPath) {
            closeCachedWriteFile();
        }
        int cacheIdx = -1;
        for (int i = 0; i < m_readCache.size(); ++i) {
            if (m_readCache[i].file && m_readCache[i].fullPath == fullPath &&
                m_readCache[i].file->isOpen()) {
                cacheIdx = i;
                break;
            }
        }
        if (cacheIdx < 0) {
            QFileInfo fi(fullPath);
            if (!fi.exists()) {
                sendStatus(sock, kLinuxEnoent);
                return;
            }
            if (fi.isDir()) {
                sendStatus(sock, kLinuxEisdir);
                return;
            }
            auto* file = new QFile(fullPath);
            if (!file->open(QIODevice::ReadOnly)) {
                delete file;
                sendStatus(sock, kLinuxEacces);
                return;
            }
            constexpr int kMaxReadCacheEntries = 8;
            if (m_readCache.size() >= kMaxReadCacheEntries) {
                int evictIdx = 0;
                for (int i = 1; i < m_readCache.size(); ++i) {
                    if (m_readCache[i].lastUseTick < m_readCache[evictIdx].lastUseTick) {
                        evictIdx = i;
                    }
                }
                if (m_readCache[evictIdx].file) {
                    m_readCache[evictIdx].file->close();
                    delete m_readCache[evictIdx].file;
                }
                m_readCache.removeAt(evictIdx);
            }
            CachedReadEntry entry;
            entry.file = file;
            entry.fullPath = fullPath;
            entry.normRel = normRel;
            entry.lastUseTick = m_readCacheTick++;
            m_readCache.append(entry);
            cacheIdx = m_readCache.size() - 1;
        }
        m_readCache[cacheIdx].lastUseTick = m_readCacheTick++;
        QFile* readFile = m_readCache[cacheIdx].file;
        const qint64 readOff = static_cast<qint64>(offset);
        if (readOff < 0 || !readFile->seek(readOff)) {
            readFile->close();
            delete readFile;
            m_readCache.removeAt(cacheIdx);
            sendStatus(sock, kLinuxEio);
            return;
        }
        const quint32 clamped = qMin(length, kMaxPayloadBytes);
        const QByteArray data = readFile->read(clamped);
        if (m_cacheIdleTimer) m_cacheIdleTimer->start();
        QByteArray out;
        out.reserve(8 + data.size());
        appendBeI32(out, 0);
        appendBe32(out, static_cast<quint32>(data.size()));
        out.append(data);
        sock->write(out);
        sock->flush();
        return;
    }
    case OpWrite: {
        if (!m_writable) {
            sendStatus(sock, kLinuxErofs);
            return;
        }
        for (int i = 0; i < m_readCache.size(); ++i) {
            if (m_readCache[i].fullPath == fullPath) {
                if (m_readCache[i].file) {
                    m_readCache[i].file->close();
                    delete m_readCache[i].file;
                }
                m_readCache.removeAt(i);
                break;
            }
        }
        if (!m_cachedWriteFile || m_cachedWritePath != fullPath || !m_cachedWriteFile->isOpen()) {
            closeCachedWriteFile();
            QFileInfo fi(fullPath);
            if (!fi.exists()) {
                sendStatus(sock, kLinuxEnoent);
                return;
            }
            if (fi.isDir()) {
                sendStatus(sock, kLinuxEisdir);
                return;
            }
            auto* file = new QFile(fullPath);
            if (!file->open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) {
                delete file;
                sendStatus(sock, kLinuxEacces);
                return;
            }
            m_cachedWriteFile = file;
            m_cachedWritePath = fullPath;
            m_cachedWriteRel = normRel;
        }
        const qint64 writeOff = static_cast<qint64>(offset);
        if (writeOff < 0 || !m_cachedWriteFile->seek(writeOff)) {
            closeCachedWriteFile();
            sendStatus(sock, kLinuxEio);
            return;
        }
        const qint64 written = m_cachedWriteFile->write(extraBytes);
        if (written < 0) {
            closeCachedWriteFile();
            sendStatus(sock, kLinuxEio);
            return;
        }
        if (m_cacheIdleTimer) m_cacheIdleTimer->start();
        QByteArray out;
        out.reserve(8);
        appendBeI32(out, 0);
        appendBe32(out, static_cast<quint32>(written));
        sock->write(out);
        sock->flush();
        return;
    }
    case OpCreate: {
        if (!m_writable) {
            sendStatus(sock, kLinuxErofs);
            return;
        }
        closeCachedFiles();
        const QFileInfo existing(fullPath);
        if ((length & kCreateFlagExcl) && existing.exists()) {
            sendStatus(sock, kLinuxEexist);
            return;
        }
        if (existing.isDir()) {
            sendStatus(sock, kLinuxEisdir);
            return;
        }
        QFile file(fullPath);
        QIODevice::OpenMode mode = QIODevice::ReadWrite;
        if (length & kCreateFlagTrunc) {
            mode |= QIODevice::Truncate;
        }
        if (!file.open(mode)) {
            sendStatus(sock, kLinuxEacces);
            return;
        }
        file.close();
        sendStatus(sock, 0);
        return;
    }
    case OpTruncate: {
        if (!m_writable) {
            sendStatus(sock, kLinuxErofs);
            return;
        }
        closeCachedFiles();
        QFileInfo fi(fullPath);
        if (!fi.exists()) {
            sendStatus(sock, kLinuxEnoent);
            return;
        }
        if (fi.isDir()) {
            sendStatus(sock, kLinuxEisdir);
            return;
        }
        QFile file(fullPath);
        if (!file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) {
            sendStatus(sock, kLinuxEacces);
            return;
        }
        if (!file.resize(static_cast<qint64>(offset))) {
            sendStatus(sock, kLinuxEio);
            return;
        }
        sendStatus(sock, 0);
        return;
    }
    case OpMkdir: {
        if (!m_writable) {
            sendStatus(sock, kLinuxErofs);
            return;
        }
        if (QFileInfo::exists(fullPath)) {
            sendStatus(sock, kLinuxEexist);
            return;
        }
        if (!QDir().mkdir(fullPath)) {
            sendStatus(sock, kLinuxEio);
            return;
        }
        sendStatus(sock, 0);
        return;
    }
    case OpUnlink: {
        if (!m_writable) {
            sendStatus(sock, kLinuxErofs);
            return;
        }
        closeCachedFiles();
        QFileInfo fi(fullPath);
        if (!fi.exists()) {
            sendStatus(sock, kLinuxEnoent);
            return;
        }
        if (fi.isDir()) {
            sendStatus(sock, kLinuxEisdir);
            return;
        }
        if (!QFile::remove(fullPath)) {
            sendStatus(sock, kLinuxEacces);
            return;
        }
        LOG_QEMU_INFO("SharedFolderServer: Deleted '{}' at guest request.", normRel.toStdString());
        sendStatus(sock, 0);
        return;
    }
    case OpRmdir: {
        if (!m_writable) {
            sendStatus(sock, kLinuxErofs);
            return;
        }
        QFileInfo fi(fullPath);
        if (!fi.exists()) {
            sendStatus(sock, kLinuxEnoent);
            return;
        }
        if (!fi.isDir()) {
            sendStatus(sock, kLinuxEnotdir);
            return;
        }
        QDir dir(fullPath);
        if (!dir.isEmpty()) {
            sendStatus(sock, kLinuxEnotempty);
            return;
        }
        if (!QDir().rmdir(fullPath)) {
            sendStatus(sock, kLinuxEio);
            return;
        }
        sendStatus(sock, 0);
        return;
    }
    case OpRename: {
        if (!m_writable) {
            sendStatus(sock, kLinuxErofs);
            return;
        }
        closeCachedFiles();
        QString newFull;
        QString newNorm;
        if (!resolveSafePath(m_canonicalRoot, QString::fromUtf8(extraBytes),
                             &newFull, &newNorm, false)) {
            sendStatus(sock, kLinuxEacces);
            return;
        }
        if (!QFileInfo::exists(fullPath)) {
            sendStatus(sock, kLinuxEnoent);
            return;
        }
#ifdef Q_OS_WIN
        const QString oldNative = QDir::toNativeSeparators(fullPath);
        const QString newNative = QDir::toNativeSeparators(newFull);
        if (!MoveFileExW(reinterpret_cast<LPCWSTR>(oldNative.utf16()),
                         reinterpret_cast<LPCWSTR>(newNative.utf16()),
                         MOVEFILE_REPLACE_EXISTING)) {
            const DWORD err = GetLastError();
            if (err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION) {
                sendStatus(sock, kLinuxEacces);
            } else if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
                sendStatus(sock, kLinuxEnoent);
            } else {
                sendStatus(sock, kLinuxEio);
            }
            return;
        }
#else
        if (std::rename(fullPath.toLocal8Bit().constData(),
                        newFull.toLocal8Bit().constData()) != 0) {
            sendStatus(sock, -(errno ? errno : EIO));
            return;
        }
#endif
        sendStatus(sock, 0);
        return;
    }
    case OpSetMtime: {
        if (!m_writable) {
            sendStatus(sock, kLinuxErofs);
            return;
        }
        closeCachedFiles();
        QFileInfo fi(fullPath);
        if (!fi.exists()) {
            sendStatus(sock, kLinuxEnoent);
            return;
        }
        QFile file(fullPath);
        if (!file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) {
            sendStatus(sock, kLinuxEacces);
            return;
        }
        const QDateTime dt = QDateTime::fromSecsSinceEpoch(
            static_cast<qint64>(offset), QTimeZone::utc());
        file.setFileTime(dt, QFileDevice::FileModificationTime);
        sendStatus(sock, 0);
        return;
    }
    default:
        sendStatus(sock, kLinuxEnosys);
        return;
    }
}

} // namespace virtual_machine
