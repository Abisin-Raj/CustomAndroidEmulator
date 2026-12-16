#pragma once

#include <QHash>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QString>
#include <QWidget>

namespace StudioTheme {
class StudioSparklineWidget;
}

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QProcess;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTimer;
class VmManager;

class AndroidTaskManager : public QWidget {
    Q_OBJECT
public:
    struct ProcessEntry {
        int pid = 0;
        QChar state = 'S';
        quint64 cpuJiffies = 0;
        double cpuPercent = 0.0;
        qint64 rssKb = 0;
        QString name;
    };

    explicit AndroidTaskManager(VmManager* vmManager, QWidget* parent = nullptr);

    void setVmManager(VmManager* vmManager);
    static bool parseProcStatSnapshot(const QString& raw,
                                      qint64& totalRamKbOut,
                                      qint64& availRamKbOut,
                                      QString& loadAvgOut,
                                      QList<ProcessEntry>& processesOut);

signals:
    void inspectPackageRequested(const QString& packageName);
    void logcatRequested(int pid, const QString& processName);

public slots:
    void refreshNow();

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private slots:
    void onSnapshotReceived(const QString& rawOutput);
    void onFilterChanged();
    void onForceStopClicked();
    void onKillPidClicked();
    void onViewLogcatClicked();

private:
    void setupUi();
    void renderProcesses();
    void updateSelectionDetails();
    void updateHistoryCharts();
    void requestAdbProcessFallback();
    int selectedPid() const;
    QString selectedProcessName() const;
    static QString findAdbExecutable();

    VmManager* m_vmManager = nullptr;
    QTimer* m_pollTimer = nullptr;
    QTabWidget* m_tabs = nullptr;
    QCheckBox* m_autoRefreshCheck = nullptr;
    QLineEdit* m_filterEdit = nullptr;
    QLabel* m_summaryLabel = nullptr;
    QLabel* m_processCountPill = nullptr;
    QTableWidget* m_table = nullptr;

    // Right sidebar: Process activity over time
    QComboBox* m_intervalCombo = nullptr;
    QComboBox* m_rangeCombo = nullptr;
    QLabel* m_procCpuTitle = nullptr;
    QLabel* m_procCpuNow = nullptr;
    QLabel* m_procCpuMax = nullptr;
    QLabel* m_procMemNow = nullptr;
    QLabel* m_procMemMax = nullptr;
    QLabel* m_procAxisStart = nullptr;
    QLabel* m_procAxisMid = nullptr;
    StudioTheme::StudioSparklineWidget* m_procCpuSpark = nullptr;
    StudioTheme::StudioSparklineWidget* m_procMemSpark = nullptr;

    // Right sidebar: Process details
    QLabel* m_detailNameLabel = nullptr;
    QLabel* m_detailPidLabel = nullptr;
    QLabel* m_detailStateLabel = nullptr;
    QLabel* m_detailCpuLabel = nullptr;
    QLabel* m_detailMemLabel = nullptr;

    // Performance tab
    QLabel* m_perfStatusPill = nullptr;
    QLabel* m_perfCpuNow = nullptr;
    QLabel* m_perfMemNow = nullptr;
    QLabel* m_perfMemMax = nullptr;
    QLabel* m_perfCpuAllocVal = nullptr;
    QLabel* m_perfMemUseVal = nullptr;
    QLabel* m_perfLoadVal = nullptr;
    StudioTheme::StudioSparklineWidget* m_perfCpuSpark = nullptr;
    StudioTheme::StudioSparklineWidget* m_perfMemSpark = nullptr;

    qint64 m_lastSnapshotMs = 0;
    QPointer<QProcess> m_adbFallbackProcess;
    qint64 m_lastAdbFallbackMs = 0;
    QHash<int, quint64> m_prevCpuJiffies;
    qint64 m_totalRamKb = 0;
    qint64 m_availRamKb = 0;
    QString m_loadAvg;
    QList<ProcessEntry> m_entries;

    // Real sample histories (PID -> list of {cpuPct, rssMb})
    QHash<int, QList<QPair<double, double>>> m_procHistory;
    QList<double> m_guestCpuHistory;
    QList<double> m_guestMemGbHistory;
    int m_sortCol = 3;
    Qt::SortOrder m_sortOrder = Qt::DescendingOrder;
};
