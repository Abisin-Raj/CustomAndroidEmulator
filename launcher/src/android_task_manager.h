#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QWidget>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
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
    void requestAdbProcessFallback();
    int selectedPid() const;
    QString selectedProcessName() const;
    static QString findAdbExecutable();

    VmManager* m_vmManager = nullptr;
    QTimer* m_pollTimer = nullptr;
    QCheckBox* m_autoRefreshCheck = nullptr;
    QLineEdit* m_filterEdit = nullptr;
    QLabel* m_summaryLabel = nullptr;
    QTableWidget* m_table = nullptr;

    qint64 m_lastSnapshotMs = 0;
    QHash<int, quint64> m_prevCpuJiffies;
    qint64 m_totalRamKb = 0;
    qint64 m_availRamKb = 0;
    QString m_loadAvg;
    QList<ProcessEntry> m_entries;
};
