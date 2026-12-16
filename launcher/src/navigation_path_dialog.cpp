#include "navigation_path_dialog.h"
#include "studio_theme.h"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QUuid>
#include <QVBoxLayout>

NavigationPathDialog::NavigationPathDialog(NavigationPathRunner* runner, QWidget* parent)
    : QDialog(parent), m_runner(runner) {
    setWindowTitle(QStringLiteral("Headless Window Navigation Paths"));
    setStyleSheet(StudioTheme::masterStyleSheet());
    resize(880, 560);

    auto* root = new QVBoxLayout(this);
    auto* split = new QSplitter(Qt::Horizontal, this);

    m_list = new QListWidget(split);
    m_list->setMinimumWidth(240);
    split->addWidget(m_list);

    auto* right = new QWidget(split);
    auto* rLay = new QVBoxLayout(right);
    auto* form = new QFormLayout();
    m_nameEdit = new QLineEdit(right);
    m_triggerCombo = new QComboBox(right);
    m_triggerCombo->addItems({QStringLiteral("manual"),
                              QStringLiteral("after_boot"),
                              QStringLiteral("on_tray_enter")});
    form->addRow(QStringLiteral("Name:"), m_nameEdit);
    form->addRow(QStringLiteral("Auto Trigger:"), m_triggerCombo);
    rLay->addLayout(form);

    m_jsonEdit = new QPlainTextEdit(right);
    m_jsonEdit->setFont(QFont(QStringLiteral("Consolas"), 9));
    rLay->addWidget(m_jsonEdit, 1);

    m_statusLabel = new QLabel(QStringLiteral("Ready"), right);
    rLay->addWidget(m_statusLabel);

    auto* btnRow = new QHBoxLayout();
    auto* newBtn = new QPushButton(QStringLiteral("+ New"), right);
    auto* saveBtn = new QPushButton(QStringLiteral("Save"), right);
    auto* delBtn = new QPushButton(QStringLiteral("Delete"), right);
    auto* runBtn = new QPushButton(QStringLiteral("▶ Run Now"), right);
    runBtn->setObjectName(QStringLiteral("primaryActionButton"));
    btnRow->addWidget(newBtn);
    btnRow->addWidget(saveBtn);
    btnRow->addWidget(delBtn);
    btnRow->addStretch();
    btnRow->addWidget(runBtn);
    rLay->addLayout(btnRow);

    split->addWidget(right);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 2);
    root->addWidget(split, 1);

    connect(m_list, &QListWidget::currentRowChanged, this, &NavigationPathDialog::onPathSelected);
    connect(newBtn, &QPushButton::clicked, this, &NavigationPathDialog::onNewClicked);
    connect(saveBtn, &QPushButton::clicked, this, &NavigationPathDialog::onSaveClicked);
    connect(delBtn, &QPushButton::clicked, this, &NavigationPathDialog::onDeleteClicked);
    connect(runBtn, &QPushButton::clicked, this, &NavigationPathDialog::onRunClicked);

    if (m_runner) {
        connect(m_runner, &NavigationPathRunner::stepProgress, this,
                [this](int idx, int total, const QString& desc) {
                    m_statusLabel->setText(QStringLiteral("Step %1/%2: %3").arg(idx).arg(total).arg(desc));
                });
        connect(m_runner, &NavigationPathRunner::pathFinished, this,
                [this](bool ok, const QString& msg) {
                    m_statusLabel->setText((ok ? QStringLiteral("[OK] ") : QStringLiteral("[ERR] ")) + msg);
                });
    }

    reloadList();
}

void NavigationPathDialog::reloadList() {
    m_paths = NavigationPathRunner::loadAllPaths();
    m_list->clear();
    for (const auto& p : m_paths) {
        m_list->addItem(QStringLiteral("%1 [%2]").arg(p.name, p.trigger));
    }
    if (!m_paths.isEmpty()) {
        m_list->setCurrentRow(0);
    }
}

void NavigationPathDialog::onPathSelected(int row) {
    if (row < 0 || row >= m_paths.size()) return;
    const auto& p = m_paths[row];
    m_nameEdit->setText(p.name);
    const int idx = m_triggerCombo->findText(p.trigger);
    if (idx >= 0) m_triggerCombo->setCurrentIndex(idx);
    m_jsonEdit->setPlainText(QString::fromUtf8(NavigationPathRunner::serializePathJson(p)));
}

void NavigationPathDialog::onNewClicked() {
    NavigationPathRunner::NavigationPath p;
    p.id = QStringLiteral("nav_") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    p.name = QStringLiteral("Custom Headless Path");
    p.trigger = QStringLiteral("manual");
    p.steps = {
        {NavigationPathRunner::StepType::KeyEvent, QStringLiteral("HOME"), 0.5, 0.5, 0.5, 0.5, 100, 3000},
        {NavigationPathRunner::StepType::WaitMs, QString(), 0.5, 0.5, 0.5, 0.5, 500, 3000}
    };
    NavigationPathRunner::savePath(p);
    reloadList();
}

void NavigationPathDialog::onSaveClicked() {
    NavigationPathRunner::NavigationPath p;
    if (!NavigationPathRunner::parsePathJson(m_jsonEdit->toPlainText().toUtf8(), p)) {
        QMessageBox::warning(this, QStringLiteral("Invalid JSON"),
                             QStringLiteral("Navigation path JSON could not be parsed (requires id & name)."));
        return;
    }
    if (!m_nameEdit->text().trimmed().isEmpty()) {
        p.name = m_nameEdit->text().trimmed();
    }
    p.trigger = m_triggerCombo->currentText();
    NavigationPathRunner::savePath(p);
    reloadList();
}

void NavigationPathDialog::onDeleteClicked() {
    const int row = m_list->currentRow();
    if (row < 0 || row >= m_paths.size()) return;
    NavigationPathRunner::deletePath(m_paths[row].id);
    reloadList();
}

void NavigationPathDialog::onRunClicked() {
    if (!m_runner) return;
    NavigationPathRunner::NavigationPath p;
    if (!NavigationPathRunner::parsePathJson(m_jsonEdit->toPlainText().toUtf8(), p)) {
        QMessageBox::warning(this, QStringLiteral("Invalid JSON"),
                             QStringLiteral("Fix JSON errors before running."));
        return;
    }
    m_runner->startPath(p);
}
