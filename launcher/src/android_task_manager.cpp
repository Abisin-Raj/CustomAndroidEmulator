#include "android_task_manager.h"
#include "core/config_manager.h"
#include "studio_theme.h"
#include "virtual_machine/vm_manager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QSplitter>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {

class NumericSortItem : public QTableWidgetItem {
public:
    NumericSortItem(const QString& text, double sortVal)
        : QTableWidgetItem(text), m_sortVal(sortVal) {}
    bool operator<(const QTableWidgetItem& other) const override {
        const auto* rhs = dynamic_cast<const NumericSortItem*>(&other);
        if (rhs) return m_sortVal < rhs->m_sortVal;
        return QTableWidgetItem::operator<(other);
    }

private:
    double m_sortVal = 0.0;
};

QColor heatTint(double ratio) {
    const double clamped = std::clamp(ratio, 0.0, 1.0);
    if (clamped <= 0.01) return Qt::transparent;
    return QColor(49, 65, 92, static_cast<int>(40 + clamped * 155));
}

} // namespace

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
    root->setContentsMargins(28, 24, 28, 24);
    root->setSpacing(14);

    auto* refreshBtn = StudioTheme::makeStudioButton(
        QStringLiteral("refresh"), QStringLiteral("Refresh"), QString(), this);
    root->addWidget(StudioTheme::makePageHeader(
        QStringLiteral("Diagnostics / Android guest"),
        QStringLiteral("Task Manager"),
        QStringLiteral("Live process views and resource history for the Android VM."),
        {refreshBtn},
        this));

    m_tabs = new QTabWidget(this);

    // Tab 1: Processes
    auto* procTab = new QWidget(m_tabs);
    auto* procTabLay = new QVBoxLayout(procTab);
    procTabLay->setContentsMargins(0, 6, 0, 0);
    procTabLay->setSpacing(12);

    // Toolbar row
    auto* topRow = new QHBoxLayout();
    topRow->setSpacing(10);
    m_filterEdit = new QLineEdit(procTab);
    m_filterEdit->setPlaceholderText(QStringLiteral("Filter process or package..."));
    m_filterEdit->setMinimumWidth(240);
    auto* guestBadge = StudioTheme::makePill(QStringLiteral("Android guest"), StudioTheme::PillTone::Pink, procTab);
    m_summaryLabel = StudioTheme::makePill(QStringLiteral("VM stopped · idle"), StudioTheme::PillTone::Gray, procTab);
    m_autoRefreshCheck = new StudioTheme::StudioSwitch(QStringLiteral("Auto-refresh"), procTab);
    m_autoRefreshCheck->setChecked(true);
    topRow->addWidget(m_filterEdit);
    topRow->addWidget(guestBadge);
    topRow->addWidget(m_summaryLabel);
    topRow->addStretch();
    topRow->addWidget(m_autoRefreshCheck);
    procTabLay->addLayout(topRow);

    auto* split = new QSplitter(Qt::Horizontal, procTab);

    // Left card: Processes Table
    m_processCountPill = StudioTheme::makePill(QStringLiteral("0 processes"), StudioTheme::PillTone::Gray, split);
    QVBoxLayout* tableCardLay = nullptr;
    auto* tableCard = StudioTheme::makeCard(QStringLiteral("Processes"), m_processCountPill, split, &tableCardLay);
    tableCardLay->setContentsMargins(0, 0, 0, 6);

    m_table = new QTableWidget(tableCard);
    m_table->setColumnCount(5);
    m_table->setHorizontalHeaderLabels(
        {QStringLiteral("Name / Package"), QStringLiteral("PID"),
         QStringLiteral("State"), QStringLiteral("CPU %"), QStringLiteral("Memory")});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setShowGrid(false);
    m_table->setSortingEnabled(true);
    m_table->horizontalHeader()->setSortIndicatorShown(true);
    m_table->horizontalHeader()->setSortIndicator(m_sortCol, m_sortOrder);
    tableCardLay->addWidget(m_table, 1);

    // Right sidebar: Activity History + Process Details inside scrollable pane
    auto* rightScroll = new QScrollArea(split);
    rightScroll->setWidgetResizable(true);
    rightScroll->setFrameShape(QFrame::NoFrame);
    rightScroll->setMinimumWidth(300);

    auto* rightPane = new QWidget(rightScroll);
    auto* rightLay = new QVBoxLayout(rightPane);
    rightLay->setContentsMargins(10, 0, 0, 0);
    rightLay->setSpacing(14);

    // Card 1: Process activity over time
    auto* livePill = StudioTheme::makePill(QStringLiteral("Live history"), StudioTheme::PillTone::Blue, rightPane);
    QVBoxLayout* histLay = nullptr;
    auto* histCard = StudioTheme::makeCard(QStringLiteral("Process activity over time"), livePill, rightPane, &histLay);
    QWidget* histBody = histLay->parentWidget();

    auto* timingHead = new QHBoxLayout();
    timingHead->setSpacing(10);

    auto* intWrap = new QWidget(histBody);
    auto* intCol = new QVBoxLayout(intWrap);
    intCol->setContentsMargins(0, 0, 0, 0);
    intCol->setSpacing(4);
    auto* intLbl = new QLabel(QStringLiteral("Sample every"), intWrap);
    intLbl->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 11px;"));
    m_intervalCombo = new QComboBox(intWrap);
    m_intervalCombo->addItem(QStringLiteral("1 second"), 1);
    m_intervalCombo->addItem(QStringLiteral("2 seconds"), 2);
    m_intervalCombo->addItem(QStringLiteral("5 seconds"), 5);
    m_intervalCombo->setCurrentIndex(1);
    intCol->addWidget(intLbl);
    intCol->addWidget(m_intervalCombo);

    auto* rngWrap = new QWidget(histBody);
    auto* rngCol = new QVBoxLayout(rngWrap);
    rngCol->setContentsMargins(0, 0, 0, 0);
    rngCol->setSpacing(4);
    auto* rngLbl = new QLabel(QStringLiteral("History"), rngWrap);
    rngLbl->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 11px;"));
    m_rangeCombo = new QComboBox(rngWrap);
    m_rangeCombo->addItem(QStringLiteral("30 seconds"), 30);
    m_rangeCombo->addItem(QStringLiteral("60 seconds"), 60);
    m_rangeCombo->addItem(QStringLiteral("5 minutes"), 300);
    m_rangeCombo->setCurrentIndex(1);
    rngCol->addWidget(rngLbl);
    rngCol->addWidget(m_rangeCombo);

    timingHead->addWidget(intWrap);
    timingHead->addWidget(rngWrap);
    timingHead->addStretch();
    histLay->addLayout(timingHead);

    // Selected process CPU sparkline
    auto* cpuHead = new QHBoxLayout();
    m_procCpuTitle = new QLabel(QStringLiteral("CPU"), histBody);
    m_procCpuTitle->setStyleSheet(QStringLiteral("font-weight: 600; font-size: 13px;"));
    m_procCpuNow = new QLabel(QStringLiteral("0.0%"), histBody);
    m_procCpuNow->setStyleSheet(QStringLiteral("color: #8AB7FF; font-weight: 700;"));
    cpuHead->addWidget(m_procCpuTitle, 1);
    cpuHead->addWidget(m_procCpuNow);
    histLay->addLayout(cpuHead);

    auto* cpuChartRow = new QHBoxLayout();
    auto* cpuAxisY = new QVBoxLayout();
    m_procCpuMax = new QLabel(QStringLiteral("20%"), histBody);
    m_procCpuMax->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 10px;"));
    m_procCpuMax->setFixedWidth(44);
    m_procCpuMax->setAlignment(Qt::AlignRight);
    auto* cpuMin = new QLabel(QStringLiteral("0%"), histBody);
    cpuMin->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 10px;"));
    cpuMin->setFixedWidth(44);
    cpuMin->setAlignment(Qt::AlignRight);
    cpuAxisY->addWidget(m_procCpuMax);
    cpuAxisY->addStretch();
    cpuAxisY->addWidget(cpuMin);
    m_procCpuSpark = new StudioTheme::StudioSparklineWidget(QColor(StudioTheme::kAccentBlue), histBody);
    cpuChartRow->addLayout(cpuAxisY);
    cpuChartRow->addWidget(m_procCpuSpark, 1);
    histLay->addLayout(cpuChartRow);

    // Selected process Memory sparkline
    auto* memHead = new QHBoxLayout();
    auto* memLbl = new QLabel(QStringLiteral("Resident memory"), histBody);
    memLbl->setStyleSheet(QStringLiteral("font-weight: 600; font-size: 13px;"));
    m_procMemNow = new QLabel(QStringLiteral("0.0 MiB"), histBody);
    m_procMemNow->setStyleSheet(QStringLiteral("color: #F5D0DF; font-weight: 700;"));
    memHead->addWidget(memLbl, 1);
    memHead->addWidget(m_procMemNow);
    histLay->addLayout(memHead);

    auto* memChartRow = new QHBoxLayout();
    auto* memAxisY = new QVBoxLayout();
    m_procMemMax = new QLabel(QStringLiteral("256 MiB"), histBody);
    m_procMemMax->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 10px;"));
    m_procMemMax->setFixedWidth(44);
    m_procMemMax->setAlignment(Qt::AlignRight);
    auto* memMin = new QLabel(QStringLiteral("0 MiB"), histBody);
    memMin->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 10px;"));
    memMin->setFixedWidth(44);
    memMin->setAlignment(Qt::AlignRight);
    memAxisY->addWidget(m_procMemMax);
    memAxisY->addStretch();
    memAxisY->addWidget(memMin);
    m_procMemSpark = new StudioTheme::StudioSparklineWidget(QColor(StudioTheme::kAccentPink), histBody);
    memChartRow->addLayout(memAxisY);
    memChartRow->addWidget(m_procMemSpark, 1);
    histLay->addLayout(memChartRow);

    auto* axisX = new QHBoxLayout();
    axisX->setContentsMargins(50, 0, 0, 0);
    m_procAxisStart = new QLabel(QStringLiteral("-60 s"), histBody);
    m_procAxisStart->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 10px;"));
    m_procAxisMid = new QLabel(QStringLiteral("-30 s"), histBody);
    m_procAxisMid->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 10px;"));
    auto* axisNow = new QLabel(QStringLiteral("Now"), histBody);
    axisNow->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 10px;"));
    axisX->addWidget(m_procAxisStart);
    axisX->addStretch();
    axisX->addWidget(m_procAxisMid);
    axisX->addStretch();
    axisX->addWidget(axisNow);
    histLay->addLayout(axisX);
    rightLay->addWidget(histCard);

    // Card 2: Process details
    QVBoxLayout* detLay = nullptr;
    auto* detCard = StudioTheme::makeCard(QStringLiteral("Process details"), nullptr, rightPane, &detLay);
    QWidget* detBody = detLay->parentWidget();

    auto* detHeader = new QHBoxLayout();
    detHeader->setSpacing(10);
    detHeader->addWidget(StudioTheme::makeTileIcon(QStringLiteral("task"), true, 34, detBody));
    m_detailNameLabel = new QLabel(QStringLiteral("No process selected"), detBody);
    m_detailNameLabel->setStyleSheet(QStringLiteral("font-weight: 700; font-size: 14px;"));
    m_detailNameLabel->setWordWrap(true);
    detHeader->addWidget(m_detailNameLabel, 1);
    detLay->addLayout(detHeader);

    QList<QLabel*> detVals;
    detLay->addWidget(StudioTheme::makeKeyValueGrid(
        {{QStringLiteral("PID"), QStringLiteral("—")},
         {QStringLiteral("State"), QStringLiteral("—")},
         {QStringLiteral("CPU"), QStringLiteral("—")},
         {QStringLiteral("Memory"), QStringLiteral("—")}},
        detBody, &detVals));
    m_detailPidLabel = detVals[0];
    m_detailStateLabel = detVals[1];
    m_detailCpuLabel = detVals[2];
    m_detailMemLabel = detVals[3];

    auto* detBtnRow1 = new QHBoxLayout();
    detBtnRow1->setSpacing(8);
    auto* useInDbBtn = StudioTheme::makeStudioButton(QStringLiteral("shell"), QStringLiteral("Use in ADB"), QString(), detBody);
    auto* logcatBtn = StudioTheme::makeStudioButton(QStringLiteral("logs"), QStringLiteral("Logcat"), QString(), detBody);
    detBtnRow1->addWidget(useInDbBtn, 1);
    detBtnRow1->addWidget(logcatBtn, 1);
    detLay->addLayout(detBtnRow1);

    auto* detBtnRow2 = new QHBoxLayout();
    detBtnRow2->setSpacing(8);
    auto* forceStopBtn = StudioTheme::makeStudioButton(QStringLiteral("stop"), QStringLiteral("Force stop"), QString(), detBody);
    auto* killBtn = StudioTheme::makeStudioButton(QStringLiteral("stop"), QStringLiteral("Kill (-9)"), QStringLiteral("warn"), detBody);
    detBtnRow2->addWidget(forceStopBtn, 1);
    detBtnRow2->addWidget(killBtn, 1);
    detLay->addLayout(detBtnRow2);

    rightLay->addWidget(detCard);
    rightLay->addStretch();
    rightScroll->setWidget(rightPane);

    split->addWidget(tableCard);
    split->addWidget(rightScroll);
    split->setStretchFactor(0, 2);
    split->setStretchFactor(1, 1);
    procTabLay->addWidget(split, 1);
    m_tabs->addTab(procTab, QStringLiteral("Processes"));

    // Tab 2: Performance
    auto* perfTab = new QWidget(m_tabs);
    auto* perfGrid = new QHBoxLayout(perfTab);
    perfGrid->setContentsMargins(0, 6, 0, 0);
    perfGrid->setSpacing(14);

    m_perfStatusPill = StudioTheme::makePill(QStringLiteral("Idle"), StudioTheme::PillTone::Gray, perfTab);
    QVBoxLayout* perfHistLay = nullptr;
    auto* perfHistCard = StudioTheme::makeCard(QStringLiteral("Android performance history"), m_perfStatusPill, perfTab, &perfHistLay);

    auto* gCpuHead = new QHBoxLayout();
    gCpuHead->addWidget(new QLabel(QStringLiteral("Guest CPU utilization"), perfHistCard), 1);
    m_perfCpuNow = new QLabel(QStringLiteral("0.0%"), perfHistCard);
    m_perfCpuNow->setStyleSheet(QStringLiteral("color: #8AB7FF; font-weight: 700;"));
    gCpuHead->addWidget(m_perfCpuNow);
    perfHistLay->addLayout(gCpuHead);

    m_perfCpuSpark = new StudioTheme::StudioSparklineWidget(QColor(StudioTheme::kAccentBlue), perfHistCard);
    m_perfCpuSpark->setMinimumHeight(96);
    perfHistLay->addWidget(m_perfCpuSpark);

    auto* gMemHead = new QHBoxLayout();
    gMemHead->addWidget(new QLabel(QStringLiteral("Guest memory in use"), perfHistCard), 1);
    m_perfMemNow = new QLabel(QStringLiteral("0.00 GiB"), perfHistCard);
    m_perfMemNow->setStyleSheet(QStringLiteral("color: #F5D0DF; font-weight: 700;"));
    gMemHead->addWidget(m_perfMemNow);
    perfHistLay->addLayout(gMemHead);

    m_perfMemSpark = new StudioTheme::StudioSparklineWidget(QColor(StudioTheme::kAccentPink), perfHistCard);
    m_perfMemSpark->setMinimumHeight(96);
    perfHistLay->addWidget(m_perfMemSpark);
    perfHistLay->addStretch();

    QVBoxLayout* resLay = nullptr;
    auto* resCard = StudioTheme::makeCard(QStringLiteral("Guest resources"), nullptr, perfTab, &resLay);
    m_perfCpuAllocVal = new QLabel(QStringLiteral("%1 vCPUs").arg(core::ConfigManager::getCpuCores()), resCard);
    m_perfCpuAllocVal->setStyleSheet(QStringLiteral("font-weight: 700;"));
    m_perfMemUseVal = new QLabel(QStringLiteral("—"), resCard);
    m_perfMemUseVal->setStyleSheet(QStringLiteral("font-weight: 700;"));
    m_perfLoadVal = new QLabel(QStringLiteral("—"), resCard);
    m_perfLoadVal->setStyleSheet(QStringLiteral("font-weight: 700;"));
    resLay->addWidget(StudioTheme::makeListRow(QStringLiteral("CPU allocation"), QStringLiteral("Virtual machine topology"),
                                               nullptr, m_perfCpuAllocVal, true, resCard));
    resLay->addWidget(StudioTheme::makeListRow(QStringLiteral("Memory in use"), QStringLiteral("Android guest, not Windows"),
                                               nullptr, m_perfMemUseVal, true, resCard));
    resLay->addWidget(StudioTheme::makeListRow(QStringLiteral("Kernel load average"), QStringLiteral("1m / 5m / 15m"),
                                               nullptr, m_perfLoadVal, false, resCard));
    resLay->addStretch();

    perfGrid->addWidget(perfHistCard, 5);
    perfGrid->addWidget(resCard, 4);
    m_tabs->addTab(perfTab, QStringLiteral("Performance"));

    root->addWidget(m_tabs, 1);

    connect(refreshBtn, &QPushButton::clicked, this, &AndroidTaskManager::refreshNow);
    connect(m_filterEdit, &QLineEdit::textChanged, this, &AndroidTaskManager::onFilterChanged);
    connect(m_autoRefreshCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked && isVisible()) {
            m_pollTimer->start();
        } else {
            m_pollTimer->stop();
        }
    });
    connect(m_intervalCombo, &QComboBox::currentIndexChanged, this, [this]() {
        const int sec = qMax(1, m_intervalCombo->currentData().toInt());
        if (m_pollTimer) m_pollTimer->setInterval(sec * 1000);
        updateHistoryCharts();
    });
    connect(m_rangeCombo, &QComboBox::currentIndexChanged, this, [this]() {
        updateHistoryCharts();
    });
    connect(m_table, &QTableWidget::currentCellChanged, this, [this](int, int, int, int) {
        updateSelectionDetails();
        updateHistoryCharts();
    });
    connect(m_table->horizontalHeader(), &QHeaderView::sortIndicatorChanged,
            this, [this](int col, Qt::SortOrder order) {
                m_sortCol = col;
                m_sortOrder = order;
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
    if (m_perfCpuAllocVal) {
        m_perfCpuAllocVal->setText(QStringLiteral("%1 vCPUs").arg(core::ConfigManager::getCpuCores()));
    }
    if (!m_vmManager || !m_vmManager->isVmRunning()) {
        m_summaryLabel->setText(QStringLiteral("VM stopped"));
        StudioTheme::setPillTone(m_summaryLabel, StudioTheme::PillTone::Gray);
        if (m_perfStatusPill) {
            m_perfStatusPill->setText(QStringLiteral("Stopped"));
            StudioTheme::setPillTone(m_perfStatusPill, StudioTheme::PillTone::Gray);
        }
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
    if (!m_vmManager || !m_vmManager->isVmRunning() || m_adbFallbackProcess) {
        return;
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_lastAdbFallbackMs > 0 && (nowMs - m_lastAdbFallbackMs) < 8000) {
        return;
    }
    const QString adb = findAdbExecutable();
    if (adb.isEmpty()) {
        m_summaryLabel->setText(QStringLiteral("Waiting for guest input_bridge or ADB"));
        return;
    }
    m_lastAdbFallbackMs = nowMs;
    auto* proc = new QProcess(this);
    m_adbFallbackProcess = proc;
    proc->setProcessChannelMode(QProcess::MergedChannels);
    QTimer::singleShot(4500, proc, [proc]() {
        if (proc->state() != QProcess::NotRunning) {
            proc->kill();
        }
    });
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, proc](int code, QProcess::ExitStatus status) {
                const QString out = QString::fromUtf8(proc->readAll());
                if (m_adbFallbackProcess == proc) {
                    m_adbFallbackProcess.clear();
                }
                proc->deleteLater();
                QList<ProcessEntry> parsed;
                qint64 totalKb = 0, availKb = 0;
                QString load;
                if (status != QProcess::NormalExit || code != 0 ||
                    !parseProcStatSnapshot(out, totalKb, availKb, load, parsed)) {
                    m_summaryLabel->setText(QStringLiteral("Guest not reachable via input_bridge or ADB"));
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
            if (isVisible()) {
                requestAdbProcessFallback();
            }
        } else {
            m_summaryLabel->setText(QStringLiteral("Waiting for guest input_bridge (:%1)")
                                        .arg(m_vmManager ? m_vmManager->guestInputPort() : 7777));
        }
        return;
    }

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const double dtSec = (m_lastSnapshotMs > 0 && nowMs > m_lastSnapshotMs)
        ? static_cast<double>(nowMs - m_lastSnapshotMs) / 1000.0
        : 0.0;

    QHash<int, quint64> nextJiffies;
    double totalCpuPct = 0.0;
    for (ProcessEntry& entry : parsed) {
        nextJiffies.insert(entry.pid, entry.cpuJiffies);
        if (dtSec > 0.05 && m_prevCpuJiffies.contains(entry.pid)) {
            const quint64 prev = m_prevCpuJiffies.value(entry.pid);
            if (entry.cpuJiffies >= prev) {
                entry.cpuPercent = (static_cast<double>(entry.cpuJiffies - prev) / dtSec);
            }
        }
        totalCpuPct += entry.cpuPercent;
        auto& hist = m_procHistory[entry.pid];
        hist.append({entry.cpuPercent, static_cast<double>(entry.rssKb) / 1024.0});
        if (hist.size() > 300) hist.removeFirst();
    }

    m_prevCpuJiffies = std::move(nextJiffies);
    m_lastSnapshotMs = nowMs;
    m_totalRamKb = totalKb;
    m_availRamKb = availKb;
    m_loadAvg = load;
    m_entries = std::move(parsed);

    const double totalGb = static_cast<double>(m_totalRamKb) / (1024.0 * 1024.0);
    const double usedGb = static_cast<double>(qMax<qint64>(0, m_totalRamKb - m_availRamKb)) / (1024.0 * 1024.0);
    const int vcpus = qMax(1, core::ConfigManager::getCpuCores());
    const double guestCpuNorm = std::clamp(totalCpuPct / static_cast<double>(vcpus), 0.0, 100.0);
    m_guestCpuHistory.append(guestCpuNorm);
    if (m_guestCpuHistory.size() > 300) m_guestCpuHistory.removeFirst();
    m_guestMemGbHistory.append(usedGb);
    if (m_guestMemGbHistory.size() > 300) m_guestMemGbHistory.removeFirst();

    m_summaryLabel->setText(
        QStringLiteral("RAM %1 / %2 GiB · Load %3")
            .arg(usedGb, 0, 'f', 2)
            .arg(totalGb, 0, 'f', 2)
            .arg(m_loadAvg.section(' ', 0, 2)));
    StudioTheme::setPillTone(m_summaryLabel, StudioTheme::PillTone::Green);

    if (m_processCountPill) {
        m_processCountPill->setText(QStringLiteral("%1 processes").arg(m_entries.size()));
    }
    if (m_perfStatusPill) {
        m_perfStatusPill->setText(QStringLiteral("Live"));
        StudioTheme::setPillTone(m_perfStatusPill, StudioTheme::PillTone::Green);
    }
    if (m_perfCpuNow) m_perfCpuNow->setText(QStringLiteral("%1%").arg(guestCpuNorm, 0, 'f', 1));
    if (m_perfMemNow) m_perfMemNow->setText(QStringLiteral("%1 GiB").arg(usedGb, 0, 'f', 2));
    if (m_perfCpuSpark) m_perfCpuSpark->setSamples(m_guestCpuHistory, 100.0);
    if (m_perfMemSpark) m_perfMemSpark->setSamples(m_guestMemGbHistory, std::max(1.0, totalGb));
    if (m_perfCpuAllocVal) m_perfCpuAllocVal->setText(QStringLiteral("%1 vCPUs").arg(vcpus));
    if (m_perfMemUseVal) m_perfMemUseVal->setText(QStringLiteral("%1 / %2 GiB").arg(usedGb, 0, 'f', 2).arg(totalGb, 0, 'f', 2));
    if (m_perfLoadVal) m_perfLoadVal->setText(m_loadAvg.isEmpty() ? QStringLiteral("—") : m_loadAvg.section(' ', 0, 2));

    renderProcesses();
}

void AndroidTaskManager::renderProcesses() {
    const int keepPid = selectedPid();
    const QString filter = m_filterEdit ? m_filterEdit->text().trimmed() : QString();
    m_table->setSortingEnabled(false);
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
        auto* nameItem = new QTableWidgetItem(entry.name);
        nameItem->setData(Qt::UserRole, entry.pid);
        m_table->setItem(r, 0, nameItem);

        auto* pidItem = new NumericSortItem(QString::number(entry.pid), entry.pid);
        pidItem->setData(Qt::UserRole, entry.pid);
        m_table->setItem(r, 1, pidItem);

        const QString stateWord = entry.state == 'R' ? QStringLiteral("Running")
                                : entry.state == 'S' ? QStringLiteral("Sleeping")
                                : entry.state == 'D' ? QStringLiteral("Disk wait")
                                : entry.state == 'Z' ? QStringLiteral("Zombie")
                                                     : QString(entry.state);
        m_table->setItem(r, 2, new QTableWidgetItem(stateWord));

        auto* cpuItem = new NumericSortItem(
            QStringLiteral("%1%").arg(entry.cpuPercent, 0, 'f', 1), entry.cpuPercent);
        cpuItem->setBackground(heatTint(entry.cpuPercent / 15.0));
        m_table->setItem(r, 3, cpuItem);

        const double rssMb = static_cast<double>(entry.rssKb) / 1024.0;
        auto* memItem = new NumericSortItem(
            QStringLiteral("%1 MiB").arg(rssMb, 0, 'f', 1), rssMb);
        memItem->setBackground(heatTint(rssMb / 300.0));
        m_table->setItem(r, 4, memItem);

        if (entry.pid == keepPid) rowToSelect = r;
    }
    m_table->setSortingEnabled(true);
    m_table->sortByColumn(m_sortCol, m_sortOrder);

    if (rowToSelect >= 0) {
        m_table->selectRow(rowToSelect);
    } else if (m_table->rowCount() > 0 && m_table->currentRow() < 0) {
        m_table->selectRow(0);
    }
    updateSelectionDetails();
    updateHistoryCharts();
}

void AndroidTaskManager::updateSelectionDetails() {
    const int pid = selectedPid();
    if (pid <= 0) {
        m_detailNameLabel->setText(QStringLiteral("No process selected"));
        m_detailPidLabel->setText(QStringLiteral("—"));
        m_detailStateLabel->setText(QStringLiteral("—"));
        m_detailCpuLabel->setText(QStringLiteral("—"));
        m_detailMemLabel->setText(QStringLiteral("—"));
        return;
    }
    for (const ProcessEntry& e : m_entries) {
        if (e.pid == pid) {
            m_detailNameLabel->setText(e.name);
            m_detailPidLabel->setText(QString::number(e.pid));
            m_detailStateLabel->setText(QString(e.state));
            m_detailCpuLabel->setText(QStringLiteral("%1%").arg(e.cpuPercent, 0, 'f', 1));
            m_detailMemLabel->setText(QStringLiteral("%1 MiB").arg(e.rssKb / 1024.0, 0, 'f', 1));
            return;
        }
    }
}

void AndroidTaskManager::updateHistoryCharts() {
    const int rangeSec = m_rangeCombo ? qMax(10, m_rangeCombo->currentData().toInt()) : 60;
    const int intervalSec = m_intervalCombo ? qMax(1, m_intervalCombo->currentData().toInt()) : 2;
    if (m_procAxisStart && m_procAxisMid) {
        m_procAxisStart->setText(rangeSec == 300 ? QStringLiteral("-5 min") : QStringLiteral("-%1 s").arg(rangeSec));
        m_procAxisMid->setText(rangeSec == 300 ? QStringLiteral("-2m 30s") : QStringLiteral("-%1 s").arg(rangeSec / 2));
    }

    const int maxSamples = qMax(2, rangeSec / intervalSec + 1);
    const int pid = selectedPid();
    const QList<QPair<double, double>> hist = m_procHistory.value(pid);

    QList<double> cpus;
    QList<double> mems;
    double peakCpu = 10.0;
    double peakMem = 64.0;
    const int startIdx = qMax(0, hist.size() - maxSamples);
    for (int i = startIdx; i < hist.size(); ++i) {
        cpus.append(hist[i].first);
        mems.append(hist[i].second);
        peakCpu = std::max(peakCpu, hist[i].first * 1.25);
        peakMem = std::max(peakMem, hist[i].second * 1.3);
    }

    const QString pname = selectedProcessName();
    m_procCpuTitle->setText(pname.isEmpty() ? QStringLiteral("CPU") : QStringLiteral("%1 · CPU").arg(pname.section('.', -1)));
    m_procCpuNow->setText(cpus.isEmpty() ? QStringLiteral("0.0%") : QStringLiteral("%1%").arg(cpus.last(), 0, 'f', 1));
    m_procMemNow->setText(mems.isEmpty() ? QStringLiteral("0.0 MiB") : QStringLiteral("%1 MiB").arg(mems.last(), 0, 'f', 1));
    m_procCpuMax->setText(QStringLiteral("%1%").arg(static_cast<int>(std::ceil(peakCpu))));
    m_procMemMax->setText(QStringLiteral("%1 MiB").arg(static_cast<int>(std::ceil(peakMem))));
    m_procCpuSpark->setSamples(cpus, peakCpu);
    m_procMemSpark->setSamples(mems, peakMem);
}

void AndroidTaskManager::onFilterChanged() {
    renderProcesses();
}

int AndroidTaskManager::selectedPid() const {
    const int row = m_table->currentRow();
    if (row < 0) return -1;
    const auto* item = m_table->item(row, 1);
    return item ? item->data(Qt::UserRole).toInt() : -1;
}

QString AndroidTaskManager::selectedProcessName() const {
    const int row = m_table->currentRow();
    if (row < 0) return {};
    const auto* item = m_table->item(row, 0);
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
