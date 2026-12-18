#pragma once
#include <QMap>
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <string>
#include <cstdint>

class QemuLauncher : public QObject {
    Q_OBJECT
public:
    explicit QemuLauncher(QObject* parent = nullptr);
    ~QemuLauncher();

    // Enable the GDB stub. Pause only when the caller needs preboot access to
    // guest memory; diagnostic clients must not hold normal boot behind -S.
    void enableGdbStub(quint16 port, bool pauseGuest = true);
    quint16 gdbPort() const { return m_gdbPort; }
    bool isGdbEnabled() const { return m_gdbEnabled; }
    void setExtraEnvironment(const QString& name, const QString& value);
    void clearExtraEnvironment();

    bool start(const std::string& qemuPath, const QStringList& args);
    void stop();
    bool waitForFinished(int timeoutMs);
    bool isRunning() const;
    qint64 processId() const;
    void writeData(const QByteArray& data);

signals:
    void stateChanged(bool running);
    void finished(int exitCode);
    void logLineRead(const QString& line);
    void frameReady(int width, int height, int stride, const uint8_t* pixels);

private slots:
    void onReadyReadStandardOutput();
    void onReadyReadStandardError();
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);

private:
    QProcess* m_process;
    quint16   m_gdbPort    = 1234;
    bool      m_gdbEnabled = false;
    bool      m_pauseGuest = true;
    QMap<QString, QString> m_extraEnv;
};

