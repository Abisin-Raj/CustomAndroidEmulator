#include "mainwindow.h"
#include "android_task_manager.h"
#include "boot_events/event_dispatcher.h"
#include "boot_manager/boot_manager.h"
#include "boot_pipeline/boot_pipeline_manager.h"
#include "core/config_manager.h"
#include "core/logger.h"
#include "core/runtime_asset_manifest.h"
#include "detached_display_window.h"
#include "display_viewport.h"
#include "hardware_button_widget.h"
#include "image_parser/image_parser.h"
#include "integrated_shell_panel.h"
#include "models/boot_report.h"
#include "navigation_path_dialog.h"
#include "ramdisk_preinit_dialog.h"
#include "sd_card_image_preparer.h"
#include "storage_health_dialog.h"
#include "virtual_machine/android_storage_manager.h"
#include "virtual_machine/navigation_path_runner.h"
#include "windows_notification_bridge.h"
#include <QCoreApplication>
#include <QAction>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QIcon>
#include <QMenu>
#include <QMetaObject>
#include <QMessageBox>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPointer>
#include <QProcess>
#include <QProgressDialog>
#include <QProgressBar>
#include <QScrollArea>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTimer>
#include <QTemporaryDir>
#include <QUuid>
#include <QUrl>
#include <QVBoxLayout>
#include <filesystem>
#include <fstream>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

void populateGraphicsCombo(QComboBox *combo) {
  combo->addItem("Windows GPU (ANGLE D3D11)", "angle_d3d11");
  combo->addItem("SwiftShader (CPU Vulkan / ANGLE)", "swiftshader");
  combo->addItem("Adreno 612 (KGSL / PM4)", "adreno");
  combo->addItem("RAMFB Legacy (Simple FB)", "ramfb");
}

void populateCoresCombo(QComboBox *combo) {
  combo->addItem("1 Core (Legacy Snapshot)", 1);
  combo->addItem("2 Cores (PSCI SMP)", 2);
  combo->addItem("4 Cores (Recommended)", 4);
  combo->addItem("6 Cores (Balanced)", 6);
  combo->addItem("8 Cores (SM6150 Octa)", 8);
}

void populateResolutionCombo(QComboBox *combo) {
  combo->addItem("720x1560 (HD+ Native, 293 dpi)", "720x1560");
  combo->addItem("540x1170 (qHD+ ~44% fewer px, 220 dpi)", "540x1170");
  combo->addItem("480x1040 (~56% fewer px, 195 dpi)", "480x1040");
  combo->addItem("360x780 (~75% fewer px, 147 dpi)", "360x780");
}

QString resolvedQemuImgPath() {
  const QString overridePath =
      qEnvironmentVariable("CUSTOM_ANDROID_QEMU_IMG").trimmed();
  if (!overridePath.isEmpty() && QFileInfo::exists(overridePath))
    return QDir::cleanPath(overridePath);

  const QString configuredQemu =
      QString::fromStdString(core::ConfigManager::getQemuPath());
  if (!configuredQemu.isEmpty()) {
    const QString sibling = QFileInfo(configuredQemu).dir().filePath("qemu-img.exe");
    if (QFileInfo::exists(sibling)) return QDir::cleanPath(sibling);
  }

  const QString fromPath = QStandardPaths::findExecutable("qemu-img.exe");
  if (!fromPath.isEmpty()) return fromPath;

  const QStringList fallbacks = {
      "C:/msys64/mingw64/bin/qemu-img.exe",
      "C:/Program Files/qemu/qemu-img.exe"};
  for (const QString &candidate : fallbacks) {
    if (QFileInfo::exists(candidate)) return QDir::cleanPath(candidate);
  }
  return QStandardPaths::findExecutable("qemu-img");
}

QString launcherSettingsOrganization() {
  const QString overrideName =
      qEnvironmentVariable("CUSTOM_ANDROID_EMULATOR_QSETTINGS_ORG").trimmed();
  return overrideName.isEmpty() ? QStringLiteral("CustomAndroidEmulator")
                                : overrideName;
}

QString graphicsDisplayName(const std::string &mode) {
  if (mode == "angle_d3d11")
    return "Windows GPU (ANGLE D3D11)";
  if (mode == "adreno")
    return "Adreno 612";
  if (mode == "ramfb")
    return "RAMFB Legacy";
  return "SwiftShader";
}

QIcon createEmulatorAppIcon() {
  QIcon bundled(QStringLiteral(":/app.png"));
  if (!bundled.isNull()) {
    return bundled;
  }
  QIcon icon;
  for (int sz : {16, 32, 64}) {
    QPixmap pm(sz, sz);
    pm.fill(Qt::transparent);
    QPainter painter(&pm);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const qreal margin = sz * 0.08;
    const QRectF badge(margin, margin, sz - 2 * margin, sz - 2 * margin);
    const qreal radius = sz * 0.22;
    painter.setPen(QPen(QColor("#4CC2D0"), sz >= 32 ? 2.0 : 1.0));
    painter.setBrush(QColor("#181818"));
    painter.drawRoundedRect(badge, radius, radius);

    const qreal pw = sz * 0.40;
    const qreal ph = sz * 0.60;
    const QRectF phone((sz - pw) * 0.5, (sz - ph) * 0.5, pw, ph);
    painter.setPen(QPen(QColor("#60CDFF"), sz >= 32 ? 1.5 : 1.0));
    painter.setBrush(QColor("#0078D4"));
    painter.drawRoundedRect(phone, sz * 0.07, sz * 0.07);

    const qreal inset = sz * 0.06;
    const QRectF screen = phone.adjusted(inset, inset * 1.1, -inset, -inset * 1.3);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor("#6CCB5F"));
    painter.drawRoundedRect(screen, sz * 0.03, sz * 0.03);

    painter.end();
    icon.addPixmap(pm);
  }
  return icon;
}

QString defaultSdStorageDirectory() {
  QString root = QStandardPaths::writableLocation(
      QStandardPaths::AppLocalDataLocation);
  if (root.isEmpty())
    root = QDir(QStandardPaths::writableLocation(
                   QStandardPaths::GenericDataLocation))
               .filePath("CustomAndroidEmulator/Launcher");
  return QDir(root).filePath("native_sd");
}

quint64 allocatedFileBytes(const QString &path) {
#ifdef Q_OS_WIN
  DWORD high = 0;
  SetLastError(NO_ERROR);
  const DWORD low = GetCompressedFileSizeW(
      reinterpret_cast<LPCWSTR>(path.utf16()), &high);
  if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) return 0;
  return (static_cast<quint64>(high) << 32) | low;
#else
  return static_cast<quint64>(QFileInfo(path).size());
#endif
}

} // namespace

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) {
  setWindowTitle("Custom Android Emulator");
  resize(1200, 800);
  setMinimumSize(950, 650);

  // Initialize configuration files
  core::ConfigManager::initializeDefaultConfigs();

  QString romsDir = core::RuntimeAssetManifest::runtimeDirectory() + "/roms";
  m_romManager = std::make_unique<RomManager>(romsDir.toStdString());
  m_vmManager = new VmManager(this);
  LOG_LAUNCHER_INFO("MainWindow startup stage: VmManager constructed");

  // Track active VM state changes
  connect(m_vmManager, &VmManager::vmStateChanged, this,
          &MainWindow::onVmStateChanged);
  connect(m_vmManager, &VmManager::aotFinished, this,
          &MainWindow::onAotFinished);
  connect(m_vmManager, &VmManager::liveFuseStatusChanged, this,
          [this](const QString &status) {
            if (m_liveFuseStatusLabel) m_liveFuseStatusLabel->setText(status);
            if (m_statusLabel && !status.isEmpty())
              m_statusLabel->setText("Status: " + status);
          });

  // Connect real-time Boot Pipeline callbacks
  connect(m_vmManager->getDispatcher(), &EventDispatcher::eventDispatched, this,
          &MainWindow::onBootEventDispatched);
  connect(m_vmManager->getDispatcher(), &EventDispatcher::stateChanged, this,
          &MainWindow::onBootStateChanged);

  m_displayViewport = new DisplayViewport(this);
  connect(m_vmManager, &VmManager::frameReady, m_displayViewport,
          &DisplayViewport::updateFramebuffer);
  connect(m_vmManager, &VmManager::frameBufferReady, m_displayViewport,
          &DisplayViewport::updateFramebufferBytes);
  connect(m_displayViewport, &DisplayViewport::pointerEvent, m_vmManager,
          &VmManager::sendPointerEvent);
  connect(m_displayViewport, &DisplayViewport::keyEvent, m_vmManager,
          &VmManager::sendKeyEvent);
  connect(m_displayViewport, &DisplayViewport::fpsUpdated, this,
          [this](double fps, int) {
            if (m_displayFpsLabel && m_displayViewport) {
              const QSize fb = m_displayViewport->framebufferSize();
              m_displayFpsLabel->setText(
                  QStringLiteral("%1 FPS | %2x%3 | %4")
                      .arg(fps, 0, 'f', 1)
                      .arg(fb.width())
                      .arg(fb.height())
                      .arg(m_displayViewport->isHardwareAccelerated()
                               ? QStringLiteral("GL")
                               : QStringLiteral("SW")));
            }
            if (m_detachedDisplayWindow && m_displayViewport) {
              m_detachedDisplayWindow->updateTelemetry(
                  fps, m_displayViewport->framebufferSize(),
                  m_displayViewport->isHardwareAccelerated());
            }
          });

  m_notificationBridge = new WindowsNotificationBridge(this);
  {
    QSettings s(launcherSettingsOrganization(), "Launcher");
    m_notificationBridge->setEnabled(
        s.value("windowsNotificationBridgeEnabled", true).toBool());
  }
  connect(m_notificationBridge, &WindowsNotificationBridge::notificationReceived,
          this, [this](const WindowsNotificationBridge::GuestNotification &n) {
            if (m_trayIcon && m_trayIcon->isVisible()) {
              const QString title = n.title.isEmpty() ? n.packageName : n.title;
              const QString body = n.text.isEmpty() ? n.packageName : n.text;
              m_trayIcon->showMessage(title, body, QSystemTrayIcon::Information, 4000);
            }
          });

  m_navPathRunner = new NavigationPathRunner(m_vmManager, this);
  connect(m_navPathRunner, &NavigationPathRunner::pathFinished, this,
          [this](bool, const QString &summary) {
            if (m_statusLabel) m_statusLabel->setText("Status: " + summary);
          });

  connect(m_vmManager, &VmManager::guestBootReady, this, [this]() {
    if (m_notificationBridge && m_notificationBridge->isEnabled()) {
      m_notificationBridge->deployAndStartGuestAgent(m_vmManager->guestAdbSerial());
      m_notificationBridge->start(QStringLiteral("127.0.0.1"), 7779);
    }
    triggerNavigationPathsForEvent(QStringLiteral("after_boot"));
  });

  setupUi();
  setupSystemTray();
  LOG_LAUNCHER_INFO("MainWindow startup stage: UI constructed");
  refreshSnapshotsList();
  LOG_LAUNCHER_INFO("MainWindow startup stage: snapshot scan dispatched");
  syncHardwareControlsFromConfig();

  m_sidebarList->setCurrentRow(0);
  loadRomsList();
  updateDashboardStats();
  LOG_LAUNCHER_INFO("MainWindow startup stage: ROM list and dashboard populated");
}

MainWindow::~MainWindow() {
  if (m_navPathRunner) {
    m_navPathRunner->stop();
  }
  if (m_notificationBridge) {
    m_notificationBridge->stop();
  }
  if (m_detachedDisplayWindow) {
    reDockDisplayViewport();
  }
  if (m_photosMonitor) {
    m_photosMonitor->stop();
  }
  if (m_trayIcon) {
    m_trayIcon->hide();
  }
  if (m_internalStorageImportThread) {
    m_internalStorageImportThread->wait();
    delete m_internalStorageImportThread;
    m_internalStorageImportThread = nullptr;
  }
  if (m_snapshotScanProcess &&
      m_snapshotScanProcess->state() != QProcess::NotRunning) {
    m_snapshotScanProcess->kill();
    m_snapshotScanProcess->waitForFinished(1000);
  }
  if (m_sdImagePreparer) {
    m_sdImagePreparer->cancel();
    m_sdImagePreparer->wait();
    delete m_sdImagePreparer;
    m_sdImagePreparer = nullptr;
  }
}

void MainWindow::setupUi() {
  setFont(QFont("Segoe UI", 10));
  setStyleSheet(R"QSS(
    QMainWindow, QWidget {
      background-color: #181818;
      color: #F3F3F3;
      font-family: "Segoe UI";
      font-size: 10pt;
    }
    QListWidget {
      background-color: #202020; border: 0; padding: 6px 5px; outline: 0;
    }
    QListWidget::item {
      color: #C8C8C8; padding: 6px 8px; margin: 1px 2px; border-radius: 3px;
    }
    QListWidget::item:hover { background-color: #2A2A2A; color: #F3F3F3; }
    QListWidget::item:selected {
      background-color: #303030; color: #FFFFFF;
      border-left: 0 solid transparent; padding-left: 8px;
    }
    QStackedWidget { background-color: #181818; }
    QPushButton {
      background-color: #2A2A2A; color: #F3F3F3;
      border: 1px solid #3A3A3A; border-radius: 4px;
      padding: 7px 12px; min-height: 18px;
    }
    QPushButton:hover { background-color: #383838; border-color: #555555; }
    QPushButton:pressed { background-color: #222222; }
    QPushButton:disabled { color: #898989; background-color: #202020; border-color: #303030; }
    QPushButton#primaryActionButton {
      background-color: #0078D4; color: #FFFFFF;
      border: 1px solid #60CDFF; font-weight: 600;
    }
    QPushButton#primaryActionButton:hover { background-color: #1C80D8; }
    QPushButton#dangerActionButton {
      background-color: #C42B1C; color: #FFFFFF;
      border: 1px solid #F1707A; font-weight: 600;
    }
    QPushButton#dangerActionButton:hover { background-color: #A4262C; }
    QComboBox, QLineEdit, QSpinBox, QDoubleSpinBox {
      background-color: #2A2A2A; color: #F3F3F3;
      border: 1px solid #3A3A3A; border-radius: 4px; padding: 6px 8px;
      selection-background-color: #0078D4;
    }
    QComboBox:hover, QLineEdit:hover, QSpinBox:hover, QDoubleSpinBox:hover { border-color: #666666; }
    QComboBox:focus, QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus {
      border: 2px solid #0078D4; padding: 5px 7px;
    }
    QComboBox QAbstractItemView {
      background-color: #2A2A2A; color: #F3F3F3;
      selection-background-color: #0067C0; border: 1px solid #3A3A3A;
    }
    QCheckBox { spacing: 8px; }
    QCheckBox::indicator { width: 16px; height: 16px; border: 1px solid #777777; border-radius: 3px; background: #2A2A2A; }
    QCheckBox::indicator:checked { background: #0078D4; border-color: #0078D4; }
    QGroupBox {
      background-color: #202020; border: 1px solid #3A3A3A;
      border-radius: 6px; margin-top: 10px; padding: 12px 10px 10px;
      font-weight: 600;
    }
    QGroupBox::title { subcontrol-origin: margin; left: 12px; padding: 0 5px; color: #4CC2D0; }
    QTableWidget, QTreeWidget, QListView {
      background-color: #181818; alternate-background-color: #1C1C1C;
      color: #F3F3F3; gridline-color: #2E2E2E;
      border: 1px solid #3A3A3A; border-radius: 8px;
      selection-background-color: #303030; selection-color: #FFFFFF;
    }
    QTableWidget::item { padding: 7px 8px; border-bottom: 1px solid #2E2E2E; }
    QHeaderView::section { background-color: #202020; color: #C8C8C8; border: 0; border-bottom: 1px solid #3A3A3A; padding: 8px 12px; font-weight: 600; }
    QTextEdit, QPlainTextEdit { background-color: #181818; color: #F3F3F3; border: 1px solid #3A3A3A; border-radius: 4px; selection-background-color: #303030; }
    QLabel#romCountBadge { background: #202020; color: #C8C8C8; border: 1px solid #3A3A3A; border-radius: 4px; padding: 6px 10px; font-family: Consolas; }
    QLabel#pathSummary { background: #202020; color: #C8C8C8; border: 1px solid #3A3A3A; border-radius: 6px; padding: 10px; }
    QProgressBar { background-color: #2A2A2A; color: #F3F3F3; border: 1px solid #3A3A3A; border-radius: 4px; text-align: center; }
    QProgressBar::chunk { background-color: #0078D4; border-radius: 3px; }
    QStatusBar { background-color: #202020; color: #C8C8C8; border-top: 1px solid #3A3A3A; }
    QScrollBar:vertical { background: #202020; width: 10px; margin: 0; }
    QScrollBar::handle:vertical { background: #444444; min-height: 24px; border-radius: 4px; }
    QScrollBar::handle:vertical:hover { background: #666666; }
    QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
    QToolTip { background-color: #2A2A2A; color: #F3F3F3; border: 1px solid #555555; padding: 4px; }
  )QSS");

  auto *centralWidget = new QWidget(this);
  setCentralWidget(centralWidget);

  auto *mainLayout = new QHBoxLayout(centralWidget);
  mainLayout->setContentsMargins(0, 0, 0, 0);
  mainLayout->setSpacing(0);

  m_sidebarList = new QListWidget(this);
  m_sidebarList->setFixedWidth(176);
  m_sidebarList->addItem("Dashboard");
  m_sidebarList->addItem("Display");
  m_sidebarList->addItem("ROMs");
  m_sidebarList->addItem("Snapshots");
  m_sidebarList->addItem("Overlays");
  m_sidebarList->addItem("Settings");
  m_sidebarList->addItem("Logs");
  m_sidebarList->addItem("Shells & DB");
  m_sidebarList->addItem("Task Manager");

  connect(m_sidebarList, &QListWidget::currentItemChanged, this,
          &MainWindow::onSidebarSelectionChanged);
  mainLayout->addWidget(m_sidebarList);

  m_stackedWidget = new QStackedWidget(this);
  mainLayout->addWidget(m_stackedWidget);

  setupDashboardPage();
  setupDisplayPage();
  setupRomsPage();
  setupSnapshotsPage();
  setupOverlaysPage();
  setupSettingsPage();
  setupLogsPage();
  setupShellsPage();
  setupTaskManagerPage();

  m_statusLabel = new QLabel("Status: Ready", this);
  statusBar()->addWidget(m_statusLabel);
}

void MainWindow::onSidebarSelectionChanged(QListWidgetItem *current,
                                           QListWidgetItem *previous) {
  if (!current)
    return;

  QString text = current->text();
  if (text == "Dashboard") {
    m_stackedWidget->setCurrentIndex(0);
    updateDashboardStats();
  } else if (text == "Display") {
    m_stackedWidget->setCurrentIndex(1);
  } else if (text == "ROMs") {
    m_stackedWidget->setCurrentIndex(2);
    loadRomsList();
  } else if (text == "Snapshots") {
    m_stackedWidget->setCurrentIndex(3);
    if (m_snapshotsTable && m_snapshotsTable->rowCount() == 0) {
      refreshSnapshotsList();
    }
  } else if (text == "Overlays") {
    m_stackedWidget->setCurrentIndex(4);
  } else if (text == "Settings") {
    m_stackedWidget->setCurrentIndex(5);
  } else if (text == "Logs") {
    m_stackedWidget->setCurrentIndex(6);
    refreshLogPanel();
  } else if (text == "Shells & DB") {
    m_stackedWidget->setCurrentIndex(7);
  } else if (text == "Task Manager") {
    m_stackedWidget->setCurrentIndex(8);
  }
}

void MainWindow::setupDisplayPage() {
  auto *page = new QWidget(this);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(10, 10, 10, 10);
  layout->setSpacing(10);

  auto *headerLayout = new QHBoxLayout();
  auto *titleLabel = new QLabel("Custom Android Emulator", this);
  QFont titleFont = titleLabel->font();
  titleFont.setPointSize(14);
  titleFont.setBold(true);
  titleLabel->setFont(titleFont);
  headerLayout->addWidget(titleLabel);
  headerLayout->addStretch();

  m_displayGraphicsCombo = new QComboBox(this);
  populateGraphicsCombo(m_displayGraphicsCombo);
  m_displayGraphicsCombo->setToolTip("Switchable Graphics Backend");
  connect(m_displayGraphicsCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onGraphicsModeChanged);
  headerLayout->addWidget(m_displayGraphicsCombo);

  m_displayCoresCombo = new QComboBox(this);
  populateCoresCombo(m_displayCoresCombo);
  m_displayCoresCombo->setToolTip("Virtual CPU Core Count");
  connect(m_displayCoresCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onCpuCoresChanged);
  headerLayout->addWidget(m_displayCoresCombo);

  m_displayLaunchBtn = new QPushButton("▶ Launch Android VM", this);
  m_displayLaunchBtn->setObjectName("primaryActionButton");
  connect(m_displayLaunchBtn, &QPushButton::clicked, this,
          &MainWindow::onLaunchClicked);
  headerLayout->addWidget(m_displayLaunchBtn);

  m_aotBtn = new QPushButton("Optimize Apps (AOT)", this);
  m_aotBtn->setEnabled(false);
  connect(m_aotBtn, &QPushButton::clicked, this,
          &MainWindow::onAotOptimizeClicked);
  headerLayout->addWidget(m_aotBtn);

  m_displayFpsLabel = new QLabel("0.0 FPS", this);
  m_displayFpsLabel->setObjectName("romCountBadge");
  headerLayout->addWidget(m_displayFpsLabel);

  m_detachDisplayBtn = new QPushButton("Detach Display", this);
  m_detachDisplayBtn->setToolTip("Detach Android Display Port into a floating window");
  connect(m_detachDisplayBtn, &QPushButton::clicked, this, [this]() {
    if (m_detachedDisplayWindow) {
      reDockDisplayViewport();
    } else {
      detachDisplayViewport();
    }
  });
  headerLayout->addWidget(m_detachDisplayBtn);

  auto *navPathsBtn = new QPushButton("Nav Paths", this);
  navPathsBtn->setToolTip("Configure & run headless navigation paths");
  connect(navPathsBtn, &QPushButton::clicked, this,
          &MainWindow::openNavigationPathsDialog);
  headerLayout->addWidget(navPathsBtn);

  auto *adbShellBtn = new QPushButton("ADB Shell", this);
  adbShellBtn->setToolTip("Open the integrated ADB Shell & Command Database");
  connect(adbShellBtn, &QPushButton::clicked, this, [this]() {
    if (m_sidebarList && m_sidebarList->count() > 7) {
      m_sidebarList->setCurrentRow(7);
    }
    if (m_shellPanel && m_vmManager && m_vmManager->isVmRunning()) {
      m_shellPanel->reconnectAdbShell();
    }
  });
  headerLayout->addWidget(adbShellBtn);

  layout->addLayout(headerLayout);

  m_displayContainerLayout = new QHBoxLayout();
  m_displayContainerLayout->addWidget(m_displayViewport, 1);

  m_hardwareButtonWidget = new HardwareButtonWidget(this);
  static int s_irqCounter = 0;
  auto handleKey = [this](HardwareKey key, bool pressed) {
    if (pressed)
      s_irqCounter++;
    QString keyName = "Key";
    int linuxCode = 0;
    switch (key) {
      case HardwareKey::VolumeUp: keyName = "VolumeUp"; linuxCode = 115; break;
      case HardwareKey::VolumeDown: keyName = "VolumeDown"; linuxCode = 114; break;
      case HardwareKey::Power: keyName = "Power"; linuxCode = 116; break;
      case HardwareKey::Back: keyName = "Back"; linuxCode = 158; break;
      case HardwareKey::Home: keyName = "Home"; linuxCode = 172; break;
      case HardwareKey::Recents: keyName = "Recents"; linuxCode = 580; break;
      case HardwareKey::RotateScreen: keyName = "Rotate"; linuxCode = 0; break;
      case HardwareKey::Screenshot: keyName = "Screenshot"; linuxCode = 0; break;
      case HardwareKey::NotificationShade: keyName = "NotifShade"; linuxCode = 0; break;
    }
    m_hardwareButtonWidget->updateHardwareState(
        keyName, linuxCode, s_irqCounter, pressed ? "DOWN" : "UP");
    m_vmManager->sendHardwareKey(key, pressed);
  };

  connect(m_hardwareButtonWidget, &HardwareButtonWidget::keyPressed, this,
          [handleKey](HardwareKey key) { handleKey(key, true); });
  connect(m_hardwareButtonWidget, &HardwareButtonWidget::keyReleased, this,
          [handleKey](HardwareKey key) { handleKey(key, false); });
  connect(m_hardwareButtonWidget, &HardwareButtonWidget::screenshotRequested, this,
          &MainWindow::captureDisplayScreenshot);
  connect(
      m_displayViewport, &DisplayViewport::hardwareKeyEvent, this,
      [handleKey](HardwareKey key, bool pressed) { handleKey(key, pressed); });

  m_displayContainerLayout->addWidget(m_hardwareButtonWidget, 0, Qt::AlignVCenter);
  layout->addLayout(m_displayContainerLayout, 1);

  m_stackedWidget->addWidget(page);
}

void MainWindow::setupDashboardPage() {
  auto *page = new QWidget(this);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(20, 20, 20, 20);
  layout->setSpacing(15);

  auto *titleLabel = new QLabel("Emulator Dashboard", this);
  QFont titleFont = titleLabel->font();
  titleFont.setPointSize(16);
  titleFont.setBold(true);
  titleLabel->setFont(titleFont);
  layout->addWidget(titleLabel);

  auto *descLabel =
      new QLabel("Welcome to CustomAndroidEmulator launcher interface.", this);
  layout->addWidget(descLabel);

  auto *infoGroupBox = new QWidget(this);
  auto *gridLayout = new QGridLayout(infoGroupBox);
  gridLayout->setSpacing(10);

  gridLayout->addWidget(new QLabel("Total ROMs Installed:", this), 0, 0);
  m_dashTotalRomsLabel = new QLabel("0", this);
  m_dashTotalRomsLabel->setStyleSheet("font-weight: bold;");
  gridLayout->addWidget(m_dashTotalRomsLabel, 0, 1);

  gridLayout->addWidget(new QLabel("Storage Directory:", this), 1, 0);
  QString romsDir = core::RuntimeAssetManifest::runtimeDirectory() + "/roms";
  auto *dirLabel = new QLabel(romsDir, this);
  gridLayout->addWidget(dirLabel, 1, 1);

  gridLayout->addWidget(new QLabel("Target Platform:", this), 2, 0);
  gridLayout->addWidget(new QLabel("Windows x86_64", this), 2, 1);

  gridLayout->addWidget(new QLabel("Virtualization Engine:", this), 3, 0);
  gridLayout->addWidget(new QLabel("QEMU Emulator Backend (TCG / MTTCG)", this),
                        3, 1);

  gridLayout->addWidget(new QLabel("Graphics Backend:", this), 4, 0);
  m_dashGraphicsCombo = new QComboBox(this);
  populateGraphicsCombo(m_dashGraphicsCombo);
  connect(m_dashGraphicsCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onGraphicsModeChanged);
  gridLayout->addWidget(m_dashGraphicsCombo, 4, 1);

  gridLayout->addWidget(new QLabel("Virtual CPU Cores:", this), 5, 0);
  m_dashCoresCombo = new QComboBox(this);
  populateCoresCombo(m_dashCoresCombo);
  connect(m_dashCoresCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, &MainWindow::onCpuCoresChanged);
  gridLayout->addWidget(m_dashCoresCombo, 5, 1);

  gridLayout->addWidget(new QLabel("Snapshot Target:", this), 6, 0);
  m_dashSnapshotCombo = new QComboBox(this);
  connect(m_dashSnapshotCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onSnapshotChanged);
  gridLayout->addWidget(m_dashSnapshotCombo, 6, 1);

  gridLayout->addWidget(new QLabel("Boot Strategy:", this), 7, 0);
  m_dashBootModeLabel = new QLabel("", this);
  m_dashBootModeLabel->setStyleSheet("color: #8A919E;");
  gridLayout->addWidget(m_dashBootModeLabel, 7, 1);

  layout->addWidget(infoGroupBox);

  m_dashLaunchBtn = new QPushButton(
      "▶ Launch Android ROM in Emulator Display (Fast Resume)", this);
  m_dashLaunchBtn->setObjectName("primaryActionButton");
  connect(m_dashLaunchBtn, &QPushButton::clicked, this,
          &MainWindow::onLaunchClicked);
  layout->addWidget(m_dashLaunchBtn);

  layout->addStretch();

  m_stackedWidget->addWidget(page);
}

void MainWindow::updateDashboardStats() {
  auto roms = m_romManager->getInstalledRoms();
  m_dashTotalRomsLabel->setText(QString::number(roms.size()));
}

void MainWindow::setupRomsPage() {
  auto *page = new QWidget(this);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(16, 16, 16, 16);
  layout->setSpacing(16);

  auto *headingLayout = new QHBoxLayout();
  auto *titleLabel = new QLabel("Installed ROM Packages", this);
  QFont titleFont = titleLabel->font();
  titleFont.setPointSize(18);
  titleFont.setWeight(QFont::DemiBold);
  titleLabel->setFont(titleFont);
  headingLayout->addWidget(titleLabel);
  headingLayout->addStretch();
  m_romCountLabel = new QLabel("0 packages installed", this);
  m_romCountLabel->setObjectName("romCountBadge");
  headingLayout->addWidget(m_romCountLabel);
  layout->addLayout(headingLayout);

  m_romsTable = new QTableWidget(this);
  m_romsTable->setColumnCount(5);
  m_romsTable->setHorizontalHeaderLabels({"ROM NAME", "TARGET DEVICE",
                                          "CODENAME", "ANDROID VERSION",
                                          "BOOTABLE STATUS"});
  m_romsTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  m_romsTable->verticalHeader()->setFixedWidth(42);
  m_romsTable->verticalHeader()->setDefaultAlignment(Qt::AlignCenter);
  m_romsTable->setAlternatingRowColors(true);
  m_romsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_romsTable->setSelectionMode(QAbstractItemView::SingleSelection);
  m_romsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_romsTable->setShowGrid(false);
  layout->addWidget(m_romsTable);

  auto *actionLayout = new QHBoxLayout();
  actionLayout->setSpacing(8);

  auto *installBtn = new QPushButton("Install ROM", this);
  installBtn->setObjectName("primaryActionButton");
  connect(installBtn, &QPushButton::clicked, this,
          &MainWindow::onInstallRomClicked);
  actionLayout->addWidget(installBtn);

  m_launchBtn = new QPushButton("Launch", this);
  m_launchBtn->setObjectName("primaryActionButton");
  m_launchBtn->setEnabled(false);
  connect(m_launchBtn, &QPushButton::clicked, this,
          &MainWindow::onLaunchClicked);
  actionLayout->addWidget(m_launchBtn);
  actionLayout->addStretch();

  m_removeBtn = new QPushButton("Remove", this);
  connect(m_removeBtn, &QPushButton::clicked, this,
          &MainWindow::onRemoveClicked);
  actionLayout->addWidget(m_removeBtn);

  m_wipeDataBtn = new QPushButton("Wipe Data", this);
  connect(m_wipeDataBtn, &QPushButton::clicked, this,
          &MainWindow::onWipeDataClicked);
  actionLayout->addWidget(m_wipeDataBtn);

  m_infoBtn = new QPushButton("ROM Info", this);
  connect(m_infoBtn, &QPushButton::clicked, this,
          &MainWindow::onRomInfoClicked);
  actionLayout->addWidget(m_infoBtn);

  auto *ramdiskEditBtn = new QPushButton("Pre-Init / Ramdisk...", this);
  ramdiskEditBtn->setToolTip("Edit declarative pre_init rules and CPIO ramdisk files");
  connect(ramdiskEditBtn, &QPushButton::clicked, this,
          &MainWindow::openRamdiskPreInitDialog);
  actionLayout->addWidget(ramdiskEditBtn);

  auto *refreshBtn = new QPushButton("Refresh", this);
  connect(refreshBtn, &QPushButton::clicked, this,
          &MainWindow::onRefreshClicked);
  actionLayout->addWidget(refreshBtn);

  layout->addLayout(actionLayout);
  m_stackedWidget->addWidget(page);
}

void MainWindow::loadRomsList() {
  if (m_vmManager->isVmRunning())
    return;

  m_romsTable->setRowCount(0);

  auto roms = m_romManager->getInstalledRoms();
  if (m_romCountLabel) {
    m_romCountLabel->setText(
        QString("%1 %2 installed")
            .arg(roms.size())
            .arg(roms.size() == 1 ? "package" : "packages"));
  }
  m_romsTable->setRowCount(static_cast<int>(roms.size()));

  for (size_t i = 0; i < roms.size(); ++i) {
    m_romsTable->setItem(
        i, 0, new QTableWidgetItem(QString::fromStdString(roms[i].name)));
    m_romsTable->setItem(
        i, 1, new QTableWidgetItem(QString::fromStdString(roms[i].device)));
    m_romsTable->setItem(
        i, 2, new QTableWidgetItem(QString::fromStdString(roms[i].codename)));
    m_romsTable->setItem(
        i, 3,
        new QTableWidgetItem(QString::fromStdString(roms[i].androidVersion)));
    const QString bootStatus = QString::fromStdString(roms[i].status);
    auto *statusItem = new QTableWidgetItem(bootStatus);
    statusItem->setForeground(
        bootStatus.contains("ready", Qt::CaseInsensitive) ||
        bootStatus.contains("bootable", Qt::CaseInsensitive) ||
                bootStatus.contains("valid", Qt::CaseInsensitive)
            ? QColor("#6CCB5F")
            : QColor("#F1707A"));
    m_romsTable->setItem(i, 4, statusItem);
  }

  bool hasRows = roms.size() > 0;
  m_removeBtn->setEnabled(hasRows);
  if (m_wipeDataBtn)
    m_wipeDataBtn->setEnabled(hasRows);
  m_infoBtn->setEnabled(hasRows);
  m_launchBtn->setEnabled(hasRows);
  if (m_dashLaunchBtn)
    m_dashLaunchBtn->setEnabled(hasRows);
  if (m_displayLaunchBtn)
    m_displayLaunchBtn->setEnabled(hasRows);
  if (hasRows && m_romsTable->currentRow() < 0) {
    int defaultRow = -1;
    const QString defaultRom =
        QStringLiteral("PixelExperience_violet-13.0-20240127-0711-OFFICIAL");
    for (int row = 0; row < m_romsTable->rowCount(); ++row) {
      if (m_romsTable->item(row, 0) &&
          m_romsTable->item(row, 0)->text() == defaultRom) {
        defaultRow = row;
        break;
      }
    }
    m_romsTable->selectRow(defaultRow >= 0 ? defaultRow : 0);
  }
}

void MainWindow::onInstallRomClicked() {
  QString zipPath = QFileDialog::getOpenFileName(
      this, "Select Custom ROM ZIP", "", "Android ROM ZIPs (*.zip)");
  if (zipPath.isEmpty())
    return;

  RomMetadata meta;
  std::string error;
  m_statusLabel->setText("Status: Validating zip...");
  QCoreApplication::processEvents();

  if (!m_romManager->validateRomZip(zipPath.toStdString(), meta, error)) {
    QMessageBox::critical(this, "Invalid ROM Package",
                          QString("The selected ZIP file is not a valid "
                                  "Android custom ROM.\n\nError: %1")
                              .arg(QString::fromStdString(error)));
    m_statusLabel->setText("Status: Validation failed");
    return;
  }

  QString details =
      QString("A valid custom ROM package was detected!\n\n"
              "Name: %1\n"
              "Device: %2\n"
              "Android Version: %3\n"
              "Architecture: %4\n\n"
              "Would you like to install it now?\n"
              "(This will extract partition images into the emulator directory "
              "and run boot validation checks)")
          .arg(QString::fromStdString(meta.name),
               QString::fromStdString(meta.device),
               QString::fromStdString(meta.androidVersion),
               QString::fromStdString(meta.architecture));

  QMessageBox::StandardButton reply =
      QMessageBox::question(this, "Confirm ROM Installation", details,
                            QMessageBox::Yes | QMessageBox::No);

  if (reply == QMessageBox::Yes) {
    bool ok;
    QString defaultName = QString::fromStdString(meta.name);
    QString romName = QInputDialog::getText(
        this, "ROM Name",
        "Enter a name for this ROM installation:", QLineEdit::Normal,
        defaultName, &ok);
    if (!ok || romName.trimmed().isEmpty()) {
      m_statusLabel->setText("Status: Installation cancelled");
      return;
    }

    m_statusLabel->setText("Status: Extracting & validating images...");
    QProgressDialog progress("Initializing ROM installation...", nullptr, 0,
                             100, this);
    progress.setWindowTitle("Installing ROM");
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setValue(0);
    progress.show();
    QCoreApplication::processEvents();

    auto progressCb = [&progress](const std::string &stage, float p) {
      int val = static_cast<int>(p * 100.0f);
      if (val > 100)
        val = 100;
      if (val < 0)
        val = 0;
      progress.setValue(val);
      progress.setLabelText(QString("%1\nProgress: %2%")
                                .arg(QString::fromStdString(stage))
                                .arg(val));
      QCoreApplication::processEvents();
    };

    std::string installError;
    bool success = m_romManager->installRom(zipPath.toStdString(),
                                            romName.trimmed().toStdString(),
                                            installError, progressCb);
    progress.setValue(100);
    progress.close();

    if (success) {
      QMessageBox::information(
          this, "Installation Complete",
          QString("ROM '%1' has been successfully installed and verified!")
              .arg(romName));
      m_statusLabel->setText("Status: Ready");
      loadRomsList();
    } else {
      QMessageBox::critical(
          this, "Installation Failed",
          QString("An error occurred during ROM installation:\n\n%1")
              .arg(QString::fromStdString(installError)));
      m_statusLabel->setText("Status: Installation failed");
    }
  } else {
    m_statusLabel->setText("Status: Ready");
  }
}

void MainWindow::onLaunchClicked() {
  if (m_sdImagePreparer) return;
  if (m_vmManager->isVmRunning()) {
    m_statusLabel->setText("Status: Stopping virtual machine...");
    m_vmManager->stopVm();
    return;
  }

  int row = m_romsTable->currentRow();
  if (row < 0 && m_romsTable->rowCount() > 0) {
    row = 0;
    m_romsTable->selectRow(0);
  }
  if (row < 0) {
    QMessageBox::warning(this, "No Selection",
                         "Please select a ROM from the table to launch.");
    return;
  }

  std::string name = m_romsTable->item(row, 0)->text().toStdString();
  QString romDir = core::RuntimeAssetManifest::runtimeDirectory() + "/roms/" +
                   QString::fromStdString(name);

  m_timelineListWidget->clear();
  m_crashAnalyzerEdit->clear();
  m_logsTextEdit->clear();
  m_logTabWidget->setCurrentIndex(0); // View timeline
  resetBootChecklist();

  requestRomLaunch(QString::fromStdString(name), romDir);
}

void MainWindow::requestRomLaunch(const QString &romName, const QString &romDir,
                                  bool showErrors,
                                  bool internalStorageAlreadyImported) {
  if (m_internalStorageImportThread || m_sdImagePreparer ||
      m_vmManager->isVmRunning()) return;
  m_pendingRomName = romName;
  m_pendingRomDir = romDir;

  if (!internalStorageAlreadyImported && m_syncToInternalStorageCheckBox &&
      m_syncToInternalStorageCheckBox->isChecked()) {
    if (m_storageModeCombo && m_storageModeCombo->currentData().toString() == "development") {
      const QString error = "Internal Storage Sync writes to the running Android storage. Switch to Normal Android storage to import into the selected persistent overlay.";
      m_statusLabel->setText("Status: Internal storage import requires normal storage mode");
      if (showErrors) QMessageBox::warning(this, "Internal storage import", error);
      else LOG_LAUNCHER_ERROR("Auto-launch skipped: {}", error.toStdString());
      return;
    }
    const QString source = m_sharedFolderLineEdit
                               ? m_sharedFolderLineEdit->text().trimmed()
                               : QString();
    const std::string selectedStorageOverlay =
        core::ConfigManager::getSelectedMainStorageOverlay();
    const QString qcow2 = selectedStorageOverlay.empty()
        ? AndroidStorageManager::configuredMainOverlayPath()
        : QString::fromStdString(selectedStorageOverlay);
    if (source.isEmpty() || !QFileInfo(source).isDir()) {
      const QString error = "Internal Storage Sync is enabled, but the selected Windows source folder does not exist.";
      m_statusLabel->setText("Status: Internal storage import failed");
      if (showErrors) QMessageBox::critical(this, "Internal storage import", error);
      else LOG_LAUNCHER_ERROR("Auto-launch skipped: {}", error.toStdString());
      return;
    }
    if (qcow2.isEmpty() || !QFileInfo(qcow2).isFile()) {
      const QString error = QString("The selected persistent storage overlay is missing: %1").arg(qcow2);
      m_statusLabel->setText("Status: Internal storage import failed");
      if (showErrors) QMessageBox::critical(this, "Internal storage import", error);
      else LOG_LAUNCHER_ERROR("Auto-launch skipped: {}", error.toStdString());
      return;
    }
    const QString qemuImg = resolvedQemuImgPath();
    if (qemuImg.isEmpty() || !QFileInfo(qemuImg).isFile()) {
      const QString error = "Could not find qemu-img.exe to prepare the selected persistent overlay.";
      m_statusLabel->setText("Status: Internal storage import failed");
      if (showErrors) QMessageBox::critical(this, "Internal storage import", error);
      else LOG_LAUNCHER_ERROR("Auto-launch skipped: {}", error.toStdString());
      return;
    }
    const bool storageModeWasEnabled =
        m_storageModeCombo && m_storageModeCombo->isEnabled();
    const bool useOverlayWasEnabled = m_useOverlayBtn && m_useOverlayBtn->isEnabled();
    if (m_storageModeCombo) m_storageModeCombo->setEnabled(false);
    if (m_useOverlayBtn) m_useOverlayBtn->setEnabled(false);
    m_statusLabel->setText("Status: Importing missing files into internal storage...");

    struct ImportResult {
      bool success = false;
      QString error;
    };
    auto result = std::make_shared<ImportResult>();
    QPointer<MainWindow> window(this);
    auto progress = [window](const QString &status) {
      if (!window) return;
      QMetaObject::invokeMethod(window.data(), [window, status]() {
        if (window && window->m_statusLabel)
          window->m_statusLabel->setText("Status: " + status);
      }, Qt::QueuedConnection);
    };
    auto *worker = QThread::create(
        [window, source, qcow2, qemuImg, progress, result]() {
          if (!window) {
            result->error = "The launcher closed before the import could start.";
            return;
          }
          result->success = window->importSharedFolderToPersistentStorage(
              source, qcow2, qemuImg, progress, &result->error);
        });
    m_internalStorageImportThread = worker;
    connect(worker, &QThread::finished, this,
            [this, worker, result, romName, romDir, showErrors,
             storageModeWasEnabled, useOverlayWasEnabled]() {
      worker->wait();
      if (m_internalStorageImportThread == worker)
        m_internalStorageImportThread = nullptr;
      worker->deleteLater();
      if (m_storageModeCombo) m_storageModeCombo->setEnabled(storageModeWasEnabled);
      if (m_useOverlayBtn) m_useOverlayBtn->setEnabled(useOverlayWasEnabled);
      if (!result->success) {
        m_statusLabel->setText("Status: Internal storage import failed");
        if (showErrors)
          QMessageBox::critical(this, "Internal storage import failed", result->error);
        else
          LOG_LAUNCHER_ERROR("Auto-launch skipped after internal storage import failure: {}",
                             result->error.toStdString());
        return;
      }
      requestRomLaunch(romName, romDir, showErrors, true);
    });
    worker->start();
    return;
  }

  const bool nativeSdEnabled =
      m_nativeSdSharingCheckBox && m_nativeSdSharingCheckBox->isChecked();
  if (!nativeSdEnabled) {
    LOG_LAUNCHER_INFO("Native SD disabled; skipping SD folder scan, source "
                      "hashing, and image preparation.");
    m_vmManager->setNativeSdSharingEnabled(false);
    m_vmManager->setNativeSdImagePath({});
    if (m_nativeSdStatusLabel) m_nativeSdStatusLabel->setText("SD card disabled");
    launchRomNow(romName, romDir, showErrors);
    return;
  }

  const QString source = m_sharedFolderLineEdit
                             ? m_sharedFolderLineEdit->text().trimmed()
                             : QString();
  if (!QFileInfo(source).isDir()) {
    const QString message = source.isEmpty()
        ? "Choose a Windows source folder before starting with SD sharing enabled."
        : "The selected SD source folder no longer exists or is not a directory.";
    if (m_nativeSdStatusLabel) m_nativeSdStatusLabel->setText("Error preparing card");
    m_statusLabel->setText("Status: Error preparing SD card");
    if (showErrors) QMessageBox::critical(this, "SD card source folder", message);
    else LOG_LAUNCHER_ERROR("Auto-launch skipped: {}", message.toStdString());
    return;
  }

  const QString cache = m_sdStoragePathLineEdit
                            ? m_sdStoragePathLineEdit->text().trimmed()
                            : defaultSdStorageDirectory();
  const QString tools = core::RuntimeAssetManifest::runtimeDirectory() + "/native_sd_tools";
  m_vmManager->setSharedFolderPath(source);
  m_vmManager->setNativeSdSharingEnabled(true);
  m_sdImagePreparer = new SdCardImagePreparer(source, cache, tools, this);
  if (m_nativeSdStatusLabel) m_nativeSdStatusLabel->setText("Preparing SD card");
  if (m_nativeSdProgressBar) {
    m_nativeSdProgressBar->setValue(0);
    m_nativeSdProgressBar->setVisible(true);
  }
  if (m_cancelSdPreparationBtn) m_cancelSdPreparationBtn->setEnabled(true);
  if (m_launchBtn) m_launchBtn->setEnabled(false);
  if (m_dashLaunchBtn) m_dashLaunchBtn->setEnabled(false);
  if (m_displayLaunchBtn) m_displayLaunchBtn->setEnabled(false);
  if (m_nativeSdSharingCheckBox) m_nativeSdSharingCheckBox->setEnabled(false);
  updateSharedFolderControlsEnabled();
  m_statusLabel->setText("Status: Preparing SD card");

  SdCardImagePreparer *worker = m_sdImagePreparer;
  connect(worker, &SdCardImagePreparer::progressChanged, this,
          [this](const QString &status, int percent) {
            if (m_nativeSdStatusLabel) m_nativeSdStatusLabel->setText(status);
            if (m_nativeSdProgressBar) m_nativeSdProgressBar->setValue(percent);
            m_statusLabel->setText("Status: " + status);
          });
  connect(worker, &SdCardImagePreparer::preparationFinished, this,
          [this, worker, romName, romDir, showErrors](bool success,
                                                     const QString &imagePath,
                                                     const QString &error) {
            worker->wait();
            if (m_sdImagePreparer == worker) m_sdImagePreparer = nullptr;
            delete worker;
            updateSharedFolderControlsEnabled();
            if (m_cancelSdPreparationBtn) m_cancelSdPreparationBtn->setEnabled(false);
            if (m_nativeSdProgressBar) m_nativeSdProgressBar->setVisible(false);
            if (m_launchBtn) m_launchBtn->setEnabled(true);
            if (m_dashLaunchBtn) m_dashLaunchBtn->setEnabled(true);
            if (m_displayLaunchBtn) m_displayLaunchBtn->setEnabled(true);
            if (m_nativeSdSharingCheckBox) m_nativeSdSharingCheckBox->setEnabled(true);
            if (!success) {
              m_vmManager->setNativeSdSharingEnabled(false);
              m_nativeSdSyncPending = false;
              if (m_syncSdBtn) m_syncSdBtn->setEnabled(false);
              const bool cancelled = error.contains("cancelled", Qt::CaseInsensitive);
              if (m_nativeSdStatusLabel)
                m_nativeSdStatusLabel->setText(
                    error.startsWith("IMAGE_MISSING:") ? "IMAGE_MISSING — existing SD image unavailable"
                    : error.startsWith("IMAGE_INVALID:") ? "IMAGE_INVALID — existing SD image rejected"
                    : cancelled ? "SD preparation cancelled" : "Error preparing card");
              m_statusLabel->setText(cancelled
                  ? "Status: SD preparation cancelled; Android was not started"
                  : "Status: Error preparing SD card");
              if (showErrors && !cancelled)
                QMessageBox::critical(this, "Error preparing SD card", error);
              else if (!cancelled)
                LOG_LAUNCHER_ERROR("Auto-launch SD preparation failed: {}",
                                   error.toStdString());
              return;
            }
            m_vmManager->setNativeSdImagePath(imagePath);
            m_vmManager->setNativeSdSharingEnabled(true);
            m_nativeSdSyncPending = error.startsWith("SYNC_PENDING:");
            if (m_syncSdBtn) m_syncSdBtn->setEnabled(m_nativeSdSyncPending);
            if (m_nativeSdStatusLabel)
              m_nativeSdStatusLabel->setText(m_nativeSdSyncPending
                  ? "SYNC_PENDING — existing card reused; host changes not copied"
                  : "READY — persistent SD image reused");
            launchRomNow(romName, romDir, showErrors);
          });
  worker->start();
}

void MainWindow::launchRomNow(const QString &romName, const QString &romDir,
                              bool showErrors) {
  if (m_sharedFolderLineEdit) {
    const QString src = m_sharedFolderLineEdit->text().trimmed();
    if (!src.isEmpty()) m_vmManager->setSharedFolderPath(src);
  }
  if (m_liveFuseSharingCheckBox) {
    m_vmManager->setLiveFuseSharingEnabled(m_liveFuseSharingCheckBox->isChecked());
  }
  if (m_autoLaunchPhotosCheckBox) {
    m_vmManager->setAutoLaunchPhotosEnabled(m_autoLaunchPhotosCheckBox->isChecked());
  }
  m_statusLabel->setText("Status: Starting Android");
  if (m_vmManager->startVm(romName.toStdString(), romDir.toStdString())) {
    m_activeRomName = romName;
    m_activeRomDir = romDir;
    LOG_LAUNCHER_INFO("Virtual machine launcher spawned successfully.");
    if (m_vmManager->isVmRunning() && m_nativeSdSharingCheckBox &&
        m_nativeSdSharingCheckBox->isChecked()) {
      if (m_nativeSdSyncPending) {
        if (m_nativeSdStatusLabel)
          m_nativeSdStatusLabel->setText(
              "SYNC_PENDING — Android started with existing SD; host changes not copied");
        m_statusLabel->setText("Status: Android started; Native SD host sync pending");
      } else {
        if (m_nativeSdStatusLabel) m_nativeSdStatusLabel->setText("READY — SD card attached");
        m_statusLabel->setText("Status: Android started with native SD card");
      }
    }
  } else {
    const QString error =
        "Failed to launch the target virtual machine. Confirm the verified "
        "native-SD QEMU candidate, packaged DTB/tools, and ROM boot_config.json are available.";
    if (showErrors) QMessageBox::critical(this, "Boot VM Failed", error);
    else LOG_LAUNCHER_ERROR("Failed to auto-launch ROM: {}", romName.toStdString());
    m_statusLabel->setText("Status: Launch Failed");
    if (m_nativeSdStatusLabel && m_nativeSdSharingCheckBox &&
        m_nativeSdSharingCheckBox->isChecked())
      m_nativeSdStatusLabel->setText(m_nativeSdSyncPending
          ? "SYNC_PENDING — existing card preserved; QEMU failed to start"
          : "READY — SD card preserved; QEMU failed to start");
  }
}

bool MainWindow::importSharedFolderToPersistentStorage(
    const QString &sourceDirectory, const QString &overlayPath,
    const QString &qemuImg,
    const std::function<void(const QString&)> &progress, QString *error) {
  if (qemuImg.isEmpty() || !QFileInfo(qemuImg).isFile()) {
    *error = "Could not find qemu-img.exe to prepare the selected persistent overlay.";
    return false;
  }
  if (!QFileInfo(overlayPath).isWritable()) {
    *error = QString("The selected persistent overlay is not writable: %1").arg(overlayPath);
    return false;
  }

  auto setStatus = [&progress](const QString &text) {
    if (progress) progress(text);
  };
  QElapsedTimer importTimer;
  importTimer.start();
  QElapsedTimer phaseTimer;
  phaseTimer.start();
  auto runTool = [](const QString &program, const QStringList &arguments,
                        int timeoutMs, QByteArray *output, QString *toolError) {
    QProcess process;
    process.start(program, arguments);
    if (!process.waitForStarted(10000)) {
      *toolError = QString("Could not start %1: %2").arg(program, process.errorString());
      return false;
    }
    QElapsedTimer timer;
    timer.start();
    while (!process.waitForFinished(250)) {
      if (timer.elapsed() > timeoutMs) {
        process.kill();
        process.waitForFinished(5000);
        *toolError = QString("Timed out running %1").arg(program);
        return false;
      }
    }
    const QByteArray stdoutBytes = process.readAllStandardOutput();
    const QByteArray stderrBytes = process.readAllStandardError();
    if (output) *output = stdoutBytes;
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
      *toolError = QString::fromLocal8Bit(stderrBytes + stdoutBytes).trimmed();
      if (toolError->isEmpty())
        *toolError = QString("%1 failed with exit code %2").arg(program).arg(process.exitCode());
      return false;
    }
    return true;
  };
  auto toWslPath = [](QString path) {
    path = QDir::fromNativeSeparators(path);
    if (path.size() >= 2 && path[1] == ':')
      path = QString("/mnt/%1%2").arg(path[0].toLower()).arg(path.mid(2));
    return path;
  };
  const auto shellQuote = [](QString value) {
    value.replace("'", "'\\''");
    return "'" + value + "'";
  };

  QByteArray infoOutput;
  QString toolError;
  setStatus("Checking selected persistent overlay...");
  if (!runTool(qemuImg, {"info", "--backing-chain", "--output=json", overlayPath},
               60000, &infoOutput, &toolError)) {
    *error = QString("Could not inspect persistent overlay: %1").arg(toolError);
    return false;
  }
  QJsonParseError jsonError;
  const QJsonDocument infoDocument = QJsonDocument::fromJson(infoOutput, &jsonError);
  if (jsonError.error != QJsonParseError::NoError || !infoDocument.isArray() ||
      infoDocument.array().isEmpty()) {
    *error = "qemu-img returned invalid backing-chain information for the selected overlay.";
    return false;
  }
  QTemporaryDir workspace(QDir(QFileInfo(overlayPath).absolutePath())
                              .filePath(".internal-import-XXXXXX"));
  if (!workspace.isValid()) {
    *error = "Could not create a temporary workspace beside the selected overlay.";
    return false;
  }
  const QString flattened = QDir(workspace.path()).filePath("flattened.qcow2");
  const QString delta = QDir(workspace.path()).filePath("import-delta.qcow2");
  phaseTimer.restart();
  setStatus("Flattening the selected overlay temporarily for WSL...");
  if (!runTool(qemuImg, {"convert", "-p", "-O", "qcow2", overlayPath, flattened},
               900000, nullptr, &toolError)) {
    *error = QString("Could not create a temporary flattened overlay: %1").arg(toolError);
    return false;
  }
  LOG_LAUNCHER_INFO("Internal import phase 'flatten overlay' finished in {} ms.",
                    phaseTimer.elapsed());

  const QString sourceWsl = toWslPath(sourceDirectory);
  const QString imageWsl = toWslPath(flattened);
  const QString script =
      "set -Eeuo pipefail; image=" + shellQuote(imageWsl) +
      "; source=" + shellQuote(sourceWsl) +
      "; dev=/dev/nbd0; mnt=/tmp/internal_storage_import; "
      "missingList=/tmp/internal-storage-import-missing.$$; "
      "mounted=0; connected=0; "
      "cleanup(){ if [ \"$mounted\" = 1 ]; then sync; umount \"$mnt\" || true; fi; "
      "if [ \"$connected\" = 1 ]; then qemu-nbd -d \"$dev\" || true; fi; "
      "rm -f \"$missingList\"; }; "
      "trap cleanup EXIT; "
      "[ -d \"$source\" ] || { echo \"Windows source folder is not visible in WSL: [$source]\" >&2; exit 30; }; "
      ": > \"$missingList\"; "
      "modprobe nbd max_part=16; "
      "qemu-nbd --connect=\"$dev\" \"$image\"; connected=1; "
      "userdataStart=$(sfdisk --dump \"$dev\" | awk -F'[,=]' '/userdata/ { gsub(/[[:space:]]/, \"\", $2); print $2 }'); "
      "[ -n \"$userdataStart\" ] || { echo 'GPT has no partition named userdata.' >&2; exit 31; }; "
      "qemu-nbd -d \"$dev\"; connected=0; offset=$((userdataStart * 512)); "
      "qemu-nbd --offset=\"$offset\" --connect=\"$dev\" \"$image\"; connected=1; "
      "udevadm settle || true; label=''; "
      "for attempt in $(seq 1 20); do "
      "label=$(blkid -p -s LABEL -o value \"$dev\" 2>/dev/null || true); "
      "[ -n \"$label\" ] && break; sleep 0.25; done; "
      "[ \"$label\" = userdata ] || { echo \"GPT userdata partition did not identify as userdata (label=[$label]).\" >&2; exit 32; }; "
      "mkdir -p \"$mnt\"; mount \"$dev\" \"$mnt\" || { echo 'Could not mount ext4 userdata partition.' >&2; exit 33; }; mounted=1; "
      "[ -d \"$mnt/media/0\" ] || { echo 'Mounted userdata filesystem does not contain media/0.' >&2; exit 34; }; "
      "target=\"$mnt/media/0/DCIM/Shared\"; mkdir -p \"$target\"; "
      "needed=0; missingFiles=0; while IFS= read -r -d '' file; do rel=\"${file#\"$source\"/}\"; "
      "if [ ! -e \"$target/$rel\" ]; then size=$(stat -c %s \"$file\"); needed=$((needed + size)); missingFiles=$((missingFiles + 1)); printf '%s\\0' \"$rel\" >> \"$missingList\"; fi; "
      "done < <(find \"$source\" -type f -print0); "
      "missingDirs=0; while IFS= read -r -d '' dir; do if [ \"$dir\" != \"$source\" ]; then rel=\"${dir#\"$source\"/}\"; if [ ! -d \"$target/$rel\" ]; then missingDirs=$((missingDirs + 1)); fi; fi; done < <(find \"$source\" -type d -print0); "
      "if [ \"$missingFiles\" -eq 0 ] && [ \"$missingDirs\" -eq 0 ]; then echo 'NO_MISSING_FILES: all source files already exist in internal storage.'; exit 0; fi; "
      "available=$(df -Pk \"$target\" | awk 'NR==2 {print $4 * 1024}'); required=$((needed + 67108864)); "
      "if [ \"$available\" -lt \"$required\" ]; then "
      "echo \"Not enough internal storage: missing files need $needed bytes plus 64 MiB reserve; only $available bytes are free.\" >&2; exit 35; fi; "
      "cpError=/tmp/internal-storage-import-cp-errors.$$; "
      "if ! cp -a --update=none \"$source\"/. \"$target\"/ 2>\"$cpError\"; then cat \"$cpError\" >&2; rm -f \"$cpError\"; exit 36; fi; "
      "rm -f \"$cpError\"; "
      "while IFS= read -r -d '' rel; do chown 1023:1023 -- \"$target/$rel\"; done < \"$missingList\"; "
      "while IFS= read -r -d '' dir; do if [ \"$dir\" = \"$source\" ]; then dest=\"$target\"; else dest=\"$target/${dir#\"$source\"/}\"; fi; "
      "chown 1023:1023 -- \"$dest\"; done < <(find \"$source\" -type d -print0); "
      "chown 1023:1023 -- \"$target\"; "
      "sync; echo 'Internal storage import completed; existing files were preserved.'";
  setStatus("Copying missing files into the internal data filesystem via WSL...");
  QProcess wslProcess;
  wslProcess.start("wsl", {"-u", "root", "bash", "-s"});
  if (!wslProcess.waitForStarted(10000)) {
    *error = QString("Could not start WSL: %1").arg(wslProcess.errorString());
    return false;
  }
  const QByteArray scriptBytes = script.toUtf8();
  if (wslProcess.write(scriptBytes) != scriptBytes.size()) {
    wslProcess.kill();
    wslProcess.waitForFinished(5000);
    *error = "Could not send the internal storage import script to WSL.";
    return false;
  }
  wslProcess.closeWriteChannel();
  QElapsedTimer wslTimer;
  wslTimer.start();
  while (!wslProcess.waitForFinished(250)) {
    if (wslTimer.elapsed() > 900000) {
      wslProcess.kill();
      wslProcess.waitForFinished(5000);
      *error = "Timed out while WSL was copying files into internal storage.";
      return false;
    }
  }
  const qint64 wslElapsedMs = wslTimer.elapsed();
  if (wslProcess.exitStatus() != QProcess::NormalExit || wslProcess.exitCode() != 0) {
    *error = QString::fromUtf8(wslProcess.readAllStandardError()).trimmed();
    if (error->isEmpty()) *error = "WSL failed while importing files into internal storage.";
    return false;
  }
  const QByteArray wslOutput = wslProcess.readAllStandardOutput();
  if (wslOutput.contains("NO_MISSING_FILES")) {
    LOG_LAUNCHER_INFO("Internal storage import skipped: every source file and folder already exists in DCIM/Shared; WSL check took {} ms.",
                      wslElapsedMs);
    setStatus("No new files to import; existing Android files were kept");
    return true;
  }
  LOG_LAUNCHER_INFO("Internal import phase 'WSL copy and ownership' finished in {} ms.",
                    wslElapsedMs);

  setStatus("Merging the imported files into the selected persistent overlay...");
  phaseTimer.restart();
  const QStringList convertArgs = {"convert", "-p", "-f", "qcow2", "-O", "qcow2",
                                   "-B", overlayPath, "-F", "qcow2",
                                   flattened, delta};
  if (!runTool(qemuImg, convertArgs, 900000, nullptr, &toolError)) {
    *error = QString("Could not prepare the imported data for the selected overlay: %1")
                 .arg(toolError);
    return false;
  }
  LOG_LAUNCHER_INFO("Internal import phase 'prepare delta' finished in {} ms.",
                    phaseTimer.elapsed());
  phaseTimer.restart();
  if (!runTool(qemuImg, {"compare", "-f", "qcow2", flattened,
                          "-F", "qcow2", delta},
               300000, nullptr, &toolError)) {
    *error = QString("Imported overlay verification failed: %1").arg(toolError);
    return false;
  }
  LOG_LAUNCHER_INFO("Internal import phase 'verify delta' finished in {} ms.",
                    phaseTimer.elapsed());
  phaseTimer.restart();
  if (!runTool(qemuImg, {"commit", "-f", "qcow2", delta},
               900000, nullptr, &toolError)) {
    *error = QString("Could not commit imported files to the persistent overlay: %1")
                 .arg(toolError);
    return false;
  }
  LOG_LAUNCHER_INFO("Internal import phase 'commit delta' finished in {} ms.",
                    phaseTimer.elapsed());
  phaseTimer.restart();
  if (!runTool(qemuImg, {"compare", "-f", "qcow2", flattened,
                          "-F", "qcow2", overlayPath},
               300000, nullptr, &toolError)) {
    *error = QString("Persistent overlay did not match the imported image after commit: %1")
                 .arg(toolError);
    return false;
  }
  LOG_LAUNCHER_INFO("Internal import phase 'verify committed overlay' finished in {} ms.",
                    phaseTimer.elapsed());
  LOG_LAUNCHER_INFO("Internal storage import finished in {} ms.",
                    importTimer.elapsed());
  LOG_LAUNCHER_INFO("Imported Windows folder '{}' into internal DCIM/Shared on selected persistent overlay '{}'.",
                    sourceDirectory.toStdString(), overlayPath.toStdString());
  setStatus("Imported files into internal storage; existing files were kept");
  return true;
}
void MainWindow::onCancelSdPreparationClicked() {
  if (!m_sdImagePreparer) return;
  m_sdImagePreparer->cancel();
  if (m_cancelSdPreparationBtn) m_cancelSdPreparationBtn->setEnabled(false);
  if (m_nativeSdStatusLabel) m_nativeSdStatusLabel->setText("Cancelling SD preparation");
  m_statusLabel->setText("Status: Cancelling SD preparation");
}

void MainWindow::onSynchronizeSdClicked() {
  if (!m_nativeSdSyncPending) return;
  if (m_vmManager && m_vmManager->isVmRunning()) {
    QMessageBox::information(this, "Synchronize Native SD",
        "Stop Android before synchronization. The card is currently attached writable.");
    return;
  }
  QMessageBox::information(this, "Synchronization pending",
      "The existing SD image is preserved and will remain the card used at startup. "
      "Host changes have not been copied. Conflict-aware incremental synchronization "
      "is not implemented yet, so this action made no changes to the SD image.");
}

void MainWindow::onRecreateSdCardClicked() {
  if ((m_vmManager && m_vmManager->isVmRunning()) || m_sdImagePreparer) {
    QMessageBox::warning(this, "Recreate SD card",
        "Stop Android and finish SD preparation before recreating the card.");
    return;
  }
  const QString source = m_sharedFolderLineEdit
      ? m_sharedFolderLineEdit->text().trimmed() : QString();
  if (source.isEmpty()) {
    QMessageBox::warning(this, "Recreate SD card",
        "Choose the Windows source folder associated with this SD card first.");
    return;
  }
  const QString cache = m_sdStoragePathLineEdit
      ? m_sdStoragePathLineEdit->text().trimmed() : defaultSdStorageDirectory();
  const auto answer = QMessageBox::warning(
      this, "Delete and recreate SD card",
      "This permanently deletes the generated SD card image for the selected source folder. "
      "The next Android launch with Removable SD sharing enabled will create a fresh image "
      "and import the current source folder contents. Android-only files on that card will be lost.",
      QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
  if (answer != QMessageBox::Yes) return;
  QString error;
  if (!SdCardImagePreparer::deleteIndexedImage(cache, source, &error)) {
    QMessageBox::critical(this, "Could not recreate SD card", error);
    return;
  }
  if (m_vmManager) m_vmManager->setNativeSdImagePath({});
  if (m_nativeSdStatusLabel)
    m_nativeSdStatusLabel->setText("Card deleted; a fresh image will be created on next launch");
  QMessageBox::information(this, "SD card deleted",
      "The old card image and its source index were removed. Enable Removable SD sharing and launch Android to create and populate a new card image.");
}

void MainWindow::onVmStateChanged(bool running) {
  if (m_nativeSdSharingCheckBox) m_nativeSdSharingCheckBox->setEnabled(!running);
  updateSharedFolderControlsEnabled();
  if (!running && m_nativeSdSharingCheckBox &&
      m_nativeSdSharingCheckBox->isChecked() && m_sharedFolderLineEdit &&
      m_vmManager && !m_vmManager->nativeSdImagePath().isEmpty()) {
    QString syncError;
    const QString tools =
        core::RuntimeAssetManifest::runtimeDirectory() + "/runtime/mtools";
    if (!SdCardImagePreparer::syncDeletedFilesFromSdImage(
            m_sharedFolderLineEdit->text(),
            m_vmManager->nativeSdImagePath(), tools, &syncError)) {
      LOG_LAUNCHER_WARN("Shutdown SD sync-back failed: {}",
                        syncError.toStdString());
    }
  }
  if (!running && m_notificationBridge) {
    m_notificationBridge->stop();
  }
  if (!running && m_navPathRunner) {
    m_navPathRunner->stop();
  }
  if (running) {
    if (m_refreshLiveFuseBtn)
      m_refreshLiveFuseBtn->setEnabled(
          m_liveFuseSharingCheckBox && m_liveFuseSharingCheckBox->isChecked());
    if (m_trayStopVmAction) m_trayStopVmAction->setEnabled(true);
    if (m_photosMonitor && m_vmManager) {
      m_photosMonitor->start(m_vmManager->guestAdbSerial());
    }
    if (m_rebootVmBtn) m_rebootVmBtn->setEnabled(true);
    m_statusLabel->setText("Status: Virtual Machine Active");
    m_launchBtn->setText("Stop VM");
    m_launchBtn->setEnabled(true);
    if (m_dashLaunchBtn)
      m_dashLaunchBtn->setText("⏹ Stop Android VM");
    if (m_displayLaunchBtn) {
      m_displayLaunchBtn->setText("⏹ Stop VM");
      m_displayLaunchBtn->setObjectName("dangerActionButton");
    }
    if (m_aotBtn) {
      m_aotBtn->setEnabled(true);
      m_aotBtn->setText("Optimize Apps (AOT)");
    }
    m_removeBtn->setEnabled(false);
    if (m_wipeDataBtn)
      m_wipeDataBtn->setEnabled(false);
    m_infoBtn->setEnabled(false);
    m_romsTable->setEnabled(false);
    setHardwareControlsEnabled(false);
    m_sidebarList->setCurrentRow(1); // Auto-switch to live Display Viewport
  } else {
    if (m_refreshLiveFuseBtn) m_refreshLiveFuseBtn->setEnabled(false);
    if (m_liveFuseStatusLabel && m_liveFuseSharingCheckBox &&
        m_liveFuseSharingCheckBox->isChecked()) {
      m_liveFuseStatusLabel->setText("Will mount live at DCIM/Shared on next launch");
    }
    if (m_trayStopVmAction) m_trayStopVmAction->setEnabled(false);
    if (m_photosMonitor) {
      m_photosMonitor->stop();
    }
    if (m_rebootVmBtn) m_rebootVmBtn->setEnabled(false);
    m_statusLabel->setText("Status: Ready");
    m_launchBtn->setText("Launch");
    m_romsTable->setEnabled(true);
    setHardwareControlsEnabled(true);
    updateLaunchSummary();
    if (m_displayLaunchBtn) {
      m_displayLaunchBtn->setText("▶ Launch Android VM");
      m_displayLaunchBtn->setObjectName("primaryActionButton");
    }
    if (m_aotBtn) {
      m_aotBtn->setEnabled(false);
      m_aotBtn->setText("Optimize Apps (AOT)");
    }

    // Re-enable tabs
    for (int i = 0; i < m_sidebarList->count(); ++i) {
      m_sidebarList->item(i)->setFlags(m_sidebarList->item(i)->flags() |
                                       Qt::ItemIsEnabled);
    }

    // Show session stats overview
    QString statsSummary = QString::fromStdString(
        m_vmManager->getPipelineManager()->getSession().generateStats());
    m_bootStatsLabel->setText(statsSummary);

    loadRomsList();
    if (m_rebootRequested) {
      m_rebootRequested = false;
      const QString romName = m_activeRomName;
      const QString romDir = m_activeRomDir;
      if (!romName.isEmpty() && !romDir.isEmpty()) {
        m_statusLabel->setText("Status: Rebooting Android...");
        QTimer::singleShot(250, this, [this, romName, romDir]() {
          launchRomNow(romName, romDir, true);
        });
      } else {
        m_statusLabel->setText("Status: Reboot cancelled; no active ROM was recorded");
      }
    }
  }
  onLoggingSettingsChanged();
}

void MainWindow::updateSharedFolderControlsEnabled() {
  const bool enabled = (!m_vmManager || !m_vmManager->isVmRunning()) &&
      !m_sdImagePreparer;
  if (m_sharedFolderLineEdit) m_sharedFolderLineEdit->setEnabled(enabled);
  if (m_browseSharedBtn) m_browseSharedBtn->setEnabled(enabled);
  if (m_openSharedBtn)
    m_openSharedBtn->setEnabled(enabled && m_sharedFolderLineEdit &&
        QFileInfo(m_sharedFolderLineEdit->text().trimmed()).isDir());
  if (m_recreateSdCardBtn)
    m_recreateSdCardBtn->setEnabled(!m_sdImagePreparer &&
        (!m_vmManager || !m_vmManager->isVmRunning()));
}

void MainWindow::onBootStateChanged(BootState state) {
  switch (state) {
  case BootState::VM_STARTING:
    m_stateVmStarting->setText("✓ VM Started");
    m_stateVmStarting->setStyleSheet(
        "color: #60CDFF; font-weight: 600;");
    break;
  case BootState::KERNEL_LOADING:
    m_stateVmStarting->setText("✓ Kernel Loaded");
    m_stateVmStarting->setStyleSheet(
        "color: #6CCB5F; font-weight: 600;");
    break;
  case BootState::KERNEL_RUNNING:
    m_stateKernelRunning->setText("✓ Kernel Running");
    m_stateKernelRunning->setStyleSheet("color: #6CCB5F; font-weight: 600;");
    break;
  case BootState::USERSPACE_STARTING:
    m_stateUserspaceStarting->setText("✓ Userspace Starting");
    m_stateUserspaceStarting->setStyleSheet(
        "color: #6CCB5F; font-weight: 600;");
    break;
  case BootState::SYSTEM_SERVICES:
    m_stateSystemServices->setText("✓ System Services");
    m_stateSystemServices->setStyleSheet("color: #6CCB5F; font-weight: 600;");
    break;
  case BootState::BOOT_COMPLETE:
    m_stateBootComplete->setText("✓ Boot Completed");
    m_stateBootComplete->setStyleSheet("color: #6CCB5F; font-weight: 600;");
    break;
  case BootState::EMULATION_FAILED:
    m_statusLabel->setText("Status: Emulation Failed / Panicked");
    break;
  }
}

void MainWindow::onBootEventDispatched(const BootEvent &event) {
  QString timeStr = QString("[%1s] ").arg(event.elapsedSeconds, 0, 'f', 2);
  QString text = timeStr + QString::fromStdString(event.details);

  // Add confidence annotation
  text +=
      QString(" (Confidence: %1%)").arg(event.confidence * 100.0, 0, 'f', 0);

  auto *item = new QListWidgetItem(text, m_timelineListWidget);

  // Apply styling based on severity level
  switch (event.severity) {
  case EventSeverity::Info:
    item->setForeground(QBrush(QColor("#60CDFF")));
    break;
  case EventSeverity::Warning:
    item->setForeground(QBrush(QColor("#FCE100")));
    break;
  case EventSeverity::Error:
  case EventSeverity::Critical:
    item->setForeground(QBrush(QColor("#F1707A")));
    item->setFont(QFont("Segoe UI", -1, QFont::Bold));
    break;
  }

  m_timelineListWidget->addItem(item);
  m_timelineListWidget->scrollToBottom();

  // Trigger crash window automatically if critical panic event occurred
  if (event.type == BootEventType::KernelPanic) {
    m_logTabWidget->setCurrentIndex(2); // Focus Crash Tab

    std::string process = event.metadata.count("process")
                              ? event.metadata.at("process")
                              : "Unknown";
    std::string pid =
        event.metadata.count("pid") ? event.metadata.at("pid") : "Unknown";
    std::string cpu =
        event.metadata.count("cpu") ? event.metadata.at("cpu") : "Unknown";
    std::string cause = event.metadata.count("suggested_cause")
                            ? event.metadata.at("suggested_cause")
                            : "Unknown";
    std::string regs =
        event.metadata.count("registers") ? event.metadata.at("registers") : "";
    std::string trace = event.metadata.count("call_trace")
                            ? event.metadata.at("call_trace")
                            : "";

    QString crashReport =
        QString("==================================================\n"
                "   GUEST SYSTEM KERNEL PANIC ANALYZER\n"
                "==================================================\n"
                "Critical panic detected during OS boot pipeline execution!\n\n"
                "● Reason:             %1\n"
                "● Process Comm:       %2 (PID: %3)\n"
                "● Faulting CPU:       Core %4\n"
                "● Suggested Cause:    %5\n\n"
                "--------------------------------------------------\n"
                "REGISTERS DUMP:\n"
                "--------------------------------------------------\n%6\n\n"
                "--------------------------------------------------\n"
                "CALL STACK BACKTRACE:\n"
                "--------------------------------------------------\n%7")
            .arg(QString::fromStdString(event.details),
                 QString::fromStdString(process), QString::fromStdString(pid),
                 QString::fromStdString(cpu), QString::fromStdString(cause),
                 QString::fromStdString(regs), QString::fromStdString(trace));

    m_crashAnalyzerEdit->setPlainText(crashReport);

    // Mark the active check state as failed visually
    if (m_vmManager->getPipelineManager()->getContext().currentState <
        BootState::KERNEL_RUNNING) {
      m_stateKernelRunning->setText("✗ Kernel Panic");
      m_stateKernelRunning->setStyleSheet("color: #F1707A; font-weight: 600;");
    } else if (m_vmManager->getPipelineManager()->getContext().currentState <
               BootState::USERSPACE_STARTING) {
      m_stateUserspaceStarting->setText("✗ Boot Failed");
      m_stateUserspaceStarting->setStyleSheet(
          "color: #F1707A; font-weight: 600;");
    } else {
      m_stateSystemServices->setText("✗ Systems Crashed");
      m_stateSystemServices->setStyleSheet(
          "color: #F1707A; font-weight: 600;");
    }
  }

  // Refresh quick stats counts
  QString statsSummary = QString::fromStdString(
      m_vmManager->getPipelineManager()->getSession().generateStats());
  m_bootStatsLabel->setText(statsSummary);
}

void MainWindow::onRemoveClicked() {
  int row = m_romsTable->currentRow();
  if (row < 0) {
    QMessageBox::warning(this, "No Selection",
                         "Please select a ROM from the table to remove.");
    return;
  }

  std::string name = m_romsTable->item(row, 0)->text().toStdString();

  QMessageBox::StandardButton reply = QMessageBox::question(
      this, "Uninstall ROM",
      QString("Are you sure you want to uninstall '%1'?\nThis will permanently "
              "delete all extracted image files for this ROM.")
          .arg(QString::fromStdString(name)),
      QMessageBox::Yes | QMessageBox::No);

  if (reply == QMessageBox::Yes) {
    std::string error;
    m_statusLabel->setText("Status: Removing files...");
    if (m_romManager->uninstallRom(name, error)) {
      QMessageBox::information(this, "Uninstalled",
                               QString("ROM '%1' has been uninstalled.")
                                   .arg(QString::fromStdString(name)));
      m_statusLabel->setText("Status: Ready");
      loadRomsList();
    } else {
      QMessageBox::critical(this, "Error",
                            QString("Failed to uninstall ROM:\n\n%1")
                                .arg(QString::fromStdString(error)));
      m_statusLabel->setText("Status: Error removing files");
    }
  }
}

void MainWindow::onRefreshClicked() {
  loadRomsList();
  m_statusLabel->setText("Status: Refreshed");
}

void MainWindow::onRomInfoClicked() {
  int row = m_romsTable->currentRow();
  if (row < 0) {
    QMessageBox::warning(
        this, "No Selection",
        "Please select a ROM from the table to inspect details.");
    return;
  }

  std::string name = m_romsTable->item(row, 0)->text().toStdString();
  auto roms = m_romManager->getInstalledRoms();

  auto it =
      std::find_if(roms.begin(), roms.end(),
                   [&name](const RomMetadata &m) { return m.name == name; });

  if (it != roms.end()) {
    const auto &meta = *it;

    // Generate a fresh Boot validation report on-the-fly to show check results
    QString romDir = core::RuntimeAssetManifest::runtimeDirectory() + "/roms/" +
                     QString::fromStdString(meta.name);
    auto report =
        BootManager::validateAndPrepareBoot(meta.name, romDir.toStdString());

    QString warningsStr = "None";
    if (!report.warnings.empty()) {
      warningsStr = "";
      for (const auto &w : report.warnings) {
        warningsStr += "  ⚠️ " + QString::fromStdString(w) + "\n";
      }
    }

    QString errorsStr = "None";
    if (!report.errors.empty()) {
      errorsStr = "";
      for (const auto &e : report.errors) {
        errorsStr += "  ❌ " + QString::fromStdString(e) + "\n";
      }
    }

    QString recsStr = "None";
    if (!report.recommendations.empty()) {
      recsStr = "";
      for (const auto &r : report.recommendations) {
        recsStr += "  💡 " + QString::fromStdString(r) + "\n";
      }
    }

    QString imagesListStr = "None";
    if (!meta.images.empty()) {
      imagesListStr = "";
      for (const auto &img : meta.images) {
        imagesListStr += "  - " + QString::fromStdString(img) + "\n";
      }
    }

    QString info =
        QString("Detailed ROM Information (Parsed & Verified):\n\n"
                "ROM Name: %1\n"
                "Device Model: %2\n"
                "Codename / Board: %3\n"
                "OS / Android version: %4\n"
                "Architecture: %5\n"
                "Kernel Release: %6\n"
                "Partition Layout: %7\n"
                "Verified Boot (AVB): %8\n\n"
                "--------------------------------------------------\n"
                "Boot validation checklist:\n"
                "Status: %9\n"
                "Virtual Machine Profile: %10\n\n"
                "Errors:\n%11\n"
                "Warnings:\n%12\n"
                "Recommendations:\n%13\n"
                "--------------------------------------------------\n"
                "Extracted partition image files:\n%14")
            .arg(QString::fromStdString(meta.name),
                 QString::fromStdString(meta.device),
                 QString::fromStdString(meta.codename),
                 QString::fromStdString(meta.androidVersion),
                 QString::fromStdString(meta.architecture),
                 QString::fromStdString(meta.kernel),
                 QString::fromStdString(meta.partitionLayout),
                 QString::fromStdString(meta.avbStatus),
                 QString::fromStdString(report.status),
                 QString::fromStdString(report.vmProfile), errorsStr,
                 warningsStr, recsStr, imagesListStr);

    QMessageBox::information(this, "Detailed ROM Verification Report", info);
  }
}

void MainWindow::setupSettingsPage() {
  auto *page = new QWidget(this);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(20, 20, 20, 20);
  layout->setSpacing(15);

  auto *titleLabel = new QLabel("System Settings", this);
  QFont titleFont = titleLabel->font();
  titleFont.setPointSize(16);
  titleFont.setBold(true);
  titleLabel->setFont(titleFont);
  layout->addWidget(titleLabel);

  auto *formLayout = new QFormLayout();
  formLayout->setSpacing(10);

  // QEMU binary path picker
  auto *qemuLayout = new QHBoxLayout();
  m_qemuPathLineEdit = new QLineEdit(this);
  m_qemuPathLineEdit->setText(
      QString::fromStdString(core::ConfigManager::getQemuPath()));
  m_qemuPathLineEdit->setPlaceholderText(
      "Detecting in system PATH / standard folders...");

  // Auto save on text changed
  connect(m_qemuPathLineEdit, &QLineEdit::textChanged, this,
          [](const QString &text) {
            core::ConfigManager::setQemuPath(text.toStdString());
          });

  m_browseQemuBtn = new QPushButton("Browse...", this);
  connect(m_browseQemuBtn, &QPushButton::clicked, this,
          &MainWindow::onBrowseQemuClicked);
  qemuLayout->addWidget(m_qemuPathLineEdit);
  qemuLayout->addWidget(m_browseQemuBtn);

  formLayout->addRow("Custom QEMU Path:", qemuLayout);

  // Offline native SD folder source (Windows -> FAT16 removable card).
  QSettings settings(launcherSettingsOrganization(), "Launcher");
  m_liveFuseSharingCheckBox = new QCheckBox(
      "Live mount Windows folder to DCIM/Shared (zero-copy, read/write)", this);
  m_liveFuseSharingCheckBox->setToolTip(
      "Streams files directly from your Windows folder over TAP/SLIRP with 0 bytes copied to persistantStorage.qcow2.\n"
      "Deletes inside Android (including Google Photos Free up space) delete the Windows file directly.\n"
      "Files previously imported into internal DCIM/Shared are temporarily hidden while mounted, not deleted.");
  const bool liveFuseEnabled =
      settings.value("liveFuseSharingEnabled", false).toBool();
  m_liveFuseSharingCheckBox->setChecked(liveFuseEnabled);
  m_vmManager->setLiveFuseSharingEnabled(liveFuseEnabled);
  connect(m_liveFuseSharingCheckBox, &QCheckBox::toggled, this,
          [this](bool enabled) {
            QSettings s(launcherSettingsOrganization(), "Launcher");
            s.setValue("liveFuseSharingEnabled", enabled);
            if (m_vmManager) m_vmManager->setLiveFuseSharingEnabled(enabled);
            if (m_liveFuseStatusLabel) {
              m_liveFuseStatusLabel->setText(enabled
                  ? (m_vmManager && m_vmManager->isVmRunning()
                         ? "Applies on next VM launch"
                         : "Will mount live at DCIM/Shared on next launch")
                  : "Live mount disabled");
            }
            if (m_refreshLiveFuseBtn) {
              m_refreshLiveFuseBtn->setEnabled(
                  enabled && m_vmManager && m_vmManager->isVmRunning());
            }
            updateSharedFolderControlsEnabled();
          });
  formLayout->addRow("Live Folder Mount:", m_liveFuseSharingCheckBox);

  auto *liveFuseStatusLayout = new QHBoxLayout();
  m_liveFuseStatusLabel = new QLabel(
      liveFuseEnabled ? "Will mount live at DCIM/Shared on next launch"
                      : "Live mount disabled",
      this);
  m_liveFuseStatusLabel->setWordWrap(true);
  m_refreshLiveFuseBtn = new QPushButton("Mount / Refresh", this);
  m_refreshLiveFuseBtn->setEnabled(false);
  m_refreshLiveFuseBtn->setToolTip(
      "Mount or refresh the Windows folder at DCIM/Shared and trigger MediaStore scan.");
  connect(m_refreshLiveFuseBtn, &QPushButton::clicked, this, [this]() {
    if (m_vmManager && m_vmManager->isVmRunning()) {
      m_vmManager->triggerLiveFuseMount();
    }
  });
  liveFuseStatusLayout->addWidget(m_liveFuseStatusLabel, 1);
  liveFuseStatusLayout->addWidget(m_refreshLiveFuseBtn);
  formLayout->addRow("Live mount status:", liveFuseStatusLayout);

  m_autoLaunchPhotosCheckBox = new QCheckBox(
      "Auto-launch Google Photos after boot", this);
  m_autoLaunchPhotosCheckBox->setToolTip(
      "Automatically opens Google Photos once Android finishes booting and ADB is ready (after DCIM/Shared mounts if enabled).");
  const bool autoLaunchPhotos =
      settings.value("autoLaunchPhotosEnabled", false).toBool();
  m_autoLaunchPhotosCheckBox->setChecked(autoLaunchPhotos);
  m_vmManager->setAutoLaunchPhotosEnabled(autoLaunchPhotos);
  connect(m_autoLaunchPhotosCheckBox, &QCheckBox::toggled, this,
          [this](bool enabled) {
            QSettings s(launcherSettingsOrganization(), "Launcher");
            s.setValue("autoLaunchPhotosEnabled", enabled);
            if (m_vmManager) m_vmManager->setAutoLaunchPhotosEnabled(enabled);
          });
  formLayout->addRow("Google Photos:", m_autoLaunchPhotosCheckBox);

  m_lowResourceTrayCheckBox = new QCheckBox(
      "Low-resource mode when minimized to tray (keep uploads running)", this);
  m_lowResourceTrayCheckBox->setToolTip(
      "When minimized to tray: pauses VNC frame polling, lowers QEMU priority to Below Normal, and caps host CPU usage. Automatically restored when reopened.");
  const bool lowResTray =
      settings.value("lowResourceTrayEnabled", true).toBool();
  m_lowResourceTrayCheckBox->setChecked(lowResTray);
  connect(m_lowResourceTrayCheckBox, &QCheckBox::toggled, this,
          [this](bool enabled) {
            QSettings s(launcherSettingsOrganization(), "Launcher");
            s.setValue("lowResourceTrayEnabled", enabled);
            if (!enabled && m_vmManager && m_vmManager->isLowResourceTrayMode()) {
              m_vmManager->setLowResourceTrayMode(false);
            }
          });
  formLayout->addRow("Tray Power Saving:", m_lowResourceTrayCheckBox);

  m_windowsNotifBridgeCheckBox = new QCheckBox(
      "Link Android notifications to Windows tray toasts (event-driven, zero polling)", this);
  m_windowsNotifBridgeCheckBox->setChecked(
      settings.value("windowsNotificationBridgeEnabled", true).toBool());
  connect(m_windowsNotifBridgeCheckBox, &QCheckBox::toggled, this,
          [this](bool enabled) {
            QSettings s(launcherSettingsOrganization(), "Launcher");
            s.setValue("windowsNotificationBridgeEnabled", enabled);
            if (m_notificationBridge) {
              m_notificationBridge->setEnabled(enabled);
              if (enabled && m_vmManager && m_vmManager->isVmRunning()) {
                m_notificationBridge->deployAndStartGuestAgent(m_vmManager->guestAdbSerial());
                m_notificationBridge->start(QStringLiteral("127.0.0.1"), 7779);
              }
            }
          });
  formLayout->addRow("Windows Notifications:", m_windowsNotifBridgeCheckBox);

  auto *navPathsSettingsBtn = new QPushButton("Configure Headless Navigation Paths...", this);
  connect(navPathsSettingsBtn, &QPushButton::clicked, this,
          &MainWindow::openNavigationPathsDialog);
  formLayout->addRow("Headless Automation:", navPathsSettingsBtn);

  m_nativeSdSharingCheckBox = new QCheckBox(
      "Share folder on an offline, read-only 32 GiB FAT32 SD card", this);
  m_syncToInternalStorageCheckBox = new QCheckBox(
      "Sync shared folder to internal storage (DCIM/Shared) via WSL before launch",
      this);
  m_syncToInternalStorageCheckBox->setChecked(
      settings.value("syncToInternalStorageEnabled", false).toBool());
  connect(m_syncToInternalStorageCheckBox, &QCheckBox::toggled, this,
          [](bool enabled) {
            QSettings s(launcherSettingsOrganization(), "Launcher");
            s.setValue("syncToInternalStorageEnabled", enabled);
          });
  formLayout->addRow("Internal Storage Sync:", m_syncToInternalStorageCheckBox);
  const QString sdEnabledOverride =
      qEnvironmentVariable("CUSTOM_ANDROID_NATIVE_SD_ENABLED").trimmed();
  const bool nativeSdEnabled =
      sdEnabledOverride.isEmpty()
          ? settings.value("nativeSdSharingEnabled", false).toBool()
          : (sdEnabledOverride == "1" ||
             sdEnabledOverride.compare("true", Qt::CaseInsensitive) == 0);
  m_nativeSdSharingCheckBox->setChecked(nativeSdEnabled);
  m_vmManager->setNativeSdSharingEnabled(nativeSdEnabled);
  connect(m_nativeSdSharingCheckBox, &QCheckBox::toggled, this,
          [this](bool enabled) {
            QSettings s(launcherSettingsOrganization(), "Launcher");
            s.setValue("nativeSdSharingEnabled", enabled);
            if (m_vmManager) m_vmManager->setNativeSdSharingEnabled(enabled);
            updateSharedFolderControlsEnabled();
            if (m_nativeSdStatusLabel) {
              m_nativeSdStatusLabel->setText(enabled
                  ? (m_sharedFolderLineEdit && !m_sharedFolderLineEdit->text().trimmed().isEmpty()
                         ? "SD card will be prepared before the next start"
                         : "Choose a folder to enable SD sharing")
                  : "SD card disabled");
            }
            updateSdStorageMetrics();
          });
  connect(m_syncToInternalStorageCheckBox, &QCheckBox::toggled, this,
          [this](bool) { updateSharedFolderControlsEnabled(); });
  formLayout->addRow("Removable SD sharing:", m_nativeSdSharingCheckBox);

  m_storageModeCombo = new QComboBox(this);
  m_storageModeCombo->addItem(
      "Normal Android storage (persistantStorage.qcow2)", "normal");
  m_storageModeCombo->addItem(
      "Development/test storage (disposable session)", "development");
  QString savedStorageMode =
      qEnvironmentVariable("CUSTOM_ANDROID_STORAGE_MODE").trimmed();
  if (savedStorageMode.isEmpty())
    savedStorageMode = settings.value("androidStorageMode", "normal").toString();
  if (savedStorageMode == "persistent")
    savedStorageMode = "normal";
  if (savedStorageMode != "normal" && savedStorageMode != "development")
    savedStorageMode = "normal";
  settings.setValue("androidStorageMode", savedStorageMode);
  const std::string selectedMainStorage =
      core::ConfigManager::getSelectedMainStorageOverlay();
  m_mainStoragePathLabel = new QLabel(
      selectedMainStorage.empty()
          ? AndroidStorageManager::configuredMainOverlayPath()
          : QString::fromStdString(selectedMainStorage),
      this);
  m_mainStoragePathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  formLayout->addRow("Normal Android storage image:", m_mainStoragePathLabel);
  const int storageModeIndex = m_storageModeCombo->findData(savedStorageMode);
  m_storageModeCombo->setCurrentIndex(storageModeIndex >= 0 ? storageModeIndex : 0);
  if (m_vmManager) {
    m_vmManager->setDisposableDevelopmentStorage(
        m_storageModeCombo->currentData().toString() == "development");
  }
  connect(m_storageModeCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [this](int index) {
            const QString mode = m_storageModeCombo->itemData(index).toString();
            QSettings s(launcherSettingsOrganization(), "Launcher");
            s.setValue("androidStorageMode", mode);
            if (m_vmManager)
              m_vmManager->setDisposableDevelopmentStorage(mode == "development");
            setHardwareControlsEnabled(!m_vmManager->isVmRunning());
            updateLaunchSummary();
          });
  const bool developmentStorageSelected =
      m_storageModeCombo->currentData().toString() == "development";
  if (m_dashSnapshotCombo)
    m_dashSnapshotCombo->setEnabled(developmentStorageSelected);
  if (m_settingsSnapshotCombo)
    m_settingsSnapshotCombo->setEnabled(developmentStorageSelected);
  formLayout->addRow("Android storage mode:", m_storageModeCombo);

  auto *sharedLayout = new QHBoxLayout();
  m_sharedFolderLineEdit = new QLineEdit(this);
  QString savedShared =
      qEnvironmentVariable("CUSTOM_ANDROID_NATIVE_SD_SOURCE").trimmed();
  if (savedShared.isEmpty())
    savedShared = settings.value("sharedFolderPath", "").toString();
  m_sharedFolderLineEdit->setText(savedShared);
  m_sharedFolderLineEdit->setPlaceholderText(
      "Choose a Windows folder; files are imported while Android is off");
  if (m_vmManager && !savedShared.isEmpty()) {
    m_vmManager->setSharedFolderPath(savedShared);
  }
  connect(m_sharedFolderLineEdit, &QLineEdit::textChanged, this,
          [this](const QString &text) {
            QSettings s(launcherSettingsOrganization(), "Launcher");
            s.setValue("sharedFolderPath", text.trimmed());
            if (m_vmManager) {
              m_vmManager->setSharedFolderPath(text.trimmed());
            }
            if (m_openSharedBtn)
              m_openSharedBtn->setEnabled(QFileInfo(text.trimmed()).isDir() &&
                  (!m_vmManager || !m_vmManager->isVmRunning()) &&
                  ((m_nativeSdSharingCheckBox && m_nativeSdSharingCheckBox->isChecked()) ||
                   (m_syncToInternalStorageCheckBox && m_syncToInternalStorageCheckBox->isChecked()) ||
                   (m_liveFuseSharingCheckBox && m_liveFuseSharingCheckBox->isChecked())));
            if (m_nativeSdStatusLabel && m_nativeSdSharingCheckBox &&
                m_nativeSdSharingCheckBox->isChecked()) {
              m_nativeSdStatusLabel->setText(text.trimmed().isEmpty()
                  ? "Choose a folder to enable SD sharing"
                  : "SD card will be prepared before the next start");
            }
            updateSharedFolderControlsEnabled();
          });
  m_browseSharedBtn = new QPushButton("Browse...", this);
  connect(m_browseSharedBtn, &QPushButton::clicked, this,
          &MainWindow::onBrowseSharedFolderClicked);
  m_openSharedBtn = new QPushButton("Open", this);
  connect(m_openSharedBtn, &QPushButton::clicked, this,
          &MainWindow::onOpenSharedFolderClicked);
  sharedLayout->addWidget(m_sharedFolderLineEdit);
  sharedLayout->addWidget(m_browseSharedBtn);
  sharedLayout->addWidget(m_openSharedBtn);
  formLayout->addRow("Windows source folder:", sharedLayout);

  auto *sdLocationLayout = new QHBoxLayout();
  m_sdStoragePathLineEdit = new QLineEdit(this);
  QString savedSdLocation =
      qEnvironmentVariable("CUSTOM_ANDROID_NATIVE_SD_CACHE").trimmed();
  if (savedSdLocation.isEmpty())
    savedSdLocation = settings.value(
        "nativeSdStorageDirectory", defaultSdStorageDirectory()).toString();
  m_sdStoragePathLineEdit->setText(savedSdLocation);
  m_sdStoragePathLineEdit->setReadOnly(true);
  m_browseSdStorageBtn = new QPushButton("Browse...", this);
  connect(m_browseSdStorageBtn, &QPushButton::clicked, this,
          &MainWindow::onBrowseSdStorageClicked);
  m_changeSdStorageBtn = new QPushButton("Change location", this);
  connect(m_changeSdStorageBtn, &QPushButton::clicked, this,
          &MainWindow::onChangeSdStorageLocationClicked);
  m_moveSdStorageBtn = new QPushButton("Move existing SD card", this);
  m_moveSdStorageBtn->setEnabled(false);
  m_moveSdStorageBtn->setToolTip(
      "Image migration is gated until writable SD persistence is validated.");
  sdLocationLayout->addWidget(m_sdStoragePathLineEdit, 1);
  sdLocationLayout->addWidget(m_browseSdStorageBtn);
  sdLocationLayout->addWidget(m_changeSdStorageBtn);
  sdLocationLayout->addWidget(m_moveSdStorageBtn);
  formLayout->addRow("SD Card Storage Location:", sdLocationLayout);
  m_sdStorageMetricsLabel = new QLabel(this);
  m_sdStorageMetricsLabel->setWordWrap(true);
  formLayout->addRow("SD storage:", m_sdStorageMetricsLabel);
  updateSdStorageMetrics();

  auto *sdStatusLayout = new QHBoxLayout();
  m_nativeSdStatusLabel = new QLabel(this);
  m_nativeSdStatusLabel->setText(!nativeSdEnabled
      ? "SD card disabled"
      : (savedShared.isEmpty() ? "Choose a folder to enable SD sharing"
                               : "SD card will be prepared before the next start"));
  m_nativeSdProgressBar = new QProgressBar(this);
  m_nativeSdProgressBar->setRange(0, 100);
  m_nativeSdProgressBar->setValue(0);
  m_nativeSdProgressBar->setVisible(false);
  m_cancelSdPreparationBtn = new QPushButton("Cancel", this);
  m_cancelSdPreparationBtn->setEnabled(false);
  connect(m_cancelSdPreparationBtn, &QPushButton::clicked, this,
          &MainWindow::onCancelSdPreparationClicked);
  m_syncSdBtn = new QPushButton("Synchronize...", this);
  m_syncSdBtn->setEnabled(false);
  m_syncSdBtn->setToolTip(
      "Review pending host changes. Conflict-safe copy is not available yet.");
  connect(m_syncSdBtn, &QPushButton::clicked, this,
          &MainWindow::onSynchronizeSdClicked);
  sdStatusLayout->addWidget(m_nativeSdStatusLabel, 1);
  sdStatusLayout->addWidget(m_nativeSdProgressBar, 2);
  sdStatusLayout->addWidget(m_syncSdBtn);
  sdStatusLayout->addWidget(m_cancelSdPreparationBtn);
  formLayout->addRow("SD image status:", sdStatusLayout);
  m_recreateSdCardBtn = new QPushButton("Delete and recreate card", this);
  m_recreateSdCardBtn->setToolTip("Deletes this source folder's generated SD card image. A fresh image is created the next time Android starts with SD sharing enabled.");
  connect(m_recreateSdCardBtn, &QPushButton::clicked, this,
          &MainWindow::onRecreateSdCardClicked);
  formLayout->addRow("SD card recovery:", m_recreateSdCardBtn);
  updateSharedFolderControlsEnabled();

  QString romsDir = core::RuntimeAssetManifest::runtimeDirectory() + "/roms";
  formLayout->addRow("ROMs Storage Path:", new QLabel(romsDir, this));
  m_settingsRamCombo = new QComboBox(this);
  m_settingsRamCombo->addItem("1024 MB (1 GB)", 1024);
  m_settingsRamCombo->addItem("2048 MB (2 GB)", 2048);
  m_settingsRamCombo->addItem("3072 MB (3 GB)", 3072);
  m_settingsRamCombo->addItem("4096 MB (4 GB)", 4096);
  m_settingsRamCombo->setToolTip(
      "Guest RAM is applied on the next VM launch; it cannot be changed while Android is running.");
  connect(m_settingsRamCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onMemoryChanged);
  formLayout->addRow("RAM Allocation:", m_settingsRamCombo);

  m_settingsNetworkCombo = new QComboBox(this);
  m_settingsNetworkCombo->addItem("User mode (current)", "user");
  m_settingsNetworkCombo->addItem("TAP (experimental)", "tap");
  m_settingsNetworkCombo->setToolTip(
      "Android Internet uses the selected Windows TAP adapter. The separate user-mode NIC is restricted to input/ADB port forwards so Android does not select it for Internet. Configure Windows Internet Connection Sharing or a bridge for TAP. Applied on next VM launch.");
  connect(m_settingsNetworkCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onNetworkBackendChanged);
  formLayout->addRow("Network Backend:", m_settingsNetworkCombo);

  m_tapAdapterNameEdit = new QLineEdit(this);
  m_tapAdapterNameEdit->setPlaceholderText("OpenVPN TAP-Windows6");
  m_tapAdapterNameEdit->setToolTip(
      "Windows TAP adapter name, as shown by Get-NetAdapter. Configure Internet Connection Sharing or a network bridge before selecting TAP.");
  connect(m_tapAdapterNameEdit, &QLineEdit::editingFinished, this,
          &MainWindow::onTapAdapterNameChanged);
  formLayout->addRow("TAP Adapter Name:", m_tapAdapterNameEdit);

  m_rebootVmBtn = new QPushButton("Reboot Android VM", this);
  m_rebootVmBtn->setEnabled(false);
  connect(m_rebootVmBtn, &QPushButton::clicked, this,
          &MainWindow::onRebootVmClicked);
  formLayout->addRow("VM Control:", m_rebootVmBtn);
  formLayout->addRow("Emulation Target:",
                     new QLabel("ARM64 (aarch64 / Cortex-A55)", this));

  m_settingsGraphicsCombo = new QComboBox(this);
  populateGraphicsCombo(m_settingsGraphicsCombo);
  connect(m_settingsGraphicsCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onGraphicsModeChanged);
  formLayout->addRow("Switchable Graphics:", m_settingsGraphicsCombo);

  m_settingsCoresCombo = new QComboBox(this);
  populateCoresCombo(m_settingsCoresCombo);
  connect(m_settingsCoresCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onCpuCoresChanged);
  formLayout->addRow("Virtual CPU Cores:", m_settingsCoresCombo);

  m_settingsResolutionCombo = new QComboBox(this);
  populateResolutionCombo(m_settingsResolutionCombo);
  m_settingsResolutionCombo->setToolTip(
      "Guest VirtIO-GPU resolution; DisplayViewport smoothly upscales smaller modes to fill the window.");
  connect(m_settingsResolutionCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onDisplayResolutionChanged);
  formLayout->addRow("Resolution (Upscaled):", m_settingsResolutionCombo);

  m_disableAnimationsCheckBox = new QCheckBox(
      "Disable Android animations (faster UI transitions)", this);
  connect(m_disableAnimationsCheckBox, &QCheckBox::toggled, this,
          &MainWindow::onDisableAnimationsToggled);
  formLayout->addRow("UI Animations:", m_disableAnimationsCheckBox);

  m_settingsSnapshotCombo = new QComboBox(this);
  connect(m_settingsSnapshotCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onSnapshotChanged);
  formLayout->addRow("Snapshot Target:", m_settingsSnapshotCombo);

  m_mttcgCheckBox = new QCheckBox(
      "Enable Multi-Threaded TCG (-accel tcg,thread=multi)", this);
  connect(m_mttcgCheckBox, &QCheckBox::toggled, this,
          &MainWindow::onMttcgToggled);
  formLayout->addRow("CPU Threading:", m_mttcgCheckBox);

  m_settingsBootStrategyLabel = new QLabel("", this);
  m_settingsBootStrategyLabel->setWordWrap(true);
  formLayout->addRow("Resolved Boot Strategy:", m_settingsBootStrategyLabel);

  layout->addLayout(formLayout);

  const core::LoggingSettings savedLogging =
      core::ConfigManager::getLoggingSettings();
  auto *loggingGroup = new QGroupBox("Logging Settings", page);
  auto *loggingForm = new QFormLayout(loggingGroup);
  loggingForm->setSpacing(8);

  m_loggingModeCombo = new QComboBox(loggingGroup);
  m_loggingModeCombo->addItem("Normal (recommended)", "normal");
  m_loggingModeCombo->addItem("Diagnostic", "diagnostic");
  m_loggingModeCombo->setCurrentIndex(
      m_loggingModeCombo->findData(QString::fromStdString(savedLogging.mode)));
  loggingForm->addRow("QEMU logging:", m_loggingModeCombo);

  auto makeLogLevelCombo = [loggingGroup](int initialValue) {
    auto *combo = new QComboBox(loggingGroup);
    combo->addItem("Off", 0);
    combo->addItem("Errors and warnings", 1);
    combo->addItem("Verbose", 2);
    combo->setCurrentIndex(combo->findData(initialValue));
    return combo;
  };
  m_sdhciLogLevelCombo = makeLogLevelCombo(savedLogging.sdhciLogLevel);
  m_dispccLogLevelCombo = makeLogLevelCombo(savedLogging.dispccLogLevel);
  m_gicLogLevelCombo = makeLogLevelCombo(savedLogging.gicLogLevel);
  m_ufsLogLevelCombo = makeLogLevelCombo(savedLogging.ufsLogLevel);
  loggingForm->addRow("SD card controller:", m_sdhciLogLevelCombo);
  loggingForm->addRow("Display controller:", m_dispccLogLevelCombo);
  loggingForm->addRow("Interrupt controller:", m_gicLogLevelCombo);
  loggingForm->addRow("UFS storage controller:", m_ufsLogLevelCombo);

  m_pl011CaptureCheckBox = new QCheckBox(
      "Capture PL011 serial output to a file", loggingGroup);
  m_pl011CaptureCheckBox->setChecked(savedLogging.pl011CaptureEnabled);
  loggingForm->addRow("Serial capture:", m_pl011CaptureCheckBox);
  auto *capturePathLayout = new QHBoxLayout();
  m_pl011CapturePathEdit = new QLineEdit(
      QString::fromStdString(savedLogging.pl011CapturePath), loggingGroup);
  capturePathLayout->addWidget(m_pl011CapturePathEdit, 1);
  m_browsePl011CaptureBtn = new QPushButton("Browse…", loggingGroup);
  connect(m_browsePl011CaptureBtn, &QPushButton::clicked, this,
          &MainWindow::onBrowsePl011CaptureClicked);
  capturePathLayout->addWidget(m_browsePl011CaptureBtn);
  loggingForm->addRow("Capture file:", capturePathLayout);

  auto *loggingHint = new QLabel(
      "Logging changes apply the next time the VM starts.", loggingGroup);
  loggingHint->setWordWrap(true);
  loggingForm->addRow(loggingHint);
  layout->addWidget(loggingGroup);

  connect(m_loggingModeCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onLoggingSettingsChanged);
  for (QComboBox *levelCombo : {m_sdhciLogLevelCombo, m_dispccLogLevelCombo,
                                m_gicLogLevelCombo, m_ufsLogLevelCombo}) {
    connect(levelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onLoggingSettingsChanged);
  }
  connect(m_pl011CaptureCheckBox, &QCheckBox::toggled, this,
          &MainWindow::onLoggingSettingsChanged);
  connect(m_pl011CapturePathEdit, &QLineEdit::textChanged, this,
          &MainWindow::onLoggingSettingsChanged);
  onLoggingSettingsChanged();

  layout->addStretch();

  auto *settingsScrollArea = new QScrollArea(this);
  settingsScrollArea->setWidgetResizable(true);
  settingsScrollArea->setFrameShape(QFrame::NoFrame);
  settingsScrollArea->setWidget(page);
  m_stackedWidget->addWidget(settingsScrollArea);
}

void MainWindow::onGraphicsModeChanged(int index) {
  auto *senderCombo = qobject_cast<QComboBox *>(sender());
  if (!senderCombo || index < 0)
    return;
  std::string mode = senderCombo->itemData(index).toString().toStdString();
  core::ConfigManager::setGraphicsMode(mode);
  LOG_LAUNCHER_INFO("Graphics mode switched to: {}", mode);
  syncHardwareControlsFromConfig();
}

void MainWindow::onCpuCoresChanged(int index) {
  auto *senderCombo = qobject_cast<QComboBox *>(sender());
  if (!senderCombo || index < 0)
    return;
  int cores = senderCombo->itemData(index).toInt();
  core::ConfigManager::setCpuCores(cores);
  LOG_LAUNCHER_INFO("Virtual CPU core count switched to: {}", cores);
  syncHardwareControlsFromConfig();
}

void MainWindow::onDisplayResolutionChanged(int index) {
  if (!m_settingsResolutionCombo || index < 0)
    return;
  const std::string res =
      m_settingsResolutionCombo->itemData(index).toString().toStdString();
  core::ConfigManager::setDisplayResolution(res);
  LOG_LAUNCHER_INFO("Display resolution switched to: {}", res);
  updateLaunchSummary();
}

void MainWindow::onDisableAnimationsToggled(bool checked) {
  core::ConfigManager::setDisableAnimations(checked);
  LOG_LAUNCHER_INFO("Disable Android animations set to: {}", checked);
}

void MainWindow::onMttcgToggled(bool checked) {
  core::ConfigManager::setMttcgEnabled(checked);
  LOG_LAUNCHER_INFO("Multi-Threaded TCG set to: {}", checked);
  updateLaunchSummary();
}

void MainWindow::onNetworkBackendChanged(int index) {
  if (!m_settingsNetworkCombo || index < 0) return;
  const std::string backend =
      m_settingsNetworkCombo->itemData(index).toString().toStdString();
  core::ConfigManager::setNetworkBackend(backend);
  LOG_LAUNCHER_INFO("VM network backend set to: {}", backend);
  updateLaunchSummary();
}

void MainWindow::onTapAdapterNameChanged() {
  if (!m_tapAdapterNameEdit) return;
  const std::string name = m_tapAdapterNameEdit->text().trimmed().toStdString();
  core::ConfigManager::setTapAdapterName(name);
  m_tapAdapterNameEdit->setText(
      QString::fromStdString(core::ConfigManager::getTapAdapterName()));
  LOG_LAUNCHER_INFO("TAP adapter name set to: {}", name);
}

void MainWindow::onMemoryChanged(int index) {
  if (!m_settingsRamCombo || index < 0) return;
  const int memoryMb = m_settingsRamCombo->itemData(index).toInt();
  core::ConfigManager::setMemoryMb(memoryMb);
  LOG_LAUNCHER_INFO("VM memory allocation set to {} MiB", memoryMb);
  updateLaunchSummary();
}

void MainWindow::onRebootVmClicked() {
  if (!m_vmManager || !m_vmManager->isVmRunning() || m_rebootRequested ||
      m_activeRomName.isEmpty() || m_activeRomDir.isEmpty()) {
    return;
  }
  const auto answer = QMessageBox::question(
      this, "Reboot Android VM",
      "Android will shut down cleanly and then start again with the current settings. Continue?",
      QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
  if (answer != QMessageBox::Yes) return;

  m_rebootRequested = true;
  m_rebootVmBtn->setEnabled(false);
  m_statusLabel->setText("Status: Shutting down Android for reboot...");
  m_vmManager->stopVm();
}

void MainWindow::onLoggingSettingsChanged() {
  if (!m_loggingModeCombo || !m_pl011CapturePathEdit) return;
  core::LoggingSettings settings = core::ConfigManager::getLoggingSettings();
  settings.mode = m_loggingModeCombo->currentData().toString().toStdString();
  settings.sdhciLogLevel = m_sdhciLogLevelCombo->currentData().toInt();
  settings.dispccLogLevel = m_dispccLogLevelCombo->currentData().toInt();
  settings.gicLogLevel = m_gicLogLevelCombo->currentData().toInt();
  settings.ufsLogLevel = m_ufsLogLevelCombo->currentData().toInt();
  settings.pl011CaptureEnabled = m_pl011CaptureCheckBox->isChecked();
  settings.pl011CapturePath =
      m_pl011CapturePathEdit->text().trimmed().toStdString();
  core::ConfigManager::setLoggingSettings(settings);

  const bool diagnostic = settings.mode == "diagnostic";
  for (QComboBox *levelCombo : {m_sdhciLogLevelCombo, m_dispccLogLevelCombo,
                                m_gicLogLevelCombo, m_ufsLogLevelCombo}) {
    if (levelCombo) levelCombo->setEnabled(diagnostic && !m_vmManager->isVmRunning());
  }
  if (m_pl011CaptureCheckBox)
    m_pl011CaptureCheckBox->setEnabled(diagnostic && !m_vmManager->isVmRunning());
  const bool editable = !m_vmManager || !m_vmManager->isVmRunning();
  m_loggingModeCombo->setEnabled(editable);
  m_pl011CapturePathEdit->setEnabled(diagnostic && m_pl011CaptureCheckBox->isChecked() && editable);
  if (m_browsePl011CaptureBtn)
    m_browsePl011CaptureBtn->setEnabled(diagnostic && m_pl011CaptureCheckBox->isChecked() && editable);
}

void MainWindow::onBrowsePl011CaptureClicked() {
  if (!m_pl011CapturePathEdit) return;
  const QString path = QFileDialog::getSaveFileName(
      this, "Choose PL011 capture file", m_pl011CapturePathEdit->text().trimmed(),
      "Log files (*.log *.txt);;All files (*.*)");
  if (!path.isEmpty()) m_pl011CapturePathEdit->setText(QDir::cleanPath(path));
}

void MainWindow::onSnapshotChanged(int index) {
  auto *senderCombo = qobject_cast<QComboBox *>(sender());
  if (!senderCombo || index < 0)
    return;
  QStringList parts = senderCombo->itemData(index).toStringList();
  if (parts.size() >= 2) {
    core::ConfigManager::setSelectedSnapshotOverlay(parts[0].toStdString());
    core::ConfigManager::setSelectedSnapshotName(parts[1].toStdString());
    LOG_LAUNCHER_INFO("Snapshot target changed to: {} :: {}",
                      parts[0].toStdString(), parts[1].toStdString());
  }
  syncHardwareControlsFromConfig();
}

void MainWindow::setupSnapshotsPage() {
  auto *page = new QWidget(this);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(16, 16, 16, 16);
  layout->setSpacing(16);

  auto *headingLayout = new QHBoxLayout();
  auto *titleLabel = new QLabel("QEMU VM Snapshots and Snapshot Overlays", this);
  QFont titleFont = titleLabel->font();
  titleFont.setPointSize(18);
  titleFont.setWeight(QFont::DemiBold);
  titleLabel->setFont(titleFont);
  headingLayout->addWidget(titleLabel);

  m_snapshotStatusLabel =
      new QLabel("Scanning QCOW2 overlays for saved VM snapshots...", this);
  m_snapshotStatusLabel->setStyleSheet("color: #8A919E;");
  m_snapshotStatusLabel->setObjectName("romCountBadge");
  headingLayout->addStretch();
  headingLayout->addWidget(m_snapshotStatusLabel);
  layout->addLayout(headingLayout);

  m_snapshotsTable = new QTableWidget(this);
  m_snapshotsTable->setColumnCount(5);
  m_snapshotsTable->setHorizontalHeaderLabels(
      {"OVERLAY FILE", "SNAPSHOT TAG", "VM SIZE", "DATE", "FULL PATH"});
  m_snapshotsTable->horizontalHeader()->setSectionResizeMode(
      QHeaderView::Stretch);
  m_snapshotsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_snapshotsTable->setSelectionMode(QAbstractItemView::SingleSelection);
  m_snapshotsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_snapshotsTable->setAlternatingRowColors(true);
  m_snapshotsTable->setShowGrid(false);
  layout->addWidget(m_snapshotsTable);

  auto *btnLayout = new QHBoxLayout();
  m_refreshSnapshotsBtn = new QPushButton("Refresh Snapshots", this);
  connect(m_refreshSnapshotsBtn, &QPushButton::clicked, this,
          &MainWindow::refreshSnapshotsList);
  btnLayout->addWidget(m_refreshSnapshotsBtn);

  m_useSnapshotBtn = new QPushButton("Use Selected Snapshot", this);
  m_useSnapshotBtn->setObjectName("primaryActionButton");
  connect(m_useSnapshotBtn, &QPushButton::clicked, this,
          &MainWindow::onUseSelectedSnapshotClicked);
  btnLayout->addWidget(m_useSnapshotBtn);
  btnLayout->addStretch();
  layout->addLayout(btnLayout);

  m_stackedWidget->addWidget(page);
}

void MainWindow::setupOverlaysPage() {
  auto *page = new QWidget(this);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(16, 16, 16, 16);
  layout->setSpacing(16);

  auto *title = new QLabel("Overlay & Snapshot Storage", page);
  QFont titleFont = title->font();
  titleFont.setPointSize(18);
  titleFont.setWeight(QFont::DemiBold);
  title->setFont(titleFont);
  layout->addWidget(title);

  auto *description = new QLabel(
      "Choose the shared data folder for Android disk overlays and saved snapshot images. "
      "The launcher stores persistent overlays in an overlays subfolder and QCOW2 "
      "snapshot images in a snapshots subfolder. Snapshot tags remain inside each QCOW2 image.",
      page);
  description->setWordWrap(true);
  layout->addWidget(description);

  m_customStorageDirectoryCheckBox =
      new QCheckBox("Use a custom storage folder", page);
  QSettings settings(launcherSettingsOrganization(), "Launcher");
  const bool useCustom = settings.value("useCustomAndroidStorageDirectory", false).toBool();
  const QString configured = settings.value("androidStorageDirectory").toString().trimmed();
  m_storageDirectoryLineEdit = new QLineEdit(
      configured.isEmpty() ? AndroidStorageManager::defaultDataDirectory() : configured,
      page);
  m_browseStorageDirectoryBtn = new QPushButton("Browse...", page);
  m_customStorageDirectoryCheckBox->setChecked(useCustom);
  m_storageDirectoryLineEdit->setEnabled(useCustom);
  m_browseStorageDirectoryBtn->setEnabled(useCustom);

  auto *pathRow = new QHBoxLayout();
  pathRow->addWidget(m_storageDirectoryLineEdit, 1);
  pathRow->addWidget(m_browseStorageDirectoryBtn);
  layout->addWidget(m_customStorageDirectoryCheckBox);
  layout->addLayout(pathRow);

  m_overlayPathsLabel = new QLabel(page);
  m_overlayPathsLabel->setWordWrap(true);
  m_overlayPathsLabel->setObjectName("pathSummary");
  auto refreshPaths = [this]() {
    const QString root = m_customStorageDirectoryCheckBox->isChecked()
        ? QDir::cleanPath(m_storageDirectoryLineEdit->text().trimmed())
        : AndroidStorageManager::defaultDataDirectory();
    const std::string selectedMainStorage =
        core::ConfigManager::getSelectedMainStorageOverlay();
    const QString normalStorage = selectedMainStorage.empty()
        ? QDir(QDir(root).filePath("overlays"))
              .filePath("persistantStorage.qcow2")
        : QString::fromStdString(selectedMainStorage);
    m_overlayPathsLabel->setText(QString("Active overlay folder: %1\n"
                                         "Active snapshot folder: %2\n"
                                         "Normal persistent image: %3")
                                     .arg(QDir(root).filePath("overlays"),
                                          QDir(root).filePath("snapshots"),
                                          normalStorage));
  };
  layout->addWidget(m_overlayPathsLabel);

  m_overlayInventoryTable = new QTableWidget(page);
  m_overlayInventoryTable->setColumnCount(3);
  m_overlayInventoryTable->setHorizontalHeaderLabels(
      {"Type", "QCOW2 Image", "Location"});
  m_overlayInventoryTable->horizontalHeader()->setSectionResizeMode(
      QHeaderView::Stretch);
  m_overlayInventoryTable->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_overlayInventoryTable->setSelectionMode(QAbstractItemView::SingleSelection);
  m_overlayInventoryTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_overlayInventoryTable->setAlternatingRowColors(true);
  m_overlayInventoryTable->setShowGrid(false);
  layout->addWidget(m_overlayInventoryTable, 1);

  auto *inventoryButtons = new QHBoxLayout();
  m_useOverlayBtn = new QPushButton("Use Selected Overlay for Normal Boot", page);
  m_useOverlayBtn->setObjectName("primaryActionButton");
  connect(m_useOverlayBtn, &QPushButton::clicked, this,
          &MainWindow::onUseSelectedOverlayClicked);
  inventoryButtons->addWidget(m_useOverlayBtn);
  auto *refreshBtn = new QPushButton("Refresh Overlay List", page);
  connect(refreshBtn, &QPushButton::clicked, this,
          &MainWindow::refreshOverlayInventory);
  inventoryButtons->addWidget(refreshBtn);
  auto *healthBtn = new QPushButton("Storage Health && Repair...", page);
  connect(healthBtn, &QPushButton::clicked, this,
          &MainWindow::openStorageHealthDialog);
  inventoryButtons->addWidget(healthBtn);
  inventoryButtons->addStretch();
  layout->addLayout(inventoryButtons);

  auto saveLocation = [this, refreshPaths]() {
    const QString root = m_storageDirectoryLineEdit->text().trimmed().isEmpty()
        ? AndroidStorageManager::defaultDataDirectory()
        : m_storageDirectoryLineEdit->text().trimmed();
    const bool enabled = m_customStorageDirectoryCheckBox->isChecked();
    AndroidStorageManager::setConfiguredDataDirectory(root, enabled);
    QDir().mkpath(AndroidStorageManager::overlayDirectory());
    QDir().mkpath(AndroidStorageManager::snapshotDirectory());
    QDir().mkpath(AndroidStorageManager::sessionDirectory());
    refreshPaths();
    refreshSnapshotsList();
    refreshOverlayInventory();
  };
  connect(m_customStorageDirectoryCheckBox, &QCheckBox::toggled, this,
          [this, saveLocation](bool enabled) {
            m_storageDirectoryLineEdit->setEnabled(enabled);
            m_browseStorageDirectoryBtn->setEnabled(enabled);
            saveLocation();
          });
  connect(m_storageDirectoryLineEdit, &QLineEdit::editingFinished, this,
          saveLocation);
  connect(m_browseStorageDirectoryBtn, &QPushButton::clicked, this, [this, saveLocation]() {
    const QString selected = QFileDialog::getExistingDirectory(
        this, "Choose Overlay and Snapshot Folder",
        m_storageDirectoryLineEdit->text().trimmed());
    if (selected.isEmpty()) return;
    m_storageDirectoryLineEdit->setText(QDir::cleanPath(selected));
    if (!m_customStorageDirectoryCheckBox->isChecked())
      m_customStorageDirectoryCheckBox->setChecked(true);
    else
      saveLocation();
  });
  refreshPaths();
  QDir().mkpath(AndroidStorageManager::overlayDirectory());
  QDir().mkpath(AndroidStorageManager::snapshotDirectory());
  QDir().mkpath(AndroidStorageManager::sessionDirectory());
  refreshOverlayInventory();
  layout->addStretch();
  m_stackedWidget->addWidget(page);
}

void MainWindow::refreshOverlayInventory() {
  if (!m_overlayInventoryTable) return;
  struct ImageRow { QString type; QFileInfo file; };
  QList<ImageRow> images;
  const QFileInfo mainOverlay(AndroidStorageManager::configuredMainOverlayPath());
  if (mainOverlay.isFile()) images.push_back({"Persistent", mainOverlay});
  for (const QString& directory : {AndroidStorageManager::overlayDirectory(),
                                   AndroidStorageManager::snapshotDirectory()}) {
    const QFileInfoList files = QDir(directory).entryInfoList(
        {QStringLiteral("*.qcow2")}, QDir::Files | QDir::Readable,
        QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo& file : files) {
      if (file.absoluteFilePath().compare(mainOverlay.absoluteFilePath(),
                                          Qt::CaseInsensitive) == 0)
        continue;
      images.push_back({directory == AndroidStorageManager::snapshotDirectory()
                            ? "Snapshot overlay" : "Persistent overlay",
                        file});
    }
  }
  m_overlayInventoryTable->setRowCount(images.size());
  for (int row = 0; row < images.size(); ++row) {
    m_overlayInventoryTable->setItem(row, 0,
        new QTableWidgetItem(images[row].type));
    m_overlayInventoryTable->setItem(row, 1,
        new QTableWidgetItem(images[row].file.fileName()));
    m_overlayInventoryTable->setItem(row, 2,
        new QTableWidgetItem(images[row].file.absoluteFilePath()));
  }
}

void MainWindow::onUseSelectedOverlayClicked() {
  if (!m_overlayInventoryTable || !m_storageModeCombo ||
      (m_vmManager && m_vmManager->isVmRunning()))
    return;
  const int row = m_overlayInventoryTable->currentRow();
  if (row < 0 || !m_overlayInventoryTable->item(row, 2)) {
    QMessageBox::information(this, "Choose an overlay",
                             "Select a QCOW2 overlay from the list first.");
    return;
  }

  const QString path = m_overlayInventoryTable->item(row, 2)->text();
  if (!QFileInfo(path).isFile()) {
    QMessageBox::warning(this, "Overlay unavailable",
                         "The selected QCOW2 image no longer exists.");
    refreshOverlayInventory();
    return;
  }

  core::ConfigManager::setSelectedMainStorageOverlay(path.toStdString());
  if (m_mainStoragePathLabel)
    m_mainStoragePathLabel->setText(path);
  if (m_overlayPathsLabel) {
    const QString root = m_customStorageDirectoryCheckBox &&
                                 m_customStorageDirectoryCheckBox->isChecked()
                             ? QDir::cleanPath(m_storageDirectoryLineEdit->text().trimmed())
                             : AndroidStorageManager::defaultDataDirectory();
    m_overlayPathsLabel->setText(QString("Active overlay folder: %1\n"
                                         "Active snapshot folder: %2\n"
                                         "Normal persistent image: %3")
                                     .arg(QDir(root).filePath("overlays"),
                                          QDir(root).filePath("snapshots"), path));
  }
  const int normalIndex = m_storageModeCombo->findData("normal");
  if (normalIndex >= 0)
    m_storageModeCombo->setCurrentIndex(normalIndex);
  if (m_vmManager)
    m_vmManager->setDisposableDevelopmentStorage(false);
  syncHardwareControlsFromConfig();
  m_statusLabel->setText(
      QString("Status: Selected %1 as normal persistent storage")
          .arg(QFileInfo(path).fileName()));
}

void MainWindow::refreshSnapshotsList() {
  if (m_snapshotScanProcess &&
      m_snapshotScanProcess->state() != QProcess::NotRunning) {
    return;
  }
  if (m_snapshotScanProcess) {
    m_snapshotScanProcess->deleteLater();
    m_snapshotScanProcess = nullptr;
  }
  if (m_snapshotStatusLabel) {
    m_snapshotStatusLabel->setText("Scanning QCOW2 overlays in background...");
  }
  if (m_refreshSnapshotsBtn) {
    m_refreshSnapshotsBtn->setEnabled(false);
  }

  m_snapshotEntries.clear();
  m_snapshotScanIndex = 0;
  m_snapshotScanFiles.clear();
  QDir snapshotDir(AndroidStorageManager::snapshotDirectory());
  const QFileInfoList snapshotFiles = snapshotDir.entryInfoList(
      {QStringLiteral("*.qcow2")}, QDir::Files | QDir::Readable,
      QDir::Name | QDir::IgnoreCase);
  for (const QFileInfo& file : snapshotFiles)
    m_snapshotScanFiles.push_back(file.absoluteFilePath());
  const QString configuredStorage =
      AndroidStorageManager::configuredMainOverlayPath();
  if (QFileInfo(configuredStorage).isFile() &&
      !m_snapshotScanFiles.contains(QFileInfo(configuredStorage).absoluteFilePath()))
    m_snapshotScanFiles.push_back(QFileInfo(configuredStorage).absoluteFilePath());
  LOG_LAUNCHER_INFO("Snapshot scan includes {} configured QCOW2 file(s) in '{}' and main storage '{}'",
                    m_snapshotScanFiles.size(),
                    AndroidStorageManager::snapshotDirectory().toStdString(),
                    configuredStorage.toStdString());
  m_snapshotScanFileCount = m_snapshotScanFiles.size();
  processNextSnapshotFile();
}

void MainWindow::processNextSnapshotFile() {
  while (m_snapshotScanIndex < m_snapshotScanFiles.size() &&
         m_snapshotScanFiles[m_snapshotScanIndex].startsWith("session_")) {
    ++m_snapshotScanIndex;
  }
  if (m_snapshotScanIndex >= m_snapshotScanFiles.size()) {
    completeSnapshotScan();
    return;
  }

  const QString fullPath = m_snapshotScanFiles[m_snapshotScanIndex];
  const QString fileName = QFileInfo(fullPath).fileName();
  const QString qemuImg = resolvedQemuImgPath();
  if (qemuImg.isEmpty()) {
    LOG_LAUNCHER_WARN("Snapshot scan skipped for '{}': qemu-img was not found.",
                      fullPath.toStdString());
    ++m_snapshotScanIndex;
    QTimer::singleShot(0, this, &MainWindow::processNextSnapshotFile);
    return;
  }
  const QStringList args{"snapshot", "-l", fullPath};
  const QString outputPath = QDir(QDir::tempPath()).filePath(
      "launcher-snapshot-" +
      QUuid::createUuid().toString(QUuid::WithoutBraces) + ".log");

  auto *process = new QProcess(this);
  m_snapshotScanProcess = process;
  process->setProcessChannelMode(QProcess::MergedChannels);
  process->setStandardInputFile(QProcess::nullDevice());
  process->setStandardOutputFile(outputPath, QIODevice::Truncate);
  connect(process,
          qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
          [this, process, fileName, fullPath, outputPath](int exitCode,
                                               QProcess::ExitStatus status) {
            if (process != m_snapshotScanProcess) return;
            QFile outputFile(outputPath);
            QByteArray outputBytes;
            if (outputFile.open(QIODevice::ReadOnly)) {
              outputBytes = outputFile.readAll();
              outputFile.close();
            }
            QFile::remove(outputPath);
            const QString output = QString::fromUtf8(outputBytes);
            if (status == QProcess::NormalExit && exitCode == 0) {
              for (const QString &line : output.split('\n', Qt::SkipEmptyParts)) {
                const QString trimmed = line.trimmed();
                if (trimmed.isEmpty() || trimmed.startsWith("Snapshot list:") ||
                    trimmed.startsWith("ID "))
                  continue;
                const QStringList cols =
                    trimmed.split(QRegularExpression("\\s+"));
                if (cols.size() >= 5) {
                  m_snapshotEntries.push_back(
                      {fileName, fullPath, cols[1], cols[2],
                       cols[3] + " " + cols[4]});
                }
              }
            } else {
              LOG_LAUNCHER_WARN(
                  "Snapshot scan failed: executable='{}', args='{}', "
                  "exitCode={}, output='{}'",
                  process->program().toStdString(),
                  process->arguments().join(" ").toStdString(), exitCode,
                  output.trimmed().toStdString());
            }
            process->deleteLater();
            m_snapshotScanProcess = nullptr;
            ++m_snapshotScanIndex;
            QTimer::singleShot(0, this, &MainWindow::processNextSnapshotFile);
          });
  connect(process, &QProcess::errorOccurred, this,
          [this, process, fullPath, outputPath](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart ||
                process != m_snapshotScanProcess)
              return;
            LOG_LAUNCHER_ERROR(
                "Snapshot qemu-img did not start: executable='{}', args='{}', "
                "cwd='{}', errorCode={}, error='{}'",
                process->program().toStdString(),
                process->arguments().join(" ").toStdString(),
                QDir::currentPath().toStdString(), static_cast<int>(error),
                process->errorString().toStdString());
            QFile::remove(outputPath);
            process->deleteLater();
            m_snapshotScanProcess = nullptr;
            ++m_snapshotScanIndex;
            QTimer::singleShot(0, this, &MainWindow::processNextSnapshotFile);
          });
  process->start(qemuImg, args);
  QTimer::singleShot(5000, this, [this, process, fullPath]() {
    if (process == m_snapshotScanProcess &&
        process->state() != QProcess::NotRunning) {
      LOG_LAUNCHER_WARN("Snapshot qemu-img timed out for '{}'",
                        fullPath.toStdString());
      process->kill();
    }
  });
}

void MainWindow::completeSnapshotScan() {
  if (m_refreshSnapshotsBtn) m_refreshSnapshotsBtn->setEnabled(true);
  if (m_snapshotsTable) {
    m_snapshotsTable->setRowCount(m_snapshotEntries.size());
    for (int i = 0; i < m_snapshotEntries.size(); ++i) {
      const auto &entry = m_snapshotEntries[i];
      m_snapshotsTable->setItem(i, 0, new QTableWidgetItem(entry.fileName));
      m_snapshotsTable->setItem(i, 1, new QTableWidgetItem(entry.tag));
      m_snapshotsTable->setItem(i, 2, new QTableWidgetItem(entry.vmSize));
      m_snapshotsTable->setItem(i, 3, new QTableWidgetItem(entry.date));
      m_snapshotsTable->setItem(i, 4, new QTableWidgetItem(entry.fullPath));
    }
  }
  if (m_snapshotStatusLabel) {
    m_snapshotStatusLabel->setText(
        QString("Found %1 saved VM snapshot(s) across %2 QCOW2 file(s).")
            .arg(m_snapshotEntries.size())
            .arg(m_snapshotScanFileCount));
  }

  auto populateSnapCombo = [this](QComboBox *combo) {
    if (!combo) return;
    QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem("Auto (Best for Mode)", QStringList{"auto", ""});
    combo->addItem("Cold Boot (Fresh Ephemeral Overlay)",
                   QStringList{"__cold_boot__", ""});
    for (const auto &entry : m_snapshotEntries) {
      combo->addItem(QString("%1 :: %2 (%3)")
                         .arg(entry.fileName, entry.tag, entry.vmSize),
                     QStringList{entry.fullPath, entry.tag});
    }
  };
  populateSnapCombo(m_dashSnapshotCombo);
  populateSnapCombo(m_settingsSnapshotCombo);
  syncHardwareControlsFromConfig();
}

void MainWindow::onUseSelectedSnapshotClicked() {
  if (!m_snapshotsTable)
    return;
  int row = m_snapshotsTable->currentRow();
  if (row < 0)
    return;
  QString tag = m_snapshotsTable->item(row, 1)->text();
  QString fullPath = m_snapshotsTable->item(row, 4)->text();
  core::ConfigManager::setSelectedSnapshotOverlay(fullPath.toStdString());
  core::ConfigManager::setSelectedSnapshotName(tag.toStdString());
  if (m_storageModeCombo) {
    const int developmentIndex = m_storageModeCombo->findData("development");
    if (developmentIndex >= 0)
      m_storageModeCombo->setCurrentIndex(developmentIndex);
  }
  syncHardwareControlsFromConfig();
  m_statusLabel->setText(QString("Status: Selected snapshot %1 for a disposable development boot").arg(tag));
}

void MainWindow::syncHardwareControlsFromConfig() {
  const QString mode =
      QString::fromStdString(core::ConfigManager::getGraphicsMode());
  const int cores = core::ConfigManager::getCpuCores();
  const bool mttcg = core::ConfigManager::getMttcgEnabled();

  auto setComboByData = [](QComboBox *combo, const QVariant &val) {
    if (!combo)
      return;
    QSignalBlocker blocker(combo);
    int idx = combo->findData(val);
    if (idx >= 0)
      combo->setCurrentIndex(idx);
  };

  setComboByData(m_dashGraphicsCombo, mode);
  setComboByData(m_displayGraphicsCombo, mode);
  setComboByData(m_settingsGraphicsCombo, mode);

  setComboByData(m_dashCoresCombo, cores);
  setComboByData(m_displayCoresCombo, cores);
  setComboByData(m_settingsCoresCombo, cores);
  setComboByData(m_settingsResolutionCombo,
                 QString::fromStdString(core::ConfigManager::getDisplayResolution()));
  if (m_disableAnimationsCheckBox) {
    QSignalBlocker blocker(m_disableAnimationsCheckBox);
    m_disableAnimationsCheckBox->setChecked(
        core::ConfigManager::getDisableAnimations());
  }

  setComboByData(m_settingsRamCombo,
                 core::ConfigManager::getMemoryMb());
  setComboByData(m_settingsNetworkCombo,
                 QString::fromStdString(core::ConfigManager::getNetworkBackend()));
  if (m_tapAdapterNameEdit) {
    QSignalBlocker blocker(m_tapAdapterNameEdit);
    m_tapAdapterNameEdit->setText(
        QString::fromStdString(core::ConfigManager::getTapAdapterName()));
  }

  const QString selOverlay =
      QString::fromStdString(core::ConfigManager::getSelectedSnapshotOverlay());
  const QString selSnap =
      QString::fromStdString(core::ConfigManager::getSelectedSnapshotName());
  auto selectSnapCombo = [&](QComboBox *combo) {
    if (!combo)
      return;
    QSignalBlocker blocker(combo);
    for (int i = 0; i < combo->count(); ++i) {
      QStringList d = combo->itemData(i).toStringList();
      if (d.size() >= 2 && d[0] == selOverlay &&
          (selOverlay == "auto" || selOverlay == "__cold_boot__" ||
           d[1] == selSnap)) {
        combo->setCurrentIndex(i);
        return;
      }
    }
    combo->setCurrentIndex(0);
  };
  selectSnapCombo(m_dashSnapshotCombo);
  selectSnapCombo(m_settingsSnapshotCombo);

  if (m_mttcgCheckBox) {
    QSignalBlocker blocker(m_mttcgCheckBox);
    m_mttcgCheckBox->setChecked(mttcg);
    m_mttcgCheckBox->setEnabled(cores > 1 && !m_vmManager->isVmRunning());
  }

  updateLaunchSummary();
}

void MainWindow::setHardwareControlsEnabled(bool enabled) {
  if (m_useOverlayBtn)
    m_useOverlayBtn->setEnabled(enabled);
  if (m_dashGraphicsCombo)
    m_dashGraphicsCombo->setEnabled(enabled);
  if (m_displayGraphicsCombo)
    m_displayGraphicsCombo->setEnabled(enabled);
  if (m_settingsGraphicsCombo)
    m_settingsGraphicsCombo->setEnabled(enabled);
  if (m_dashCoresCombo)
    m_dashCoresCombo->setEnabled(enabled);
  if (m_displayCoresCombo)
    m_displayCoresCombo->setEnabled(enabled);
  if (m_settingsCoresCombo)
    m_settingsCoresCombo->setEnabled(enabled);
  if (m_settingsResolutionCombo)
    m_settingsResolutionCombo->setEnabled(enabled);
  if (m_disableAnimationsCheckBox)
    m_disableAnimationsCheckBox->setEnabled(enabled);
  if (m_settingsRamCombo)
    m_settingsRamCombo->setEnabled(enabled);
  if (m_settingsNetworkCombo)
    m_settingsNetworkCombo->setEnabled(enabled);
  if (m_tapAdapterNameEdit)
    m_tapAdapterNameEdit->setEnabled(enabled);
  const bool developmentStorageSelected =
      m_storageModeCombo &&
      m_storageModeCombo->currentData().toString() == "development";
  if (m_dashSnapshotCombo)
    m_dashSnapshotCombo->setEnabled(enabled && developmentStorageSelected);
  if (m_settingsSnapshotCombo)
    m_settingsSnapshotCombo->setEnabled(enabled && developmentStorageSelected);
  if (m_mttcgCheckBox)
    m_mttcgCheckBox->setEnabled(enabled &&
                                core::ConfigManager::getCpuCores() > 1);
}

void MainWindow::updateLaunchSummary() {
  const std::string mode = core::ConfigManager::getGraphicsMode();
  const QString networkBackend =
      core::ConfigManager::getNetworkBackend() == "tap" ? "TAP" : "user mode";
  const int cores = core::ConfigManager::getCpuCores();
  const int memoryMb = core::ConfigManager::getMemoryMb();
  const bool mttcg = core::ConfigManager::getMttcgEnabled() && cores > 1;

  QString strategy;
  const std::string selOverlay =
      core::ConfigManager::getSelectedSnapshotOverlay();
  const std::string selSnap = core::ConfigManager::getSelectedSnapshotName();
  const bool developmentStorageSelected =
      m_storageModeCombo &&
      m_storageModeCombo->currentData().toString() == "development";
  if (!developmentStorageSelected) {
    const std::string selectedMainStorage =
        core::ConfigManager::getSelectedMainStorageOverlay();
    const QString activeMainStorage = selectedMainStorage.empty()
        ? AndroidStorageManager::configuredMainOverlayPath()
        : QString::fromStdString(selectedMainStorage);
    strategy = QString("Normal persistent storage: %1 · %2 MB RAM · %3 Cores · %4")
                   .arg(QFileInfo(activeMainStorage).fileName())
                   .arg(memoryMb)
                   .arg(cores)
                   .arg(QString::fromStdString(core::ConfigManager::getDisplayResolution()));
  } else if (selOverlay == "__cold_boot__") {
    strategy = QString("Forced Cold Boot (%1 · %2 Cores%3)")
                   .arg(graphicsDisplayName(mode))
                   .arg(cores)
                   .arg(mttcg ? ", MTTCG" : "");
  } else if (selOverlay != "auto" && !selOverlay.empty() &&
             std::filesystem::exists(selOverlay)) {
    QFileInfo fi(QString::fromStdString(selOverlay));
    strategy = QString("Snapshot: %1 :: %2 (%3 Cores%4)")
                   .arg(fi.fileName(), QString::fromStdString(selSnap))
                   .arg(cores)
                   .arg(mttcg ? ", MTTCG" : "");
  } else if (mode == "swiftshader" || mode == "angle_d3d11") {
    const QString snapshotDir = AndroidStorageManager::snapshotDirectory();
    const std::string fastOverlay = QDir(snapshotDir)
        .filePath("emmc_overlay_swiftshader_fast.qcow2").toStdString();
    const std::string ssOverlay = QDir(snapshotDir)
        .filePath(QString("emmc_overlay_swiftshader_%1core.qcow2").arg(cores))
        .toStdString();
    const QString prefix =
        (mode == "angle_d3d11") ? "Windows GPU (ANGLE D3D11)" : "SwiftShader";
    if (cores == 4 && std::filesystem::exists(fastOverlay)) {
      strategy = QString("%1 + Fast Checkpoint (4 Cores%2)")
                     .arg(prefix, mttcg ? ", MTTCG" : "");
    } else {
      strategy = std::filesystem::exists(ssOverlay)
                     ? QString("%1 Checkpoint (%2 Cores%3)")
                           .arg(prefix)
                           .arg(cores)
                           .arg(mttcg ? ", MTTCG" : "")
                     : QString("%1 Cold Boot (%2 Cores%3) -> Ephemeral QCOW2")
                           .arg(prefix)
                           .arg(cores)
                           .arg(mttcg ? ", MTTCG" : "");
    }
  } else if (mode == "adreno") {
    strategy = (cores == 1) ? "Adreno 612 Fast Resume (1 Core, cp02_sf_stable)"
                            : QString("Adreno 612 Cold Boot (%1 Cores%2)")
                                  .arg(cores)
                                  .arg(mttcg ? ", MTTCG" : "");
  } else {
    strategy = (cores == 1)
                   ? "RAMFB Legacy Fast Resume (1 Core, cp02_rtr_token)"
                   : QString("RAMFB Legacy Cold Boot (%1 Cores%2)")
                         .arg(cores)
                         .arg(mttcg ? ", MTTCG" : "");
  }

  if (m_dashBootModeLabel)
    m_dashBootModeLabel->setText(strategy + QString(" · Network %1").arg(networkBackend));
  if (m_settingsBootStrategyLabel)
    m_settingsBootStrategyLabel->setText(strategy + QString(" · Network %1").arg(networkBackend));
  if (m_dashLaunchBtn && !m_vmManager->isVmRunning()) {
    m_dashLaunchBtn->setText(QString("▶ Launch Android VM [%1 · %2 %3]")
                                 .arg(graphicsDisplayName(mode))
                                 .arg(cores)
                                 .arg(cores == 1 ? "Core" : "Cores"));
  }
}

void MainWindow::onBrowseQemuClicked() {
  QString qemuFile = QFileDialog::getOpenFileName(
      this, "Select QEMU Executable", "", "QEMU Executable (*.exe)");
  if (!qemuFile.isEmpty()) {
    m_qemuPathLineEdit->setText(qemuFile);
    core::ConfigManager::setQemuPath(qemuFile.toStdString());
    LOG_LAUNCHER_INFO("Selected custom QEMU path: {}", qemuFile.toStdString());
  }
}

void MainWindow::onBrowseSharedFolderClicked() {
  QString current = m_sharedFolderLineEdit ? m_sharedFolderLineEdit->text() : "";
  QString dir = QFileDialog::getExistingDirectory(
      this, "Select Windows Folder for Offline SD Import", current);
  if (!dir.isEmpty()) {
    m_sharedFolderLineEdit->setText(dir);
    LOG_LAUNCHER_INFO("Selected shared folder: {}", dir.toStdString());
  }
}

void MainWindow::onBrowseSdStorageClicked() {
  const QString current = m_sdStoragePathLineEdit
                              ? m_sdStoragePathLineEdit->text().trimmed()
                              : defaultSdStorageDirectory();
  const QString destination = QFileDialog::getExistingDirectory(
      this, "Choose SD Card Storage Location", current,
      QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
  if (!destination.isEmpty() && m_sdStoragePathLineEdit)
    m_sdStoragePathLineEdit->setText(QDir::cleanPath(destination));
}

void MainWindow::onChangeSdStorageLocationClicked() {
  if ((m_vmManager && m_vmManager->isVmRunning()) || m_sdImagePreparer) {
    QMessageBox::warning(this, "SD card storage",
                         "Stop Android and finish SD preparation before changing this location.");
    return;
  }
  QSettings settings(launcherSettingsOrganization(), "Launcher");
  const QString current = settings.value(
      "nativeSdStorageDirectory", defaultSdStorageDirectory()).toString();
  auto restoreCurrentLocation = [this, &current]() {
    if (m_sdStoragePathLineEdit) m_sdStoragePathLineEdit->setText(current);
  };
  const QString destination = m_sdStoragePathLineEdit
                                  ? m_sdStoragePathLineEdit->text().trimmed()
                                  : QString();
  if (destination.isEmpty()) return;
#ifdef Q_OS_WIN
  if (destination.startsWith("\\\\")) {
    QMessageBox::critical(this, "SD card storage",
                          "Choose a writable local Windows directory, not a network share.");
    restoreCurrentLocation();
    return;
  }
#endif
  QDir destinationDir(destination);
  if (!destinationDir.exists() || !QFileInfo(destination).isWritable()) {
    QMessageBox::critical(this, "SD card storage",
                          "The selected directory does not exist or is not writable.");
    restoreCurrentLocation();
    return;
  }
  QStorageInfo storage(destination);
  if (!storage.isValid() || !storage.isReady() || storage.bytesAvailable() < 0) {
    QMessageBox::critical(this, "SD card storage",
                          "Available space could not be determined for this directory.");
    restoreCurrentLocation();
    return;
  }

  const QString oldLocation = current;
  const QString normalizedDestination = QDir::cleanPath(destination);
  if (QDir::cleanPath(oldLocation).compare(normalizedDestination,
                                            Qt::CaseInsensitive) == 0)
    return;

  QDirIterator existing(oldLocation, {"*.raw"}, QDir::Files,
                        QDirIterator::Subdirectories);
  if (existing.hasNext()) {
    QMessageBox::warning(
        this, "SD card migration is not available yet",
        "This storage directory contains an existing SD image. Changing the path now could cause the launcher to prepare a different card and lose Android-side changes. The image-move operation will be enabled after writable persistence validation.");
    restoreCurrentLocation();
    return;
  }

  QDirIterator destinationImages(normalizedDestination, {"*.raw"}, QDir::Files,
                                 QDirIterator::Subdirectories);
  if (destinationImages.hasNext()) {
    QMessageBox::warning(
        this, "SD card storage is not empty",
        "The selected directory already contains an SD image. It will not be adopted or overwritten automatically.");
    restoreCurrentLocation();
    return;
  }

  settings.setValue("nativeSdStorageDirectory", normalizedDestination);
  settings.sync();
  if (settings.status() != QSettings::NoError) {
    QMessageBox::critical(this, "SD card storage",
                          "Could not save the new SD storage location. The previous setting remains active.");
    restoreCurrentLocation();
    return;
  }
  if (m_sdStoragePathLineEdit)
    m_sdStoragePathLineEdit->setText(normalizedDestination);
  updateSdStorageMetrics();
}

void MainWindow::updateSdStorageMetrics() {
  if (!m_sdStorageMetricsLabel || !m_sdStoragePathLineEdit) return;
  if (!m_nativeSdSharingCheckBox || !m_nativeSdSharingCheckBox->isChecked()) {
    m_sdStorageMetricsLabel->setText(
        "Native SD disabled; image directory scan skipped.");
    return;
  }
  const QString directory = m_sdStoragePathLineEdit->text().trimmed();
  QStorageInfo storage(directory);
  const quint64 available = storage.isValid() && storage.isReady() &&
                                    storage.bytesAvailable() > 0
                                ? static_cast<quint64>(storage.bytesAvailable())
                                : 0;
  quint64 allocated = 0;
  QDirIterator images(directory, {"*.raw"}, QDir::Files,
                      QDirIterator::Subdirectories);
  while (images.hasNext()) allocated += allocatedFileBytes(images.next());
  const double allocatedGiB = static_cast<double>(allocated) /
                              (1024.0 * 1024.0 * 1024.0);
  const double availableGiB = static_cast<double>(available) /
                              (1024.0 * 1024.0 * 1024.0);
  m_sdStorageMetricsLabel->setText(
      QString("Virtual Capacity: 32 GiB    Actual Windows Disk Usage: %1 GiB    Available disk space: %2 GiB")
          .arg(allocatedGiB, 0, 'f', 3)
          .arg(availableGiB, 0, 'f', 2));
}

void MainWindow::onOpenSharedFolderClicked() {
  QString dir = m_sharedFolderLineEdit ? m_sharedFolderLineEdit->text().trimmed() : "";
  if (dir.isEmpty() || !QFileInfo::exists(dir)) {
    QMessageBox::information(this, "Shared Folder",
                             "Please select an existing Windows folder first.");
    return;
  }
  QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

void MainWindow::setupLogsPage() {
  auto *page = new QWidget(this);
  auto *mainHLayout = new QHBoxLayout(page);
  mainHLayout->setContentsMargins(10, 10, 10, 10);
  mainHLayout->setSpacing(15);

  // Left Panel: Checkpoints & Stats
  auto *leftWidget = new QWidget(this);
  leftWidget->setFixedWidth(210);
  auto *leftVLayout = new QVBoxLayout(leftWidget);
  leftVLayout->setContentsMargins(0, 0, 0, 0);
  leftVLayout->setSpacing(10);

  auto *checkGroup = new QGroupBox("Boot Checkpoints", this);
  auto *checkLayout = new QVBoxLayout(checkGroup);
  checkLayout->setSpacing(8);

  m_stateVmStarting = new QLabel("○ Preparing", this);
  m_stateKernelRunning = new QLabel("○ Kernel Running", this);
  m_stateUserspaceStarting = new QLabel("○ Userspace Starting", this);
  m_stateSystemServices = new QLabel("○ System Services", this);
  m_stateBootComplete = new QLabel("○ Boot Completed", this);

  checkLayout->addWidget(m_stateVmStarting);
  checkLayout->addWidget(m_stateKernelRunning);
  checkLayout->addWidget(m_stateUserspaceStarting);
  checkLayout->addWidget(m_stateSystemServices);
  checkLayout->addWidget(m_stateBootComplete);
  checkLayout->addStretch();

  leftVLayout->addWidget(checkGroup);

  auto *statsGroup = new QGroupBox("Session Statistics", this);
  auto *statsLayout = new QVBoxLayout(statsGroup);
  m_bootStatsLabel = new QLabel("No active boot session.", this);
  m_bootStatsLabel->setWordWrap(true);
  statsLayout->addWidget(m_bootStatsLabel);

  leftVLayout->addWidget(statsGroup);

  auto *bootDoctorBtn = new QPushButton("Run Boot Doctor", leftWidget);
  bootDoctorBtn->setToolTip("Inspect serial/log errors and suggest Pre-Init HAL fixes");
  connect(bootDoctorBtn, &QPushButton::clicked, this,
          &MainWindow::runBootDoctorAnalysis);
  leftVLayout->addWidget(bootDoctorBtn);

  leftVLayout->addStretch();

  mainHLayout->addWidget(leftWidget);

  // Right Panel: Tab Widgets
  m_logTabWidget = new QTabWidget(this);

  m_timelineListWidget = new QListWidget(this);
  m_logTabWidget->addTab(m_timelineListWidget, "Boot Timeline");

  m_logsTextEdit = new QTextEdit(this);
  m_logsTextEdit->setReadOnly(true);
  m_logsTextEdit->document()->setMaximumBlockCount(2000);
  QFont monoFont("Courier New");
  monoFont.setStyleHint(QFont::Monospace);
  m_logsTextEdit->setFont(monoFont);

  m_logTabWidget->addTab(m_logsTextEdit, "Console Output");

  m_crashAnalyzerEdit = new QTextEdit(this);
  m_crashAnalyzerEdit->setReadOnly(true);
  m_crashAnalyzerEdit->setFont(monoFont);
  m_logTabWidget->addTab(m_crashAnalyzerEdit, "Crash Analyzer");

  mainHLayout->addWidget(m_logTabWidget);

  // Default checklist labels stylesheet
  resetBootChecklist();

  m_stackedWidget->addWidget(page);
}

void MainWindow::resetBootChecklist() {
  m_stateVmStarting->setText("○ Preparing");
  m_stateKernelRunning->setText("○ Kernel Running");
  m_stateUserspaceStarting->setText("○ Userspace Starting");
  m_stateSystemServices->setText("○ System Services");
  m_stateBootComplete->setText("○ Boot Completed");

  QString style = "color: #757575; font-size: 11pt;"; // Gray color
  m_stateVmStarting->setStyleSheet(style);
  m_stateKernelRunning->setStyleSheet(style);
  m_stateUserspaceStarting->setStyleSheet(style);
  m_stateSystemServices->setStyleSheet(style);
  m_stateBootComplete->setStyleSheet(style);
}

void MainWindow::refreshLogPanel() {
  QString logPath =
      core::RuntimeAssetManifest::runtimeDirectory() + "/logs/launcher.log";
  std::ifstream in(logPath.toStdString());
  if (in) {
    std::stringstream ss;
    ss << in.rdbuf();
    m_logsTextEdit->setPlainText(QString::fromStdString(ss.str()));
  } else {
    m_logsTextEdit->setPlainText(
        "[System Logging Output]\nLogs are printed to stdout "
        "console.\nInitialize simulator to view tracing details.");
  }
}

void MainWindow::setupSystemTray() {
  const QIcon appIcon = createEmulatorAppIcon();
  setWindowIcon(appIcon);

  m_photosMonitor = new PhotosUploadMonitor(this);
  connect(m_photosMonitor, &PhotosUploadMonitor::statusChanged, this,
          &MainWindow::updateTrayPhotosStatus);

  if (!QSystemTrayIcon::isSystemTrayAvailable()) {
    LOG_LAUNCHER_INFO("System tray is not available; minimize-to-tray disabled.");
    return;
  }

  m_trayIcon = new QSystemTrayIcon(appIcon, this);
  auto *trayMenu = new QMenu(this);

  auto *showAction = trayMenu->addAction("Show Emulator");
  connect(showAction, &QAction::triggered, this, &MainWindow::restoreFromTray);

  trayMenu->addSeparator();
  m_trayPhotosAction = trayMenu->addAction("Photos: VM stopped");
  m_trayPhotosAction->setEnabled(false);

  trayMenu->addSeparator();
  m_trayStopVmAction = trayMenu->addAction("Stop VM");
  m_trayStopVmAction->setEnabled(m_vmManager && m_vmManager->isVmRunning());
  connect(m_trayStopVmAction, &QAction::triggered, this, [this]() {
    if (m_vmManager && m_vmManager->isVmRunning()) {
      m_statusLabel->setText("Status: Stopping virtual machine...");
      m_vmManager->stopVm();
    }
  });

  auto *quitAction = trayMenu->addAction("Quit");
  connect(quitAction, &QAction::triggered, this, &MainWindow::close);

  m_trayIcon->setContextMenu(trayMenu);
  connect(m_trayIcon, &QSystemTrayIcon::activated, this,
          [this](QSystemTrayIcon::ActivationReason reason) {
            if (reason == QSystemTrayIcon::DoubleClick ||
                reason == QSystemTrayIcon::Trigger) {
              restoreFromTray();
            }
          });

  updateTrayPhotosStatus(m_photosMonitor->currentStatus());
  m_trayIcon->show();
}

void MainWindow::updateTrayPhotosStatus(
    const PhotosUploadMonitor::Status &status) {
  if (m_trayPhotosAction) {
    m_trayPhotosAction->setText(status.formatSummary());
  }
  if (m_trayIcon) {
    m_trayIcon->setToolTip(status.formatTrayTooltip());
  }
}

void MainWindow::hideToTray() {
  if (!m_trayIcon || !m_trayIcon->isVisible()) {
    return;
  }
  hide();
  if (m_vmManager && m_vmManager->isVmRunning() &&
      (!m_lowResourceTrayCheckBox || m_lowResourceTrayCheckBox->isChecked())) {
    m_vmManager->setLowResourceTrayMode(true);
  }
  if (m_vmManager && m_vmManager->isVmRunning()) {
    triggerNavigationPathsForEvent(QStringLiteral("on_tray_enter"));
  }
  if (m_photosMonitor && m_vmManager && m_vmManager->isVmRunning()) {
    m_photosMonitor->pollNow();
  }
  if (!m_shownTrayHint) {
    m_shownTrayHint = true;
    const QString message =
        (m_vmManager && m_vmManager->isVmRunning())
            ? QStringLiteral(
                  "Still running in the system tray. Hover this icon for Photos upload status.")
            : QStringLiteral("Minimized to the system tray.");
    m_trayIcon->showMessage(QStringLiteral("Custom Android Emulator"), message,
                            QSystemTrayIcon::Information, 3000);
  }
}

void MainWindow::restoreFromTray() {
  if (m_vmManager && m_vmManager->isLowResourceTrayMode()) {
    m_vmManager->setLowResourceTrayMode(false);
  }
  setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
  show();
  raise();
  activateWindow();
}

void MainWindow::changeEvent(QEvent *event) {
  if (event->type() == QEvent::WindowStateChange && isMinimized() &&
      m_trayIcon && m_trayIcon->isVisible() &&
      QSystemTrayIcon::isSystemTrayAvailable()) {
    QTimer::singleShot(0, this, [this]() {
      if (isMinimized()) {
        hideToTray();
      }
    });
  }
  QMainWindow::changeEvent(event);
}

void MainWindow::closeEvent(QCloseEvent *event) {
  if (m_detachedDisplayWindow) {
    reDockDisplayViewport();
  }
  if (m_navPathRunner) {
    m_navPathRunner->stop();
  }
  if (m_notificationBridge) {
    m_notificationBridge->stop();
  }
  if (m_vmManager && m_vmManager->isLowResourceTrayMode()) {
    m_vmManager->setLowResourceTrayMode(false);
  }
  if (m_navPathRunner) {
    m_navPathRunner->stop();
  }
  if (m_notificationBridge) {
    m_notificationBridge->stop();
  }
  if (m_detachedDisplayWindow) {
    reDockDisplayViewport();
  }
  if (m_photosMonitor) {
    m_photosMonitor->stop();
  }
  if (m_vmManager && m_vmManager->isVmRunning()) {
    m_statusLabel->setText("Status: Saving state and stopping VM...");
    m_statusLabel->repaint();
    m_vmManager->stopVmBlocking(15000, 5000);
  }
  if (m_trayIcon) {
    m_trayIcon->hide();
  }
  event->accept();
  QCoreApplication::quit();
}

void MainWindow::onWipeDataClicked() {
  int row = m_romsTable->currentRow();
  if (row < 0)
    return;
  if (m_vmManager && m_vmManager->isVmRunning()) {
    QMessageBox::warning(this, "VM Running",
                         "Stop the virtual machine before wiping persistent data.");
    return;
  }
  QString romName = m_romsTable->item(row, 0)->text();
  if (QMessageBox::question(
          this, "Wipe Persistent Data",
          QString("Delete persistent /data overlays for '%1'?\nNext boot will "
                  "start from a fresh baseline.")
              .arg(romName),
          QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
    return;
  }
  int removed = 0;
  std::error_code ec;
  const std::filesystem::path overlayDir =
      AndroidStorageManager::overlayDirectory().toStdString();
  if (std::filesystem::exists(overlayDir, ec)) {
    const std::string prefix = "persistent_overlay_" + romName.toStdString() + "_";
    for (const auto &entry : std::filesystem::directory_iterator(overlayDir, ec)) {
      std::string fn = entry.path().filename().string();
      if (fn.rfind(prefix, 0) == 0 &&
          entry.path().extension() == ".qcow2") {
        if (std::filesystem::remove(entry.path(), ec))
          ++removed;
      }
    }
  }
  m_statusLabel->setText(
      QString("Status: Wiped %1 persistent overlay(s) for %2.")
          .arg(removed)
          .arg(romName));
}

void MainWindow::onAotOptimizeClicked() {
  if (!m_vmManager || !m_vmManager->isVmRunning())
    return;
  if (QMessageBox::question(
          this, "Optimize Apps (AOT)",
          "Compile core Android framework & apps to native ARM64 machine code "
          "(dex2oat --compiler-filter=speed)?\n\n"
          "This takes several minutes in the background and saves compiled "
          ".odex files to your persistent storage so future launches are much "
          "faster.",
          QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
    return;
  }
  if (m_aotBtn) {
    m_aotBtn->setEnabled(false);
    m_aotBtn->setText("Optimizing (AOT)...");
  }
  m_statusLabel->setText("Status: Running AOT compilation inside guest...");
  if (!m_vmManager->triggerAotCompile()) {
    if (m_aotBtn) {
      m_aotBtn->setEnabled(m_vmManager->isVmRunning());
      m_aotBtn->setText("Optimize Apps (AOT)");
    }
    m_statusLabel->setText("Status: Failed to start AOT compilation.");
  }
}

void MainWindow::onAotFinished(bool success, const QString &summary) {
  if (m_aotBtn) {
    m_aotBtn->setEnabled(m_vmManager && m_vmManager->isVmRunning());
    m_aotBtn->setText("Optimize Apps (AOT)");
  }
  m_statusLabel->setText("Status: " + summary);
  if (success) {
    QMessageBox::information(this, "AOT Optimization Complete", summary);
  } else {
    QMessageBox::warning(this, "AOT Optimization", summary);
  }
}

void MainWindow::autoLaunchRom(const QString &romName) {
  if (m_sdImagePreparer) return;
  QString romDir = core::RuntimeAssetManifest::runtimeDirectory() + "/roms/" + romName;
  m_timelineListWidget->clear();
  m_crashAnalyzerEdit->clear();
  m_logsTextEdit->clear();
  m_logTabWidget->setCurrentIndex(0);
  resetBootChecklist();

  LOG_LAUNCHER_INFO("Auto-launching ROM: {}", romName.toStdString());
  requestRomLaunch(romName, romDir, false);
}

void MainWindow::setupShellsPage() {
  m_shellPanel = new IntegratedShellPanel(m_vmManager, this);
  m_stackedWidget->addWidget(m_shellPanel);
}

void MainWindow::setupTaskManagerPage() {
  m_taskManager = new AndroidTaskManager(m_vmManager, this);
  connect(m_taskManager, &AndroidTaskManager::inspectPackageRequested, this,
          [this](const QString &packageName) {
            if (m_shellPanel) m_shellPanel->setSuggestedPackage(packageName);
            if (m_sidebarList && m_sidebarList->count() > 7) {
              m_sidebarList->setCurrentRow(7);
            }
          });
  connect(m_taskManager, &AndroidTaskManager::logcatRequested, this,
          [this](int pid, const QString &) {
            if (m_shellPanel) {
              m_shellPanel->runAdbCommandInShell(
                  QStringLiteral("logcat -d --pid=%1 | tail -n 120").arg(pid));
            }
            if (m_sidebarList && m_sidebarList->count() > 7) {
              m_sidebarList->setCurrentRow(7);
            }
          });
  m_stackedWidget->addWidget(m_taskManager);
}

void MainWindow::detachDisplayViewport() {
  if (!m_displayViewport || m_detachedDisplayWindow) return;
  if (m_displayContainerLayout) {
    m_displayContainerLayout->removeWidget(m_displayViewport);
  }
  m_detachedDisplayWindow = new DetachedDisplayWindow(nullptr);
  connect(m_detachedDisplayWindow, &DetachedDisplayWindow::reDockRequested, this,
          &MainWindow::reDockDisplayViewport);
  connect(m_detachedDisplayWindow, &DetachedDisplayWindow::hardwareKeyTriggered,
          this, [this](HardwareKey key, bool pressed) {
            if (m_vmManager) m_vmManager->sendHardwareKey(key, pressed);
          });
  connect(m_detachedDisplayWindow, &DetachedDisplayWindow::screenshotRequested,
          this, &MainWindow::captureDisplayScreenshot);
  m_detachedDisplayWindow->attachViewport(m_displayViewport);
  m_detachedDisplayWindow->show();
  if (m_detachDisplayBtn) m_detachDisplayBtn->setText("Re-dock Display");
}

void MainWindow::reDockDisplayViewport() {
  if (!m_detachedDisplayWindow) return;
  DisplayViewport *vp = m_detachedDisplayWindow->takeViewport();
  DetachedDisplayWindow *win = m_detachedDisplayWindow;
  m_detachedDisplayWindow = nullptr;
  win->deleteLater();
  if (vp && m_displayContainerLayout) {
    m_displayContainerLayout->insertWidget(0, vp, 1);
    vp->show();
    vp->setFocus();
  }
  if (m_detachDisplayBtn) m_detachDisplayBtn->setText("Detach Display");
}

void MainWindow::captureDisplayScreenshot() {
  if (!m_displayViewport) return;
  QString outDir =
      QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
  if (outDir.isEmpty()) {
    outDir = core::RuntimeAssetManifest::runtimeDirectory() + "/screenshots";
  }
  QDir().mkpath(outDir);
  const QString outPath = QDir(outDir).filePath(
      QStringLiteral("android_%1.png")
          .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss")));
  if (m_displayViewport->saveScreenshot(outPath)) {
    m_statusLabel->setText("Status: Screenshot saved to " + outPath);
  } else {
    m_statusLabel->setText("Status: No framebuffer available to screenshot.");
  }
}

void MainWindow::openStorageHealthDialog() {
  const QString qemuImg = resolvedQemuImgPath();
  const QString sdImg = m_vmManager ? m_vmManager->nativeSdImagePath() : QString();
  const QString shared =
      m_sharedFolderLineEdit ? m_sharedFolderLineEdit->text().trimmed() : QString();
  const QString mdirExe =
      core::RuntimeAssetManifest::runtimeDirectory() + "/native_sd_tools/mdir.exe";
  StorageHealthDialog dlg(qemuImg, sdImg, shared, mdirExe, {}, this);
  dlg.exec();
  refreshOverlayInventory();
  refreshSnapshotsList();
}

void MainWindow::openRamdiskPreInitDialog() {
  QString romDir = m_activeRomDir;
  if (romDir.isEmpty() && m_romsTable && m_romsTable->currentRow() >= 0) {
    const QString romName = m_romsTable->item(m_romsTable->currentRow(), 0)->text();
    romDir = core::RuntimeAssetManifest::runtimeDirectory() + "/roms/" + romName;
  }
  RamdiskPreInitDialog dlg(QString(), romDir, this);
  dlg.exec();
}

void MainWindow::openNavigationPathsDialog() {
  NavigationPathDialog dlg(m_navPathRunner, this);
  dlg.exec();
}

void MainWindow::runBootDoctorAnalysis() {
  QStringList findings;
  const QString text = m_logsTextEdit ? m_logsTextEdit->toPlainText() : QString();
  const QStringList lines = text.split('\n', Qt::SkipEmptyParts);
  QStringList candidateRcs;
  for (const QString &line : lines) {
    if (line.contains("Kernel panic", Qt::CaseInsensitive) ||
        line.contains("Watchdog", Qt::CaseInsensitive) ||
        line.contains("critical process", Qt::CaseInsensitive) ||
        line.contains("avc: denied", Qt::CaseInsensitive)) {
      findings.append(line.trimmed());
    }
    if (line.contains("vendor.qti.", Qt::CaseInsensitive) &&
        line.contains("exited", Qt::CaseInsensitive)) {
      candidateRcs.append("/vendor/etc/init/" + line.section("vendor.qti.", 1, 1).section(' ', 0, 0) + ".rc");
    }
  }
  QString summary = findings.isEmpty()
      ? QStringLiteral("No critical panics or watchdog loops detected in current session logs.")
      : QStringLiteral("Boot Doctor found %1 blocker line(s):\n\n%2")
            .arg(findings.size())
            .arg(findings.mid(0, 12).join('\n'));
  if (!candidateRcs.isEmpty()) {
    summary += QStringLiteral("\n\nSuggested Pre-Init disable candidates:\n") +
               candidateRcs.join('\n');
  }
  QMessageBox::information(this, QStringLiteral("Boot Doctor Analysis"), summary);
}

void MainWindow::triggerNavigationPathsForEvent(const QString &triggerName) {
  if (!m_navPathRunner || !m_vmManager || !m_vmManager->isVmRunning()) return;
  const auto allPaths = NavigationPathRunner::loadAllPaths();
  for (const auto &p : allPaths) {
    if (p.trigger == triggerName && !p.steps.isEmpty()) {
      m_navPathRunner->startPath(p);
      break;
    }
  }
}
