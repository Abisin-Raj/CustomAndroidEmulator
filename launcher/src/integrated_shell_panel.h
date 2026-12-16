#pragma once

#include "core/adb_command_db.h"
#include <QList>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProcess;
class QPushButton;
class QTabWidget;
class QTableWidget;
class VmManager;

class IntegratedShellPanel : public QWidget {
    Q_OBJECT
public:
    explicit IntegratedShellPanel(VmManager* vmManager, QWidget* parent = nullptr);
    ~IntegratedShellPanel() override;

    void setVmManager(VmManager* vmManager);
    void setSuggestedPackage(const QString& packageName);
    void appendSerialLine(const QString& line);
    void runAdbCommandInShell(const QString& shellCommand);

public slots:
    void reconnectAdbShell();
    void stopAdbShell();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    void onAdbSendClicked();
    void onAdbRootClicked();
    void onAdbOutputReady();
    void onAdbProcessFinished(int exitCode);
    void onDbFilterChanged();
    void onDbRunClicked();
    void onDbCopyClicked();
    void onDbAddClicked();
    void onDbDeleteClicked();
    void onSerialSendClicked();
    void onSerialFilterChanged();
    void onQmpSendClicked();

private:
    void setupUi();
    void startInteractiveAdbShell();
    void refreshDbTable();
    void updateAdbConnectionPill(bool connected, const QString& label);
    QString resolveCommandPlaceholders(const QString& cmdTemplate, bool* cancelled);
    static QString stripAnsiSequences(const QString& text);
    static QString findAdbExecutable();

    VmManager* m_vmManager = nullptr;
    core::AdbCommandDb m_db;
    QString m_suggestedPackage;

    QTabWidget* m_tabs = nullptr;

    // ADB Shell + DB tab
    QLabel* m_adbStatusPill = nullptr;
    QPlainTextEdit* m_adbOutput = nullptr;
    QLineEdit* m_adbInput = nullptr;
    QPushButton* m_adbReconnectBtn = nullptr;
    QPointer<QProcess> m_adbProcess;
    QStringList m_adbHistory;
    int m_adbHistoryIdx = -1;

    QLineEdit* m_dbSearchEdit = nullptr;
    QComboBox* m_dbCategoryCombo = nullptr;
    QTableWidget* m_dbTable = nullptr;
    QList<core::AdbCommandEntry> m_visibleDbEntries;

    // PL011 Serial Console tab
    QLineEdit* m_serialFilterEdit = nullptr;
    QPlainTextEdit* m_serialOutput = nullptr;
    QLineEdit* m_serialInput = nullptr;
    QStringList m_serialBuffer;

    // QMP Monitor tab
    QPlainTextEdit* m_qmpOutput = nullptr;
    QLineEdit* m_qmpInput = nullptr;
};
