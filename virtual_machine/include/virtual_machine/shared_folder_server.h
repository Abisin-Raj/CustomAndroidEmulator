#pragma once

#include <QHash>
#include <QHostAddress>
#include <QObject>
#include <QString>
#include <QVector>

class QFile;
class QTcpServer;
class QTcpSocket;
class QTimer;

namespace virtual_machine {

class SharedFolderServer final : public QObject {
    Q_OBJECT
public:
    enum Op : quint8 {
        OpAuth     = 0,
        OpList     = 1,
        OpStat     = 2,
        OpRead     = 3,
        OpWrite    = 4,
        OpCreate   = 5,
        OpTruncate = 6,
        OpMkdir    = 7,
        OpUnlink   = 8,
        OpRmdir    = 9,
        OpRename   = 10,
        OpStatfs   = 11,
        OpSetMtime = 12,
    };

    static constexpr quint32 kCreateFlagExcl  = 1U;
    static constexpr quint32 kCreateFlagTrunc = 2U;

    explicit SharedFolderServer(QObject* parent = nullptr);
    ~SharedFolderServer() override;

    bool start(const QString& rootDirectory,
               const QHostAddress& bindAddress,
               quint16 port,
               const QHostAddress& allowedClientIp,
               bool writable,
               QString* errorOut = nullptr);
    void stop();

    bool isRunning() const;
    quint16 serverPort() const;
    QHostAddress bindAddress() const { return m_bindAddress; }
    QString rootDirectory() const { return m_canonicalRoot; }
    QString authToken() const { return m_authToken; }
    bool isWritable() const { return m_writable; }

    static bool resolveSafePath(const QString& canonicalRoot,
                                const QString& relPosix,
                                QString* outFullPath,
                                QString* outNormalizedRel,
                                bool allowRoot = true);
    static quint64 stableInode(const QString& normalizedRel);

private slots:
    void onNewConnection();

private:
    struct ClientState {
        QTcpSocket* socket = nullptr;
        QByteArray buffer;
        bool authenticated = false;
    };

    void handleClientData(ClientState* state);
    void dispatchRequest(ClientState* state, quint8 op, quint64 offset,
                         quint32 length, const QByteArray& pathBytes,
                         const QByteArray& extraBytes);
    void sendStatus(QTcpSocket* socket, qint32 status);
    void removeClient(QTcpSocket* socket);
    quint64 cachedStableInode(const QString& normalizedRel);
    void closeCachedFiles();
    void closeCachedReadFile();
    void closeCachedWriteFile();

    struct CachedReadEntry {
        QFile* file = nullptr;
        QString fullPath;
        QString normRel;
        quint64 lastUseTick = 0;
    };

    QTcpServer* m_server = nullptr;
    QVector<ClientState*> m_clients;
    QVector<CachedReadEntry> m_readCache;
    quint64 m_readCacheTick = 1;
    QFile* m_cachedWriteFile = nullptr;
    QString m_cachedWritePath;
    QString m_cachedWriteRel;
    QHash<QString, quint64> m_inodeCache;
    QTimer* m_cacheIdleTimer = nullptr;
    QString m_canonicalRoot;
    QString m_authToken;
    QHostAddress m_bindAddress;
    QHostAddress m_allowedClientIp;
    bool m_writable = false;
};

} // namespace virtual_machine
