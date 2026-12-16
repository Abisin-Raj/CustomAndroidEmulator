#pragma once

#include "virtual_machine/storage_health_checker.h"
#include <QDialog>
#include <QString>
#include <QStringList>

class QLabel;
class QPushButton;
class QTableWidget;
class QTextEdit;

class StorageHealthDialog : public QDialog {
    Q_OBJECT
public:
    explicit StorageHealthDialog(const QString& qemuImgPath,
                                 const QString& sdImagePath = QString(),
                                 const QString& sharedFolderPath = QString(),
                                 const QString& mdirPath = QString(),
                                 const QStringList& extraImagePaths = {},
                                 QWidget* parent = nullptr);

private slots:
    void runDiagnostics();
    void onBackupSelectedClicked();
    void onRepairLeaksClicked();
    void onRepairAllClicked();
    void onRebaseBackingClicked();
    void onCleanOrphansClicked();
    void onClearLocksClicked();

private:
    QString selectedImagePath() const;
    void populateReport(const StorageHealthChecker::StorageHealthReport& report);

    QString m_qemuImgPath;
    QString m_sdImagePath;
    QString m_sharedFolderPath;
    QString m_mdirPath;
    QStringList m_extraImagePaths;
    StorageHealthChecker::StorageHealthReport m_lastReport;

    QLabel* m_summaryLabel = nullptr;
    QTableWidget* m_imagesTable = nullptr;
    QTableWidget* m_issuesTable = nullptr;
    QTextEdit* m_outputLog = nullptr;
    QPushButton* m_rescanBtn = nullptr;
    QPushButton* m_backupBtn = nullptr;
    QPushButton* m_repairLeaksBtn = nullptr;
    QPushButton* m_repairAllBtn = nullptr;
    QPushButton* m_rebaseBtn = nullptr;
    QPushButton* m_cleanOrphansBtn = nullptr;
    QPushButton* m_clearLocksBtn = nullptr;
};
