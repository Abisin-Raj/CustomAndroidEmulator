#include "android_task_manager.h"
#include "virtual_machine/vm_manager.h"

#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QShowEvent>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

AndroidTaskManager::AndroidTaskManager(VmManager* vmManager, QWidget* parent)
    : QWidget(parent), m_vmManager(vmManager) {
    setupUi();
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(2000);
    connect(m_pollTimer, &QTimer::timeout, this, &AndroidTaskManager::refreshNow);
    setVmManager(vmManager);
}

void AndroidTaskManager::setVmManager(VmManager* vmManager) {
    m_vmManager = vmManager;
    if (m_vmManager) {
        connect(m_vmManager, &VmManager::guestProcessSnapshotReady, this,
                &AndroidTaskManager::onSnapshotReceived, Qt::UniqueConnection);
    }
}

QString AndroidTaskManager::findAdbExecutable() {
    QString adb = QStandardPaths::findExecutable(QStringLiteral("adb.exe"));
    if (!adb.isEmpty()) return QDir::cleanPath(adb);
    adb = QStandardPaths::findExecutable(QStringLiteral("adb"));
    if (!adb.isEmpty()) return QDir::cleanPath(adb);
    const QString fallback = QDir::home().filePath(QStringLiteral("platform-tools/adb.exe"));
    if (QFileInfo::exists(fallback)) return QDir::cleanPath(fallback);
    return {};
}

void AndroidTaskManager::setupUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(10);

    m_summaryLabel = new QLabel(
        QStringLiteral("Task Manager idle (zero overhead while hidden). Open while VM is running to sample."),
        this);
    m_summaryLabel->setObjectName(QStringLiteral("pathSummary"));
    root->addWidget(m_summaryLabel);

    auto* topRow = new QHBoxLayout();
    m_filterEdit = new QLineEdit(this);
    m_filterEdit->setPlaceholderText(QStringLiteral("Filter process / package..."));
    m_autoRefreshCheck = new QCheckBox(QStringLiteral("Auto-refresh (2s)"), this);
    m_autoRefreshCheck->setChecked(true);
    auto* refreshBtn = new QPushButton(QStringLiteral("Refresh"), this);
    topRow->addWidget(m_filterEdit, 1);
    topRow->addWidget(m_autoRefreshCheck);
    topRow->addWidget(refreshBtn);
    root->addLayout(topRow);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(5);
    m_table->setHorizontalHeaderLabels(
        {QStringLiteral("PID"), QStringLiteral("Process / Package"),
         QStringLiteral("State"), QStringLiteral("CPU %"), QStringLiteral("RSS (MB)")});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    root->addWidget(m_table, 1);

    auto* btnRow = new QHBoxLayout();
    auto* forceStopBtn = new QPushButton(QStringLiteral("Force Stop Package"), this);
    forceStopBtn->setObjectName(QStringLiteral("primaryActionButton"));
    auto* killBtn = new QPushButton(QStringLiteral("Kill PID (-9)"), this);
    killBtn->setObjectName(QStringLiteral("dangerActionButton"));
    auto* logcatBtn = new QPushButton(QStringLiteral("Logcat for PID"), this);
    auto* useInDbBtn = new QPushButton(QStringLiteral("Use in ADB DB"), this);
    btnRow->addWidget(forceStopBtn);
    btnRow->addWidget(killBtn);
    btnRow->addWidget(logcatBtn);
    btnRow->addWidget(useInDbBtn);
    btnRow->addStretch();
    root->addLayout(btnRow);

    connect(refreshBtn, &QPushButton::clicked, this, &AndroidTaskManager::refreshNow);
    connect(m_filterEdit, &QLineEdit::textChanged, this, &AndroidTaskManager::onFilterChanged);
    connect(m_autoRefreshCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked && isVisible()) {
            m_pollTimer->start();
        } else {
            m_pollTimer->stop();
        }
    });
    connect(forceStopBtn, &QPushButton::clicked, this, &AndroidTaskManager::onForceStopClicked);
    connect(killBtn, &QPushButton::clicked, this, &AndroidTaskManager::onKillPidClicked);
    connect(logcatBtn, &QPushButton::clicked, this, &AndroidTaskManager::onViewLogcatClicked);
    connect(useInDbBtn, &QPushButton::clicked, this, [this]() {
        const QString name = selectedProcessName();
        if (!name.isEmpty()) emit inspectPackageRequested(name);
    });
}

void AndroidTaskManager::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    refreshNow();
    if (m_autoRefreshCheck && m_autoRefreshCheck->isChecked() && m_pollTimer) {
        m_pollTimer->start();
    }
}

void AndroidTaskManager::hideEvent(QHideEvent* event) {
    if (m_pollTimer) {
        m_pollTimer->stop();
    }
    QWidget::hideEvent(event);
}

void AndroidTaskManager::refreshNow() {
    if (!m_vmManager || !m_vmManager->isVmRunning()) {
        m_summaryLabel->setText(QStringLiteral("VM is stopped."));
        return;
    }
    m_vmManager->requestGuestProcessSnapshot();
}

bool AndroidTaskManager::parseProcStatSnapshot(const QString& raw,
                                               qint64& totalRamKbOut,
                                               qint64& availRamKbOut,
                                               QString& loadAvgOut,
                                               QList<ProcessEntry>& processesOut) {
    processesOut.clear();
    totalRamKbOut = 0;
    availRamKbOut = 0;
    loadAvgOut.clear();
    if (raw.trimmed().isEmpty()) {
        return false;
    }

    const QStringList lines = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString& line : lines) {
        const QString trimmed = line.trimmed();
        if (trimmed.startsWith(QStringLiteral("MEM "))) {
            const QStringList parts = trimmed.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (parts.size() >= 3) {
                totalRamKbOut = parts[1].toLongLong();
                availRamKbOut = parts[2].toLongLong();
            }
        } else if (trimmed.startsWith(QStringLiteral("LOAD "))) {
            loadAvgOut = trimmed.mid(5).trimmed();
        } else if (trimmed.startsWith(QStringLiteral("PROC "))) {
            const QStringList parts = trimmed.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (parts.size() >= 6) {
                ProcessEntry entry;
                entry.pid = parts[1].toInt();
                entry.state = parts[2].isEmpty() ? QChar('?') : parts[2][0];
                entry.cpuJiffies = parts[3].toULongLong();
                entry.rssKb = parts[4].toLongLong();
                entry.name = parts.mid(5).join(QStringLiteral(" "));
                processesOut.append(entry);
            }
        }
    }
    return !processesOut.isEmpty() || totalRamKbOut > 0;
}

void AndroidTaskManager::requestAdbProcessFallback() {
    const QString adb = findAdbExecutable();
    if (adb.isEmpty() || !m_vmManager) {
        m_summaryLabel->setText(QStringLiteral("Waiting for guest input_bridge or ADB..."));
        return;
    }
    auto* proc = new QProcess(this);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, proc](int code, QProcess::ExitStatus) {
                const QString out = QString::fromUtf8(proc->readAll());
                proc->deleteLater();
                QList<ProcessEntry> parsed;
                qint64 totalKb = 0, availKb = 0;
                QString load;
                if (code != 0 || !parseProcStatSnapshot(out, totalKb, availKb, load, parsed)) {
                    m_summaryLabel->setText(QStringLiteral("Guest not yet reachable via input_bridge or ADB."));
                    return;
                }
                onSnapshotReceived(out);
            });
    const QString cmd = QStringLiteral(
        "awk '/MemTotal/{t=$2}/MemAvailable/{a=$2}END{printf \"MEM %d %d\\n\",t,a}' /proc/meminfo; "
        "printf 'LOAD '; cat /proc/loadavg; "
        "ps -A -o PID,STAT,RSS,NAME 2>/dev/null | awk 'NR>1{printf \"PROC %s %s 0 %s %s\\n\",$1,$2,$3,$4}'; "
        "echo PROC_STAT_END");
    proc->start(adb, {QStringLiteral("-s"), m_vmManager->guestAdbSerial(), QStringLiteral("shell"), cmd});
}

void AndroidTaskManager::onSnapshotReceived(const QString& rawOutput) {
    QList<ProcessEntry> parsed;
    qint64 totalKb = 0, availKb = 0;
    QString load;
    if (!parseProcStatSnapshot(rawOutput, totalKb, availKb, load, parsed)) {
        if (rawOutput.isEmpty()) {
            requestAdbProcessFallback();
        } else {
            m_summaryLabel->setText(QStringLiteral("Waiting for guest input_bridge (TCP:%1)...")
                                        .arg(m_vmManager ? m_vmManager->guestInputPort() : 7777));
        }
        return;
    }

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const double dtSec = (m_lastSnapshotMs > 0 && nowMs > m_lastSnapshotMs)
        ? static_cast<double>(nowMs - m_lastSnapshotMs) / 1000.0
        : 0.0;

    QHash<int, quint64> nextJiffies;
    for (ProcessEntry& entry : parsed) {
        nextJiffies.insert(entry.pid, entry.cpuJiffies);
        if (dtSec > 0.05 && m_prevCpuJiffies.contains(entry.pid)) {
            const quint64 prev = m_prevCpuJiffies.value(entry.pid);
            if (entry.cpuJiffies >= prev) {
                // USER_HZ is 100 Hz on ARM64 Android kernels
                entry.cpuPercent = (static_cast<double>(entry.cpuJiffies - prev) / dtSec);
            }
        }
    }

    std::sort(parsed.begin(), parsed.end(), [](const ProcessEntry& a, const ProcessEntry& b) {
        if (a.cpuPercent != b.cpuPercent) return a.cpuPercent > b.cpuPercent;
        return a.rssKb > b.rssKb;
    });

    m_prevCpuJiffies = std::move(nextJiffies);
    m_lastSnapshotMs = nowMs;
    m_totalRamKb = totalKb;
    m_availRamKb = availKb;
    m_loadAvg = load;
    m_entries = std::move(parsed);

    const double totalMb = static_cast<double>(m_totalRamKb) / 1024.0;
    const double usedMb = static_cast<double>(qMax<qint64>(0, m_totalRamKb - m_availRamKb)) / 1024.0;
    m_summaryLabel->setText(
        QStringLiteral("Processes: %1 | RAM Used: %2 / %3 MB | Load: %4")
            .arg(m_entries.size())
            .arg(usedMb, 0, 'f', 0)
            .arg(totalMb, 0, 'f', 0)
            .arg(m_loadAvg.isEmpty() ? QStringLiteral("n/a") : m_loadAvg));

    renderProcesses();
}

void AndroidTaskManager::renderProcesses() {
    const int keepPid = selectedPid();
    const QString filter = m_filterEdit ? m_filterEdit->text().trimmed() : QString();
    m_table->setRowCount(0);
    int rowToSelect = -1;
    for (const ProcessEntry& entry : m_entries) {
        if (!filter.isEmpty() &&
            !entry.name.contains(filter, Qt::CaseInsensitive) &&
            !QString::number(entry.pid).contains(filter)) {
            continue;
        }
        const int r = m_table->rowCount();
        m_table->insertRow(r);
        auto* pidItem = new QTableWidgetItem(QString::number(entry.pid));
        pidItem->setData(Qt::UserRole, entry.pid);
        m_table->setItem(r, 0, pidItem);
        m_table->setItem(r, 1, new QTableWidgetItem(entry.name));
        m_table->setItem(r, 2, new QTableWidgetItem(QString(entry.state)));
        m_table->setItem(r, 3, new QTableWidgetItem(QString::number(entry.cpuPercent, 'f', 1)));
        m_table->setItem(r, 4, new QTableWidgetItem(QString::number(entry.rssKb / 1024.0, 'f', 1)));
        if (entry.pid == keepPid) rowToSelect = r;
    }
    if (rowToSelect >= 0) m_table->selectRow(rowToSelect);
}

void AndroidTaskManager::onFilterChanged() {
    renderProcesses();
}

int AndroidTaskManager::selectedPid() const {
    const int row = m_table->currentRow();
    if (row < 0) return -1;
    const auto* item = m_table->item(row, 0);
    return item ? item->data(Qt::UserRole).toInt() : -1;
}

QString AndroidTaskManager::selectedProcessName() const {
    const int row = m_table->currentRow();
    if (row < 0) return {};
    const auto* item = m_table->item(row, 1);
    return item ? item->text() : QString();
}

void AndroidTaskManager::onForceStopClicked() {
    const QString pkg = selectedProcessName();
    const QString adb = findAdbExecutable();
    if (pkg.isEmpty() || adb.isEmpty() || !m_vmManager) return;
    QProcess::startDetached(adb, {QStringLiteral("-s"), m_vmManager->guestAdbSerial(),
                                  QStringLiteral("shell"), QStringLiteral("am force-stop ") + pkg});
    QTimer::singleShot(400, this, &AndroidTaskManager::refreshNow);
}

void AndroidTaskManager::onKillPidClicked() {
    const int pid = selectedPid();
    const QString adb = findAdbExecutable();
    if (pid <= 0 || adb.isEmpty() || !m_vmManager) return;
    QProcess::startDetached(adb, {QStringLiteral("-s"), m_vmManager->guestAdbSerial(),
                                  QStringLiteral("shell"), QStringLiteral("kill -9 %1").arg(pid)});
    QTimer::singleShot(400, this, &AndroidTaskManager::refreshNow);
}

void AndroidTaskManager::onViewLogcatClicked() {
    const int pid = selectedPid();
    const QString name = selectedProcessName();
    if (pid > 0) {
        emit logcatRequested(pid, name);
    }
}
