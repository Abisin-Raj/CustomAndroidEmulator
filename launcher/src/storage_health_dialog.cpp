#include "storage_health_dialog.h"
#include "studio_theme.h"

#include <QFileDialog>
#include <QFileInfo>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QTextEdit>
#include <QVBoxLayout>

namespace {

QString formatBytesHuman(qint64 bytes) {
    if (bytes <= 0) return QStringLiteral("0 B");
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    if (mb >= 1024.0) {
        return QStringLiteral("%1 GiB").arg(mb / 1024.0, 0, 'f', 2);
    }
    return QStringLiteral("%1 MiB").arg(mb, 0, 'f', 1);
}

QString severityText(StorageHealthChecker::Severity s) {
    switch (s) {
        case StorageHealthChecker::Severity::Error: return QStringLiteral("ERROR");
        case StorageHealthChecker::Severity::Warning: return QStringLiteral("WARN");
        default: return QStringLiteral("INFO");
    }
}

} // namespace

StorageHealthDialog::StorageHealthDialog(const QString& qemuImgPath,
                                         const QString& sdImagePath,
                                         const QString& sharedFolderPath,
                                         const QString& mdirPath,
                                         const QStringList& extraImagePaths,
                                         QWidget* parent)
    : QDialog(parent),
      m_qemuImgPath(qemuImgPath),
      m_sdImagePath(sdImagePath),
      m_sharedFolderPath(sharedFolderPath),
      m_mdirPath(mdirPath),
      m_extraImagePaths(extraImagePaths) {
    setWindowTitle(QStringLiteral("Storage Health Checker & Repair Kit"));
    setStyleSheet(StudioTheme::masterStyleSheet());
    resize(920, 660);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(10);

    m_summaryLabel = new QLabel(QStringLiteral("Running storage inspection..."), this);
    m_summaryLabel->setWordWrap(true);
    m_summaryLabel->setObjectName(QStringLiteral("pathSummary"));
    layout->addWidget(m_summaryLabel);

    auto* imagesGroup = new QGroupBox(QStringLiteral("QCOW2 Images & Backing Chains"), this);
    auto* imagesLayout = new QVBoxLayout(imagesGroup);
    m_imagesTable = new QTableWidget(imagesGroup);
    m_imagesTable->setColumnCount(5);
    m_imagesTable->setHorizontalHeaderLabels(
        {QStringLiteral("Image"), QStringLiteral("Actual / Virtual"),
         QStringLiteral("Leaks / Corrupt"), QStringLiteral("Backing Chain"),
         QStringLiteral("Path")});
    m_imagesTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_imagesTable->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    m_imagesTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_imagesTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_imagesTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    imagesLayout->addWidget(m_imagesTable);
    layout->addWidget(imagesGroup, 2);

    auto* issuesGroup = new QGroupBox(QStringLiteral("Detected Issues & Recommendations"), this);
    auto* issuesLayout = new QVBoxLayout(issuesGroup);
    m_issuesTable = new QTableWidget(issuesGroup);
    m_issuesTable->setColumnCount(4);
    m_issuesTable->setHorizontalHeaderLabels(
        {QStringLiteral("Severity"), QStringLiteral("Issue"),
         QStringLiteral("Detail"), QStringLiteral("Suggested Action")});
    m_issuesTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_issuesTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_issuesTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_issuesTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    issuesLayout->addWidget(m_issuesTable);
    layout->addWidget(issuesGroup, 2);

    auto* btnRow = new QHBoxLayout();
    m_rescanBtn = new QPushButton(QStringLiteral("Rescan"), this);
    m_backupBtn = new QPushButton(QStringLiteral("Backup Selected"), this);
    m_repairLeaksBtn = new QPushButton(QStringLiteral("Backup && Repair Leaks"), this);
    m_repairLeaksBtn->setObjectName(QStringLiteral("primaryActionButton"));
    m_repairAllBtn = new QPushButton(QStringLiteral("Backup && Repair All"), this);
    m_repairAllBtn->setObjectName(QStringLiteral("dangerActionButton"));
    m_rebaseBtn = new QPushButton(QStringLiteral("Rebase Backing..."), this);
    m_cleanOrphansBtn = new QPushButton(QStringLiteral("Clean Orphan Sessions"), this);
    m_clearLocksBtn = new QPushButton(QStringLiteral("Clear Stale Locks"), this);

    btnRow->addWidget(m_rescanBtn);
    btnRow->addWidget(m_backupBtn);
    btnRow->addWidget(m_repairLeaksBtn);
    btnRow->addWidget(m_repairAllBtn);
    btnRow->addWidget(m_rebaseBtn);
    btnRow->addWidget(m_cleanOrphansBtn);
    btnRow->addWidget(m_clearLocksBtn);
    layout->addLayout(btnRow);

    m_outputLog = new QTextEdit(this);
    m_outputLog->setReadOnly(true);
    m_outputLog->setMaximumHeight(110);
    m_outputLog->setPlaceholderText(QStringLiteral("Repair command output and backup paths appear here."));
    layout->addWidget(m_outputLog);

    connect(m_rescanBtn, &QPushButton::clicked, this, &StorageHealthDialog::runDiagnostics);
    connect(m_backupBtn, &QPushButton::clicked, this, &StorageHealthDialog::onBackupSelectedClicked);
    connect(m_repairLeaksBtn, &QPushButton::clicked, this, &StorageHealthDialog::onRepairLeaksClicked);
    connect(m_repairAllBtn, &QPushButton::clicked, this, &StorageHealthDialog::onRepairAllClicked);
    connect(m_rebaseBtn, &QPushButton::clicked, this, &StorageHealthDialog::onRebaseBackingClicked);
    connect(m_cleanOrphansBtn, &QPushButton::clicked, this, &StorageHealthDialog::onCleanOrphansClicked);
    connect(m_clearLocksBtn, &QPushButton::clicked, this, &StorageHealthDialog::onClearLocksClicked);

    runDiagnostics();
}

void StorageHealthDialog::runDiagnostics() {
    m_lastReport = StorageHealthChecker::inspectAll(
        m_qemuImgPath, m_sdImagePath, m_sharedFolderPath, m_mdirPath, m_extraImagePaths);
    populateReport(m_lastReport);
}

void StorageHealthDialog::populateReport(const StorageHealthChecker::StorageHealthReport& report) {
    const QString statusText = report.healthy
        ? QStringLiteral("Storage Health: OK (%1 warnings, %2 QCOW2 images scanned)")
              .arg(report.warningCount)
              .arg(report.images.size())
        : QStringLiteral("Storage Health: ISSUES FOUND (%1 errors, %2 warnings)")
              .arg(report.errorCount)
              .arg(report.warningCount);
    m_summaryLabel->setText(statusText);

    m_imagesTable->setRowCount(0);
    for (int i = 0; i < report.images.size(); ++i) {
        const auto& img = report.images[i];
        m_imagesTable->insertRow(i);
        auto* nameItem = new QTableWidgetItem(QFileInfo(img.path).fileName());
        nameItem->setData(Qt::UserRole, img.path);
        m_imagesTable->setItem(i, 0, nameItem);
        m_imagesTable->setItem(i, 1, new QTableWidgetItem(
            QStringLiteral("%1 / %2").arg(formatBytesHuman(img.actualSizeBytes),
                                          formatBytesHuman(img.virtualSizeBytes))));
        const QString healthStr = img.missingBackingFile
            ? QStringLiteral("MISSING BACKING")
            : QStringLiteral("%1 leaks / %2 corrupt").arg(img.leakedClusters).arg(img.corruptions);
        m_imagesTable->setItem(i, 2, new QTableWidgetItem(healthStr));
        m_imagesTable->setItem(i, 3, new QTableWidgetItem(
            img.backingChain.isEmpty() ? QStringLiteral("(standalone)") : img.backingChain.join(QStringLiteral(" -> "))));
        m_imagesTable->setItem(i, 4, new QTableWidgetItem(img.path));
    }
    if (m_imagesTable->rowCount() > 0 && m_imagesTable->currentRow() < 0) {
        m_imagesTable->selectRow(0);
    }

    m_issuesTable->setRowCount(0);
    for (int i = 0; i < report.issues.size(); ++i) {
        const auto& issue = report.issues[i];
        m_issuesTable->insertRow(i);
        m_issuesTable->setItem(i, 0, new QTableWidgetItem(severityText(issue.severity)));
        m_issuesTable->setItem(i, 1, new QTableWidgetItem(issue.summary));
        m_issuesTable->setItem(i, 2, new QTableWidgetItem(issue.detail));
        m_issuesTable->setItem(i, 3, new QTableWidgetItem(issue.suggestedAction));
    }

    m_cleanOrphansBtn->setEnabled(!report.orphanSessionOverlays.isEmpty());
    m_cleanOrphansBtn->setText(report.orphanSessionOverlays.isEmpty()
        ? QStringLiteral("Clean Orphan Sessions")
        : QStringLiteral("Clean Orphans (%1)").arg(report.orphanSessionOverlays.size()));
    m_clearLocksBtn->setEnabled(!report.staleLockFiles.isEmpty());
}

QString StorageHealthDialog::selectedImagePath() const {
    const int row = m_imagesTable->currentRow();
    if (row < 0) return {};
    const auto* item = m_imagesTable->item(row, 0);
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void StorageHealthDialog::onBackupSelectedClicked() {
    const QString path = selectedImagePath();
    if (path.isEmpty()) return;
    const auto res = StorageHealthChecker::backupImage(path);
    m_outputLog->append(res.message);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("Backup Failed"), res.message);
    }
}

void StorageHealthDialog::onRepairLeaksClicked() {
    const QString path = selectedImagePath();
    if (path.isEmpty()) return;
    const auto res = StorageHealthChecker::repairQcow2(path, m_qemuImgPath, false);
    m_outputLog->append(res.message);
    if (!res.commandOutput.isEmpty()) m_outputLog->append(res.commandOutput);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("Repair Leaks"), res.message);
    }
    runDiagnostics();
}

void StorageHealthDialog::onRepairAllClicked() {
    const QString path = selectedImagePath();
    if (path.isEmpty()) return;
    const auto reply = QMessageBox::question(
        this,
        QStringLiteral("Confirm Structural Repair"),
        QStringLiteral("This will create a full backup and run 'qemu-img check -r all' on:\n%1\n\nContinue?")
            .arg(path),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (reply != QMessageBox::Yes) return;

    const auto res = StorageHealthChecker::repairQcow2(path, m_qemuImgPath, true);
    m_outputLog->append(res.message);
    if (!res.commandOutput.isEmpty()) m_outputLog->append(res.commandOutput);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("Repair All"), res.message);
    }
    runDiagnostics();
}

void StorageHealthDialog::onRebaseBackingClicked() {
    const QString path = selectedImagePath();
    if (path.isEmpty()) return;
    const QString newBacking = QFileDialog::getOpenFileName(
        this,
        QStringLiteral("Select New Backing Image"),
        QFileInfo(path).absolutePath(),
        QStringLiteral("Disk Images (*.img *.qcow2 *.raw);;All Files (*.*)"));
    if (newBacking.isEmpty()) return;

    const QString fmt = newBacking.endsWith(QStringLiteral(".qcow2"), Qt::CaseInsensitive)
        ? QStringLiteral("qcow2")
        : QStringLiteral("raw");
    const auto res = StorageHealthChecker::rebaseQcow2Backing(path, newBacking, fmt, m_qemuImgPath);
    m_outputLog->append(res.message);
    if (!res.commandOutput.isEmpty()) m_outputLog->append(res.commandOutput);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("Rebase Backing"), res.message);
    }
    runDiagnostics();
}

void StorageHealthDialog::onCleanOrphansClicked() {
    qint64 freed = 0;
    const int removed = StorageHealthChecker::cleanOrphanSessions(
        m_lastReport.orphanSessionOverlays, &freed);
    m_outputLog->append(QStringLiteral("Removed %1 orphan session overlay(s), freed %2.")
                            .arg(removed)
                            .arg(formatBytesHuman(freed)));
    runDiagnostics();
}

void StorageHealthDialog::onClearLocksClicked() {
    const int removed = StorageHealthChecker::clearStaleLocks(m_lastReport.staleLockFiles);
    m_outputLog->append(QStringLiteral("Cleared %1 stale lockfile(s).").arg(removed));
    runDiagnostics();
}
