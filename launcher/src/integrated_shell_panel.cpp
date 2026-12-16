#include "integrated_shell_panel.h"
#include "studio_theme.h"
#include "virtual_machine/vm_manager.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextCursor>
#include <QVBoxLayout>

IntegratedShellPanel::IntegratedShellPanel(VmManager* vmManager, QWidget* parent)
    : QWidget(parent), m_vmManager(vmManager) {
    QString dbErr;
    m_db.initialize(&dbErr);
    setupUi();
    setVmManager(vmManager);
    refreshDbTable();
}

IntegratedShellPanel::~IntegratedShellPanel() {
    stopAdbShell();
}

void IntegratedShellPanel::setVmManager(VmManager* vmManager) {
    m_vmManager = vmManager;
    if (m_vmManager) {
        connect(m_vmManager, &VmManager::serialLineReceived, this,
                &IntegratedShellPanel::appendSerialLine, Qt::UniqueConnection);
    }
}

void IntegratedShellPanel::setSuggestedPackage(const QString& packageName) {
    m_suggestedPackage = packageName.trimmed();
}

QString IntegratedShellPanel::findAdbExecutable() {
    QString adb = QStandardPaths::findExecutable(QStringLiteral("adb.exe"));
    if (!adb.isEmpty()) return QDir::cleanPath(adb);
    adb = QStandardPaths::findExecutable(QStringLiteral("adb"));
    if (!adb.isEmpty()) return QDir::cleanPath(adb);
    const QString fallback = QDir::home().filePath(QStringLiteral("platform-tools/adb.exe"));
    if (QFileInfo::exists(fallback)) return QDir::cleanPath(fallback);
    return {};
}

QString IntegratedShellPanel::stripAnsiSequences(const QString& text) {
    static const QRegularExpression ansiRe(
        QStringLiteral("\\x1B\\[[0-9;?]*[ -/]*[@-~]|\\x1B\\][^\\x07]*\\x07|\\r"));
    QString cleaned = text;
    cleaned.remove(ansiRe);
    return cleaned;
}

void IntegratedShellPanel::updateAdbConnectionPill(bool connected, const QString& label) {
    if (!m_adbStatusPill) return;
    m_adbStatusPill->setText(label);
    StudioTheme::setPillTone(m_adbStatusPill,
                             connected ? StudioTheme::PillTone::Green
                                       : StudioTheme::PillTone::Gray);
}

void IntegratedShellPanel::setupUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(28, 24, 28, 24);
    root->setSpacing(14);

    auto* addSnippetTopBtn = StudioTheme::makeStudioButton(
        QStringLiteral("plus"), QStringLiteral("Add snippet"), QStringLiteral("primary"), this);
    root->addWidget(StudioTheme::makePageHeader(
        QStringLiteral("Diagnostics / Developer tools"),
        QStringLiteral("Shells & DB"),
        QStringLiteral("ADB, PL011 serial and QMP in one workspace."),
        {addSnippetTopBtn},
        this));

    m_tabs = new QTabWidget(this);

    // Tab 1: ADB Shell + Command Database
    auto* adbPage = new QWidget(m_tabs);
    auto* adbPageLayout = new QVBoxLayout(adbPage);
    adbPageLayout->setContentsMargins(0, 6, 0, 0);

    auto* splitter = new QSplitter(Qt::Horizontal, adbPage);

    // Left: Interactive ADB Shell Card
    m_adbStatusPill = StudioTheme::makePill(QStringLiteral("Disconnected"), StudioTheme::PillTone::Gray, adbPage);
    QVBoxLayout* adbCardLay = nullptr;
    auto* leftCard = StudioTheme::makeCard(QStringLiteral("ADB Shell"), m_adbStatusPill, splitter, &adbCardLay);
    adbCardLay->setSpacing(10);

    auto* adbToolbar = new QHBoxLayout();
    adbToolbar->setSpacing(8);
    m_adbReconnectBtn = StudioTheme::makeStudioButton(QStringLiteral("play"), QStringLiteral("Connect Shell"), QString(), leftCard);
    auto* rootBtn = StudioTheme::makeStudioButton(QString(), QStringLiteral("adb root"), QString(), leftCard);
    auto* stopAdbBtn = StudioTheme::makeStudioButton(QStringLiteral("stop"), QStringLiteral("Stop"), QString(), leftCard);
    adbToolbar->addWidget(m_adbReconnectBtn);
    adbToolbar->addWidget(rootBtn);
    adbToolbar->addWidget(stopAdbBtn);
    adbToolbar->addStretch();
    adbCardLay->addLayout(adbToolbar);

    m_adbOutput = new QPlainTextEdit(leftCard);
    m_adbOutput->setReadOnly(true);
    m_adbOutput->setMaximumBlockCount(4000);
    m_adbOutput->setMinimumHeight(300);
    m_adbOutput->setPlaceholderText(QStringLiteral("Click 'Connect Shell' to open an interactive ADB shell session..."));
    adbCardLay->addWidget(m_adbOutput, 1);

    auto* adbInputRow = new QHBoxLayout();
    adbInputRow->setSpacing(8);
    m_adbInput = new QLineEdit(leftCard);
    m_adbInput->setPlaceholderText(QStringLiteral("Enter guest shell command (Up/Down for history)..."));
    m_adbInput->installEventFilter(this);
    auto* sendAdbBtn = StudioTheme::makeStudioButton(QStringLiteral("arrow"), QStringLiteral("Send"), QStringLiteral("primary"), leftCard);
    auto* clearAdbBtn = StudioTheme::makeIconButton(QStringLiteral("refresh"), QStringLiteral("Clear console"), 36, leftCard);
    adbInputRow->addWidget(m_adbInput, 1);
    adbInputRow->addWidget(sendAdbBtn);
    adbInputRow->addWidget(clearAdbBtn);
    adbCardLay->addLayout(adbInputRow);

    // Right: ADB Command Database Card
    QVBoxLayout* dbCardLay = nullptr;
    auto* rightCard = StudioTheme::makeCard(QStringLiteral("Command database"), nullptr, splitter, &dbCardLay);
    dbCardLay->setSpacing(10);

    auto* dbFilterRow = new QHBoxLayout();
    dbFilterRow->setSpacing(8);
    m_dbSearchEdit = new QLineEdit(rightCard);
    m_dbSearchEdit->setPlaceholderText(QStringLiteral("Find snippet"));
    m_dbCategoryCombo = new QComboBox(rightCard);
    m_dbCategoryCombo->addItem(QStringLiteral("All"));
    for (const QString& cat : m_db.categories()) {
        m_dbCategoryCombo->addItem(cat);
    }
    dbFilterRow->addWidget(m_dbSearchEdit, 1);
    dbFilterRow->addWidget(m_dbCategoryCombo);
    dbCardLay->addLayout(dbFilterRow);

    m_dbTable = new QTableWidget(rightCard);
    m_dbTable->setColumnCount(3);
    m_dbTable->setHorizontalHeaderLabels(
        {QStringLiteral("Snippet"), QStringLiteral("Category"), QStringLiteral("Command")});
    m_dbTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_dbTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_dbTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_dbTable->verticalHeader()->setVisible(false);
    m_dbTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_dbTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_dbTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_dbTable->setShowGrid(false);
    dbCardLay->addWidget(m_dbTable, 1);

    auto* dbBtnRow = new QHBoxLayout();
    dbBtnRow->setSpacing(8);
    auto* copyDbBtn = StudioTheme::makeStudioButton(QStringLiteral("arrow"), QStringLiteral("To input"), QString(), rightCard);
    auto* runDbBtn = StudioTheme::makeStudioButton(QStringLiteral("play"), QStringLiteral("Run"), QStringLiteral("primary"), rightCard);
    auto* delDbBtn = StudioTheme::makeStudioButton(QString(), QStringLiteral("Delete"), QStringLiteral("warn"), rightCard);
    dbBtnRow->addWidget(copyDbBtn);
    dbBtnRow->addWidget(runDbBtn);
    dbBtnRow->addStretch();
    dbBtnRow->addWidget(delDbBtn);
    dbCardLay->addLayout(dbBtnRow);

    splitter->addWidget(leftCard);
    splitter->addWidget(rightCard);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    adbPageLayout->addWidget(splitter, 1);
    m_tabs->addTab(adbPage, QStringLiteral("ADB Shell"));

    // Tab 2: Live PL011 Serial Console
    auto* serialPage = new QWidget(m_tabs);
    auto* serialLayout = new QVBoxLayout(serialPage);
    serialLayout->setContentsMargins(0, 6, 0, 0);

    auto* serialActions = new QWidget(serialPage);
    auto* serialActLay = new QHBoxLayout(serialActions);
    serialActLay->setContentsMargins(0, 0, 0, 0);
    serialActLay->setSpacing(8);
    m_serialFilterEdit = new QLineEdit(serialActions);
    m_serialFilterEdit->setPlaceholderText(QStringLiteral("Filter serial console lines..."));
    m_serialFilterEdit->setMinimumWidth(220);
    auto* clearSerialBtn = StudioTheme::makeStudioButton(QStringLiteral("refresh"), QStringLiteral("Clear"), QString(), serialActions);
    auto* saveSerialBtn = StudioTheme::makeStudioButton(QStringLiteral("download"), QStringLiteral("Export..."), QString(), serialActions);
    serialActLay->addWidget(m_serialFilterEdit);
    serialActLay->addWidget(clearSerialBtn);
    serialActLay->addWidget(saveSerialBtn);

    QVBoxLayout* serialCardLay = nullptr;
    auto* serialCard = StudioTheme::makeCard(QStringLiteral("Serial Console (PL011)"), serialActions, serialPage, &serialCardLay);

    m_serialOutput = new QPlainTextEdit(serialCard);
    m_serialOutput->setReadOnly(true);
    m_serialOutput->setMaximumBlockCount(6000);
    m_serialOutput->setPlaceholderText(QStringLiteral("Live PL011 kernel/init serial output appears here when VM is running..."));
    serialCardLay->addWidget(m_serialOutput, 1);

    auto* serialInputRow = new QHBoxLayout();
    serialInputRow->setSpacing(8);
    m_serialInput = new QLineEdit(serialCard);
    m_serialInput->setPlaceholderText(QStringLiteral("Send command to serial console..."));
    auto* serialSendBtn = StudioTheme::makeStudioButton(QStringLiteral("arrow"), QStringLiteral("Send Serial"), QStringLiteral("primary"), serialCard);
    serialInputRow->addWidget(m_serialInput, 1);
    serialInputRow->addWidget(serialSendBtn);
    serialCardLay->addLayout(serialInputRow);
    serialLayout->addWidget(serialCard, 1);
    m_tabs->addTab(serialPage, QStringLiteral("Serial Console"));

    // Tab 3: QMP Monitor
    auto* qmpPage = new QWidget(m_tabs);
    auto* qmpLayout = new QVBoxLayout(qmpPage);
    qmpLayout->setContentsMargins(0, 6, 0, 0);

    auto* qmpQuickBox = new QWidget(qmpPage);
    auto* qmpQuickRow = new QHBoxLayout(qmpQuickBox);
    qmpQuickRow->setContentsMargins(0, 0, 0, 0);
    qmpQuickRow->setSpacing(6);
    auto addQmpQuick = [this, qmpQuickBox, qmpQuickRow](const QString& label, const QString& json) {
        auto* btn = StudioTheme::makeStudioButton(QString(), label, QString(), qmpQuickBox);
        connect(btn, &QPushButton::clicked, this, [this, json]() {
            m_qmpInput->setText(json);
            onQmpSendClicked();
        });
        qmpQuickRow->addWidget(btn);
    };
    addQmpQuick(QStringLiteral("Status"), QStringLiteral("{\"execute\":\"query-status\"}"));
    addQmpQuick(QStringLiteral("Balloon Info"), QStringLiteral("{\"execute\":\"query-balloon\"}"));
    addQmpQuick(QStringLiteral("CPUs"), QStringLiteral("{\"execute\":\"query-cpus-fast\"}"));

    QVBoxLayout* qmpCardLay = nullptr;
    auto* qmpCard = StudioTheme::makeCard(QStringLiteral("QMP Monitor"), qmpQuickBox, qmpPage, &qmpCardLay);

    m_qmpOutput = new QPlainTextEdit(qmpCard);
    m_qmpOutput->setReadOnly(true);
    m_qmpOutput->setPlaceholderText(QStringLiteral("QMP Monitor output will appear here when commands are executed..."));
    qmpCardLay->addWidget(m_qmpOutput, 1);

    auto* qmpInputRow = new QHBoxLayout();
    qmpInputRow->setSpacing(8);
    m_qmpInput = new QLineEdit(qmpCard);
    m_qmpInput->setPlaceholderText(QStringLiteral("{\"execute\":\"query-status\"}"));
    auto* qmpSendBtn = StudioTheme::makeStudioButton(QStringLiteral("arrow"), QStringLiteral("Execute QMP"), QStringLiteral("primary"), qmpCard);
    qmpInputRow->addWidget(m_qmpInput, 1);
    qmpInputRow->addWidget(qmpSendBtn);
    qmpCardLay->addLayout(qmpInputRow);
    qmpLayout->addWidget(qmpCard, 1);
    m_tabs->addTab(qmpPage, QStringLiteral("QMP Monitor"));

    root->addWidget(m_tabs, 1);

    connect(m_adbReconnectBtn, &QPushButton::clicked, this, &IntegratedShellPanel::reconnectAdbShell);
    connect(rootBtn, &QPushButton::clicked, this, &IntegratedShellPanel::onAdbRootClicked);
    connect(clearAdbBtn, &QPushButton::clicked, m_adbOutput, &QPlainTextEdit::clear);
    connect(stopAdbBtn, &QPushButton::clicked, this, &IntegratedShellPanel::stopAdbShell);
    connect(sendAdbBtn, &QPushButton::clicked, this, &IntegratedShellPanel::onAdbSendClicked);
    connect(m_adbInput, &QLineEdit::returnPressed, this, &IntegratedShellPanel::onAdbSendClicked);

    connect(m_dbSearchEdit, &QLineEdit::textChanged, this, &IntegratedShellPanel::onDbFilterChanged);
    connect(m_dbCategoryCombo, &QComboBox::currentIndexChanged, this, &IntegratedShellPanel::onDbFilterChanged);
    connect(runDbBtn, &QPushButton::clicked, this, &IntegratedShellPanel::onDbRunClicked);
    connect(copyDbBtn, &QPushButton::clicked, this, &IntegratedShellPanel::onDbCopyClicked);
    connect(addSnippetTopBtn, &QPushButton::clicked, this, &IntegratedShellPanel::onDbAddClicked);
    connect(delDbBtn, &QPushButton::clicked, this, &IntegratedShellPanel::onDbDeleteClicked);
    connect(m_dbTable, &QTableWidget::cellDoubleClicked, this, [this](int, int) { onDbRunClicked(); });

    connect(m_serialFilterEdit, &QLineEdit::textChanged, this, &IntegratedShellPanel::onSerialFilterChanged);
    connect(clearSerialBtn, &QPushButton::clicked, this, [this]() {
        m_serialBuffer.clear();
        m_serialOutput->clear();
    });
    connect(saveSerialBtn, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getSaveFileName(
            this, QStringLiteral("Export Serial Console"), QStringLiteral("serial_console.log"),
            QStringLiteral("Log Files (*.log *.txt)"));
        if (path.isEmpty()) return;
        QFile f(path);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            f.write(m_serialBuffer.join(QStringLiteral("\n")).toUtf8());
        }
    });
    connect(serialSendBtn, &QPushButton::clicked, this, &IntegratedShellPanel::onSerialSendClicked);
    connect(m_serialInput, &QLineEdit::returnPressed, this, &IntegratedShellPanel::onSerialSendClicked);

    connect(qmpSendBtn, &QPushButton::clicked, this, &IntegratedShellPanel::onQmpSendClicked);
    connect(m_qmpInput, &QLineEdit::returnPressed, this, &IntegratedShellPanel::onQmpSendClicked);
}

bool IntegratedShellPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_adbInput && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Up && !m_adbHistory.isEmpty()) {
            if (m_adbHistoryIdx < 0) m_adbHistoryIdx = m_adbHistory.size() - 1;
            else if (m_adbHistoryIdx > 0) m_adbHistoryIdx--;
            m_adbInput->setText(m_adbHistory[m_adbHistoryIdx]);
            return true;
        }
        if (ke->key() == Qt::Key_Down && !m_adbHistory.isEmpty()) {
            if (m_adbHistoryIdx >= 0 && m_adbHistoryIdx + 1 < m_adbHistory.size()) {
                m_adbHistoryIdx++;
                m_adbInput->setText(m_adbHistory[m_adbHistoryIdx]);
            } else {
                m_adbHistoryIdx = -1;
                m_adbInput->clear();
            }
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void IntegratedShellPanel::reconnectAdbShell() {
    stopAdbShell();
    const QString adb = findAdbExecutable();
    if (adb.isEmpty()) {
        m_adbOutput->appendPlainText(QStringLiteral("[ERROR] adb executable not found on PATH or ~/platform-tools."));
        updateAdbConnectionPill(false, QStringLiteral("ADB missing"));
        return;
    }
    const QString serial = m_vmManager ? m_vmManager->guestAdbSerial() : QStringLiteral("127.0.0.1:5555");
    m_adbOutput->appendPlainText(QStringLiteral("[ADB] Connecting to %1...").arg(serial));
    updateAdbConnectionPill(false, QStringLiteral("Connecting..."));

    auto* connProc = new QProcess(this);
    connProc->setProcessChannelMode(QProcess::MergedChannels);
    connect(connProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, connProc](int, QProcess::ExitStatus) {
                const QString out = QString::fromUtf8(connProc->readAll()).trimmed();
                if (!out.isEmpty()) m_adbOutput->appendPlainText(out);
                connProc->deleteLater();
                startInteractiveAdbShell();
            });
    connProc->start(adb, {QStringLiteral("connect"), serial});
}

void IntegratedShellPanel::startInteractiveAdbShell() {
    const QString adb = findAdbExecutable();
    if (adb.isEmpty()) return;
    const QString serial = m_vmManager ? m_vmManager->guestAdbSerial() : QStringLiteral("127.0.0.1:5555");

    m_adbProcess = new QProcess(this);
    m_adbProcess->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_adbProcess, &QProcess::readyReadStandardOutput,
            this, &IntegratedShellPanel::onAdbOutputReady);
    connect(m_adbProcess, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &IntegratedShellPanel::onAdbProcessFinished);
    m_adbProcess->start(adb, {QStringLiteral("-s"), serial, QStringLiteral("shell")});
    m_adbOutput->appendPlainText(QStringLiteral("[ADB] Interactive shell started for %1.").arg(serial));
    updateAdbConnectionPill(true, QStringLiteral("Connected · ") + serial);
}

void IntegratedShellPanel::stopAdbShell() {
    if (m_adbProcess) {
        m_adbProcess->kill();
        m_adbProcess->waitForFinished(1000);
        m_adbProcess->deleteLater();
        m_adbProcess.clear();
    }
    updateAdbConnectionPill(false, QStringLiteral("Disconnected"));
}

void IntegratedShellPanel::onAdbRootClicked() {
    const QString adb = findAdbExecutable();
    if (adb.isEmpty()) return;
    const QString serial = m_vmManager ? m_vmManager->guestAdbSerial() : QStringLiteral("127.0.0.1:5555");
    auto* proc = new QProcess(this);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, proc](int, QProcess::ExitStatus) {
                m_adbOutput->appendPlainText(QStringLiteral("[adb root] ") + QString::fromUtf8(proc->readAll()).trimmed());
                proc->deleteLater();
            });
    proc->start(adb, {QStringLiteral("-s"), serial, QStringLiteral("root")});
}

void IntegratedShellPanel::onAdbOutputReady() {
    if (!m_adbProcess) return;
    const QString cleaned = stripAnsiSequences(QString::fromUtf8(m_adbProcess->readAllStandardOutput()));
    if (!cleaned.isEmpty()) {
        m_adbOutput->moveCursor(QTextCursor::End);
        m_adbOutput->insertPlainText(cleaned);
        m_adbOutput->moveCursor(QTextCursor::End);
    }
}

void IntegratedShellPanel::onAdbProcessFinished(int exitCode) {
    m_adbOutput->appendPlainText(QStringLiteral("\n[ADB] Shell exited (code %1).").arg(exitCode));
    if (m_adbProcess) {
        m_adbProcess->deleteLater();
        m_adbProcess.clear();
    }
    updateAdbConnectionPill(false, QStringLiteral("Disconnected"));
}

void IntegratedShellPanel::onAdbSendClicked() {
    const QString cmd = m_adbInput->text();
    if (cmd.trimmed().isEmpty()) return;
    m_adbHistory.append(cmd);
    if (m_adbHistory.size() > 200) m_adbHistory.removeFirst();
    m_adbHistoryIdx = -1;
    m_adbInput->clear();
    runAdbCommandInShell(cmd);
}

void IntegratedShellPanel::runAdbCommandInShell(const QString& shellCommand) {
    if (m_tabs) m_tabs->setCurrentIndex(0);
    if (!m_adbProcess || m_adbProcess->state() != QProcess::Running) {
        const QString adb = findAdbExecutable();
        if (adb.isEmpty()) {
            m_adbOutput->appendPlainText(QStringLiteral("[ERROR] adb not found."));
            return;
        }
        const QString serial = m_vmManager ? m_vmManager->guestAdbSerial() : QStringLiteral("127.0.0.1:5555");
        m_adbOutput->appendPlainText(QStringLiteral("$ %1").arg(shellCommand));
        auto* oneshot = new QProcess(this);
        oneshot->setProcessChannelMode(QProcess::MergedChannels);
        connect(oneshot, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, [this, oneshot](int, QProcess::ExitStatus) {
                    const QString out = stripAnsiSequences(QString::fromUtf8(oneshot->readAll())).trimmed();
                    if (!out.isEmpty()) m_adbOutput->appendPlainText(out);
                    oneshot->deleteLater();
                });
        oneshot->start(adb, {QStringLiteral("-s"), serial, QStringLiteral("shell"), shellCommand});
        return;
    }
    m_adbOutput->appendPlainText(QStringLiteral("$ %1").arg(shellCommand));
    m_adbProcess->write((shellCommand + QStringLiteral("\n")).toUtf8());
}

void IntegratedShellPanel::refreshDbTable() {
    m_visibleDbEntries = m_db.search(m_dbSearchEdit->text(), m_dbCategoryCombo->currentText());
    m_dbTable->setRowCount(0);
    for (int i = 0; i < m_visibleDbEntries.size(); ++i) {
        const auto& e = m_visibleDbEntries[i];
        m_dbTable->insertRow(i);
        auto* nameItem = new QTableWidgetItem(e.pinned ? QStringLiteral("★ ") + e.name : e.name);
        nameItem->setToolTip(e.description);
        m_dbTable->setItem(i, 0, nameItem);
        m_dbTable->setItem(i, 1, new QTableWidgetItem(e.category));
        m_dbTable->setItem(i, 2, new QTableWidgetItem(e.commandTemplate));
    }
    if (m_dbTable->rowCount() > 0 && m_dbTable->currentRow() < 0) {
        m_dbTable->selectRow(0);
    }
}

void IntegratedShellPanel::onDbFilterChanged() {
    refreshDbTable();
}

QString IntegratedShellPanel::resolveCommandPlaceholders(const QString& cmdTemplate, bool* cancelled) {
    if (cancelled) *cancelled = false;
    const QStringList placeholders = core::AdbCommandDb::extractPlaceholders(cmdTemplate);
    if (placeholders.isEmpty()) {
        return cmdTemplate;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Command Parameters"));
    dlg.setStyleSheet(StudioTheme::masterStyleSheet());
    auto* form = new QFormLayout(&dlg);
    QHash<QString, QLineEdit*> fields;
    for (const QString& p : placeholders) {
        auto* le = new QLineEdit(&dlg);
        if (p == QStringLiteral("package") && !m_suggestedPackage.isEmpty()) {
            le->setText(m_suggestedPackage);
        }
        form->addRow(p + QStringLiteral(":"), le);
        fields.insert(p, le);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        if (cancelled) *cancelled = true;
        return {};
    }

    QHash<QString, QString> vals;
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
        vals.insert(it.key(), it.value()->text().trimmed());
    }
    return core::AdbCommandDb::substitutePlaceholders(cmdTemplate, vals);
}

void IntegratedShellPanel::onDbRunClicked() {
    const int row = m_dbTable->currentRow();
    if (row < 0 || row >= m_visibleDbEntries.size()) return;
    const auto entry = m_visibleDbEntries[row];
    bool cancelled = false;
    const QString resolved = resolveCommandPlaceholders(entry.commandTemplate, &cancelled);
    if (cancelled) return;
    m_db.recordUsage(entry.id);
    runAdbCommandInShell(resolved);
    refreshDbTable();
}

void IntegratedShellPanel::onDbCopyClicked() {
    const int row = m_dbTable->currentRow();
    if (row < 0 || row >= m_visibleDbEntries.size()) return;
    bool cancelled = false;
    const QString resolved = resolveCommandPlaceholders(m_visibleDbEntries[row].commandTemplate, &cancelled);
    if (cancelled) return;
    m_adbInput->setText(resolved);
    m_adbInput->setFocus();
}

void IntegratedShellPanel::onDbAddClicked() {
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Add Custom ADB Command"));
    dlg.setStyleSheet(StudioTheme::masterStyleSheet());
    auto* form = new QFormLayout(&dlg);
    auto* nameEdit = new QLineEdit(&dlg);
    auto* catEdit = new QLineEdit(QStringLiteral("Custom"), &dlg);
    auto* cmdEdit = new QLineEdit(&dlg);
    auto* descEdit = new QLineEdit(&dlg);
    cmdEdit->setPlaceholderText(QStringLiteral("e.g. dumpsys package {package}"));
    form->addRow(QStringLiteral("Name:"), nameEdit);
    form->addRow(QStringLiteral("Category:"), catEdit);
    form->addRow(QStringLiteral("Command:"), cmdEdit);
    form->addRow(QStringLiteral("Description:"), descEdit);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);
    if (dlg.exec() != QDialog::Accepted) return;

    core::AdbCommandEntry entry;
    entry.name = nameEdit->text().trimmed();
    entry.category = catEdit->text().trimmed();
    entry.commandTemplate = cmdEdit->text().trimmed();
    entry.description = descEdit->text().trimmed();
    if (entry.name.isEmpty() || entry.commandTemplate.isEmpty()) return;

    QString err;
    if (!m_db.upsertCommand(entry, &err)) {
        QMessageBox::warning(this, QStringLiteral("ADB Command DB"), err);
        return;
    }
    if (m_dbCategoryCombo->findText(entry.category) < 0) {
        m_dbCategoryCombo->addItem(entry.category);
    }
    refreshDbTable();
}

void IntegratedShellPanel::onDbDeleteClicked() {
    const int row = m_dbTable->currentRow();
    if (row < 0 || row >= m_visibleDbEntries.size()) return;
    const auto entry = m_visibleDbEntries[row];
    if (entry.isBuiltin) {
        QMessageBox::information(this, QStringLiteral("ADB Command DB"),
                                 QStringLiteral("Built-in snippets cannot be deleted."));
        return;
    }
    QString err;
    m_db.removeCommand(entry.id, &err);
    refreshDbTable();
}

void IntegratedShellPanel::appendSerialLine(const QString& line) {
    m_serialBuffer.append(line);
    if (m_serialBuffer.size() > 6000) {
        m_serialBuffer.removeFirst();
    }
    const QString filter = m_serialFilterEdit ? m_serialFilterEdit->text().trimmed() : QString();
    if (filter.isEmpty() || line.contains(filter, Qt::CaseInsensitive)) {
        m_serialOutput->appendPlainText(line);
    }
}

void IntegratedShellPanel::onSerialFilterChanged() {
    const QString filter = m_serialFilterEdit->text().trimmed();
    m_serialOutput->clear();
    for (const QString& line : m_serialBuffer) {
        if (filter.isEmpty() || line.contains(filter, Qt::CaseInsensitive)) {
            m_serialOutput->appendPlainText(line);
        }
    }
}

void IntegratedShellPanel::onSerialSendClicked() {
    const QString cmd = m_serialInput->text();
    if (cmd.isEmpty() || !m_vmManager) return;
    m_vmManager->sendSerialCommand((cmd + QStringLiteral("\n")).toUtf8());
    m_serialInput->clear();
}

void IntegratedShellPanel::onQmpSendClicked() {
    const QString cmd = m_qmpInput->text().trimmed();
    if (cmd.isEmpty() || !m_vmManager) return;
    QString reply;
    m_vmManager->executeQmpCommand(cmd, &reply);
    m_qmpOutput->appendPlainText(QStringLiteral("> %1\n%2\n").arg(cmd, reply));
}
