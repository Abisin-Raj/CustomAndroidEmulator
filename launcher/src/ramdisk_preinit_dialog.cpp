#include "ramdisk_preinit_dialog.h"
#include "studio_theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTabWidget>
#include <QVBoxLayout>
#include <filesystem>
#include <fstream>

RamdiskPreInitDialog::RamdiskPreInitDialog(const QString& initialRamdiskPath,
                                           const QString& initialRomDir,
                                           QWidget* parent)
    : QDialog(parent), m_romDir(initialRomDir) {
    setWindowTitle(QStringLiteral("Editable Pre-Init & Ramdisk Studio"));
    setStyleSheet(StudioTheme::masterStyleSheet());
    resize(980, 700);
    setupUi();

    QString resolvedRamdisk = initialRamdiskPath.trimmed();
    if (resolvedRamdisk.isEmpty()) {
        const QStringList candidates = {
            QStringLiteral("Z:/Projects/qemu_work/boot_ramdisk_virtio_gpu.gz"),
            QStringLiteral("Z:/Projects/qemu_work/boot_ramdisk_swiftshader.gz"),
            QStringLiteral("Z:/Projects/CustomAndroidEmulator/boot_ramdisk.gz")
        };
        for (const QString& c : candidates) {
            if (QFileInfo::exists(c)) {
                resolvedRamdisk = c;
                break;
            }
        }
    }
    m_ramdiskPathEdit->setText(resolvedRamdisk);
    if (!resolvedRamdisk.isEmpty() && QFileInfo::exists(resolvedRamdisk)) {
        onLoadRamdiskClicked();
    } else {
        loadPreInitFromRomOrRamdisk();
    }
}

void RamdiskPreInitDialog::setupUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(10);

    auto* topRow = new QHBoxLayout();
    topRow->addWidget(new QLabel(QStringLiteral("Target Ramdisk (.gz):"), this));
    m_ramdiskPathEdit = new QLineEdit(this);
    auto* browseBtn = new QPushButton(QStringLiteral("Browse..."), this);
    auto* loadBtn = new QPushButton(QStringLiteral("Load Ramdisk"), this);
    auto* restoreBtn = new QPushButton(QStringLiteral("Restore .bak"), this);
    topRow->addWidget(m_ramdiskPathEdit, 1);
    topRow->addWidget(browseBtn);
    topRow->addWidget(loadBtn);
    topRow->addWidget(restoreBtn);
    root->addLayout(topRow);

    m_tabs = new QTabWidget(this);

    // Tab 1: Declarative Pre-Init Editor
    auto* preTab = new QWidget(m_tabs);
    auto* preLayout = new QVBoxLayout(preTab);
    auto* form = new QFormLayout();
    m_execModeCombo = new QComboBox(preTab);
    m_execModeCombo->addItem(QStringLiteral("Universal VirtIO (VirtIO-GPU)"), QStringLiteral("virtio_universal"));
    m_execModeCombo->addItem(QStringLiteral("SoC-Emulated (Hardware Profile)"), QStringLiteral("soc_emulated"));

    m_gfxProfileCombo = new QComboBox(preTab);
    m_gfxProfileCombo->addItems({QStringLiteral("virgl"), QStringLiteral("swiftshader"),
                                 QStringLiteral("adreno"), QStringLiteral("ramfb")});

    m_fastBootCheck = new QCheckBox(QStringLiteral("Fast Boot (disable bootanim/perfetto/sensors)"), preTab);
    m_disableModemBtCheck = new QCheckBox(QStringLiteral("Disable Modem / RIL / Bluetooth HALs"), preTab);
    m_debloatCheck = new QCheckBox(QStringLiteral("Apply APK debloat hide list"), preTab);

    form->addRow(QStringLiteral("Execution Mode:"), m_execModeCombo);
    form->addRow(QStringLiteral("Graphics Profile:"), m_gfxProfileCombo);
    form->addRow(QStringLiteral("Boot Flags:"), m_fastBootCheck);
    form->addRow(QString(), m_disableModemBtCheck);
    form->addRow(QString(), m_debloatCheck);
    preLayout->addLayout(form);

    auto* listsSplit = new QSplitter(Qt::Horizontal, preTab);
    auto* rcBox = new QGroupBox(QStringLiteral("Disabled .rc Services (one path per line)"), listsSplit);
    auto* rcLay = new QVBoxLayout(rcBox);
    m_disabledRcEdit = new QPlainTextEdit(rcBox);
    m_disabledRcEdit->setFont(QFont(QStringLiteral("Consolas"), 9));
    rcLay->addWidget(m_disabledRcEdit);

    auto* apkBox = new QGroupBox(QStringLiteral("Hidden APK Directories (one path per line)"), listsSplit);
    auto* apkLay = new QVBoxLayout(apkBox);
    m_hiddenApksEdit = new QPlainTextEdit(apkBox);
    m_hiddenApksEdit->setFont(QFont(QStringLiteral("Consolas"), 9));
    apkLay->addWidget(m_hiddenApksEdit);

    auto* propBox = new QGroupBox(QStringLiteral("Property Overrides (key=value)"), listsSplit);
    auto* propLay = new QVBoxLayout(propBox);
    m_propOverridesEdit = new QPlainTextEdit(propBox);
    m_propOverridesEdit->setFont(QFont(QStringLiteral("Consolas"), 9));
    m_propOverridesEdit->setPlaceholderText(QStringLiteral("ro.sf.lcd_density=293\ndebug.sf.latch_unsignaled=1"));
    propLay->addWidget(m_propOverridesEdit);

    auto* hookBox = new QGroupBox(QStringLiteral("Custom /pre_init_hook.sh (runs before /system/bin/init)"), listsSplit);
    auto* hookLay = new QVBoxLayout(hookBox);
    m_earlyHookEdit = new QPlainTextEdit(hookBox);
    m_earlyHookEdit->setFont(QFont(QStringLiteral("Consolas"), 9));
    m_earlyHookEdit->setPlaceholderText(QStringLiteral("#!/system/bin/sh\n# Optional early-init commands"));
    hookLay->addWidget(m_earlyHookEdit);

    preLayout->addWidget(listsSplit, 1);

    auto* preBtnRow = new QHBoxLayout();
    auto* scanVendorBtn = new QPushButton(QStringLiteral("Scan vendor.img / folder for HALs..."), preTab);
    auto* injectPreBtn = new QPushButton(QStringLiteral("Save Profile && Inject into Ramdisk"), preTab);
    injectPreBtn->setObjectName(QStringLiteral("primaryActionButton"));
    preBtnRow->addWidget(scanVendorBtn);
    preBtnRow->addStretch();
    preBtnRow->addWidget(injectPreBtn);
    preLayout->addLayout(preBtnRow);
    m_tabs->addTab(preTab, QStringLiteral("Editable Pre-Init"));

    // Tab 2: Raw CPIO Ramdisk Editor
    auto* cpioTab = new QWidget(m_tabs);
    auto* cpioLayout = new QVBoxLayout(cpioTab);
    auto* cpioSplit = new QSplitter(Qt::Horizontal, cpioTab);

    m_entriesList = new QListWidget(cpioSplit);
    m_entriesList->setMinimumWidth(280);
    cpioSplit->addWidget(m_entriesList);

    auto* rightEditor = new QWidget(cpioSplit);
    auto* rightLay = new QVBoxLayout(rightEditor);
    rightLay->setContentsMargins(0, 0, 0, 0);
    m_entryContentEdit = new QPlainTextEdit(rightEditor);
    m_entryContentEdit->setFont(QFont(QStringLiteral("Consolas"), 9));
    rightLay->addWidget(m_entryContentEdit, 1);

    auto* cpioBtnRow = new QHBoxLayout();
    m_saveEntryBtn = new QPushButton(QStringLiteral("Apply Entry Changes"), rightEditor);
    auto* injectFileBtn = new QPushButton(QStringLiteral("Inject / Replace File..."), rightEditor);
    auto* repackBtn = new QPushButton(QStringLiteral("Backup && Repack Ramdisk .gz"), rightEditor);
    repackBtn->setObjectName(QStringLiteral("primaryActionButton"));
    cpioBtnRow->addWidget(m_saveEntryBtn);
    cpioBtnRow->addWidget(injectFileBtn);
    cpioBtnRow->addStretch();
    cpioBtnRow->addWidget(repackBtn);
    rightLay->addLayout(cpioBtnRow);

    cpioSplit->addWidget(rightEditor);
    cpioSplit->setStretchFactor(0, 1);
    cpioSplit->setStretchFactor(1, 2);
    cpioLayout->addWidget(cpioSplit, 1);
    m_tabs->addTab(cpioTab, QStringLiteral("Editable Ramdisk (CPIO)"));

    root->addWidget(m_tabs, 1);

    connect(browseBtn, &QPushButton::clicked, this, &RamdiskPreInitDialog::onBrowseRamdiskClicked);
    connect(loadBtn, &QPushButton::clicked, this, &RamdiskPreInitDialog::onLoadRamdiskClicked);
    connect(restoreBtn, &QPushButton::clicked, this, &RamdiskPreInitDialog::onRestoreBackupClicked);
    connect(scanVendorBtn, &QPushButton::clicked, this, &RamdiskPreInitDialog::onScanVendorHalClicked);
    connect(injectPreBtn, &QPushButton::clicked, this, &RamdiskPreInitDialog::onSavePreInitClicked);
    connect(m_entriesList, &QListWidget::currentTextChanged, this, &RamdiskPreInitDialog::onRamdiskEntrySelected);
    connect(m_saveEntryBtn, &QPushButton::clicked, this, &RamdiskPreInitDialog::onSaveCpioEntryClicked);
    connect(injectFileBtn, &QPushButton::clicked, this, &RamdiskPreInitDialog::onInjectFileClicked);
    connect(repackBtn, &QPushButton::clicked, this, &RamdiskPreInitDialog::onRepackRamdiskClicked);
}

void RamdiskPreInitDialog::onBrowseRamdiskClicked() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Select Ramdisk Image"),
        QFileInfo(m_ramdiskPathEdit->text()).absolutePath(),
        QStringLiteral("Ramdisk Archives (*.gz *.img *.cpio);;All Files (*.*)"));
    if (!path.isEmpty()) {
        m_ramdiskPathEdit->setText(QDir::cleanPath(path));
        onLoadRamdiskClicked();
    }
}

void RamdiskPreInitDialog::onLoadRamdiskClicked() {
    const QString path = m_ramdiskPathEdit->text().trimmed();
    if (path.isEmpty()) return;
    std::string err;
    if (!m_editor.loadFromGzipFile(std::filesystem::path(path.toStdString()), &err)) {
        m_ramdiskLoaded = false;
        QMessageBox::warning(this, QStringLiteral("Load Ramdisk"), QString::fromStdString(err));
        return;
    }
    m_ramdiskLoaded = true;
    populateRamdiskEntriesList();
    loadPreInitFromRomOrRamdisk();
}

void RamdiskPreInitDialog::populateRamdiskEntriesList() {
    m_entriesList->clear();
    for (const auto& entry : m_editor.entries()) {
        m_entriesList->addItem(QString::fromStdString(entry.name));
    }
}

void RamdiskPreInitDialog::loadPreInitFromRomOrRamdisk() {
    bool loaded = false;
    if (!m_romDir.isEmpty()) {
        const std::filesystem::path jsonPath =
            std::filesystem::path(m_romDir.toStdString()) / "pre_init_profile.json";
        if (std::filesystem::exists(jsonPath)) {
            loaded = boot_assets::PreInitConfig::loadJsonFile(jsonPath, m_preInit);
        }
    }
    if (!loaded && m_ramdiskLoaded) {
        if (const auto* conf = m_editor.findEntry("pre_init.conf")) {
            const std::string text(conf->data.begin(), conf->data.end());
            m_preInit = boot_assets::PreInitConfig::fromPreInitConfText(text);
            loaded = true;
        }
    }
    if (m_ramdiskLoaded) {
        if (const auto* hook = m_editor.findEntry("pre_init_hook.sh")) {
            m_preInit.customEarlyInitScript.assign(hook->data.begin(), hook->data.end());
        }
    }
    syncPreInitToUi();
}

void RamdiskPreInitDialog::syncPreInitToUi() {
    const int execIdx = m_execModeCombo->findData(QString::fromStdString(m_preInit.executionMode));
    if (execIdx >= 0) m_execModeCombo->setCurrentIndex(execIdx);
    const int gfxIdx = m_gfxProfileCombo->findText(QString::fromStdString(m_preInit.graphicsProfile));
    if (gfxIdx >= 0) m_gfxProfileCombo->setCurrentIndex(gfxIdx);
    m_fastBootCheck->setChecked(m_preInit.fastBoot);
    m_disableModemBtCheck->setChecked(m_preInit.disableModemBtHals);
    m_debloatCheck->setChecked(m_preInit.debloatApks);

    QStringList rcLines, apkLines, propLines;
    for (const auto& r : m_preInit.disabledRcPaths) rcLines << QString::fromStdString(r);
    for (const auto& a : m_preInit.hiddenApkDirs) apkLines << QString::fromStdString(a);
    for (const auto& kv : m_preInit.propOverrides) {
        propLines << QStringLiteral("%1=%2").arg(QString::fromStdString(kv.first),
                                                 QString::fromStdString(kv.second));
    }
    m_disabledRcEdit->setPlainText(rcLines.join(QLatin1Char('\n')));
    m_hiddenApksEdit->setPlainText(apkLines.join(QLatin1Char('\n')));
    if (m_propOverridesEdit) m_propOverridesEdit->setPlainText(propLines.join(QLatin1Char('\n')));
    m_earlyHookEdit->setPlainText(QString::fromStdString(m_preInit.customEarlyInitScript));
}

boot_assets::PreInitConfig RamdiskPreInitDialog::readPreInitFromUi() const {
    boot_assets::PreInitConfig cfg = m_preInit;
    cfg.executionMode = m_execModeCombo->currentData().toString().toStdString();
    cfg.graphicsProfile = m_gfxProfileCombo->currentText().toStdString();
    cfg.fastBoot = m_fastBootCheck->isChecked();
    cfg.disableModemBtHals = m_disableModemBtCheck->isChecked();
    cfg.debloatApks = m_debloatCheck->isChecked();

    cfg.disabledRcPaths.clear();
    for (const QString& line : m_disabledRcEdit->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString t = line.trimmed();
        if (!t.isEmpty()) cfg.disabledRcPaths.push_back(t.toStdString());
    }
    cfg.hiddenApkDirs.clear();
    for (const QString& line : m_hiddenApksEdit->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString t = line.trimmed();
        if (!t.isEmpty()) cfg.hiddenApkDirs.push_back(t.toStdString());
    }
    cfg.propOverrides.clear();
    if (m_propOverridesEdit) {
        for (const QString& line : m_propOverridesEdit->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            const QString t = line.trimmed();
            const qsizetype eq = t.indexOf(QLatin1Char('='));
            if (eq > 0 && !t.startsWith(QLatin1Char('#'))) {
                cfg.propOverrides[t.left(eq).trimmed().toStdString()] =
                    t.mid(eq + 1).trimmed().toStdString();
            }
        }
    }
    cfg.customEarlyInitScript = m_earlyHookEdit->toPlainText().toStdString();
    return cfg;
}

void RamdiskPreInitDialog::onScanVendorHalClicked() {
    const QString vendorPath = QFileDialog::getOpenFileName(
        this, QStringLiteral("Select vendor.img (or cancel to pick folder)"),
        m_romDir, QStringLiteral("Vendor Image (vendor.img *.img);;All Files (*.*)"));
    QString target = vendorPath;
    if (target.isEmpty()) {
        target = QFileDialog::getExistingDirectory(this, QStringLiteral("Select Extracted vendor/ Directory"), m_romDir);
    }
    if (target.isEmpty()) return;

    const auto detected =
        boot_assets::PreInitConfig::scanVendorInitForHardwareHals(std::filesystem::path(target.toStdString()));
    QStringList existing = m_disabledRcEdit->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const auto& rc : detected) {
        const QString qrc = QString::fromStdString(rc);
        if (!existing.contains(qrc)) existing.append(qrc);
    }
    m_disabledRcEdit->setPlainText(existing.join(QLatin1Char('\n')));
    QMessageBox::information(this, QStringLiteral("Vendor HAL Scan"),
                             QStringLiteral("Found %1 hardware HAL .rc entries.").arg(detected.size()));
}

void RamdiskPreInitDialog::onSavePreInitClicked() {
    m_preInit = readPreInitFromUi();
    if (!m_romDir.isEmpty()) {
        m_preInit.saveJsonFile(std::filesystem::path(m_romDir.toStdString()) / "pre_init_profile.json");
    }
    if (!m_ramdiskLoaded) {
        QMessageBox::information(this, QStringLiteral("Pre-Init Saved"),
                                 QStringLiteral("Saved pre_init_profile.json (load a ramdisk to inject /pre_init.conf)."));
        return;
    }

    m_editor.upsertTextFile("pre_init.conf", m_preInit.toPreInitConfText(), 0100644);
    if (!m_preInit.propOverrides.empty()) {
        if (const auto* propEntry = m_editor.findEntry("system_build.prop")) {
            const std::string existing(propEntry->data.begin(), propEntry->data.end());
            const std::string merged =
                boot_assets::PreInitConfig::applyPropertyOverridesToBuildProp(
                    existing, m_preInit.propOverrides);
            m_editor.upsertTextFile("system_build.prop", merged, propEntry->mode);
        }
    }
    if (!m_preInit.customEarlyInitScript.empty()) {
        m_editor.upsertTextFile("pre_init_hook.sh", m_preInit.customEarlyInitScript, 0100755);
    } else {
        m_editor.removeEntry("pre_init_hook.sh");
    }

    std::string err;
    const QString path = m_ramdiskPathEdit->text().trimmed();
    if (!m_editor.saveToGzipFile(std::filesystem::path(path.toStdString()), true, &err)) {
        QMessageBox::warning(this, QStringLiteral("Inject Pre-Init"), QString::fromStdString(err));
        return;
    }
    populateRamdiskEntriesList();
    QMessageBox::information(this, QStringLiteral("Pre-Init Injected"),
                             QStringLiteral("Injected /pre_init.conf into %1 (backup preserved as .bak).").arg(path));
}

void RamdiskPreInitDialog::onRamdiskEntrySelected(const QString& entryName) {
    m_currentEntryName = entryName;
    if (!m_ramdiskLoaded || entryName.isEmpty()) return;
    const auto* e = m_editor.findEntry(entryName.toStdString());
    if (!e) return;

    bool looksBinary = false;
    const size_t checkLen = std::min<size_t>(e->data.size(), 512);
    for (size_t i = 0; i < checkLen; ++i) {
        if (e->data[i] == 0) {
            looksBinary = true;
            break;
        }
    }
    if (looksBinary) {
        m_entryContentEdit->setPlainText(
            QStringLiteral("[Binary entry: %1 bytes, mode=0%2]")
                .arg(e->data.size())
                .arg(e->mode, 0, 8));
        m_entryContentEdit->setReadOnly(true);
        m_saveEntryBtn->setEnabled(false);
    } else {
        m_entryContentEdit->setReadOnly(false);
        m_saveEntryBtn->setEnabled(true);
        m_entryContentEdit->setPlainText(QString::fromUtf8(
            reinterpret_cast<const char*>(e->data.data()),
            static_cast<qsizetype>(e->data.size())));
    }
}

void RamdiskPreInitDialog::onSaveCpioEntryClicked() {
    if (!m_ramdiskLoaded || m_currentEntryName.isEmpty()) return;
    const std::string text = m_entryContentEdit->toPlainText().toStdString();
    if (m_currentEntryName.contains(QStringLiteral("fstab"), Qt::CaseInsensitive)) {
        std::string syntaxErr;
        if (!boot_assets::RamdiskEditor::validateFstabSyntax(text, &syntaxErr)) {
            QMessageBox::warning(this, QStringLiteral("fstab Syntax Error"),
                                 QString::fromStdString(syntaxErr));
            return;
        }
    }
    uint32_t mode = 0100644;
    if (const auto* existing = m_editor.findEntry(m_currentEntryName.toStdString())) {
        mode = existing->mode;
    }
    m_editor.upsertTextFile(m_currentEntryName.toStdString(), text, mode);
    QMessageBox::information(this, QStringLiteral("Entry Updated"),
                             QStringLiteral("Updated '%1' in memory. Click 'Backup & Repack Ramdisk .gz' to write disk.")
                                 .arg(m_currentEntryName));
}

void RamdiskPreInitDialog::onInjectFileClicked() {
    if (!m_ramdiskLoaded) return;
    const QString hostFile = QFileDialog::getOpenFileName(this, QStringLiteral("Select File to Inject"));
    if (hostFile.isEmpty()) return;

    QFile f(hostFile);
    if (!f.open(QIODevice::ReadOnly)) return;
    const QByteArray bytes = f.readAll();
    const QString targetName = m_currentEntryName.isEmpty()
        ? QFileInfo(hostFile).fileName()
        : m_currentEntryName;
    m_editor.upsertFile(targetName.toStdString(),
                        std::vector<uint8_t>(bytes.begin(), bytes.end()), 0100755);
    populateRamdiskEntriesList();
}

void RamdiskPreInitDialog::onRepackRamdiskClicked() {
    if (!m_ramdiskLoaded) return;
    const QString path = m_ramdiskPathEdit->text().trimmed();
    std::string err;
    if (!m_editor.saveToGzipFile(std::filesystem::path(path.toStdString()), true, &err)) {
        QMessageBox::warning(this, QStringLiteral("Repack Failed"), QString::fromStdString(err));
        return;
    }
    QMessageBox::information(this, QStringLiteral("Ramdisk Repacked"),
                             QStringLiteral("Successfully repacked %1 (backup preserved as .bak).").arg(path));
}

void RamdiskPreInitDialog::onRestoreBackupClicked() {
    const QString path = m_ramdiskPathEdit->text().trimmed();
    if (path.isEmpty()) return;
    std::string err;
    if (!boot_assets::RamdiskEditor::restoreBackup(std::filesystem::path(path.toStdString()), &err)) {
        QMessageBox::warning(this, QStringLiteral("Restore Backup"), QString::fromStdString(err));
        return;
    }
    onLoadRamdiskClicked();
    QMessageBox::information(this, QStringLiteral("Restored"),
                             QStringLiteral("Restored ramdisk from .bak backup."));
}
