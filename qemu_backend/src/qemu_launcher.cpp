#include "qemu_backend/qemu_launcher.h"
#include "core/logger.h"
#include "core/runtime_asset_manifest.h"
#include <QFileInfo>
#include <QMap>
#include <QProcessEnvironment>
#include <QTextStream>

void QemuLauncher::enableGdbStub(quint16 port, bool pauseGuest) {
    m_gdbPort    = port;
    m_gdbEnabled = true;
    m_pauseGuest = pauseGuest;
    LOG_QEMU_INFO("QemuLauncher: GDB stub enabled on :{}; initial pause={}",
                  port, pauseGuest);
}

void QemuLauncher::setExtraEnvironment(const QString& name, const QString& value) {
    if (!name.trimmed().isEmpty()) {
        m_extraEnv.insert(name.trimmed(), value);
    }
}

void QemuLauncher::clearExtraEnvironment() {
    m_extraEnv.clear();
}

QemuLauncher::QemuLauncher(QObject* parent)
    : QObject(parent), m_process(new QProcess(this)) {
    connect(m_process, &QProcess::readyReadStandardOutput, this, &QemuLauncher::onReadyReadStandardOutput);
    connect(m_process, &QProcess::readyReadStandardError, this, &QemuLauncher::onReadyReadStandardError);
    connect(m_process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, &QemuLauncher::onProcessFinished);
}

QemuLauncher::~QemuLauncher() {
    stop();
}

bool QemuLauncher::start(const std::string& qemuPath, const QStringList& args) {
    if (isRunning()) {
        LOG_QEMU_WARN("QemuLauncher: QEMU is already running. Please terminate the active session first.");
        return false;
    }

    // -S is needed for preboot patching (for example SMC interception).
    // DRM discovery runs asynchronously against an already-running guest.
    QStringList effectiveArgs = args;
    if (m_gdbEnabled) {
        effectiveArgs << "-gdb" << QString("tcp::%1").arg(m_gdbPort);
        if (m_pauseGuest) {
            effectiveArgs << "-S";
            LOG_QEMU_INFO("QemuLauncher: GDB preboot mode; guest paused on :{}",
                          m_gdbPort);
        } else {
            LOG_QEMU_INFO("QemuLauncher: GDB diagnostic mode; guest starts running on :{}",
                          m_gdbPort);
        }
    }

    LOG_QEMU_INFO("QemuLauncher: Executing: {} {}", qemuPath, effectiveArgs.join(" ").toStdString());
    
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    QStringList dllDirectories;
    const QString executableDirectory =
        QFileInfo(QString::fromStdString(qemuPath)).absolutePath();
    if (!executableDirectory.isEmpty()) dllDirectories << executableDirectory;
    const QString manifestDllDirectory = core::RuntimeAssetManifest::path(
        QStringLiteral("qemu_dll_directory"));
    if (!manifestDllDirectory.isEmpty() &&
        QFileInfo(manifestDllDirectory).isDir())
        dllDirectories << manifestDllDirectory;
    const QString currentPath = environment.value("PATH");
    QStringList pathEntries = currentPath.split(';', Qt::SkipEmptyParts);
    for (const QString& directory : dllDirectories) {
        if (!pathEntries.contains(directory, Qt::CaseInsensitive))
            pathEntries.prepend(directory);
    }
    environment.insert("PATH", pathEntries.join(';'));
    for (auto it = m_extraEnv.constBegin(); it != m_extraEnv.constEnd(); ++it) {
        if (it.value().isEmpty()) {
            environment.remove(it.key());
        } else {
            environment.insert(it.key(), it.value());
        }
    }
    m_process->setProcessEnvironment(environment);
    m_process->start(QString::fromStdString(qemuPath), effectiveArgs);
    if (!m_process->waitForStarted(3000)) {
        LOG_QEMU_ERROR("QemuLauncher: Failed to launch QEMU process: {}", m_process->errorString().toStdString());
        return false;
    }

    LOG_QEMU_INFO("QemuLauncher: Process spawned successfully (PID: {})", m_process->processId());
    emit stateChanged(true);
    return true;
}

void QemuLauncher::stop() {
    if (isRunning()) {
        LOG_QEMU_INFO("QemuLauncher: Terminating active virtual machine process...");
        m_process->terminate();
        if (!m_process->waitForFinished(3000)) {
            LOG_QEMU_WARN("QemuLauncher: QEMU did not close gracefully. Killing process...");
            m_process->kill();
            m_process->waitForFinished(1000);
        }
    }
}

bool QemuLauncher::waitForFinished(int timeoutMs) {
    if (!m_process) {
        return true;
    }
    if (m_process->state() == QProcess::NotRunning) {
        return true;
    }
    return m_process->waitForFinished(timeoutMs);
}

bool QemuLauncher::isRunning() const {
    return m_process && m_process->state() == QProcess::Running;
}

qint64 QemuLauncher::processId() const {
    return (m_process && m_process->state() == QProcess::Running)
               ? m_process->processId()
               : 0;
}

void QemuLauncher::writeData(const QByteArray& data) {
    if (m_process && m_process->state() == QProcess::Running) {
        m_process->write(data);
        m_process->waitForBytesWritten(5);
    }
}

void QemuLauncher::onReadyReadStandardOutput() {
    QByteArray data = m_process->readAllStandardOutput();
    QTextStream stream(&data);
    QString line;
    while (stream.readLineInto(&line)) {
        LOG_QEMU_INFO("{}", line.toStdString());
        emit logLineRead(line);
    }
}

void QemuLauncher::onReadyReadStandardError() {
    QByteArray data = m_process->readAllStandardError();
    QTextStream stream(&data);
    QString line;
    while (stream.readLineInto(&line)) {
        LOG_QEMU_WARN("{}", line.toStdString());
        emit logLineRead(line);
    }
}

void QemuLauncher::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    LOG_QEMU_INFO("QemuLauncher: Process terminated with exit code {} ({})", 
        exitCode, exitStatus == QProcess::NormalExit ? "Normal Exit" : "Crash Exit");
    emit stateChanged(false);
    emit finished(exitCode);
}
