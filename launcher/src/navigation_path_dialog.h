#pragma once

#include "virtual_machine/navigation_path_runner.h"
#include <QDialog>
#include <QList>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;

class NavigationPathDialog : public QDialog {
    Q_OBJECT
public:
    explicit NavigationPathDialog(NavigationPathRunner* runner, QWidget* parent = nullptr);

private slots:
    void onPathSelected(int row);
    void onSaveClicked();
    void onNewClicked();
    void onDeleteClicked();
    void onRunClicked();

private:
    void reloadList();

    NavigationPathRunner* m_runner = nullptr;
    QList<NavigationPathRunner::NavigationPath> m_paths;

    QListWidget* m_list = nullptr;
    QLineEdit* m_nameEdit = nullptr;
    QComboBox* m_triggerCombo = nullptr;
    QPlainTextEdit* m_jsonEdit = nullptr;
    QLabel* m_statusLabel = nullptr;
};
