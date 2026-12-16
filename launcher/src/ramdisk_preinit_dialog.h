#pragma once

#include "boot_assets/pre_init_config.h"
#include "boot_assets/ramdisk_editor.h"
#include <QDialog>
#include <QString>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;

class RamdiskPreInitDialog : public QDialog {
    Q_OBJECT
public:
    explicit RamdiskPreInitDialog(const QString& initialRamdiskPath = QString(),
                                  const QString& initialRomDir = QString(),
                                  QWidget* parent = nullptr);

private slots:
    void onBrowseRamdiskClicked();
    void onLoadRamdiskClicked();
    void onRestoreBackupClicked();
    void onScanVendorHalClicked();
    void onSavePreInitClicked();
    void onRamdiskEntrySelected(const QString& entryName);
    void onSaveCpioEntryClicked();
    void onInjectFileClicked();
    void onRepackRamdiskClicked();

private:
    void setupUi();
    void loadPreInitFromRomOrRamdisk();
    void syncPreInitToUi();
    boot_assets::PreInitConfig readPreInitFromUi() const;
    void populateRamdiskEntriesList();

    QString m_romDir;
    boot_assets::RamdiskEditor m_editor;
    boot_assets::PreInitConfig m_preInit;
    bool m_ramdiskLoaded = false;

    QLineEdit* m_ramdiskPathEdit = nullptr;
    QTabWidget* m_tabs = nullptr;

    // Pre-Init Editor tab
    QComboBox* m_execModeCombo = nullptr;
    QComboBox* m_gfxProfileCombo = nullptr;
    QCheckBox* m_fastBootCheck = nullptr;
    QCheckBox* m_disableModemBtCheck = nullptr;
    QCheckBox* m_debloatCheck = nullptr;
    QPlainTextEdit* m_disabledRcEdit = nullptr;
    QPlainTextEdit* m_hiddenApksEdit = nullptr;
    QPlainTextEdit* m_propOverridesEdit = nullptr;
    QPlainTextEdit* m_earlyHookEdit = nullptr;

    // Raw CPIO Ramdisk Editor tab
    QListWidget* m_entriesList = nullptr;
    QPlainTextEdit* m_entryContentEdit = nullptr;
    QString m_currentEntryName;
    QPushButton* m_saveEntryBtn = nullptr;
};
