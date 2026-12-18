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
#include "virtual_machine/storage_health_checker.h"
#include "studio_theme.h"
#include "windows_notification_bridge.h"
#include <QButtonGroup>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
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
#include <QScrollBar>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QSplitter>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QStyle>
#include <QSignalBlocker>
#include <QTimer>
#include <QTemporaryDir>
#include <QUuid>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <thread>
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
  combo->addItem("1 Core (Single)", 1);
  combo->addItem("2 Cores (PSCI SMP)", 2);
  combo->addItem("4 Cores (Balanced)", 4);
  combo->addItem("6 Cores (6+1 Split)", 6);
  combo->addItem("7 Cores (7+1 Split Recommended)", 7);
  combo->addItem("8 Cores (All-Core)", 8);
}

void populateResolutionCombo(QComboBox *combo) {
  combo->addItem("720x1560 (HD+ Native, 293 dpi)", "720x1560");
  combo->addItem("540x1170 (qHD+ ~44% fewer px, 220 dpi)", "540x1170");
  combo->addItem("480x1040 (~56% fewer px, 195 dpi)", "480x1040");
  combo->addItem("360x780 (~75% fewer px, 160 dpi)", "360x780");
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
  resize(1280, 840);
  setMinimumSize(1000, 680);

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
            if (!status.isEmpty()) setGlobalStateBadge(status);
          });

  // Connect real-time Boot Pipeline callbacks
  connect(m_vmManager->getDispatcher(), &EventDispatcher::eventDispatched, this,
          &MainWindow::onBootEventDispatched);
  connect(m_vmManager->getDispatcher(), &EventDispatcher::stateChanged, this,
          &MainWindow::onBootStateChanged);
  {
    auto *liveLogTimer = new QTimer(this);
    liveLogTimer->setSingleShot(true);
    liveLogTimer->setInterval(250);
    connect(liveLogTimer, &QTimer::timeout, this, [this]() {
      if (m_stackedWidget && m_stackedWidget->currentIndex() == 6) {
        refreshLogPanel();
      }
    });
    connect(m_vmManager, &VmManager::serialLineReceived, this,
            [this, liveLogTimer](const QString &) {
              if (m_stackedWidget && m_stackedWidget->currentIndex() == 6 &&
                  !liveLogTimer->isActive()) {
                liveLogTimer->start();
              }
            });
  }

  m_displayViewport = new DisplayViewport(this);
  {
    const QString resStr = QString::fromStdString(core::ConfigManager::getDisplayResolution());
    const QStringList parts = resStr.split(QLatin1Char('x'));
    if (parts.size() == 2) {
      const int rw = parts[0].toInt();
      const int rh = parts[1].toInt();
      if (rw > 0 && rh > 0) {
        m_displayViewport->setTargetResolution(QSize(rw, rh));
      }
    }
  }
  connect(m_vmManager, &VmManager::frameReady, m_displayViewport,
          &DisplayViewport::updateFramebuffer);
  connect(m_vmManager, &VmManager::frameBufferReady, m_displayViewport,
          &DisplayViewport::updateFramebufferBytes);
  connect(m_vmManager, &VmManager::sharedD3dFrameReady, m_displayViewport,
          &DisplayViewport::updateSharedD3DFrame);
  connect(m_displayViewport, &DisplayViewport::zeroCopyStatusChanged, m_vmManager,
          &VmManager::confirmSharedD3DZeroCopy);
  connect(m_displayViewport, &DisplayViewport::pointerEvent, m_vmManager,
          &VmManager::sendPointerEvent);
  connect(m_displayViewport, &DisplayViewport::keyEvent, m_vmManager,
          &VmManager::sendKeyEvent);
  connect(m_displayViewport, &DisplayViewport::telemetryUpdated, this,
          [this](double guestFps, double outputFps, int fgMode, bool zeroCopy, int) {
            if (m_displayFpsLabel && m_displayViewport) {
              const QSize fb = m_displayViewport->framebufferSize();
              const QString backendTag =
                  zeroCopy
                      ? QStringLiteral("D3D11")
                      : (m_displayViewport->isHardwareAccelerated()
                             ? QStringLiteral("RHI")
                             : QStringLiteral("SW"));
              QString text;
              if (fgMode > 0 && zeroCopy) {
                text = QStringLiteral("%1→%2 FPS · %3x FG · %4")
                           .arg(guestFps, 0, 'f', 0)
                           .arg(outputFps, 0, 'f', 0)
                           .arg(fgMode == 2 ? 3 : 2)
                           .arg(backendTag);
              } else if (fgMode > 0) {
                text = QStringLiteral("%1 FPS · %2x FG · %3")
                           .arg(outputFps, 0, 'f', 1)
                           .arg(fgMode == 2 ? 3 : 2)
                           .arg(backendTag);
              } else {
                text = QStringLiteral("%1 FPS · %2")
                           .arg(outputFps, 0, 'f', 1)
                           .arg(backendTag);
              }
              m_displayFpsLabel->setText(text);
              StudioTheme::setPillTone(m_displayFpsLabel,
                                       outputFps > 1.0 ? StudioTheme::PillTone::Green
                                                       : StudioTheme::PillTone::Gray);
              if (m_displayResPill && fb.width() > 0 && fb.height() > 0) {
                m_displayResPill->setText(QStringLiteral("%1 × %2").arg(fb.width()).arg(fb.height()));
              }
            }
            if (m_detachedDisplayWindow && m_displayViewport) {
              m_detachedDisplayWindow->updateTelemetry(
                  outputFps, m_displayViewport->framebufferSize(),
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
            setGlobalStateBadge(summary);
          });

  connect(m_vmManager, &VmManager::guestBootReady, this, [this]() {
    if (m_notificationBridge && m_notificationBridge->isEnabled()) {
      m_notificationBridge->deployAndStartGuestAgent(m_vmManager->guestAdbSerial());
      m_notificationBridge->start(QStringLiteral("127.0.0.1"), 7779);
    }
    triggerNavigationPathsForEvent(QStringLiteral("after_boot"));
  });

  connect(m_vmManager, &VmManager::guestSystemSnapshotReady, this,
          [this](const QString &rawOutput) {
            qint64 totalKb = 0, availKb = 0;
            bool hasCpu = false;
            quint64 busyJiffies = 0, totalJiffies = 0;
            const QStringList lines = rawOutput.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (const QString &line : lines) {
              const QString t = line.trimmed();
              if (t.startsWith(QStringLiteral("MEM "))) {
                const QStringList parts = t.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                if (parts.size() >= 3) {
                  totalKb = parts[1].toLongLong();
                  availKb = parts[2].toLongLong();
                }
              } else if (t.startsWith(QStringLiteral("CPU "))) {
                const QStringList parts = t.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                if (parts.size() >= 5) {
                  const quint64 cu = parts[1].toULongLong();
                  const quint64 cn = parts[2].toULongLong();
                  const quint64 cs = parts[3].toULongLong();
                  const quint64 ci = parts[4].toULongLong();
                  const quint64 cw = parts.size() > 5 ? parts[5].toULongLong() : 0;
                  const quint64 cr = parts.size() > 6 ? parts[6].toULongLong() : 0;
                  const quint64 cso = parts.size() > 7 ? parts[7].toULongLong() : 0;
                  const quint64 cst = parts.size() > 8 ? parts[8].toULongLong() : 0;
                  busyJiffies = cu + cn + cs + cr + cso + cst;
                  totalJiffies = busyJiffies + ci + cw;
                  hasCpu = true;
                }
              }
            }
            if (!hasCpu && totalKb <= 0) {
              return;
            }
            double cpuNorm = 0.0;
            bool haveSample = false;
            if (hasCpu) {
              if (m_displayPrevTotalJiffies > 0 &&
                  totalJiffies > m_displayPrevTotalJiffies &&
                  busyJiffies >= m_displayPrevBusyJiffies) {
                const double dBusy = static_cast<double>(busyJiffies - m_displayPrevBusyJiffies);
                const double dTot = static_cast<double>(totalJiffies - m_displayPrevTotalJiffies);
                cpuNorm = std::clamp((100.0 * dBusy) / dTot, 0.0, 100.0);
                haveSample = true;
              }
              m_displayPrevBusyJiffies = busyJiffies;
              m_displayPrevTotalJiffies = totalJiffies;
            }
            if (haveSample) {
              m_displayCpuHistory.append(cpuNorm);
              if (m_displayCpuHistory.size() > 60) m_displayCpuHistory.removeFirst();
              if (m_displayCpuNowLabel)
                m_displayCpuNowLabel->setText(QStringLiteral("%1%").arg(cpuNorm, 0, 'f', 1));
              if (m_displayCpuSpark)
                m_displayCpuSpark->setSamples(m_displayCpuHistory, 100.0);
            }
            if (totalKb > 0) {
              const double totGb = static_cast<double>(totalKb) / (1024.0 * 1024.0);
              const double usedGb = static_cast<double>(qMax<qint64>(0, totalKb - availKb)) / (1024.0 * 1024.0);
              const int pct = qBound(0, static_cast<int>((usedGb / std::max(0.01, totGb)) * 100.0), 100);
              if (m_displayMemLabel)
                m_displayMemLabel->setText(QStringLiteral("%1 / %2 GiB").arg(usedGb, 0, 'f', 2).arg(totGb, 0, 'f', 2));
              if (m_displayMemPill)
                m_displayMemPill->setText(QStringLiteral("%1%").arg(pct));
            }
          });

  m_displayTelemetryTimer = new QTimer(this);
  m_displayTelemetryTimer->setInterval(4000);
  connect(m_displayTelemetryTimer, &QTimer::timeout, this, [this]() {
    if (m_vmManager && m_vmManager->isVmRunning() &&
        m_stackedWidget && m_stackedWidget->currentIndex() == 1 &&
        m_vmManager->getPipelineManager() &&
        static_cast<int>(m_vmManager->getPipelineManager()->getContext().currentState) >=
            static_cast<int>(BootState::USERSPACE_STARTING)) {
      m_vmManager->requestGuestSystemSnapshot();
    }
  });

  setupUi();
  setupSystemTray();
  LOG_LAUNCHER_INFO("MainWindow startup stage: UI constructed");
  syncHardwareControlsFromConfig();
  switchToPage(0);
  QTimer::singleShot(0, this, [this]() {
    refreshSnapshotsList();
    loadRomsList();
    updateDashboardStats();
    LOG_LAUNCHER_INFO("MainWindow startup stage: snapshot scan, ROM list, and dashboard populated");
  });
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
  setStyleSheet(StudioTheme::masterStyleSheet());

  auto *centralWidget = new QWidget(this);
  setCentralWidget(centralWidget);

  auto *shellLayout = new QVBoxLayout(centralWidget);
  shellLayout->setContentsMargins(0, 0, 0, 0);
  shellLayout->setSpacing(0);

  m_chromeStatePill = StudioTheme::makePill(QStringLiteral("Ready"), StudioTheme::PillTone::Green, this);

  // Main Row: Icon Rail (68px) + Viewport
  auto *bodyRow = new QHBoxLayout();
  bodyRow->setContentsMargins(0, 0, 0, 0);
  bodyRow->setSpacing(0);

  auto *rail = new QFrame(centralWidget);
  rail->setObjectName(QStringLiteral("studioRail"));
  rail->setFixedWidth(68);
  auto *railLay = new QVBoxLayout(rail);
  railLay->setContentsMargins(6, 22, 8, 18);
  railLay->setSpacing(7);

  m_railGroup = new QButtonGroup(this);
  m_railGroup->setExclusive(true);

  const QList<QPair<QString, QString>> railItems = {
      {QStringLiteral("dashboard"), QStringLiteral("Dashboard")},
      {QStringLiteral("display"),   QStringLiteral("Display")},
      {QStringLiteral("rom"),       QStringLiteral("ROMs")},
      {QStringLiteral("snap"),      QStringLiteral("Snapshots")},
      {QStringLiteral("layers"),    QStringLiteral("Overlays")},
      {QStringLiteral("settings"),  QStringLiteral("Settings")},
      {QStringLiteral("logs"),      QStringLiteral("Logs")},
      {QStringLiteral("shell"),     QStringLiteral("Shells & DB")},
      {QStringLiteral("task"),      QStringLiteral("Task Manager")}
  };

  m_railIndicators.clear();
  for (int i = 0; i < railItems.size(); ++i) {
    if (i == 5) {
      auto *sep = new QFrame(rail);
      sep->setFixedSize(23, 1);
      sep->setStyleSheet(QStringLiteral("background-color: #30343E;"));
      railLay->addSpacing(4);
      railLay->addWidget(sep, 0, Qt::AlignHCenter);
      railLay->addSpacing(4);
    }

    auto *slot = new QWidget(rail);
    slot->setFixedHeight(40);
    auto *slotLay = new QHBoxLayout(slot);
    slotLay->setContentsMargins(0, 0, 0, 0);
    slotLay->setSpacing(5);

    auto *indicator = new QFrame(slot);
    indicator->setFixedSize(3, 23);
    indicator->setStyleSheet(QStringLiteral(
        "QFrame { border-radius: 2px; background: qlineargradient(x1:0, y1:0, x2:0, y2:1, "
        "stop:0 #8AB7FF, stop:1 #F5D0DF); }"));
    indicator->setVisible(i == 0);
    m_railIndicators.append(indicator);
    slotLay->addWidget(indicator, 0, Qt::AlignVCenter);

    auto *btn = new QPushButton(slot);
    btn->setObjectName(QStringLiteral("railNavButton"));
    btn->setCheckable(true);
    btn->setChecked(i == 0);
    btn->setFixedSize(40, 40);
    btn->setToolTip(railItems[i].second);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setIcon(StudioTheme::icon(railItems[i].first,
                                   i == 0 ? QColor("#A9CDFF") : QColor(StudioTheme::kTextMuted),
                                   20));
    btn->setIconSize(QSize(20, 20));
    m_railGroup->addButton(btn, i);
    slotLay->addWidget(btn);
    slotLay->addStretch();

    railLay->addWidget(slot);
  }
  railLay->addStretch();

  connect(m_railGroup, &QButtonGroup::idClicked, this, &MainWindow::switchToPage);
  bodyRow->addWidget(rail);

  auto *viewport = new QWidget(centralWidget);
  viewport->setObjectName(QStringLiteral("studioViewport"));
  auto *vpLay = new QVBoxLayout(viewport);
  vpLay->setContentsMargins(0, 0, 0, 0);
  vpLay->setSpacing(0);

  m_stackedWidget = new QStackedWidget(viewport);
  vpLay->addWidget(m_stackedWidget);
  bodyRow->addWidget(viewport, 1);
  shellLayout->addLayout(bodyRow, 1);

  setupDashboardPage();
  setupDisplayPage();
  setupRomsPage();
  setupSnapshotsPage();
  setupOverlaysPage();
  setupSettingsPage();
  setupLogsPage();
  setupShellsPage();
  setupTaskManagerPage();
  attachStatusPillToPage(0);
}

void MainWindow::attachStatusPillToPage(int index) {
  if (!m_chromeStatePill || !m_stackedWidget || index < 0 || index >= m_stackedWidget->count())
    return;
  QWidget *page = m_stackedWidget->widget(index);
  if (!page)
    return;
  auto *rightLay = page->findChild<QHBoxLayout *>(QStringLiteral("studioPageHeaderRight"));
  if (!rightLay)
    return;
  if (rightLay->indexOf(m_chromeStatePill) < 0) {
    m_chromeStatePill->setParent(rightLay->parentWidget());
    rightLay->insertWidget(0, m_chromeStatePill, 0, Qt::AlignVCenter);
    m_chromeStatePill->show();
  }
}

void MainWindow::setGlobalStateBadge(const QString &text, int toneIndex) {
  QString clean = text.trimmed();
  if (clean.startsWith(QStringLiteral("Status:"), Qt::CaseInsensitive)) {
    clean = clean.mid(7).trimmed();
  }
  if (clean.isEmpty()) {
    clean = QStringLiteral("Ready");
  }

  int resolvedTone = toneIndex;
  if (resolvedTone < 0) {
    const QString lower = clean.toLower();
    if (lower.contains(QStringLiteral("fail")) || lower.contains(QStringLiteral("panic")) ||
        lower.contains(QStringLiteral("error")) || lower.contains(QStringLiteral("crash")) ||
        lower.contains(QStringLiteral("no framebuffer"))) {
      resolvedTone = 3; // Pink
    } else if (lower.contains(QStringLiteral("stop")) || lower.contains(QStringLiteral("cancel")) ||
               lower.contains(QStringLiteral("shutting")) || lower.contains(QStringLiteral("reboot")) ||
               lower.contains(QStringLiteral("pending")) || lower.contains(QStringLiteral("saving"))) {
      resolvedTone = 2; // Amber
    } else if (lower.contains(QStringLiteral("active")) || lower.contains(QStringLiteral("running")) ||
               lower.contains(QStringLiteral("starting")) || lower.contains(QStringLiteral("validating")) ||
               lower.contains(QStringLiteral("extracting")) || lower.contains(QStringLiteral("importing")) ||
               lower.contains(QStringLiteral("preparing")) || lower.contains(QStringLiteral("removing")) ||
               lower.contains(QStringLiteral("optimiz")) || lower.contains(QStringLiteral("aot"))) {
      resolvedTone = 0; // Blue
    } else {
      resolvedTone = 1; // Green
    }
  }

  const StudioTheme::PillTone tone =
      resolvedTone == 0 ? StudioTheme::PillTone::Blue
      : resolvedTone == 1 ? StudioTheme::PillTone::Green
      : resolvedTone == 2 ? StudioTheme::PillTone::Amber
      : resolvedTone == 3 ? StudioTheme::PillTone::Pink
                          : StudioTheme::PillTone::Gray;
  if (m_chromeStatePill) {
    m_chromeStatePill->setMaximumWidth(400);
    m_chromeStatePill->setToolTip(clean);
    const QString shown = m_chromeStatePill->fontMetrics().elidedText(clean, Qt::ElideMiddle, 376);
    m_chromeStatePill->setText(shown);
    StudioTheme::setPillTone(m_chromeStatePill, tone);
  }
}

void MainWindow::switchToPage(int index) {
  if (!m_stackedWidget || index < 0 || index >= m_stackedWidget->count())
    return;

  static const char* const kIconNames[] = {
      "dashboard", "display", "rom", "snap", "layers",
      "settings", "logs", "shell", "task"
  };

  if (m_railGroup) {
    if (QAbstractButton *btn = m_railGroup->button(index)) {
      btn->setChecked(true);
    }
    for (int i = 0; i < m_railIndicators.size(); ++i) {
      if (m_railIndicators[i]) m_railIndicators[i]->setVisible(i == index);
      if (QAbstractButton *b = m_railGroup->button(i)) {
        b->setIcon(StudioTheme::icon(
            QString::fromLatin1(kIconNames[i]),
            i == index ? QColor("#A9CDFF") : QColor(StudioTheme::kTextMuted),
            20));
      }
    }
  }

  m_stackedWidget->setCurrentIndex(index);
  attachStatusPillToPage(index);

  if (index == 0) {
    updateDashboardStats();
  } else if (index == 1) {
    if (m_displayTelemetryTimer && m_vmManager && m_vmManager->isVmRunning()) {
      m_displayTelemetryTimer->start();
      m_vmManager->requestGuestSystemSnapshot();
    }
  } else if (index == 2) {
    loadRomsList();
  } else if (index == 3) {
    if (m_snapshotsTable && m_snapshotsTable->rowCount() == 0) {
      refreshSnapshotsList();
    }
  } else if (index == 4) {
    refreshOverlayInventory();
  } else if (index == 6) {
    refreshLogPanel();
  }

  if (index != 1 && m_displayTelemetryTimer) {
    m_displayTelemetryTimer->stop();
  }
}

void MainWindow::setupDisplayPage() {
  auto *page = new QWidget(this);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(24, 14, 24, 14);
  layout->setSpacing(10);

  m_detachDisplayBtn = StudioTheme::makeIconButton(
      QStringLiteral("open"), QStringLiteral("Detach display"), 36, page);
  m_detachDisplayBtn->setObjectName(QStringLiteral("primaryActionButton"));
  m_detachDisplayBtn->setStyleSheet(QStringLiteral("QPushButton { padding: 0; border-radius: 9px; }"));
  m_detachDisplayBtn->setIcon(StudioTheme::icon(QStringLiteral("open"), QColor(QStringLiteral("#14243B")), 18));
  connect(m_detachDisplayBtn, &QPushButton::clicked, this, [this]() {
    if (m_detachedDisplayWindow) {
      reDockDisplayViewport();
    } else {
      detachDisplayViewport();
    }
  });

  layout->addWidget(StudioTheme::makePageHeader(
      QStringLiteral("Workspace / Guest console"),
      QStringLiteral("Display"),
      QStringLiteral("Android framebuffer and device controls."),
      {m_detachDisplayBtn},
      page,
      nullptr,
      &m_displaySubtitleLabel));

  // Display Toolbar Card
  auto *toolbarCard = new QFrame(page);
  toolbarCard->setObjectName(QStringLiteral("studioCard"));
  auto *barLay = new QHBoxLayout(toolbarCard);
  barLay->setContentsMargins(12, 9, 12, 9);
  barLay->setSpacing(8);

  m_displayGraphicsCombo = new QComboBox(toolbarCard);
  populateGraphicsCombo(m_displayGraphicsCombo);
  m_displayGraphicsCombo->setToolTip(QStringLiteral("Switchable Graphics Backend"));
  connect(m_displayGraphicsCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onGraphicsModeChanged);
  barLay->addWidget(m_displayGraphicsCombo);

  m_displayCoresCombo = new QComboBox(toolbarCard);
  populateCoresCombo(m_displayCoresCombo);
  m_displayCoresCombo->setToolTip(QStringLiteral("Virtual CPU Core Count"));
  connect(m_displayCoresCombo,
          QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &MainWindow::onCpuCoresChanged);
  barLay->addWidget(m_displayCoresCombo);

  auto *sep = new QFrame(toolbarCard);
  sep->setFixedSize(1, 22);
  sep->setStyleSheet(QStringLiteral("background-color: #30343E;"));
  barLay->addWidget(sep);

  m_displayResPill = StudioTheme::makePill(
      QString::fromStdString(core::ConfigManager::getDisplayResolution()).replace('x', QStringLiteral(" × ")),
      StudioTheme::PillTone::Gray, toolbarCard);
  barLay->addWidget(m_displayResPill);

  m_displayFpsLabel = StudioTheme::makePill(QStringLiteral("0.0 FPS · SW"), StudioTheme::PillTone::Gray, toolbarCard);
  barLay->addWidget(m_displayFpsLabel);

  m_displayFrameGenCombo = new QComboBox(toolbarCard);
  m_displayFrameGenCombo->addItem(QStringLiteral("FG: Off"), 0);
  m_displayFrameGenCombo->addItem(QStringLiteral("FG: 2x"), 1);
  m_displayFrameGenCombo->addItem(QStringLiteral("FG: 3x"), 2);
  m_displayFrameGenCombo->setToolTip(QStringLiteral("Host GPU optical-flow frame generation (Off / 2x / 3x)"));
  connect(m_displayFrameGenCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, &MainWindow::onFrameGenModeChanged);
  barLay->addWidget(m_displayFrameGenCombo);

  barLay->addStretch();

  m_aotBtn = StudioTheme::makeIconButton(QStringLiteral("spark"), QStringLiteral("Optimize Apps (AOT)"), 34, toolbarCard);
  m_aotBtn->setEnabled(false);
  connect(m_aotBtn, &QPushButton::clicked, this, &MainWindow::onAotOptimizeClicked);
  barLay->addWidget(m_aotBtn);

  auto *navPathsBtn = StudioTheme::makeIconButton(QStringLiteral("layers"), QStringLiteral("Navigation Paths"), 34, toolbarCard);
  connect(navPathsBtn, &QPushButton::clicked, this, &MainWindow::openNavigationPathsDialog);
  barLay->addWidget(navPathsBtn);

  auto *adbShellBtn = StudioTheme::makeIconButton(QStringLiteral("shell"), QStringLiteral("Open ADB Shell & Command DB"), 34, toolbarCard);
  connect(adbShellBtn, &QPushButton::clicked, this, [this]() {
    switchToPage(7);
    if (m_shellPanel && m_vmManager && m_vmManager->isVmRunning()) {
      m_shellPanel->reconnectAdbShell();
    }
  });
  barLay->addWidget(adbShellBtn);

  m_displayLaunchBtn = StudioTheme::makeStudioButton(
      QStringLiteral("play"), QStringLiteral("Launch VM"), QStringLiteral("primary"), toolbarCard);
  connect(m_displayLaunchBtn, &QPushButton::clicked, this, &MainWindow::onLaunchClicked);
  barLay->addWidget(m_displayLaunchBtn);

  layout->addWidget(toolbarCard);

  // Split: Phone Stage + Right Sidebar Stack
  auto *splitRow = new QHBoxLayout();
  splitRow->setSpacing(14);

  auto *stageCard = new QWidget(page);
  stageCard->setStyleSheet(QStringLiteral("background: transparent; border: 0;"));
  m_displayContainerLayout = new QHBoxLayout(stageCard);
  m_displayContainerLayout->setContentsMargins(0, 0, 0, 0);
  m_displayContainerLayout->setSpacing(12);
  m_displayContainerLayout->addWidget(m_displayViewport, 1);

  m_hardwareButtonWidget = new HardwareButtonWidget(stageCard);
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
    const QString stateStr = pressed ? QStringLiteral("DOWN") : QStringLiteral("UP");
    m_hardwareButtonWidget->updateHardwareState(keyName, linuxCode, s_irqCounter, stateStr);
    if (m_inspectKeyLabel) m_inspectKeyLabel->setText(keyName);
    if (m_inspectCodeLabel) m_inspectCodeLabel->setText(QString::number(linuxCode));
    if (m_inspectIrqLabel) m_inspectIrqLabel->setText(QString::number(s_irqCounter));
    if (m_inspectStatusLabel) m_inspectStatusLabel->setText(stateStr);
    if (m_inspectStatePill) {
      m_inspectStatePill->setText(stateStr);
      StudioTheme::setPillTone(m_inspectStatePill,
                               pressed ? StudioTheme::PillTone::Pink
                                       : StudioTheme::PillTone::Green);
    }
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
  splitRow->addWidget(stageCard, 22);

  // Right Sidebar Stack
  auto *sideCol = new QWidget(page);
  sideCol->setMinimumWidth(265);
  sideCol->setMaximumWidth(350);
  auto *sideLay = new QVBoxLayout(sideCol);
  sideLay->setContentsMargins(0, 0, 0, 0);
  sideLay->setSpacing(10);

  // Card 1: Android activity
  m_displayActPill = StudioTheme::makePill(QStringLiteral("Stopped"), StudioTheme::PillTone::Gray, sideCol);
  QVBoxLayout *actLay = nullptr;
  auto *actCard = StudioTheme::makeCard(QStringLiteral("Android activity"), m_displayActPill, sideCol, &actLay);

  auto *cpuHead = new QHBoxLayout();
  auto *cpuCap = new QLabel(QStringLiteral("CPU UTILIZATION"), actCard);
  cpuCap->setObjectName(QStringLiteral("studioCap"));
  m_displayCpuNowLabel = new QLabel(QStringLiteral("0.0%"), actCard);
  m_displayCpuNowLabel->setStyleSheet(QStringLiteral("color: #8AB7FF; font-weight: 700;"));
  cpuHead->addWidget(cpuCap, 1);
  cpuHead->addWidget(m_displayCpuNowLabel);
  actLay->addLayout(cpuHead);

  m_displayCpuSpark = new StudioTheme::StudioSparklineWidget(QColor(StudioTheme::kAccentBlue), actCard);
  actLay->addWidget(m_displayCpuSpark);

  auto *axisRow = new QHBoxLayout();
  for (const char* lbl : {"-60 s", "-30 s", "Now"}) {
    auto *a = new QLabel(QString::fromLatin1(lbl), actCard);
    a->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 10px;"));
    axisRow->addWidget(a);
    if (QString::fromLatin1(lbl) != QLatin1String("Now")) axisRow->addStretch();
  }
  actLay->addLayout(axisRow);

  m_displayFgLabel = new QLabel(QStringLiteral("VM Idle"), actCard);
  m_displayFgLabel->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 12px;"));
  actLay->addWidget(StudioTheme::makeListRow(
      QStringLiteral("Guest state"), QStringLiteral("Android OS status"),
      StudioTheme::makeTileIcon(QStringLiteral("task"), false, 34, actCard),
      m_displayFgLabel, true, actCard));

  m_displayMemPill = StudioTheme::makePill(QStringLiteral("0%"), StudioTheme::PillTone::Pink, actCard);
  m_displayMemLabel = new QLabel(QStringLiteral("0.00 / 2.00 GiB"), actCard);
  m_displayMemLabel->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 12px;"));
  auto *memRow = new QWidget(actCard);
  auto *memRowLay = new QHBoxLayout(memRow);
  memRowLay->setContentsMargins(0, 8, 0, 8);
  memRowLay->setSpacing(10);
  auto *memTextCol = new QVBoxLayout();
  memTextCol->setSpacing(2);
  auto *memT = new QLabel(QStringLiteral("Guest memory"), memRow);
  memT->setStyleSheet(QStringLiteral("font-weight: 600;"));
  memTextCol->addWidget(memT);
  memTextCol->addWidget(m_displayMemLabel);
  memRowLay->addLayout(memTextCol, 1);
  memRowLay->addWidget(m_displayMemPill);
  actLay->addWidget(memRow);

  auto *openTaskBtn = StudioTheme::makeStudioButton(
      QStringLiteral("arrow"), QStringLiteral("Open Task Manager"), QString(), actCard);
  connect(openTaskBtn, &QPushButton::clicked, this, [this]() { switchToPage(8); });
  actLay->addWidget(openTaskBtn);
  sideLay->addWidget(actCard);

  // Card 2: Input inspector
  m_inspectStatePill = StudioTheme::makePill(QStringLiteral("Ready"), StudioTheme::PillTone::Gray, sideCol);
  QVBoxLayout *inspLay = nullptr;
  auto *inspCard = StudioTheme::makeCard(QStringLiteral("Input inspector"), m_inspectStatePill, sideCol, &inspLay);
  QList<QLabel*> inspVals;
  inspLay->addWidget(StudioTheme::makeKeyValueGrid(
      {{QStringLiteral("Key"), QStringLiteral("None")},
       {QStringLiteral("Code"), QStringLiteral("—")},
       {QStringLiteral("IRQs"), QStringLiteral("0")},
       {QStringLiteral("Last state"), QStringLiteral("IDLE")}},
      inspCard, &inspVals));
  m_inspectKeyLabel = inspVals[0];
  m_inspectCodeLabel = inspVals[1];
  m_inspectIrqLabel = inspVals[2];
  m_inspectStatusLabel = inspVals[3];
  for (QLabel *lbl : inspVals) {
    lbl->setObjectName(QStringLiteral("studioInspectCode"));
    lbl->setStyleSheet(QStringLiteral("color: #8AB7FF; font-family: 'Consolas', monospace; font-weight: 600;"));
  }
  sideLay->addWidget(inspCard);
  sideLay->addStretch();

  splitRow->addWidget(sideCol, 10);
  layout->addLayout(splitRow, 1);

  m_stackedWidget->addWidget(page);
}

void MainWindow::setupDashboardPage() {
  auto *scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);

  auto *page = new QWidget(scroll);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(28, 24, 28, 24);
  layout->setSpacing(14);

  auto *refreshBtn = StudioTheme::makeStudioButton(
      QStringLiteral("refresh"), QStringLiteral("Refresh"), QString(), page);
  connect(refreshBtn, &QPushButton::clicked, this, &MainWindow::updateDashboardStats);

  auto *openDisplayBtn = StudioTheme::makeStudioButton(
      QStringLiteral("display"), QStringLiteral("Open display"), QString(), page);
  connect(openDisplayBtn, &QPushButton::clicked, this, [this]() { switchToPage(1); });

  m_dashLaunchBtn = StudioTheme::makeStudioButton(
      QStringLiteral("play"), QStringLiteral("Launch Android VM"), QStringLiteral("primary"), page);
  connect(m_dashLaunchBtn, &QPushButton::clicked, this, &MainWindow::onLaunchClicked);

  layout->addWidget(StudioTheme::makePageHeader(
      QStringLiteral("Overview / Windows & Android"),
      QStringLiteral("Dashboard"),
      QStringLiteral("Health, storage and hardware for your Android workspace."),
      {refreshBtn, openDisplayBtn, m_dashLaunchBtn},
      page));

  // 4 Stat KPI Cards
  auto *statRow = new QHBoxLayout();
  statRow->setSpacing(14);
  m_statRomsCard = new StudioTheme::StudioStatCard(
      QStringLiteral("Installed ROMs"), QStringLiteral("rom"), QStringLiteral("0"), QStringLiteral("Scanning..."), false, page);
  connect(m_statRomsCard, &QPushButton::clicked, this, [this]() { switchToPage(2); });

  m_statDrivesCard = new StudioTheme::StudioStatCard(
      QStringLiteral("Windows free space"), QStringLiteral("disk"), QStringLiteral("—"), QStringLiteral("Detecting drives..."), true, page);
  connect(m_statDrivesCard, &QPushButton::clicked, this, &MainWindow::showWindowsDrivesDialog);

  m_statHardwareCard = new StudioTheme::StudioStatCard(
      QStringLiteral("Windows hardware"), QStringLiteral("chip"), QStringLiteral("—"), QStringLiteral("Detecting host CPU..."), false, page);
  connect(m_statHardwareCard, &QPushButton::clicked, this, &MainWindow::showWindowsHardwareDialog);

  m_statHealthCard = new StudioTheme::StudioStatCard(
      QStringLiteral("Android partitions"), QStringLiteral("health"), QStringLiteral("Ready"), QStringLiteral("Click to inspect storage"), true, page);
  connect(m_statHealthCard, &QPushButton::clicked, this, &MainWindow::openStorageHealthDialog);

  statRow->addWidget(m_statRomsCard, 1);
  statRow->addWidget(m_statDrivesCard, 1);
  statRow->addWidget(m_statHardwareCard, 1);
  statRow->addWidget(m_statHealthCard, 1);
  layout->addLayout(statRow);

  // 2-Column Grid (1.25 : 1)
  auto *cols = new QHBoxLayout();
  cols->setSpacing(14);

  auto *leftCol = new QVBoxLayout();
  leftCol->setSpacing(14);

  // Left Card 1: Android partition health
  m_dashPartPill = StudioTheme::makePill(QStringLiteral("Ready"), StudioTheme::PillTone::Green, page);
  QVBoxLayout *partBody = nullptr;
  auto *partCard = StudioTheme::makeCard(QStringLiteral("Android partition health"), m_dashPartPill, page, &partBody);
  m_dashPartitionsHost = new QVBoxLayout();
  m_dashPartitionsHost->setSpacing(0);
  partBody->addLayout(m_dashPartitionsHost);

  auto *partFooter = new QHBoxLayout();
  auto *partHint = new QLabel(QStringLiteral("Live capacity from active ROM partitions & persistent storage"), partCard);
  partHint->setObjectName(QStringLiteral("studioMuted"));
  partHint->setWordWrap(true);
  auto *healthBtn = StudioTheme::makeStudioButton(QStringLiteral("health"), QStringLiteral("View health check"), QString(), partCard);
  connect(healthBtn, &QPushButton::clicked, this, &MainWindow::openStorageHealthDialog);
  partFooter->addWidget(partHint, 1);
  partFooter->addWidget(healthBtn);
  partBody->addLayout(partFooter);
  leftCol->addWidget(partCard);

  // Left Card 2: Windows storage
  m_dashDrivesPill = StudioTheme::makePill(QStringLiteral("0 drives"), StudioTheme::PillTone::Gray, page);
  QVBoxLayout *drivesBody = nullptr;
  auto *drivesCard = StudioTheme::makeCard(QStringLiteral("Windows storage"), m_dashDrivesPill, page, &drivesBody);
  m_dashDrivesHost = new QVBoxLayout();
  m_dashDrivesHost->setSpacing(0);
  drivesBody->addLayout(m_dashDrivesHost);

  auto *drivesFooter = new QHBoxLayout();
  auto *drivesHint = new QLabel(QStringLiteral("Host free space, not Android filesystem capacity"), drivesCard);
  drivesHint->setObjectName(QStringLiteral("studioMuted"));
  drivesHint->setWordWrap(true);
  auto *driveDetailsBtn = StudioTheme::makeStudioButton(QStringLiteral("open"), QStringLiteral("Drive details"), QString(), drivesCard);
  connect(driveDetailsBtn, &QPushButton::clicked, this, &MainWindow::showWindowsDrivesDialog);
  drivesFooter->addWidget(drivesHint, 1);
  drivesFooter->addWidget(driveDetailsBtn);
  drivesBody->addLayout(drivesFooter);
  leftCol->addWidget(drivesCard);
  leftCol->addStretch();

  // Right Column
  auto *rightCol = new QVBoxLayout();
  rightCol->setSpacing(14);

  // Right Card 1: Installed ROM
  m_dashRomPill = StudioTheme::makePill(QStringLiteral("Ready"), StudioTheme::PillTone::Green, page);
  QVBoxLayout *romBody = nullptr;
  auto *romCard = StudioTheme::makeCard(QStringLiteral("Installed ROM"), m_dashRomPill, page, &romBody);

  auto *romIdRow = new QHBoxLayout();
  romIdRow->setSpacing(12);
  romIdRow->addWidget(StudioTheme::makeTileIcon(QStringLiteral("rom"), true, 34, romCard));
  auto *romIdCol = new QVBoxLayout();
  romIdCol->setSpacing(2);
  m_dashRomTitleLabel = new QLabel(QStringLiteral("No ROM installed"), romCard);
  m_dashRomTitleLabel->setStyleSheet(QStringLiteral("font-weight: 700; font-size: 14px;"));
  m_dashRomSubLabel = new QLabel(QStringLiteral("Install a ROM package from the ROMs tab"), romCard);
  m_dashRomSubLabel->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 12px;"));
  romIdCol->addWidget(m_dashRomTitleLabel);
  romIdCol->addWidget(m_dashRomSubLabel);
  romIdRow->addLayout(romIdCol, 1);
  romBody->addLayout(romIdRow);

  romBody->addWidget(StudioTheme::makeKeyValueGrid(
      {{QStringLiteral("Device"), QStringLiteral("—")},
       {QStringLiteral("Codename"), QStringLiteral("—")},
       {QStringLiteral("Android"), QStringLiteral("—")},
       {QStringLiteral("Architecture"), QStringLiteral("ARM64")},
       {QStringLiteral("Guest memory"), QStringLiteral("2 GB")},
       {QStringLiteral("Guest CPU"), QStringLiteral("4 vCPUs")},
       {QStringLiteral("Graphics"), QStringLiteral("ANGLE D3D11")},
       {QStringLiteral("Display"), QStringLiteral("720 × 1560")}},
      romCard, &m_dashRomSpecValues));

  auto *romBtnRow = new QHBoxLayout();
  auto *romDetailsBtn = StudioTheme::makeStudioButton(QStringLiteral("arrow"), QStringLiteral("ROM details"), QString(), romCard);
  connect(romDetailsBtn, &QPushButton::clicked, this, [this]() { switchToPage(2); });
  romBtnRow->addWidget(romDetailsBtn);
  romBtnRow->addStretch();
  romBody->addLayout(romBtnRow);
  rightCol->addWidget(romCard);

  // Right Card 2: Guest runtime & quick controls
  m_dashRuntimePill = StudioTheme::makePill(QStringLiteral("Configured"), StudioTheme::PillTone::Gray, page);
  QVBoxLayout *rtBody = nullptr;
  auto *rtCard = StudioTheme::makeCard(QStringLiteral("Guest runtime"), m_dashRuntimePill, page, &rtBody);
  QWidget *rtHost = rtBody->parentWidget();

  rtBody->addWidget(StudioTheme::makeListRow(
      QStringLiteral("QEMU · TCG / MTTCG"),
      QStringLiteral("Windows x64 host → ARM64 guest"),
      StudioTheme::makeTileIcon(QStringLiteral("chip"), false, 34, rtHost),
      nullptr, true, rtHost));

  auto *storRow = StudioTheme::makeListRow(
      QStringLiteral("Active storage"),
      QFileInfo(AndroidStorageManager::configuredMainOverlayPath()).fileName(),
      StudioTheme::makeTileIcon(QStringLiteral("layers"), true, 34, rtHost),
      nullptr, true, rtHost);
  rtBody->addWidget(storRow);

  m_dashGraphicsCombo = new QComboBox(rtHost);
  populateGraphicsCombo(m_dashGraphicsCombo);
  connect(m_dashGraphicsCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, &MainWindow::onGraphicsModeChanged);
  rtBody->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Graphics"), QStringLiteral("GPU renderer backend"),
      m_dashGraphicsCombo, rtHost));

  m_dashCoresCombo = new QComboBox(rtHost);
  populateCoresCombo(m_dashCoresCombo);
  connect(m_dashCoresCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, &MainWindow::onCpuCoresChanged);
  rtBody->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Virtual CPU cores"), QStringLiteral("PSCI SMP count"),
      m_dashCoresCombo, rtHost));

  m_dashSnapshotCombo = new QComboBox(rtHost);
  connect(m_dashSnapshotCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, &MainWindow::onSnapshotChanged);
  rtBody->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Snapshot target"), QStringLiteral("Applies in development mode"),
      m_dashSnapshotCombo, rtHost));

  m_dashBootModeLabel = new QLabel(QString(), rtHost);
  m_dashBootModeLabel->setObjectName(QStringLiteral("studioMuted"));
  m_dashBootModeLabel->setWordWrap(true);
  rtBody->addWidget(m_dashBootModeLabel);

  rightCol->addWidget(rtCard);
  rightCol->addStretch();

  cols->addLayout(leftCol, 5);
  cols->addLayout(rightCol, 4);
  layout->addLayout(cols);

  scroll->setWidget(page);
  m_stackedWidget->addWidget(scroll);
}

QList<MainWindow::HostDriveInfo> MainWindow::collectHostDrives() const {
  QList<HostDriveInfo> result;
  QSet<QString> seenRoots;
  for (const QStorageInfo &vol : QStorageInfo::mountedVolumes()) {
    if (!vol.isValid() || !vol.isReady() || vol.bytesTotal() <= 0)
      continue;
    const QString root = QDir::cleanPath(vol.rootPath()).toUpper();
    if (root.isEmpty() || seenRoots.contains(root))
      continue;
    seenRoots.insert(root);
    HostDriveInfo info;
    info.driveLetter = root.left(2);
    info.label = vol.displayName().isEmpty() ? QStringLiteral("Local Volume") : vol.displayName();
    if (info.label.compare(info.driveLetter, Qt::CaseInsensitive) == 0 ||
        info.label.compare(root, Qt::CaseInsensitive) == 0) {
      info.label = QStringLiteral("Local Disk");
    }
    info.totalGb = vol.bytesTotal() / (1024LL * 1024LL * 1024LL);
    info.freeGb = vol.bytesAvailable() / (1024LL * 1024LL * 1024LL);
    const qint64 used = qMax<qint64>(0, vol.bytesTotal() - vol.bytesAvailable());
    info.usedPercent = qBound(0, static_cast<int>((used * 100LL) / qMax<qint64>(1, vol.bytesTotal())), 100);
    result.append(info);
  }
  return result;
}

void MainWindow::refreshDashboardPartitions(const std::vector<RomMetadata> &roms) {
  if (!m_dashPartitionsHost) return;
  while (QLayoutItem *item = m_dashPartitionsHost->takeAt(0)) {
    if (QWidget *w = item->widget()) w->deleteLater();
    delete item;
  }

  QString romDir;
  if (!m_activeRomDir.isEmpty()) {
    romDir = m_activeRomDir;
  } else if (!roms.empty()) {
    romDir = core::RuntimeAssetManifest::runtimeDirectory() + "/roms/" +
             QString::fromStdString(roms[0].name);
  }

  struct PartRow {
    QString name;
    QString fsType;
    double usedGiB = 0.0;
    double totalGiB = 0.0;
    int pct = 0;
    bool present = false;
    bool pink = false;
  };
  QList<PartRow> rows;

  const auto fileGiB = [](const QString &path) -> double {
    QFileInfo fi(path);
    return fi.exists() ? static_cast<double>(fi.size()) / (1024.0 * 1024.0 * 1024.0) : 0.0;
  };

  const QString sysPath = romDir.isEmpty() ? QString() : QDir(romDir).filePath(QStringLiteral("system.img"));
  const QString venPath = romDir.isEmpty() ? QString() : QDir(romDir).filePath(QStringLiteral("vendor.img"));
  const std::string selOverlay = core::ConfigManager::getSelectedMainStorageOverlay();
  const QString dataPath = selOverlay.empty() ? AndroidStorageManager::configuredMainOverlayPath()
                                              : QString::fromStdString(selOverlay);

  const double sysG = fileGiB(sysPath);
  rows.append({QStringLiteral("/system"), QStringLiteral("ext4"), sysG, std::max(0.5, sysG),
               sysG > 0.0 ? 92 : 0, QFileInfo::exists(sysPath), false});

  const double venG = fileGiB(venPath);
  rows.append({QStringLiteral("/vendor"), QStringLiteral("ext4"), venG, std::max(0.5, venG),
               venG > 0.0 ? 88 : 0, QFileInfo::exists(venPath), false});

  const qint64 dataAlloc = allocatedFileBytes(dataPath);
  const double dataAllocG = static_cast<double>(dataAlloc) / (1024.0 * 1024.0 * 1024.0);
  const double dataVirtG = 24.0;
  rows.append({QStringLiteral("/userdata"), QStringLiteral("qcow2"), dataAllocG, dataVirtG,
               qBound(0, static_cast<int>((dataAllocG / dataVirtG) * 100.0), 100),
               QFileInfo::exists(dataPath), true});

  int okCount = 0;
  for (int i = 0; i < rows.size(); ++i) {
    const PartRow &r = rows[i];
    if (r.present) ++okCount;

    auto *rowFrame = new QFrame();
    rowFrame->setObjectName(QStringLiteral("studioRowDivider"));
    rowFrame->setStyleSheet(i + 1 < rows.size()
        ? QStringLiteral("QFrame#studioRowDivider { border: 0; border-bottom: 1px solid #2C3038; background: transparent; }")
        : QStringLiteral("QFrame#studioRowDivider { border: 0; background: transparent; }"));
    auto *grid = new QHBoxLayout(rowFrame);
    grid->setContentsMargins(0, 10, 0, 10);
    grid->setSpacing(12);

    auto *nameCol = new QVBoxLayout();
    nameCol->setSpacing(1);
    auto *pn = new QLabel(r.name, rowFrame);
    pn->setFixedWidth(84);
    pn->setStyleSheet(QStringLiteral("font-weight: 700;"));
    auto *pfs = new QLabel(r.fsType, rowFrame);
    pfs->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 11px;"));
    nameCol->addWidget(pn);
    nameCol->addWidget(pfs);
    grid->addLayout(nameCol);

    auto *barCol = new QVBoxLayout();
    barCol->setSpacing(5);
    auto *unitsRow = new QHBoxLayout();
    auto *uLbl = new QLabel(QStringLiteral("%1 / %2 GiB").arg(r.usedGiB, 0, 'f', 2).arg(r.totalGiB, 0, 'f', 1), rowFrame);
    uLbl->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 11px;"));
    auto *pctLbl = new QLabel(QStringLiteral("%1% used").arg(r.pct), rowFrame);
    pctLbl->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 11px;"));
    unitsRow->addWidget(uLbl);
    unitsRow->addStretch();
    unitsRow->addWidget(pctLbl);
    barCol->addLayout(unitsRow);
    barCol->addWidget(new StudioTheme::StudioBarWidget(r.pct, r.pink, rowFrame));
    grid->addLayout(barCol, 1);

    auto *statusPill = StudioTheme::makePill(
        r.present ? QStringLiteral("Ready") : QStringLiteral("Missing"),
        r.present ? StudioTheme::PillTone::Green : StudioTheme::PillTone::Pink,
        rowFrame);
    grid->addWidget(statusPill);
    m_dashPartitionsHost->addWidget(rowFrame);
  }

  if (m_dashPartPill) {
    m_dashPartPill->setText(m_lastHealthChecked ? m_lastHealthText
                                                : QStringLiteral("%1/%2 ready").arg(okCount).arg(rows.size()));
    StudioTheme::setPillTone(m_dashPartPill,
                             okCount == rows.size() ? StudioTheme::PillTone::Green
                                                    : StudioTheme::PillTone::Amber);
  }
  if (m_statHealthCard) {
    m_statHealthCard->setStatData(
        m_lastHealthChecked ? m_lastHealthText : QStringLiteral("%1/%2 Ready").arg(okCount).arg(rows.size()),
        QStringLiteral("%1 storage targets tracked").arg(rows.size()));
  }
}

void MainWindow::refreshDashboardDrives(const QList<HostDriveInfo> &drives) {
  if (!m_dashDrivesHost) return;
  while (QLayoutItem *item = m_dashDrivesHost->takeAt(0)) {
    if (QWidget *w = item->widget()) w->deleteLater();
    delete item;
  }

  qint64 totalFreeGb = 0;
  for (const auto &d : drives) totalFreeGb += d.freeGb;
  if (m_statDrivesCard) {
    m_statDrivesCard->setStatData(
        QStringLiteral("%1 GB").arg(totalFreeGb),
        QStringLiteral("Across %1 detected drive%2").arg(drives.size()).arg(drives.size() == 1 ? "" : "s"));
  }
  if (m_dashDrivesPill) {
    m_dashDrivesPill->setText(QStringLiteral("%1 drive%2").arg(drives.size()).arg(drives.size() == 1 ? "" : "s"));
  }

  const int showCount = std::min<int>(drives.size(), 4);
  for (int i = 0; i < showCount; ++i) {
    const HostDriveInfo &d = drives[i];
    auto *rowFrame = new QFrame();
    rowFrame->setObjectName(QStringLiteral("studioRowDivider"));
    rowFrame->setStyleSheet(i + 1 < showCount
        ? QStringLiteral("QFrame#studioRowDivider { border: 0; border-bottom: 1px solid #2C3038; background: transparent; }")
        : QStringLiteral("QFrame#studioRowDivider { border: 0; background: transparent; }"));
    auto *rowLay = new QHBoxLayout(rowFrame);
    rowLay->setContentsMargins(0, 10, 0, 10);
    rowLay->setSpacing(10);
    rowLay->addWidget(StudioTheme::makeTileIcon(QStringLiteral("disk"), i % 2 == 1, 30, rowFrame));

    auto *col = new QVBoxLayout();
    col->setSpacing(6);
    auto *hdr = new QHBoxLayout();
    auto *name = new QLabel(QStringLiteral("%1  %2").arg(d.driveLetter, d.label), rowFrame);
    name->setStyleSheet(QStringLiteral("font-weight: 650;"));
    auto *cap = new QLabel(QStringLiteral("%1 GB free / %2 GB").arg(d.freeGb).arg(d.totalGb), rowFrame);
    cap->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 11px;"));
    hdr->addWidget(name);
    hdr->addStretch();
    hdr->addWidget(cap);
    col->addLayout(hdr);
    col->addWidget(new StudioTheme::StudioBarWidget(d.usedPercent, i % 2 == 1, rowFrame));
    rowLay->addLayout(col, 1);

    m_dashDrivesHost->addWidget(rowFrame);
  }
}

void MainWindow::showWindowsDrivesDialog() {
  const auto drives = collectHostDrives();
  QDialog dlg(this);
  dlg.setWindowTitle(QStringLiteral("Windows drives"));
  dlg.setStyleSheet(StudioTheme::masterStyleSheet());
  dlg.resize(480, 320);
  auto *lay = new QVBoxLayout(&dlg);
  lay->setContentsMargins(20, 18, 20, 18);
  lay->setSpacing(12);

  auto *desc = new QLabel(QStringLiteral("Detected local Windows volumes and available storage capacity."), &dlg);
  desc->setObjectName(QStringLiteral("studioMuted"));
  lay->addWidget(desc);

  for (int i = 0; i < drives.size(); ++i) {
    const auto &d = drives[i];
    auto *bar = new StudioTheme::StudioBarWidget(d.usedPercent, i % 2 == 1, &dlg);
    auto *right = new QWidget(&dlg);
    auto *rl = new QVBoxLayout(right);
    rl->setContentsMargins(0, 0, 0, 0);
    rl->setSpacing(4);
    auto *lbl = new QLabel(QStringLiteral("%1 GB free / %2 GB (%3% used)").arg(d.freeGb).arg(d.totalGb).arg(d.usedPercent), right);
    lbl->setStyleSheet(QStringLiteral("color: #ADB4C0; font-size: 11px;"));
    rl->addWidget(lbl);
    rl->addWidget(bar);
    lay->addWidget(StudioTheme::makeListRow(
        QStringLiteral("%1 %2").arg(d.driveLetter, d.label),
        QString(),
        StudioTheme::makeTileIcon(QStringLiteral("disk"), i % 2 == 1, 30, &dlg),
        right, i + 1 < drives.size(), &dlg));
  }
  lay->addStretch();
  auto *closeBtn = StudioTheme::makeStudioButton(QStringLiteral("check"), QStringLiteral("Close"), QStringLiteral("primary"), &dlg);
  connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
  lay->addWidget(closeBtn, 0, Qt::AlignRight);
  dlg.exec();
}

void MainWindow::showWindowsHardwareDialog() {
  qint64 hostRamGb = 0;
#ifdef Q_OS_WIN
  MEMORYSTATUSEX mem{};
  mem.dwLength = sizeof(mem);
  if (GlobalMemoryStatusEx(&mem)) {
    hostRamGb = static_cast<qint64>(std::llround(static_cast<double>(mem.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0)));
  }
#endif
  const unsigned int threads = std::max(1u, std::thread::hardware_concurrency());

  QDialog dlg(this);
  dlg.setWindowTitle(QStringLiteral("Windows hardware"));
  dlg.setStyleSheet(StudioTheme::masterStyleSheet());
  dlg.resize(440, 260);
  auto *lay = new QVBoxLayout(&dlg);
  lay->setContentsMargins(20, 18, 20, 18);
  lay->setSpacing(12);

  auto *desc = new QLabel(QStringLiteral("Detected host capabilities vs current guest VM allocation."), &dlg);
  desc->setObjectName(QStringLiteral("studioMuted"));
  lay->addWidget(desc);

  lay->addWidget(StudioTheme::makeKeyValueGrid(
      {{QStringLiteral("Host RAM"), hostRamGb > 0 ? QStringLiteral("%1 GB").arg(hostRamGb) : QStringLiteral("Unknown")},
       {QStringLiteral("Host CPU threads"), QStringLiteral("%1 logical threads").arg(threads)},
       {QStringLiteral("Guest allocation"), QStringLiteral("%1 MB · %2 vCPUs")
                                                .arg(core::ConfigManager::getMemoryMb())
                                                .arg(core::ConfigManager::getCpuCores())},
       {QStringLiteral("Graphics backend"), graphicsDisplayName(core::ConfigManager::getGraphicsMode())}},
      &dlg));
  lay->addStretch();
  auto *closeBtn = StudioTheme::makeStudioButton(QStringLiteral("check"), QStringLiteral("Close"), QStringLiteral("primary"), &dlg);
  connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
  lay->addWidget(closeBtn, 0, Qt::AlignRight);
  dlg.exec();
}

void MainWindow::updateDashboardStats() {
  const auto roms = m_romManager->getInstalledRoms();
  if (m_statRomsCard) {
    const QString sub = roms.empty()
        ? QStringLiteral("No ROM packages installed")
        : QStringLiteral("%1 · Android %2")
              .arg(QString::fromStdString(roms[0].name).section('_', 0, 0),
                   QString::fromStdString(roms[0].androidVersion));
    m_statRomsCard->setStatData(QString::number(roms.size()), sub);
  }

  qint64 hostRamGb = 0;
#ifdef Q_OS_WIN
  MEMORYSTATUSEX mem{};
  mem.dwLength = sizeof(mem);
  if (GlobalMemoryStatusEx(&mem)) {
    hostRamGb = static_cast<qint64>(std::llround(static_cast<double>(mem.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0)));
  }
#endif
  const unsigned int threads = std::max(1u, std::thread::hardware_concurrency());
  if (m_statHardwareCard) {
    m_statHardwareCard->setStatData(
        hostRamGb > 0 ? QStringLiteral("%1 GB").arg(hostRamGb) : QStringLiteral("x64 Host"),
        QStringLiteral("%1 logical CPU threads").arg(threads));
  }

  refreshDashboardDrives(collectHostDrives());
  refreshDashboardPartitions(roms);

  // Selected or first ROM summary
  int activeIdx = (m_romsTable && m_romsTable->currentRow() >= 0) ? m_romsTable->currentRow() : 0;
  if (activeIdx >= static_cast<int>(roms.size())) activeIdx = 0;
  if (!roms.empty()) {
    const auto &meta = roms[activeIdx];
    const QString romTitle = QString::fromStdString(meta.name);
    if (m_dashRomTitleLabel) m_dashRomTitleLabel->setText(romTitle);
    if (m_dashRomSubLabel) {
      m_dashRomSubLabel->setText(QStringLiteral("%1 · %2")
                                     .arg(QString::fromStdString(meta.codename),
                                          QString::fromStdString(meta.device)));
    }
    if (m_dashRomSpecValues.size() >= 8) {
      m_dashRomSpecValues[0]->setText(QString::fromStdString(meta.device));
      m_dashRomSpecValues[1]->setText(QString::fromStdString(meta.codename));
      m_dashRomSpecValues[2]->setText(QString::fromStdString(meta.androidVersion));
      m_dashRomSpecValues[3]->setText(QString::fromStdString(meta.architecture).toUpper());
      m_dashRomSpecValues[4]->setText(QStringLiteral("%1 MB").arg(core::ConfigManager::getMemoryMb()));
      m_dashRomSpecValues[5]->setText(QStringLiteral("%1 vCPUs").arg(core::ConfigManager::getCpuCores()));
      m_dashRomSpecValues[6]->setText(graphicsDisplayName(core::ConfigManager::getGraphicsMode()));
      m_dashRomSpecValues[7]->setText(
          QString::fromStdString(core::ConfigManager::getDisplayResolution()).replace('x', QStringLiteral(" × ")));
    }
  }
}

void MainWindow::setupRomsPage() {
  auto *scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);

  auto *page = new QWidget(scroll);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(28, 24, 28, 24);
  layout->setSpacing(14);

  auto *ramdiskEditBtn = StudioTheme::makeStudioButton(
      QStringLiteral("settings"), QStringLiteral("Pre-Init / Ramdisk..."), QString(), page);
  ramdiskEditBtn->setToolTip(QStringLiteral("Edit declarative pre_init rules and CPIO ramdisk files"));
  connect(ramdiskEditBtn, &QPushButton::clicked, this, &MainWindow::openRamdiskPreInitDialog);

  auto *refreshBtn = StudioTheme::makeStudioButton(
      QStringLiteral("refresh"), QStringLiteral("Refresh"), QString(), page);
  connect(refreshBtn, &QPushButton::clicked, this, &MainWindow::onRefreshClicked);

  auto *installBtn = StudioTheme::makeStudioButton(
      QStringLiteral("plus"), QStringLiteral("Install ROM"), QStringLiteral("primary"), page);
  connect(installBtn, &QPushButton::clicked, this, &MainWindow::onInstallRomClicked);

  layout->addWidget(StudioTheme::makePageHeader(
      QStringLiteral("Workspace / ROM library"),
      QStringLiteral("ROMs"),
      QStringLiteral("Install, inspect and boot Android images."),
      {ramdiskEditBtn, refreshBtn, installBtn},
      page));

  auto *splitRow = new QHBoxLayout();
  splitRow->setSpacing(14);

  // Left card: Installed ROMs Table
  m_romCountLabel = StudioTheme::makePill(QStringLiteral("0 total"), StudioTheme::PillTone::Pink, page);
  QVBoxLayout *tableCardLay = nullptr;
  auto *tableCard = StudioTheme::makeCard(QStringLiteral("Installed ROMs"), m_romCountLabel, page, &tableCardLay);
  tableCardLay->setContentsMargins(0, 0, 0, 6);

  m_romsTable = new QTableWidget(tableCard);
  m_romsTable->setColumnCount(5);
  m_romsTable->setHorizontalHeaderLabels(
      {QStringLiteral("ROM package"), QStringLiteral("Device"),
       QStringLiteral("Codename"), QStringLiteral("Android"), QStringLiteral("Status")});
  m_romsTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  for (int col = 1; col < 5; ++col) {
    m_romsTable->horizontalHeader()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
  }
  m_romsTable->verticalHeader()->setVisible(false);
  m_romsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_romsTable->setSelectionMode(QAbstractItemView::SingleSelection);
  m_romsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_romsTable->setShowGrid(false);
  connect(m_romsTable, &QTableWidget::currentCellChanged, this, [this](int, int, int, int) {
    updateSelectedRomInspector();
  });
  tableCardLay->addWidget(m_romsTable, 1);

  // Right card: ROM specifications inspector
  QVBoxLayout *specLay = nullptr;
  auto *specCard = StudioTheme::makeCard(QStringLiteral("ROM specifications"), nullptr, page, &specLay);
  specCard->setMinimumWidth(290);
  specCard->setMaximumWidth(380);

  auto *romHdr = new QHBoxLayout();
  romHdr->setSpacing(10);
  romHdr->addWidget(StudioTheme::makeTileIcon(QStringLiteral("rom"), true, 34, specCard));
  auto *romHdrText = new QVBoxLayout();
  m_romSpecTitleLabel = new QLabel(QStringLiteral("No ROM selected"), specCard);
  m_romSpecTitleLabel->setStyleSheet(QStringLiteral("font-weight: 700; font-size: 14px;"));
  m_romSpecTitleLabel->setWordWrap(true);
  m_romSpecSubLabel = new QLabel(QStringLiteral("Select a ROM from the list"), specCard);
  m_romSpecSubLabel->setObjectName(QStringLiteral("studioMuted"));
  romHdrText->addWidget(m_romSpecTitleLabel);
  romHdrText->addWidget(m_romSpecSubLabel);
  romHdr->addLayout(romHdrText, 1);
  specLay->addLayout(romHdr);

  specLay->addWidget(StudioTheme::makeKeyValueGrid(
      {{QStringLiteral("Device"), QStringLiteral("—")},
       {QStringLiteral("Codename"), QStringLiteral("—")},
       {QStringLiteral("Android"), QStringLiteral("—")},
       {QStringLiteral("Architecture"), QStringLiteral("—")},
       {QStringLiteral("Kernel"), QStringLiteral("—")},
       {QStringLiteral("Layout"), QStringLiteral("—")},
       {QStringLiteral("AVB"), QStringLiteral("—")},
       {QStringLiteral("Status"), QStringLiteral("—")}},
      specCard, &m_romSpecValues));

  m_launchBtn = StudioTheme::makeStudioButton(
      QStringLiteral("play"), QStringLiteral("Boot ROM"), QStringLiteral("primary"), specCard);
  m_launchBtn->setEnabled(false);
  connect(m_launchBtn, &QPushButton::clicked, this, &MainWindow::onLaunchClicked);
  specLay->addWidget(m_launchBtn);

  auto *secBtnRow = new QHBoxLayout();
  secBtnRow->setSpacing(8);
  m_infoBtn = StudioTheme::makeStudioButton(QStringLiteral("health"), QStringLiteral("ROM Info"), QString(), specCard);
  connect(m_infoBtn, &QPushButton::clicked, this, &MainWindow::onRomInfoClicked);
  m_wipeDataBtn = StudioTheme::makeStudioButton(QStringLiteral("refresh"), QStringLiteral("Wipe Data"), QString(), specCard);
  connect(m_wipeDataBtn, &QPushButton::clicked, this, &MainWindow::onWipeDataClicked);
  m_removeBtn = StudioTheme::makeStudioButton(QStringLiteral("stop"), QStringLiteral("Remove"), QStringLiteral("warn"), specCard);
  connect(m_removeBtn, &QPushButton::clicked, this, &MainWindow::onRemoveClicked);
  secBtnRow->addWidget(m_infoBtn, 1);
  secBtnRow->addWidget(m_wipeDataBtn, 1);
  secBtnRow->addWidget(m_removeBtn, 1);
  specLay->addLayout(secBtnRow);
  specLay->addStretch();

  splitRow->addWidget(tableCard, 22);
  splitRow->addWidget(specCard, 10);
  layout->addLayout(splitRow, 1);

  scroll->setWidget(page);
  m_stackedWidget->addWidget(scroll);
}

void MainWindow::updateSelectedRomInspector() {
  if (!m_romsTable || !m_romSpecTitleLabel) return;
  const int row = m_romsTable->currentRow();
  const auto roms = m_romManager->getInstalledRoms();
  if (row < 0 || row >= static_cast<int>(roms.size())) {
    m_romSpecTitleLabel->setText(QStringLiteral("No ROM selected"));
    m_romSpecSubLabel->setText(QStringLiteral("Install or select a ROM"));
    for (QLabel *v : m_romSpecValues) v->setText(QStringLiteral("—"));
    return;
  }
  const auto &meta = roms[row];
  m_romSpecTitleLabel->setText(QString::fromStdString(meta.name));
  m_romSpecSubLabel->setText(QString::fromStdString(meta.device) + QStringLiteral(" · ") + QString::fromStdString(meta.codename));
  if (m_romSpecValues.size() >= 8) {
    m_romSpecValues[0]->setText(QString::fromStdString(meta.device));
    m_romSpecValues[1]->setText(QString::fromStdString(meta.codename));
    m_romSpecValues[2]->setText(QString::fromStdString(meta.androidVersion));
    m_romSpecValues[3]->setText(QString::fromStdString(meta.architecture).toUpper());
    m_romSpecValues[4]->setText(QString::fromStdString(meta.kernel));
    m_romSpecValues[5]->setText(QString::fromStdString(meta.partitionLayout));
    m_romSpecValues[6]->setText(QString::fromStdString(meta.avbStatus));
    m_romSpecValues[7]->setText(QString::fromStdString(meta.status));
  }
}

void MainWindow::loadRomsList() {
  if (m_vmManager->isVmRunning())
    return;

  m_romsTable->setRowCount(0);

  auto roms = m_romManager->getInstalledRoms();
  if (m_romCountLabel) {
    m_romCountLabel->setText(
        QString("%1 total").arg(roms.size()));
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
            ? QColor("#A2D9C6")
            : QColor("#F5D0DF"));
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
  updateSelectedRomInspector();
}

void MainWindow::onInstallRomClicked() {
  QString zipPath = QFileDialog::getOpenFileName(
      this, "Select Custom ROM ZIP", "", "Android ROM ZIPs (*.zip)");
  if (zipPath.isEmpty())
    return;

  RomMetadata meta;
  std::string error;
  setGlobalStateBadge(QStringLiteral("Validating zip..."), 0);
  QCoreApplication::processEvents();

  if (!m_romManager->validateRomZip(zipPath.toStdString(), meta, error)) {
    QMessageBox::critical(this, "Invalid ROM Package",
                          QString("The selected ZIP file is not a valid "
                                  "Android custom ROM.\n\nError: %1")
                              .arg(QString::fromStdString(error)));
    setGlobalStateBadge(QStringLiteral("Validation failed"), 3);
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
      setGlobalStateBadge(QStringLiteral("Installation cancelled"), 2);
      return;
    }

    setGlobalStateBadge(QStringLiteral("Extracting & validating images..."), 0);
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
      setGlobalStateBadge(QStringLiteral("Ready"), 1);
      loadRomsList();
    } else {
      QMessageBox::critical(
          this, "Installation Failed",
          QString("An error occurred during ROM installation:\n\n%1")
              .arg(QString::fromStdString(installError)));
      setGlobalStateBadge(QStringLiteral("Installation failed"), 3);
    }
  } else {
    setGlobalStateBadge(QStringLiteral("Ready"), 1);
  }
}

void MainWindow::onLaunchClicked() {
  if (m_sdImagePreparer) return;
  if (m_vmManager->isVmRunning()) {
    setGlobalStateBadge(QStringLiteral("Stopping virtual machine..."), 2);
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
      setGlobalStateBadge(QStringLiteral("Internal storage import requires normal storage mode"), 2);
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
      setGlobalStateBadge(QStringLiteral("Internal storage import failed"), 3);
      if (showErrors) QMessageBox::critical(this, "Internal storage import", error);
      else LOG_LAUNCHER_ERROR("Auto-launch skipped: {}", error.toStdString());
      return;
    }
    if (qcow2.isEmpty() || !QFileInfo(qcow2).isFile()) {
      const QString error = QString("The selected persistent storage overlay is missing: %1").arg(qcow2);
      setGlobalStateBadge(QStringLiteral("Internal storage import failed"), 3);
      if (showErrors) QMessageBox::critical(this, "Internal storage import", error);
      else LOG_LAUNCHER_ERROR("Auto-launch skipped: {}", error.toStdString());
      return;
    }
    const QString qemuImg = resolvedQemuImgPath();
    if (qemuImg.isEmpty() || !QFileInfo(qemuImg).isFile()) {
      const QString error = "Could not find qemu-img.exe to prepare the selected persistent overlay.";
      setGlobalStateBadge(QStringLiteral("Internal storage import failed"), 3);
      if (showErrors) QMessageBox::critical(this, "Internal storage import", error);
      else LOG_LAUNCHER_ERROR("Auto-launch skipped: {}", error.toStdString());
      return;
    }
    const bool storageModeWasEnabled =
        m_storageModeCombo && m_storageModeCombo->isEnabled();
    const bool useOverlayWasEnabled = m_useOverlayBtn && m_useOverlayBtn->isEnabled();
    if (m_storageModeCombo) m_storageModeCombo->setEnabled(false);
    if (m_useOverlayBtn) m_useOverlayBtn->setEnabled(false);
    setGlobalStateBadge(QStringLiteral("Importing missing files into internal storage..."), 0);

    struct ImportResult {
      bool success = false;
      QString error;
    };
    auto result = std::make_shared<ImportResult>();
    QPointer<MainWindow> window(this);
    auto progress = [window](const QString &status) {
      if (!window) return;
      QMetaObject::invokeMethod(window.data(), [window, status]() {
        if (window) window->setGlobalStateBadge(status, 0);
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
        setGlobalStateBadge(QStringLiteral("Internal storage import failed"), 3);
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
    setGlobalStateBadge(QStringLiteral("Error preparing SD card"), 3);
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
  setGlobalStateBadge(QStringLiteral("Preparing SD card"), 0);

  SdCardImagePreparer *worker = m_sdImagePreparer;
  connect(worker, &SdCardImagePreparer::progressChanged, this,
          [this](const QString &status, int percent) {
            if (m_nativeSdStatusLabel) m_nativeSdStatusLabel->setText(status);
            if (m_nativeSdProgressBar) m_nativeSdProgressBar->setValue(percent);
            setGlobalStateBadge(status, 0);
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
              const bool cancelled = error.contains("cancelled", Qt::CaseInsensitive);
              if (m_nativeSdStatusLabel)
                m_nativeSdStatusLabel->setText(
                    error.startsWith("IMAGE_MISSING:") ? "IMAGE_MISSING — existing SD image unavailable"
                    : error.startsWith("IMAGE_INVALID:") ? "IMAGE_INVALID — existing SD image rejected"
                    : cancelled ? "SD preparation cancelled" : "Error preparing card");
              setGlobalStateBadge(cancelled
                  ? QStringLiteral("SD preparation cancelled; Android was not started")
                  : QStringLiteral("Error preparing SD card"),
                  cancelled ? 2 : 3);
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
            if (m_nativeSdStatusLabel)
              m_nativeSdStatusLabel->setText(m_nativeSdSyncPending
                  ? "Existing card reused (host changes pending)"
                  : "READY — persistent SD image attached");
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
  setGlobalStateBadge(QStringLiteral("Starting Android"), 0);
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
        setGlobalStateBadge(QStringLiteral("Android started; Native SD host sync pending"), 2);
      } else {
        if (m_nativeSdStatusLabel) m_nativeSdStatusLabel->setText("READY — SD card attached");
        setGlobalStateBadge(QStringLiteral("Android started with native SD card"), 1);
      }
    }
  } else {
    const QString error =
        "Failed to launch the target virtual machine. Confirm the verified "
        "native-SD QEMU candidate, packaged DTB/tools, and ROM boot_config.json are available.";
    if (showErrors) QMessageBox::critical(this, "Boot VM Failed", error);
    else LOG_LAUNCHER_ERROR("Failed to auto-launch ROM: {}", romName.toStdString());
    setGlobalStateBadge(QStringLiteral("Launch Failed"), 3);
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
  setGlobalStateBadge(QStringLiteral("Cancelling SD preparation"), 2);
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
  if (!running && m_displayViewport) {
    m_displayViewport->clearSharedD3DState();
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
    if (m_trayStopVmAction) {
      m_trayStopVmAction->setEnabled(true);
      m_trayStopVmAction->setIcon(
          StudioTheme::icon(QStringLiteral("stop"), QColor(StudioTheme::kAccentPink), 16));
    }
    if (m_photosMonitor && m_vmManager) {
      m_photosMonitor->start(m_vmManager->guestAdbSerial());
    }
    if (m_rebootVmBtn) m_rebootVmBtn->setEnabled(true);
    setGlobalStateBadge(QStringLiteral("VM Active"), 0);
    if (m_displayActPill) {
      m_displayActPill->setText(QStringLiteral("Active"));
      StudioTheme::setPillTone(m_displayActPill, StudioTheme::PillTone::Green);
    }
    if (m_displayFgLabel) {
      m_displayFgLabel->setText(m_activeRomName.isEmpty() ? QStringLiteral("Android Running")
                                                          : m_activeRomName);
    }
    if (m_displaySubtitleLabel && !m_activeRomName.isEmpty()) {
      m_displaySubtitleLabel->setText(QStringLiteral("Live Android framebuffer · %1").arg(m_activeRomName));
    }
    if (m_dashRuntimePill) {
      m_dashRuntimePill->setText(QStringLiteral("Running"));
      StudioTheme::setPillTone(m_dashRuntimePill, StudioTheme::PillTone::Green);
    }
    m_launchBtn->setText("Stop VM");
    m_launchBtn->setEnabled(true);
    if (m_dashLaunchBtn)
      m_dashLaunchBtn->setText("Stop Android VM");
    if (m_displayLaunchBtn) {
      m_displayLaunchBtn->setText("Stop VM");
      m_displayLaunchBtn->setIcon(StudioTheme::icon(QStringLiteral("stop"), QColor(StudioTheme::kAccentPink), 15));
      m_displayLaunchBtn->setObjectName("dangerActionButton");
      m_displayLaunchBtn->style()->unpolish(m_displayLaunchBtn);
      m_displayLaunchBtn->style()->polish(m_displayLaunchBtn);
    }
    if (m_aotBtn) {
      m_aotBtn->setEnabled(true);
    }
    m_removeBtn->setEnabled(false);
    if (m_wipeDataBtn)
      m_wipeDataBtn->setEnabled(false);
    m_infoBtn->setEnabled(false);
    m_romsTable->setEnabled(false);
    setHardwareControlsEnabled(false);
    switchToPage(1); // Auto-switch to live Display Viewport
  } else {
    if (m_refreshLiveFuseBtn) m_refreshLiveFuseBtn->setEnabled(false);
    if (m_liveFuseStatusLabel && m_liveFuseSharingCheckBox &&
        m_liveFuseSharingCheckBox->isChecked()) {
      m_liveFuseStatusLabel->setText("Will mount live at DCIM/Shared on next launch");
    }
    if (m_trayStopVmAction) {
      m_trayStopVmAction->setEnabled(false);
      m_trayStopVmAction->setIcon(
          StudioTheme::icon(QStringLiteral("stop"), QColor(QStringLiteral("#7D8593")), 16));
    }
    if (m_photosMonitor) {
      m_photosMonitor->stop();
    }
    if (m_rebootVmBtn) m_rebootVmBtn->setEnabled(false);
    setGlobalStateBadge(QStringLiteral("Ready"), 1);
    if (m_displayTelemetryTimer) m_displayTelemetryTimer->stop();
    if (m_displayActPill) {
      m_displayActPill->setText(QStringLiteral("Stopped"));
      StudioTheme::setPillTone(m_displayActPill, StudioTheme::PillTone::Gray);
    }
    if (m_displayFgLabel) {
      m_displayFgLabel->setText(QStringLiteral("VM Idle"));
    }
    if (m_displaySubtitleLabel) {
      m_displaySubtitleLabel->setText(QStringLiteral("Android framebuffer and device controls."));
    }
    if (m_dashRuntimePill) {
      m_dashRuntimePill->setText(QStringLiteral("Configured"));
      StudioTheme::setPillTone(m_dashRuntimePill, StudioTheme::PillTone::Gray);
    }
    m_launchBtn->setText("Boot ROM");
    m_romsTable->setEnabled(true);
    setHardwareControlsEnabled(true);
    if (m_displayResPill) {
    m_displayResPill->setText(
        QString::fromStdString(core::ConfigManager::getDisplayResolution())
            .replace('x', QStringLiteral(" × ")));
  }
  if (m_displayViewport) {
    const QStringList parts = QString::fromStdString(core::ConfigManager::getDisplayResolution()).split(QLatin1Char('x'));
    if (parts.size() == 2 && parts[0].toInt() > 0 && parts[1].toInt() > 0) {
      m_displayViewport->setTargetResolution(QSize(parts[0].toInt(), parts[1].toInt()));
    }
  }

  updateLaunchSummary();
  updateDashboardStats();
    if (m_displayLaunchBtn) {
      m_displayLaunchBtn->setText("Launch VM");
      m_displayLaunchBtn->setIcon(StudioTheme::icon(QStringLiteral("play"), QColor("#14243B"), 15));
      m_displayLaunchBtn->setObjectName("primaryActionButton");
      m_displayLaunchBtn->style()->unpolish(m_displayLaunchBtn);
      m_displayLaunchBtn->style()->polish(m_displayLaunchBtn);
    }
    if (m_aotBtn) {
      m_aotBtn->setEnabled(false);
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
        setGlobalStateBadge(QStringLiteral("Rebooting Android..."), 2);
        QTimer::singleShot(250, this, [this, romName, romDir]() {
          launchRomNow(romName, romDir, true);
        });
      } else {
        setGlobalStateBadge(QStringLiteral("Reboot cancelled; no active ROM was recorded"), 2);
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
  auto markDone = [](QLabel *lbl, const QString &text, const QString &color = QStringLiteral("#6CCB5F")) {
    if (!lbl) return;
    lbl->setText(text);
    lbl->setStyleSheet(QStringLiteral("color: %1; font-weight: 600; font-size: 12px;").arg(color));
  };

  if (state == BootState::EMULATION_FAILED) {
    setGlobalStateBadge(QStringLiteral("Emulation Failed / Panicked"), 3);
    if (m_logSessionPill) {
      m_logSessionPill->setText(QStringLiteral("Boot failed"));
      StudioTheme::setPillTone(m_logSessionPill, StudioTheme::PillTone::Pink);
    }
  } else {
    const int s = static_cast<int>(state);
    if (s >= static_cast<int>(BootState::VM_STARTING)) {
      markDone(m_stateVmStarting,
               s == static_cast<int>(BootState::VM_STARTING)
                   ? QStringLiteral("✓ VM Started")
                   : QStringLiteral("✓ Kernel Loaded"),
               s == static_cast<int>(BootState::VM_STARTING)
                   ? QStringLiteral("#60CDFF")
                   : QStringLiteral("#6CCB5F"));
    }
    if (s >= static_cast<int>(BootState::KERNEL_RUNNING)) {
      markDone(m_stateKernelRunning, QStringLiteral("✓ Kernel Running"));
    }
    if (s >= static_cast<int>(BootState::USERSPACE_STARTING)) {
      markDone(m_stateUserspaceStarting, QStringLiteral("✓ Userspace Starting"));
    }
    if (s >= static_cast<int>(BootState::SYSTEM_SERVICES)) {
      markDone(m_stateSystemServices, QStringLiteral("✓ System Services"));
    }
    if (state == BootState::BOOT_COMPLETE) {
      markDone(m_stateBootComplete, QStringLiteral("✓ Boot Completed"));
      if (m_logSessionPill) {
        m_logSessionPill->setText(QStringLiteral("Boot completed"));
        StudioTheme::setPillTone(m_logSessionPill, StudioTheme::PillTone::Green);
      }
    } else if (m_logSessionPill) {
      m_logSessionPill->setText(QStringLiteral("Booting..."));
      StudioTheme::setPillTone(m_logSessionPill, StudioTheme::PillTone::Blue);
    }
  }

  if (m_bootStatsLabel && m_vmManager && m_vmManager->getPipelineManager()) {
    m_bootStatsLabel->setText(
        QString::fromStdString(m_vmManager->getPipelineManager()->getSession().generateStats()));
  }
}

void MainWindow::onBootEventDispatched(const BootEvent &event) {
  QString timeStr = QString("[%1s] ").arg(event.elapsedSeconds, 0, 'f', 2);
  QString text = timeStr + QString::fromStdString(event.details);

  // Add confidence annotation
  text +=
      QString(" (Confidence: %1%)").arg(event.confidence * 100.0, 0, 'f', 0);

  auto *item = new QListWidgetItem(text, m_timelineListWidget);
  item->setData(Qt::UserRole, QString::fromStdString(event.details));
  item->setData(Qt::UserRole + 1, QStringLiteral("%1 s").arg(event.elapsedSeconds, 0, 'f', 3));
  item->setData(Qt::UserRole + 2, QStringLiteral("%1%").arg(event.confidence * 100.0, 0, 'f', 0));
  item->setData(Qt::UserRole + 3, static_cast<int>(event.severity));

  // Apply styling based on severity level
  switch (event.severity) {
  case EventSeverity::Info:
    item->setForeground(QBrush(QColor("#8AB7FF")));
    break;
  case EventSeverity::Warning:
    item->setForeground(QBrush(QColor("#F0C38B")));
    break;
  case EventSeverity::Error:
  case EventSeverity::Critical:
    item->setForeground(QBrush(QColor("#F5D0DF")));
    item->setFont(QFont("Segoe UI", -1, QFont::Bold));
    break;
  }

  m_timelineListWidget->addItem(item);
  m_timelineListWidget->setCurrentItem(item);
  m_timelineListWidget->scrollToBottom();
  if (m_logSessionPill) {
    m_logSessionPill->setText(QStringLiteral("%1 events · %2 s")
                                  .arg(m_timelineListWidget->count())
                                  .arg(event.elapsedSeconds, 0, 'f', 2));
  }

  // Trigger crash window automatically if critical panic event occurred
  if (event.type == BootEventType::KernelPanic) {
    if (m_crashEmptyState) m_crashEmptyState->setVisible(false);
    if (m_crashAnalyzerEdit) m_crashAnalyzerEdit->setVisible(true);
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
    setGlobalStateBadge(QStringLiteral("Removing files..."), 0);
    if (m_romManager->uninstallRom(name, error)) {
      QMessageBox::information(this, "Uninstalled",
                               QString("ROM '%1' has been uninstalled.")
                                   .arg(QString::fromStdString(name)));
      setGlobalStateBadge(QStringLiteral("Ready"), 1);
      loadRomsList();
    } else {
      QMessageBox::critical(this, "Error",
                            QString("Failed to uninstall ROM:\n\n%1")
                                .arg(QString::fromStdString(error)));
      setGlobalStateBadge(QStringLiteral("Error removing files"), 3);
    }
  }
}

void MainWindow::onRefreshClicked() {
  loadRomsList();
  setGlobalStateBadge(QStringLiteral("Refreshed"), 1);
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
  auto *scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);

  auto *page = new QWidget(scroll);
  auto *outerLay = new QVBoxLayout(page);
  outerLay->setContentsMargins(28, 24, 28, 24);
  outerLay->setSpacing(14);

  auto *applyNotePill = StudioTheme::makePill(QStringLiteral("Saved automatically"), StudioTheme::PillTone::Green, page);
  outerLay->addWidget(StudioTheme::makePageHeader(
      QStringLiteral("Configuration / Preferences"),
      QStringLiteral("Settings"),
      QStringLiteral("Grouped by what each setting controls."),
      {applyNotePill},
      page));

  auto *layoutRow = new QHBoxLayout();
  layoutRow->setSpacing(14);

  // Left Category Nav Card (220px)
  auto *navCard = new QFrame(page);
  navCard->setObjectName(QStringLiteral("studioCard"));
  navCard->setFixedWidth(220);
  auto *navLay = new QVBoxLayout(navCard);
  navLay->setContentsMargins(10, 12, 10, 12);
  navLay->setSpacing(4);

  m_settingsNavGroup = new QButtonGroup(this);
  m_settingsNavGroup->setExclusive(true);

  const QList<QPair<QString, QString>> cats = {
      {QStringLiteral("Virtual machine"),      QStringLiteral("chip")},
      {QStringLiteral("Display & graphics"),   QStringLiteral("display")},
      {QStringLiteral("Network"),              QStringLiteral("network")},
      {QStringLiteral("Storage & sharing"),    QStringLiteral("disk")},
      {QStringLiteral("Windows integration"),  QStringLiteral("bell")},
      {QStringLiteral("Automation"),           QStringLiteral("spark")},
      {QStringLiteral("Logging & diagnostics"),QStringLiteral("logs")}
  };
  for (int i = 0; i < cats.size(); ++i) {
    QString btnText = cats[i].first;
    btnText.replace(QLatin1Char('&'), QLatin1String("&&"));
    auto *btn = new QPushButton(btnText, navCard);
    btn->setObjectName(QStringLiteral("settingsCatButton"));
    btn->setCheckable(true);
    btn->setChecked(i == 0);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setIcon(StudioTheme::icon(cats[i].second,
                                   i == 0 ? QColor("#CCE0FF") : QColor(StudioTheme::kTextMuted),
                                   16));
    btn->setIconSize(QSize(16, 16));
    m_settingsNavGroup->addButton(btn, i);
    navLay->addWidget(btn);
  }
  navLay->addStretch();

  auto *navWrap = new QVBoxLayout();
  navWrap->setSpacing(0);
  navWrap->addWidget(navCard);
  navWrap->addStretch();
  layoutRow->addLayout(navWrap);

  // Right Stacked Category Container
  auto *rightCol = new QVBoxLayout();
  rightCol->setSpacing(12);

  auto *catHeaderRow = new QHBoxLayout();
  auto *catTitleLbl = new QLabel(QStringLiteral("Virtual machine"), page);
  catTitleLbl->setObjectName(QStringLiteral("studioH2"));
  catHeaderRow->addWidget(catTitleLbl);
  catHeaderRow->addStretch();
  rightCol->addLayout(catHeaderRow);

  m_settingsStack = new QStackedWidget(page);
  rightCol->addWidget(m_settingsStack, 1);

  connect(m_settingsNavGroup, &QButtonGroup::idClicked, this,
          [this, cats, catTitleLbl](int idx) {
            if (m_settingsStack && idx >= 0 && idx < m_settingsStack->count()) {
              m_settingsStack->setCurrentIndex(idx);
              catTitleLbl->setText(cats[idx].first);
            }
            for (int i = 0; i < cats.size(); ++i) {
              if (QAbstractButton *b = m_settingsNavGroup->button(i)) {
                b->setIcon(StudioTheme::icon(
                    cats[i].second,
                    i == idx ? QColor("#CCE0FF") : QColor(StudioTheme::kTextMuted),
                    16));
              }
            }
          });

  QSettings settings(launcherSettingsOrganization(), "Launcher");

  // --- Category 0: Virtual machine ---
  auto *vmPage = new QWidget(m_settingsStack);
  auto *vmLay = new QVBoxLayout(vmPage);
  vmLay->setContentsMargins(0, 0, 0, 0);
  vmLay->setSpacing(14);

  QVBoxLayout *computeLay = nullptr;
  auto *computeCard = StudioTheme::makeCard(QStringLiteral("Compute"), nullptr, vmPage, &computeLay);

  auto *qemuCtrl = new QWidget(computeCard);
  auto *qemuLay = new QHBoxLayout(qemuCtrl);
  qemuLay->setContentsMargins(0, 0, 0, 0);
  qemuLay->setSpacing(8);
  m_qemuPathLineEdit = new QLineEdit(qemuCtrl);
  m_qemuPathLineEdit->setMinimumWidth(260);
  m_qemuPathLineEdit->setText(QString::fromStdString(core::ConfigManager::getQemuPath()));
  m_qemuPathLineEdit->setPlaceholderText(QStringLiteral("Detect from system PATH"));
  connect(m_qemuPathLineEdit, &QLineEdit::textChanged, this,
          [](const QString &text) { core::ConfigManager::setQemuPath(text.toStdString()); });
  m_browseQemuBtn = StudioTheme::makeStudioButton(QStringLiteral("folder"), QStringLiteral("Browse"), QString(), qemuCtrl);
  connect(m_browseQemuBtn, &QPushButton::clicked, this, &MainWindow::onBrowseQemuClicked);
  qemuLay->addWidget(m_qemuPathLineEdit, 1);
  qemuLay->addWidget(m_browseQemuBtn);
  computeLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("QEMU executable"), QStringLiteral("Custom qemu-system-aarch64 path or PATH lookup"), qemuCtrl, computeCard));

  auto *archPill = StudioTheme::makePill(QStringLiteral("ARM64 · Cortex-A55"), StudioTheme::PillTone::Gray, computeCard);
  computeLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Emulation target"), QStringLiteral("Guest CPU architecture"), archPill, computeCard));

  m_settingsRamCombo = new QComboBox(computeCard);
  m_settingsRamCombo->addItem("1024 MB (1 GB)", 1024);
  m_settingsRamCombo->addItem("2048 MB (2 GB)", 2048);
  m_settingsRamCombo->addItem("3072 MB (3 GB)", 3072);
  m_settingsRamCombo->addItem("4096 MB (4 GB)", 4096);
  connect(m_settingsRamCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onMemoryChanged);
  computeLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("RAM allocation"), QStringLiteral("Memory assigned to Android"), m_settingsRamCombo, computeCard));

  m_settingsCoresCombo = new QComboBox(computeCard);
  populateCoresCombo(m_settingsCoresCombo);
  connect(m_settingsCoresCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onCpuCoresChanged);
  computeLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Virtual CPU cores"), QStringLiteral("PSCI SMP topology"), m_settingsCoresCombo, computeCard));

  m_mttcgCheckBox = new StudioTheme::StudioSwitch(QString(), computeCard);
  connect(m_mttcgCheckBox, &QCheckBox::toggled, this, &MainWindow::onMttcgToggled);
  computeLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Multi-threaded TCG"), QStringLiteral("One host execution thread per vCPU where supported"), m_mttcgCheckBox, computeCard));

  m_splitDisplayCoreCheckBox = new StudioTheme::StudioSwitch(QString(), computeCard);
  connect(m_splitDisplayCoreCheckBox, &QCheckBox::toggled, this, &MainWindow::onSplitDisplayCoreToggled);
  computeLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Split Display Core (N + 1)"), QStringLiteral("Pin N TCG translation threads on dedicated cores and isolate 1 core solely for Display/VirGL"), m_splitDisplayCoreCheckBox, computeCard));

  m_settingsTbSizeCombo = new QComboBox(computeCard);
  m_settingsTbSizeCombo->addItem(QStringLiteral("512 MB"), 512);
  m_settingsTbSizeCombo->addItem(QStringLiteral("1024 MB (Recommended)"), 1024);
  m_settingsTbSizeCombo->addItem(QStringLiteral("2048 MB"), 2048);
  m_settingsTbSizeCombo->setToolTip(QStringLiteral("QEMU JIT translation block cache size (applied on next launch)"));
  connect(m_settingsTbSizeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, &MainWindow::onTbSizeChanged);
  computeLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("JIT code cache"), QStringLiteral("QEMU TCG translation buffer size (tb-size)"), m_settingsTbSizeCombo, computeCard));
  vmLay->addWidget(computeCard);

  QVBoxLayout *bootRtLay = nullptr;
  auto *bootRtCard = StudioTheme::makeCard(QStringLiteral("Boot & runtime"), nullptr, vmPage, &bootRtLay);
  m_settingsSnapshotCombo = new QComboBox(bootRtCard);
  connect(m_settingsSnapshotCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onSnapshotChanged);
  bootRtLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Snapshot target"), QStringLiteral("Choose the initial boot state in development mode"), m_settingsSnapshotCombo, bootRtCard));

  m_settingsBootStrategyLabel = new QLabel(bootRtLay->parentWidget());
  m_settingsBootStrategyLabel->setObjectName(QStringLiteral("studioMuted"));
  m_settingsBootStrategyLabel->setWordWrap(true);
  m_settingsBootStrategyLabel->setMinimumWidth(220);
  m_settingsBootStrategyLabel->setMaximumWidth(340);
  m_settingsBootStrategyLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  m_settingsBootStrategyLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
  bootRtLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Resolved strategy"), QStringLiteral("Active storage, GPU and network mode"), m_settingsBootStrategyLabel, bootRtLay->parentWidget()));

  m_rebootVmBtn = StudioTheme::makeStudioButton(QStringLiteral("refresh"), QStringLiteral("Reboot VM"), QStringLiteral("warn"), bootRtCard);
  m_rebootVmBtn->setEnabled(false);
  connect(m_rebootVmBtn, &QPushButton::clicked, this, &MainWindow::onRebootVmClicked);
  bootRtLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("VM control"), QStringLiteral("Cleanly restart the running Android guest"), m_rebootVmBtn, bootRtCard));
  vmLay->addWidget(bootRtCard);
  vmLay->addStretch();
  m_settingsStack->addWidget(vmPage);

  // --- Category 1: Display & graphics ---
  auto *gfxPage = new QWidget(m_settingsStack);
  auto *gfxLay = new QVBoxLayout(gfxPage);
  gfxLay->setContentsMargins(0, 0, 0, 0);
  QVBoxLayout *gfxCardLay = nullptr;
  auto *gfxCard = StudioTheme::makeCard(QStringLiteral("Graphics"), nullptr, gfxPage, &gfxCardLay);

  m_settingsGraphicsCombo = new QComboBox(gfxCard);
  populateGraphicsCombo(m_settingsGraphicsCombo);
  connect(m_settingsGraphicsCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onGraphicsModeChanged);
  gfxCardLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Renderer"), QStringLiteral("Windows GPU acceleration backend"), m_settingsGraphicsCombo, gfxCard));

  m_settingsResolutionCombo = new QComboBox(gfxCard);
  populateResolutionCombo(m_settingsResolutionCombo);
  connect(m_settingsResolutionCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onDisplayResolutionChanged);
  gfxCardLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Resolution"), QStringLiteral("Guest display resolution (upscaled in viewport)"), m_settingsResolutionCombo, gfxCard));

  m_settingsFrameGenCombo = new QComboBox(gfxCard);
  m_settingsFrameGenCombo->addItem(QStringLiteral("Off (Native Guest FPS)"), 0);
  m_settingsFrameGenCombo->addItem(QStringLiteral("2x Optical Flow"), 1);
  m_settingsFrameGenCombo->addItem(QStringLiteral("3x Optical Flow"), 2);
  connect(m_settingsFrameGenCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
          this, &MainWindow::onFrameGenModeChanged);
  gfxCardLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Frame generation"), QStringLiteral("Host RTX GPU motion-compensated smoothing"), m_settingsFrameGenCombo, gfxCard));

  m_disableAnimationsCheckBox = new StudioTheme::StudioSwitch(QString(), gfxCard);
  connect(m_disableAnimationsCheckBox, &QCheckBox::toggled, this, &MainWindow::onDisableAnimationsToggled);
  gfxCardLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Android transitions"), QStringLiteral("Reduce guest UI window & animator durations"), m_disableAnimationsCheckBox, gfxCard));
  gfxLay->addWidget(gfxCard);
  gfxLay->addStretch();
  m_settingsStack->addWidget(gfxPage);

  // --- Category 2: Network ---
  auto *netPage = new QWidget(m_settingsStack);
  auto *netLay = new QVBoxLayout(netPage);
  netLay->setContentsMargins(0, 0, 0, 0);
  QVBoxLayout *netCardLay = nullptr;
  auto *netCard = StudioTheme::makeCard(QStringLiteral("Network connection"), nullptr, netPage, &netCardLay);

  m_settingsNetworkCombo = new QComboBox(netCard);
  m_settingsNetworkCombo->addItem("User-mode NAT", "user");
  m_settingsNetworkCombo->addItem("TAP Virtual Ethernet", "tap");
  m_settingsNetworkCombo->setToolTip(
      "Android Internet uses the selected Windows TAP adapter or QEMU SLIRP user-mode NAT. Applied on next VM launch.");
  connect(m_settingsNetworkCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onNetworkBackendChanged);
  netCardLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Network backend"), QStringLiteral("SLIRP NAT or bridged TAP adapter"), m_settingsNetworkCombo, netCard));

  m_tapAdapterNameEdit = new QLineEdit(netCard);
  m_tapAdapterNameEdit->setMinimumWidth(240);
  m_tapAdapterNameEdit->setPlaceholderText(QStringLiteral("OpenVPN TAP-Windows6"));
  connect(m_tapAdapterNameEdit, &QLineEdit::editingFinished, this, &MainWindow::onTapAdapterNameChanged);
  netCardLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("TAP adapter"), QStringLiteral("Windows virtual Ethernet adapter name"), m_tapAdapterNameEdit, netCard));
  netLay->addWidget(netCard);
  netLay->addStretch();
  m_settingsStack->addWidget(netPage);

  // --- Category 3: Storage & sharing ---
  auto *storPage = new QWidget(m_settingsStack);
  auto *storLay = new QVBoxLayout(storPage);
  storLay->setContentsMargins(0, 0, 0, 0);
  storLay->setSpacing(14);

  QVBoxLayout *andStorLay = nullptr;
  auto *andStorCard = StudioTheme::makeCard(QStringLiteral("Android storage"), nullptr, storPage, &andStorLay);

  m_storageModeCombo = new QComboBox(andStorCard);
  m_storageModeCombo->addItem("Normal persistent storage", "normal");
  m_storageModeCombo->addItem("Development storage (disposable session)", "development");
  QString savedStorageMode = qEnvironmentVariable("CUSTOM_ANDROID_STORAGE_MODE").trimmed();
  if (savedStorageMode.isEmpty()) savedStorageMode = settings.value("androidStorageMode", "normal").toString();
  if (savedStorageMode == "persistent") savedStorageMode = "normal";
  if (savedStorageMode != "normal" && savedStorageMode != "development") savedStorageMode = "normal";
  settings.setValue("androidStorageMode", savedStorageMode);
  const int storageModeIndex = m_storageModeCombo->findData(savedStorageMode);
  m_storageModeCombo->setCurrentIndex(storageModeIndex >= 0 ? storageModeIndex : 0);
  if (m_vmManager) {
    m_vmManager->setDisposableDevelopmentStorage(m_storageModeCombo->currentData().toString() == "development");
  }
  connect(m_storageModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
    const QString mode = m_storageModeCombo->itemData(index).toString();
    QSettings s(launcherSettingsOrganization(), "Launcher");
    s.setValue("androidStorageMode", mode);
    if (m_vmManager) m_vmManager->setDisposableDevelopmentStorage(mode == "development");
    setHardwareControlsEnabled(!m_vmManager->isVmRunning());
    if (m_displayResPill) {
    m_displayResPill->setText(
        QString::fromStdString(core::ConfigManager::getDisplayResolution())
            .replace('x', QStringLiteral(" × ")));
  }
  if (m_displayViewport) {
    const QStringList parts = QString::fromStdString(core::ConfigManager::getDisplayResolution()).split(QLatin1Char('x'));
    if (parts.size() == 2 && parts[0].toInt() > 0 && parts[1].toInt() > 0) {
      m_displayViewport->setTargetResolution(QSize(parts[0].toInt(), parts[1].toInt()));
    }
  }

  updateLaunchSummary();
  updateDashboardStats();
  });
  andStorLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Storage mode"), QStringLiteral("Select the guest's boot storage"), m_storageModeCombo, andStorCard));

  const std::string selectedMainStorage = core::ConfigManager::getSelectedMainStorageOverlay();
  const QString mainOverlayPath = selectedMainStorage.empty()
      ? AndroidStorageManager::configuredMainOverlayPath()
      : QString::fromStdString(selectedMainStorage);
  auto *overlayBtn = StudioTheme::makeStudioButton(QStringLiteral("layers"), QStringLiteral("Open overlays"), QString(), andStorCard);
  connect(overlayBtn, &QPushButton::clicked, this, [this]() { switchToPage(4); });
  m_mainStoragePathLabel = nullptr;
  andStorLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Normal persistent image"), mainOverlayPath, overlayBtn, andStorCard, nullptr, &m_mainStoragePathLabel));

  auto *storHealthBtn = StudioTheme::makeStudioButton(QStringLiteral("health"), QStringLiteral("View report"), QString(), andStorCard);
  connect(storHealthBtn, &QPushButton::clicked, this, &MainWindow::openStorageHealthDialog);
  andStorLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Partition health checker"), QStringLiteral("Inspect QCOW2 chains, cluster leaks, and locks"), storHealthBtn, andStorCard));

  const QString romsDir = core::RuntimeAssetManifest::runtimeDirectory() + "/roms";
  auto *openRomsDirBtn = StudioTheme::makeStudioButton(QStringLiteral("folder"), QStringLiteral("Open folder"), QString(), andStorCard);
  connect(openRomsDirBtn, &QPushButton::clicked, this, [romsDir]() {
    QDesktopServices::openUrl(QUrl::fromLocalFile(romsDir));
  });
  andStorLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("ROM storage directory"), romsDir, openRomsDirBtn, andStorCard));
  storLay->addWidget(andStorCard);

  // Card: Windows folder sharing
  QVBoxLayout *winShareLay = nullptr;
  auto *winShareCard = StudioTheme::makeCard(QStringLiteral("Windows folder sharing"), nullptr, storPage, &winShareLay);

  m_liveFuseSharingCheckBox = new StudioTheme::StudioSwitch(QString(), winShareCard);
  const bool liveFuseEnabled = settings.value("liveFuseSharingEnabled", false).toBool();
  m_liveFuseSharingCheckBox->setChecked(liveFuseEnabled);
  m_vmManager->setLiveFuseSharingEnabled(liveFuseEnabled);
  connect(m_liveFuseSharingCheckBox, &QCheckBox::toggled, this, [this](bool enabled) {
    QSettings s(launcherSettingsOrganization(), "Launcher");
    s.setValue("liveFuseSharingEnabled", enabled);
    if (m_vmManager) m_vmManager->setLiveFuseSharingEnabled(enabled);
    if (m_liveFuseStatusLabel) {
      m_liveFuseStatusLabel->setText(enabled
          ? (m_vmManager && m_vmManager->isVmRunning()
                 ? "Applies on next VM launch"
                 : "Will mount live at DCIM/Shared on next launch")
          : "Zero-copy read/write · DCIM/Shared (disabled)");
    }
    if (m_refreshLiveFuseBtn) {
      m_refreshLiveFuseBtn->setEnabled(enabled && m_vmManager && m_vmManager->isVmRunning());
    }
    updateSharedFolderControlsEnabled();
  });
  m_refreshLiveFuseBtn = StudioTheme::makeStudioButton(QStringLiteral("refresh"), QStringLiteral("Mount / Refresh"), QString(), winShareCard);
  m_refreshLiveFuseBtn->setEnabled(false);
  connect(m_refreshLiveFuseBtn, &QPushButton::clicked, this, [this]() {
    if (m_vmManager && m_vmManager->isVmRunning()) m_vmManager->triggerLiveFuseMount();
  });
  auto *liveRight = new QWidget(winShareCard);
  auto *liveRightLay = new QHBoxLayout(liveRight);
  liveRightLay->setContentsMargins(0, 0, 0, 0);
  liveRightLay->setSpacing(10);
  liveRightLay->addWidget(m_refreshLiveFuseBtn);
  liveRightLay->addWidget(m_liveFuseSharingCheckBox);
  m_liveFuseStatusLabel = nullptr;
  winShareLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Live folder mount"),
      liveFuseEnabled ? QStringLiteral("Will mount live at DCIM/Shared on next launch")
                      : QStringLiteral("Zero-copy read/write · DCIM/Shared"),
      liveRight, winShareCard, nullptr, &m_liveFuseStatusLabel));

  auto *srcCtrl = new QWidget(winShareCard);
  auto *srcLay = new QHBoxLayout(srcCtrl);
  srcLay->setContentsMargins(0, 0, 0, 0);
  srcLay->setSpacing(8);
  m_sharedFolderLineEdit = new QLineEdit(srcCtrl);
  m_sharedFolderLineEdit->setMinimumWidth(220);
  QString savedShared = qEnvironmentVariable("CUSTOM_ANDROID_NATIVE_SD_SOURCE").trimmed();
  if (savedShared.isEmpty()) savedShared = settings.value("sharedFolderPath", "").toString();
  m_sharedFolderLineEdit->setText(savedShared);
  m_sharedFolderLineEdit->setPlaceholderText(QStringLiteral("Choose a Windows source folder"));
  if (m_vmManager && !savedShared.isEmpty()) m_vmManager->setSharedFolderPath(savedShared);
  connect(m_sharedFolderLineEdit, &QLineEdit::textChanged, this, [this](const QString &text) {
    QSettings s(launcherSettingsOrganization(), "Launcher");
    s.setValue("sharedFolderPath", text.trimmed());
    if (m_vmManager) m_vmManager->setSharedFolderPath(text.trimmed());
    if (m_openSharedBtn)
      m_openSharedBtn->setEnabled(QFileInfo(text.trimmed()).isDir() &&
          (!m_vmManager || !m_vmManager->isVmRunning()) &&
          ((m_nativeSdSharingCheckBox && m_nativeSdSharingCheckBox->isChecked()) ||
           (m_syncToInternalStorageCheckBox && m_syncToInternalStorageCheckBox->isChecked()) ||
           (m_liveFuseSharingCheckBox && m_liveFuseSharingCheckBox->isChecked())));
    if (m_nativeSdStatusLabel && m_nativeSdSharingCheckBox && m_nativeSdSharingCheckBox->isChecked()) {
      m_nativeSdStatusLabel->setText(text.trimmed().isEmpty()
          ? "Choose a folder to enable SD sharing"
          : "SD card will be prepared before the next start");
    }
    updateSharedFolderControlsEnabled();
  });
  m_browseSharedBtn = StudioTheme::makeStudioButton(QStringLiteral("folder"), QStringLiteral("Browse"), QString(), srcCtrl);
  connect(m_browseSharedBtn, &QPushButton::clicked, this, &MainWindow::onBrowseSharedFolderClicked);
  m_openSharedBtn = StudioTheme::makeStudioButton(QStringLiteral("open"), QStringLiteral("Open"), QString(), srcCtrl);
  connect(m_openSharedBtn, &QPushButton::clicked, this, &MainWindow::onOpenSharedFolderClicked);
  srcLay->addWidget(m_sharedFolderLineEdit, 1);
  srcLay->addWidget(m_browseSharedBtn);
  srcLay->addWidget(m_openSharedBtn);
  winShareLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Source folder"), QStringLiteral("Use a separate test folder for read/write mounts"), srcCtrl, winShareCard));

  m_syncToInternalStorageCheckBox = new StudioTheme::StudioSwitch(QString(), winShareCard);
  m_syncToInternalStorageCheckBox->setChecked(settings.value("syncToInternalStorageEnabled", false).toBool());
  connect(m_syncToInternalStorageCheckBox, &QCheckBox::toggled, this, [this](bool enabled) {
    QSettings s(launcherSettingsOrganization(), "Launcher");
    s.setValue("syncToInternalStorageEnabled", enabled);
    updateSharedFolderControlsEnabled();
  });
  winShareLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Sync to internal storage"), QStringLiteral("Import into DCIM/Shared via WSL before launch"), m_syncToInternalStorageCheckBox, winShareCard));

  m_nativeSdSharingCheckBox = new StudioTheme::StudioSwitch(QString(), winShareCard);
  const QString sdEnabledOverride = qEnvironmentVariable("CUSTOM_ANDROID_NATIVE_SD_ENABLED").trimmed();
  const bool nativeSdEnabled = sdEnabledOverride.isEmpty()
      ? settings.value("nativeSdSharingEnabled", false).toBool()
      : (sdEnabledOverride == "1" || sdEnabledOverride.compare("true", Qt::CaseInsensitive) == 0);
  m_nativeSdSharingCheckBox->setChecked(nativeSdEnabled);
  m_vmManager->setNativeSdSharingEnabled(nativeSdEnabled);
  connect(m_nativeSdSharingCheckBox, &QCheckBox::toggled, this, [this](bool enabled) {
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
  winShareLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Removable SD sharing"), QStringLiteral("Offline FAT32 card · 32 GiB logical"), m_nativeSdSharingCheckBox, winShareCard));

  auto *sdLocCtrl = new QWidget(winShareCard);
  auto *sdLocLay = new QHBoxLayout(sdLocCtrl);
  sdLocLay->setContentsMargins(0, 0, 0, 0);
  sdLocLay->setSpacing(8);
  m_sdStoragePathLineEdit = new QLineEdit(sdLocCtrl);
  m_sdStoragePathLineEdit->setMinimumWidth(200);
  QString savedSdLocation = qEnvironmentVariable("CUSTOM_ANDROID_NATIVE_SD_CACHE").trimmed();
  if (savedSdLocation.isEmpty()) savedSdLocation = settings.value("nativeSdStorageDirectory", defaultSdStorageDirectory()).toString();
  m_sdStoragePathLineEdit->setText(savedSdLocation);
  m_sdStoragePathLineEdit->setReadOnly(true);
  m_browseSdStorageBtn = StudioTheme::makeStudioButton(QStringLiteral("folder"), QStringLiteral("Browse"), QString(), sdLocCtrl);
  connect(m_browseSdStorageBtn, &QPushButton::clicked, this, &MainWindow::onBrowseSdStorageClicked);
  m_changeSdStorageBtn = StudioTheme::makeStudioButton(QStringLiteral("check"), QStringLiteral("Apply path"), QString(), sdLocCtrl);
  connect(m_changeSdStorageBtn, &QPushButton::clicked, this, &MainWindow::onChangeSdStorageLocationClicked);
  sdLocLay->addWidget(m_sdStoragePathLineEdit, 1);
  sdLocLay->addWidget(m_browseSdStorageBtn);
  sdLocLay->addWidget(m_changeSdStorageBtn);
  m_sdStorageMetricsLabel = nullptr;
  winShareLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("SD image location"), QStringLiteral("Calculating usage..."), sdLocCtrl, winShareCard, nullptr, &m_sdStorageMetricsLabel));
  updateSdStorageMetrics();

  auto *sdToolCtrl = new QWidget(winShareCard);
  auto *sdToolLay = new QHBoxLayout(sdToolCtrl);
  sdToolLay->setContentsMargins(0, 0, 0, 0);
  sdToolLay->setSpacing(8);
  m_nativeSdProgressBar = new QProgressBar(sdToolCtrl);
  m_nativeSdProgressBar->setRange(0, 100);
  m_nativeSdProgressBar->setValue(0);
  m_nativeSdProgressBar->setFixedWidth(120);
  m_nativeSdProgressBar->setVisible(false);
  m_cancelSdPreparationBtn = StudioTheme::makeStudioButton(QStringLiteral("stop"), QStringLiteral("Cancel"), QString(), sdToolCtrl);
  m_cancelSdPreparationBtn->setEnabled(false);
  connect(m_cancelSdPreparationBtn, &QPushButton::clicked, this, &MainWindow::onCancelSdPreparationClicked);
  m_recreateSdCardBtn = StudioTheme::makeStudioButton(QStringLiteral("refresh"), QStringLiteral("Recreate card"), QStringLiteral("warn"), sdToolCtrl);
  connect(m_recreateSdCardBtn, &QPushButton::clicked, this, &MainWindow::onRecreateSdCardClicked);
  sdToolLay->addWidget(m_nativeSdProgressBar);
  sdToolLay->addWidget(m_cancelSdPreparationBtn);
  sdToolLay->addWidget(m_recreateSdCardBtn);
  m_nativeSdStatusLabel = nullptr;
  winShareLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("SD card maintenance"),
      !nativeSdEnabled ? QStringLiteral("SD card disabled")
                       : (savedShared.isEmpty() ? QStringLiteral("Choose a folder to enable SD sharing")
                                                : QStringLiteral("SD card will be prepared before the next start")),
      sdToolCtrl, winShareCard, nullptr, &m_nativeSdStatusLabel));
  updateSharedFolderControlsEnabled();
  storLay->addWidget(winShareCard);

  storLay->addWidget(StudioTheme::makeWarningNote(
      QStringLiteral("health"),
      QStringLiteral("Read/write mounts can modify the Windows source files. Use a separate test folder."),
      storPage));
  storLay->addStretch();
  m_settingsStack->addWidget(storPage);

  // --- Category 4: Windows integration ---
  auto *winPage = new QWidget(m_settingsStack);
  auto *winLay = new QVBoxLayout(winPage);
  winLay->setContentsMargins(0, 0, 0, 0);
  QVBoxLayout *winCardLay = nullptr;
  auto *winCard = StudioTheme::makeCard(QStringLiteral("Desktop integration"), nullptr, winPage, &winCardLay);

  m_windowsNotifBridgeCheckBox = new StudioTheme::StudioSwitch(QString(), winCard);
  m_windowsNotifBridgeCheckBox->setChecked(settings.value("windowsNotificationBridgeEnabled", true).toBool());
  connect(m_windowsNotifBridgeCheckBox, &QCheckBox::toggled, this, [this](bool enabled) {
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
  winCardLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Android notifications"), QStringLiteral("Forward guest notifications to Windows tray toasts"), m_windowsNotifBridgeCheckBox, winCard));

  m_lowResourceTrayCheckBox = new StudioTheme::StudioSwitch(QString(), winCard);
  m_lowResourceTrayCheckBox->setChecked(settings.value("lowResourceTrayEnabled", true).toBool());
  connect(m_lowResourceTrayCheckBox, &QCheckBox::toggled, this, [this](bool enabled) {
    QSettings s(launcherSettingsOrganization(), "Launcher");
    s.setValue("lowResourceTrayEnabled", enabled);
    if (!enabled && m_vmManager && m_vmManager->isLowResourceTrayMode()) {
      m_vmManager->setLowResourceTrayMode(false);
    }
  });
  winCardLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Tray power saving"), QStringLiteral("Pause frame polling and lower priority while minimized"), m_lowResourceTrayCheckBox, winCard));
  winLay->addWidget(winCard);
  winLay->addStretch();
  m_settingsStack->addWidget(winPage);

  // --- Category 5: Automation ---
  auto *autoPage = new QWidget(m_settingsStack);
  auto *autoLay = new QVBoxLayout(autoPage);
  autoLay->setContentsMargins(0, 0, 0, 0);
  QVBoxLayout *autoCardLay = nullptr;
  auto *autoCard = StudioTheme::makeCard(QStringLiteral("Boot automation"), nullptr, autoPage, &autoCardLay);

  m_autoLaunchPhotosCheckBox = new StudioTheme::StudioSwitch(QString(), autoCard);
  const bool autoLaunchPhotos = settings.value("autoLaunchPhotosEnabled", false).toBool();
  m_autoLaunchPhotosCheckBox->setChecked(autoLaunchPhotos);
  m_vmManager->setAutoLaunchPhotosEnabled(autoLaunchPhotos);
  connect(m_autoLaunchPhotosCheckBox, &QCheckBox::toggled, this, [this](bool enabled) {
    QSettings s(launcherSettingsOrganization(), "Launcher");
    s.setValue("autoLaunchPhotosEnabled", enabled);
    if (m_vmManager) m_vmManager->setAutoLaunchPhotosEnabled(enabled);
  });
  autoCardLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Launch Google Photos"), QStringLiteral("Open after Android completes boot and ADB is ready"), m_autoLaunchPhotosCheckBox, autoCard));

  auto *navPathsSettingsBtn = StudioTheme::makeStudioButton(QStringLiteral("settings"), QStringLiteral("Configure"), QString(), autoCard);
  connect(navPathsSettingsBtn, &QPushButton::clicked, this, &MainWindow::openNavigationPathsDialog);
  autoCardLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Headless navigation paths"), QStringLiteral("Configure UI automation triggers and steps"), navPathsSettingsBtn, autoCard));
  autoLay->addWidget(autoCard);
  autoLay->addStretch();
  m_settingsStack->addWidget(autoPage);

  // --- Category 6: Logging & diagnostics ---
  auto *logSetPage = new QWidget(m_settingsStack);
  auto *logSetLay = new QVBoxLayout(logSetPage);
  logSetLay->setContentsMargins(0, 0, 0, 0);
  logSetLay->setSpacing(14);

  const core::LoggingSettings savedLogging = core::ConfigManager::getLoggingSettings();
  QVBoxLayout *qemuOutLay = nullptr;
  auto *qemuOutCard = StudioTheme::makeCard(QStringLiteral("QEMU output"), nullptr, logSetPage, &qemuOutLay);

  m_loggingModeCombo = new QComboBox(qemuOutCard);
  m_loggingModeCombo->addItem("Normal (recommended)", "normal");
  m_loggingModeCombo->addItem("Diagnostic", "diagnostic");
  m_loggingModeCombo->setCurrentIndex(m_loggingModeCombo->findData(QString::fromStdString(savedLogging.mode)));
  qemuOutLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Logging level"), QStringLiteral("Applies on next VM start"), m_loggingModeCombo, qemuOutCard));

  auto makeLogLevelCombo = [qemuOutCard](int initialValue) {
    auto *combo = new QComboBox(qemuOutCard);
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
  qemuOutLay->addWidget(StudioTheme::makeSettingRow(QStringLiteral("SD card controller"), QStringLiteral("Device trace output"), m_sdhciLogLevelCombo, qemuOutCard));
  qemuOutLay->addWidget(StudioTheme::makeSettingRow(QStringLiteral("Display controller"), QStringLiteral("Device trace output"), m_dispccLogLevelCombo, qemuOutCard));
  qemuOutLay->addWidget(StudioTheme::makeSettingRow(QStringLiteral("Interrupt controller"), QStringLiteral("Device trace output"), m_gicLogLevelCombo, qemuOutCard));
  qemuOutLay->addWidget(StudioTheme::makeSettingRow(QStringLiteral("UFS storage controller"), QStringLiteral("Device trace output"), m_ufsLogLevelCombo, qemuOutCard));
  logSetLay->addWidget(qemuOutCard);

  QVBoxLayout *serCapLay = nullptr;
  auto *serCapCard = StudioTheme::makeCard(QStringLiteral("Serial capture"), nullptr, logSetPage, &serCapLay);
  m_pl011CaptureCheckBox = new StudioTheme::StudioSwitch(QString(), serCapCard);
  m_pl011CaptureCheckBox->setChecked(savedLogging.pl011CaptureEnabled);
  serCapLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Capture PL011 serial output"), QStringLiteral("Write raw boot output to a file"), m_pl011CaptureCheckBox, serCapCard));

  auto *capCtrl = new QWidget(serCapCard);
  auto *capLay = new QHBoxLayout(capCtrl);
  capLay->setContentsMargins(0, 0, 0, 0);
  capLay->setSpacing(8);
  m_pl011CapturePathEdit = new QLineEdit(QString::fromStdString(savedLogging.pl011CapturePath), capCtrl);
  m_pl011CapturePathEdit->setMinimumWidth(240);
  m_browsePl011CaptureBtn = StudioTheme::makeStudioButton(QStringLiteral("folder"), QStringLiteral("Browse"), QString(), capCtrl);
  connect(m_browsePl011CaptureBtn, &QPushButton::clicked, this, &MainWindow::onBrowsePl011CaptureClicked);
  capLay->addWidget(m_pl011CapturePathEdit, 1);
  capLay->addWidget(m_browsePl011CaptureBtn);
  serCapLay->addWidget(StudioTheme::makeSettingRow(
      QStringLiteral("Capture file"), QStringLiteral("Output destination"), capCtrl, serCapCard));
  logSetLay->addWidget(serCapCard);
  logSetLay->addStretch();
  m_settingsStack->addWidget(logSetPage);

  connect(m_loggingModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onLoggingSettingsChanged);
  for (QComboBox *levelCombo : {m_sdhciLogLevelCombo, m_dispccLogLevelCombo, m_gicLogLevelCombo, m_ufsLogLevelCombo}) {
    connect(levelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onLoggingSettingsChanged);
  }
  connect(m_pl011CaptureCheckBox, &QCheckBox::toggled, this, &MainWindow::onLoggingSettingsChanged);
  connect(m_pl011CapturePathEdit, &QLineEdit::textChanged, this, &MainWindow::onLoggingSettingsChanged);
  onLoggingSettingsChanged();

  layoutRow->addLayout(rightCol, 1);
  outerLay->addLayout(layoutRow, 1);

  scroll->setWidget(page);
  m_stackedWidget->addWidget(scroll);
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
  if (m_displayResPill) {
    m_displayResPill->setText(
        QString::fromStdString(core::ConfigManager::getDisplayResolution())
            .replace('x', QStringLiteral(" × ")));
  }
  if (m_displayViewport) {
    const QStringList parts = QString::fromStdString(core::ConfigManager::getDisplayResolution()).split(QLatin1Char('x'));
    if (parts.size() == 2 && parts[0].toInt() > 0 && parts[1].toInt() > 0) {
      m_displayViewport->setTargetResolution(QSize(parts[0].toInt(), parts[1].toInt()));
    }
  }

  updateLaunchSummary();
  updateDashboardStats();
}

void MainWindow::onDisableAnimationsToggled(bool checked) {
  core::ConfigManager::setDisableAnimations(checked);
  LOG_LAUNCHER_INFO("Disable Android animations set to: {}", checked);
}

void MainWindow::onMttcgToggled(bool checked) {
  core::ConfigManager::setMttcgEnabled(checked);
  LOG_LAUNCHER_INFO("Multi-Threaded TCG set to: {}", checked);
  if (m_displayResPill) {
    m_displayResPill->setText(
        QString::fromStdString(core::ConfigManager::getDisplayResolution())
            .replace('x', QStringLiteral(" × ")));
  }
  if (m_displayViewport) {
    const QStringList parts = QString::fromStdString(core::ConfigManager::getDisplayResolution()).split(QLatin1Char('x'));
    if (parts.size() == 2 && parts[0].toInt() > 0 && parts[1].toInt() > 0) {
      m_displayViewport->setTargetResolution(QSize(parts[0].toInt(), parts[1].toInt()));
    }
  }

  updateLaunchSummary();
  updateDashboardStats();
}

void MainWindow::onSplitDisplayCoreToggled(bool checked) {
  core::ConfigManager::setSplitDisplayCore(checked);
  LOG_LAUNCHER_INFO("Split Display Core (N+1) set to: {}", checked);
  updateLaunchSummary();
  updateDashboardStats();
}

void MainWindow::onNetworkBackendChanged(int index) {
  if (!m_settingsNetworkCombo || index < 0) return;
  const std::string backend =
      m_settingsNetworkCombo->itemData(index).toString().toStdString();
  core::ConfigManager::setNetworkBackend(backend);
  LOG_LAUNCHER_INFO("VM network backend set to: {}", backend);
  if (m_displayResPill) {
    m_displayResPill->setText(
        QString::fromStdString(core::ConfigManager::getDisplayResolution())
            .replace('x', QStringLiteral(" × ")));
  }
  if (m_displayViewport) {
    const QStringList parts = QString::fromStdString(core::ConfigManager::getDisplayResolution()).split(QLatin1Char('x'));
    if (parts.size() == 2 && parts[0].toInt() > 0 && parts[1].toInt() > 0) {
      m_displayViewport->setTargetResolution(QSize(parts[0].toInt(), parts[1].toInt()));
    }
  }

  updateLaunchSummary();
  updateDashboardStats();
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
  if (m_displayResPill) {
    m_displayResPill->setText(
        QString::fromStdString(core::ConfigManager::getDisplayResolution())
            .replace('x', QStringLiteral(" × ")));
  }
  if (m_displayViewport) {
    const QStringList parts = QString::fromStdString(core::ConfigManager::getDisplayResolution()).split(QLatin1Char('x'));
    if (parts.size() == 2 && parts[0].toInt() > 0 && parts[1].toInt() > 0) {
      m_displayViewport->setTargetResolution(QSize(parts[0].toInt(), parts[1].toInt()));
    }
  }

  updateLaunchSummary();
  updateDashboardStats();
}

void MainWindow::onTbSizeChanged(int index) {
  if (!m_settingsTbSizeCombo || index < 0) return;
  const int tbMb = m_settingsTbSizeCombo->itemData(index).toInt();
  core::ConfigManager::setTcgTbSizeMb(tbMb);
  LOG_LAUNCHER_INFO("TCG tb_size set to {} MiB", tbMb);
  updateLaunchSummary();
}

void MainWindow::onFrameGenModeChanged(int index) {
  QComboBox* senderCombo = qobject_cast<QComboBox*>(sender());
  if (!senderCombo || index < 0) return;
  const int fgMode = std::clamp(senderCombo->itemData(index).toInt(), 0, 2);
  core::ConfigManager::setFrameGenMode(fgMode);
  for (QComboBox* combo : {m_displayFrameGenCombo, m_settingsFrameGenCombo}) {
    if (!combo || combo == senderCombo) continue;
    QSignalBlocker blocker(combo);
    const int idx = combo->findData(fgMode);
    if (idx >= 0) combo->setCurrentIndex(idx);
  }
  if (m_displayViewport) {
    m_displayViewport->setFrameGenMode(
        static_cast<DisplayViewport::FrameGenMode>(fgMode));
  }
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
  setGlobalStateBadge(QStringLiteral("Shutting down Android for reboot..."), 2);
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
  auto *scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);

  auto *page = new QWidget(scroll);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(28, 24, 28, 24);
  layout->setSpacing(14);

  m_refreshSnapshotsBtn = StudioTheme::makeStudioButton(
      QStringLiteral("refresh"), QStringLiteral("Refresh"), QString(), page);
  connect(m_refreshSnapshotsBtn, &QPushButton::clicked, this, &MainWindow::refreshSnapshotsList);

  layout->addWidget(StudioTheme::makePageHeader(
      QStringLiteral("Workspace / Storage"),
      QStringLiteral("Snapshots"),
      QStringLiteral("Choose a saved Android boot state."),
      {m_refreshSnapshotsBtn},
      page));

  auto *splitRow = new QHBoxLayout();
  splitRow->setSpacing(14);

  m_snapshotStatusLabel = StudioTheme::makePill(QStringLiteral("Scanning..."), StudioTheme::PillTone::Gray, page);
  QVBoxLayout *tableCardLay = nullptr;
  auto *tableCard = StudioTheme::makeCard(QStringLiteral("Saved snapshots"), m_snapshotStatusLabel, page, &tableCardLay);
  tableCardLay->setContentsMargins(0, 0, 0, 6);

  m_snapshotsTable = new QTableWidget(tableCard);
  m_snapshotsTable->setColumnCount(5);
  m_snapshotsTable->setHorizontalHeaderLabels(
      {QStringLiteral("Snapshot image"), QStringLiteral("Tag"),
       QStringLiteral("Size"), QStringLiteral("Date"), QStringLiteral("Full path")});
  m_snapshotsTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  for (int col = 1; col < 5; ++col) {
    m_snapshotsTable->horizontalHeader()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
  }
  m_snapshotsTable->setColumnHidden(4, true);
  m_snapshotsTable->verticalHeader()->setVisible(false);
  m_snapshotsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_snapshotsTable->setSelectionMode(QAbstractItemView::SingleSelection);
  m_snapshotsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_snapshotsTable->setShowGrid(false);
  connect(m_snapshotsTable, &QTableWidget::currentCellChanged, this,
          [this](int, int, int, int) { updateSelectedSnapshotInspector(); });
  tableCardLay->addWidget(m_snapshotsTable, 1);

  QVBoxLayout *detLay = nullptr;
  auto *detCard = StudioTheme::makeCard(QStringLiteral("Snapshot details"), nullptr, page, &detLay);
  detCard->setMinimumWidth(290);
  detCard->setMaximumWidth(380);
  detLay->addWidget(StudioTheme::makeTileIcon(QStringLiteral("snap"), true, 34, detCard));
  detLay->addWidget(StudioTheme::makeKeyValueGrid(
      {{QStringLiteral("Image"), QStringLiteral("—")},
       {QStringLiteral("Tag"), QStringLiteral("—")},
       {QStringLiteral("Size"), QStringLiteral("—")},
       {QStringLiteral("Date"), QStringLiteral("—")},
       {QStringLiteral("Folder"), QStringLiteral("—")}},
      detCard, &m_snapDetailValues));

  m_useSnapshotBtn = StudioTheme::makeStudioButton(
      QStringLiteral("arrow"), QStringLiteral("Use snapshot"), QStringLiteral("primary"), detCard);
  connect(m_useSnapshotBtn, &QPushButton::clicked, this, &MainWindow::onUseSelectedSnapshotClicked);
  detLay->addWidget(m_useSnapshotBtn);
  detLay->addStretch();

  splitRow->addWidget(tableCard, 22);
  splitRow->addWidget(detCard, 10);
  layout->addLayout(splitRow, 1);

  scroll->setWidget(page);
  m_stackedWidget->addWidget(scroll);
}

void MainWindow::updateSelectedSnapshotInspector() {
  if (!m_snapshotsTable || m_snapDetailValues.size() < 5) return;
  const int row = m_snapshotsTable->currentRow();
  if (row < 0) {
    for (QLabel *v : m_snapDetailValues) v->setText(QStringLiteral("—"));
    return;
  }
  auto cell = [this, row](int col) {
    return m_snapshotsTable->item(row, col) ? m_snapshotsTable->item(row, col)->text() : QStringLiteral("—");
  };
  m_snapDetailValues[0]->setText(cell(0));
  m_snapDetailValues[1]->setText(cell(1));
  m_snapDetailValues[2]->setText(cell(2));
  m_snapDetailValues[3]->setText(cell(3));
  m_snapDetailValues[4]->setText(QFileInfo(cell(4)).absolutePath());
}

void MainWindow::setupOverlaysPage() {
  auto *scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);

  auto *page = new QWidget(scroll);
  auto *layout = new QVBoxLayout(page);
  layout->setContentsMargins(28, 24, 28, 24);
  layout->setSpacing(14);

  auto *refreshBtn = StudioTheme::makeStudioButton(
      QStringLiteral("refresh"), QStringLiteral("Refresh"), QString(), page);
  connect(refreshBtn, &QPushButton::clicked, this, &MainWindow::refreshOverlayInventory);

  auto *healthBtn = StudioTheme::makeStudioButton(
      QStringLiteral("health"), QStringLiteral("Storage health"), QStringLiteral("primary"), page);
  connect(healthBtn, &QPushButton::clicked, this, &MainWindow::openStorageHealthDialog);

  layout->addWidget(StudioTheme::makePageHeader(
      QStringLiteral("Workspace / Storage"),
      QStringLiteral("Overlays"),
      QStringLiteral("Manage QCOW2 images and the folders that store them."),
      {refreshBtn, healthBtn},
      page));

  // Top Card: Custom storage folder
  QSettings settings(launcherSettingsOrganization(), "Launcher");
  const bool useCustom = settings.value("useCustomAndroidStorageDirectory", false).toBool();
  const QString configured = settings.value("androidStorageDirectory").toString().trimmed();

  m_customStorageDirectoryCheckBox = new StudioTheme::StudioSwitch(QStringLiteral("Custom folder"), page);
  m_customStorageDirectoryCheckBox->setChecked(useCustom);

  QVBoxLayout *folderCardLay = nullptr;
  auto *folderCard = StudioTheme::makeCard(
      QStringLiteral("Custom storage folder"), m_customStorageDirectoryCheckBox, page, &folderCardLay);
  QWidget *folderHost = folderCardLay->parentWidget();

  auto *locCtrl = new QWidget(folderHost);
  auto *locLay = new QHBoxLayout(locCtrl);
  locLay->setContentsMargins(0, 0, 0, 4);
  locLay->setSpacing(8);
  m_storageDirectoryLineEdit = new QLineEdit(
      configured.isEmpty() ? AndroidStorageManager::defaultDataDirectory() : configured, locCtrl);
  m_storageDirectoryLineEdit->setMinimumWidth(240);
  m_storageDirectoryLineEdit->setEnabled(useCustom);
  m_browseStorageDirectoryBtn = StudioTheme::makeStudioButton(
      QStringLiteral("folder"), QStringLiteral("Browse"), QString(), locCtrl);
  m_browseStorageDirectoryBtn->setEnabled(useCustom);
  locLay->addWidget(m_storageDirectoryLineEdit, 1);
  locLay->addWidget(m_browseStorageDirectoryBtn);
  folderCardLay->addWidget(locCtrl);

  m_overlayPathsLabel = new QLabel(folderHost);
  m_overlayPathsLabel->setWordWrap(true);
  m_overlayPathsLabel->setObjectName(QStringLiteral("pathSummary"));
  auto refreshPaths = [this]() {
    const QString root = m_customStorageDirectoryCheckBox->isChecked()
        ? QDir::cleanPath(m_storageDirectoryLineEdit->text().trimmed())
        : AndroidStorageManager::defaultDataDirectory();
    const std::string selectedMainStorage =
        core::ConfigManager::getSelectedMainStorageOverlay();
    const QString normalStorage = selectedMainStorage.empty()
        ? QDir(QDir(root).filePath("overlays")).filePath("persistantStorage.qcow2")
        : QString::fromStdString(selectedMainStorage);
    m_overlayPathsLabel->setText(QString("Data root: %1\nActive snapshot folder: %2\nNormal boot image: %3")
                                     .arg(root, QDir(root).filePath("snapshots"), normalStorage));
  };
  folderCardLay->addWidget(m_overlayPathsLabel);
  layout->addWidget(folderCard);

  // Split: Disk images table + Overlay details
  auto *splitRow = new QHBoxLayout();
  splitRow->setSpacing(14);

  m_overlayCountPill = StudioTheme::makePill(QStringLiteral("0 images"), StudioTheme::PillTone::Gray, page);
  QVBoxLayout *invLay = nullptr;
  auto *invCard = StudioTheme::makeCard(QStringLiteral("Disk images"), m_overlayCountPill, page, &invLay);
  invLay->setContentsMargins(0, 0, 0, 6);

  m_overlayInventoryTable = new QTableWidget(invCard);
  m_overlayInventoryTable->setColumnCount(3);
  m_overlayInventoryTable->setHorizontalHeaderLabels(
      {QStringLiteral("Type"), QStringLiteral("QCOW2 image"), QStringLiteral("Subfolder")});
  m_overlayInventoryTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  m_overlayInventoryTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  m_overlayInventoryTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
  m_overlayInventoryTable->verticalHeader()->setVisible(false);
  m_overlayInventoryTable->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_overlayInventoryTable->setSelectionMode(QAbstractItemView::SingleSelection);
  m_overlayInventoryTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_overlayInventoryTable->setShowGrid(false);
  connect(m_overlayInventoryTable, &QTableWidget::currentCellChanged, this,
          [this](int, int, int, int) { updateSelectedOverlayInspector(); });
  invLay->addWidget(m_overlayInventoryTable, 1);

  QVBoxLayout *ovDetLay = nullptr;
  auto *ovDetCard = StudioTheme::makeCard(QStringLiteral("Overlay details"), nullptr, page, &ovDetLay);
  ovDetCard->setMinimumWidth(290);
  ovDetCard->setMaximumWidth(380);
  ovDetLay->addWidget(StudioTheme::makeTileIcon(QStringLiteral("layers"), true, 34, ovDetCard));
  ovDetLay->addWidget(StudioTheme::makeKeyValueGrid(
      {{QStringLiteral("Image"), QStringLiteral("—")},
       {QStringLiteral("Type"), QStringLiteral("—")},
       {QStringLiteral("Location"), QStringLiteral("—")}},
      ovDetCard, &m_overlayDetailValues));

  m_useOverlayBtn = StudioTheme::makeStudioButton(
      QStringLiteral("arrow"), QStringLiteral("Use for normal boot"), QStringLiteral("primary"), ovDetCard);
  connect(m_useOverlayBtn, &QPushButton::clicked, this, &MainWindow::onUseSelectedOverlayClicked);
  ovDetLay->addWidget(m_useOverlayBtn);
  ovDetLay->addStretch();

  splitRow->addWidget(invCard, 22);
  splitRow->addWidget(ovDetCard, 10);
  layout->addLayout(splitRow, 1);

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
  connect(m_storageDirectoryLineEdit, &QLineEdit::editingFinished, this, saveLocation);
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

  scroll->setWidget(page);
  m_stackedWidget->addWidget(scroll);
}

void MainWindow::updateSelectedOverlayInspector() {
  if (!m_overlayInventoryTable || m_overlayDetailValues.size() < 3) return;
  const int row = m_overlayInventoryTable->currentRow();
  if (row < 0) {
    for (QLabel *v : m_overlayDetailValues) v->setText(QStringLiteral("—"));
    return;
  }
  auto cell = [this, row](int col) {
    QTableWidgetItem *item = m_overlayInventoryTable->item(row, col);
    if (!item) return QStringLiteral("—");
    if (col == 2) {
      const QString fullPath = item->data(Qt::UserRole).toString();
      if (!fullPath.isEmpty()) return fullPath;
    }
    return item->text();
  };
  m_overlayDetailValues[0]->setText(cell(1));
  m_overlayDetailValues[1]->setText(cell(0));
  m_overlayDetailValues[2]->setText(cell(2));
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
    auto *imgItem = new QTableWidgetItem(images[row].file.fileName());
    imgItem->setToolTip(images[row].file.absoluteFilePath());
    m_overlayInventoryTable->setItem(row, 1, imgItem);
    const QString folderLabel = images[row].file.dir().dirName();
    auto *locItem = new QTableWidgetItem(folderLabel.isEmpty() ? images[row].file.absolutePath() : folderLabel);
    locItem->setData(Qt::UserRole, images[row].file.absoluteFilePath());
    locItem->setToolTip(images[row].file.absoluteFilePath());
    m_overlayInventoryTable->setItem(row, 2, locItem);
  }
  if (m_overlayCountPill) {
    m_overlayCountPill->setText(QStringLiteral("%1 images").arg(images.size()));
  }
  if (images.size() > 0 && m_overlayInventoryTable->currentRow() < 0) {
    m_overlayInventoryTable->selectRow(0);
  }
  updateSelectedOverlayInspector();
}

void MainWindow::onUseSelectedOverlayClicked() {
  if (!m_overlayInventoryTable || !m_storageModeCombo ||
      (m_vmManager && m_vmManager->isVmRunning()))
    return;
  const int row = m_overlayInventoryTable->currentRow();
  QTableWidgetItem *locItem = (row >= 0) ? m_overlayInventoryTable->item(row, 2) : nullptr;
  if (!locItem) {
    QMessageBox::information(this, "Choose an overlay",
                             "Select a QCOW2 overlay from the list first.");
    return;
  }

  QString path = locItem->data(Qt::UserRole).toString();
  if (path.isEmpty()) path = locItem->text();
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
  setGlobalStateBadge(
      QString("Selected %1 as normal persistent storage")
          .arg(QFileInfo(path).fileName()),
      1);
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
                static const QStringList kSizeUnits = {
                    QStringLiteral("B"),   QStringLiteral("K"),
                    QStringLiteral("M"),   QStringLiteral("G"),
                    QStringLiteral("T"),   QStringLiteral("KiB"),
                    QStringLiteral("MiB"), QStringLiteral("GiB"),
                    QStringLiteral("TiB")};
                if (cols.size() >= 6 && kSizeUnits.contains(cols[3])) {
                  m_snapshotEntries.push_back(
                      {fileName, fullPath, cols[1],
                       cols[2] + " " + cols[3],
                       cols[4] + " " + cols[5]});
                } else if (cols.size() >= 5) {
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
        QString("%1 images")
            .arg(m_snapshotEntries.size()));
  }
  if (m_snapshotsTable && m_snapshotEntries.size() > 0 && m_snapshotsTable->currentRow() < 0) {
    m_snapshotsTable->selectRow(0);
  }
  updateSelectedSnapshotInspector();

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
  setGlobalStateBadge(QString("Selected snapshot %1 for a disposable development boot").arg(tag), 1);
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
  const QString resStr = QString::fromStdString(core::ConfigManager::getDisplayResolution());
  setComboByData(m_settingsResolutionCombo, resStr);
  if (m_displayViewport) {
    const QStringList parts = resStr.split(QLatin1Char('x'));
    if (parts.size() == 2 && parts[0].toInt() > 0 && parts[1].toInt() > 0) {
      m_displayViewport->setTargetResolution(QSize(parts[0].toInt(), parts[1].toInt()));
    }
  }
  if (m_disableAnimationsCheckBox) {
    QSignalBlocker blocker(m_disableAnimationsCheckBox);
    m_disableAnimationsCheckBox->setChecked(
        core::ConfigManager::getDisableAnimations());
  }

  setComboByData(m_settingsRamCombo,
                 core::ConfigManager::getMemoryMb());
  setComboByData(m_settingsTbSizeCombo,
                 core::ConfigManager::getTcgTbSizeMb());
  const int fgMode = core::ConfigManager::getFrameGenMode();
  setComboByData(m_displayFrameGenCombo, fgMode);
  setComboByData(m_settingsFrameGenCombo, fgMode);
  if (m_displayViewport) {
    m_displayViewport->setFrameGenMode(
        static_cast<DisplayViewport::FrameGenMode>(fgMode));
  }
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
  if (m_splitDisplayCoreCheckBox) {
    QSignalBlocker blocker(m_splitDisplayCoreCheckBox);
    m_splitDisplayCoreCheckBox->setChecked(core::ConfigManager::getSplitDisplayCore());
    m_splitDisplayCoreCheckBox->setEnabled(!m_vmManager->isVmRunning());
  }

  if (m_displayResPill) {
    m_displayResPill->setText(
        QString::fromStdString(core::ConfigManager::getDisplayResolution())
            .replace('x', QStringLiteral(" × ")));
  }
  if (m_displayViewport) {
    const QStringList parts = QString::fromStdString(core::ConfigManager::getDisplayResolution()).split(QLatin1Char('x'));
    if (parts.size() == 2 && parts[0].toInt() > 0 && parts[1].toInt() > 0) {
      m_displayViewport->setTargetResolution(QSize(parts[0].toInt(), parts[1].toInt()));
    }
  }

  updateLaunchSummary();
  updateDashboardStats();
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
  if (m_settingsTbSizeCombo)
    m_settingsTbSizeCombo->setEnabled(enabled);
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
  if (m_splitDisplayCoreCheckBox)
    m_splitDisplayCoreCheckBox->setEnabled(enabled);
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
    m_dashLaunchBtn->setText(QString("Launch VM (%1 · %2c)")
                                 .arg(graphicsDisplayName(mode))
                                 .arg(cores));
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
        this, "SD card folder contains an existing image",
        "This storage directory already contains an SD card image. Delete or recreate the card before switching to a different storage directory.");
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
  auto *scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);

  auto *page = new QWidget(scroll);
  auto *outerLay = new QVBoxLayout(page);
  outerLay->setContentsMargins(28, 24, 28, 24);
  outerLay->setSpacing(14);

  auto *bootDoctorTopBtn = StudioTheme::makeStudioButton(
      QStringLiteral("health"), QStringLiteral("Run Boot Doctor"), QString(), page);
  bootDoctorTopBtn->setToolTip(QStringLiteral("Inspect serial/log errors and suggest Pre-Init HAL fixes"));
  connect(bootDoctorTopBtn, &QPushButton::clicked, this, &MainWindow::runBootDoctorAnalysis);

  auto *exportLogBtn = StudioTheme::makeStudioButton(
      QStringLiteral("download"), QStringLiteral("Export log"), QStringLiteral("primary"), page);
  connect(exportLogBtn, &QPushButton::clicked, this, &MainWindow::exportLogsToFile);

  outerLay->addWidget(StudioTheme::makePageHeader(
      QStringLiteral("Diagnostics / Session"),
      QStringLiteral("Logs"),
      QStringLiteral("Follow startup checkpoints, read console output or inspect crashes."),
      {bootDoctorTopBtn, exportLogBtn},
      page));

  // Filter Row
  auto *filterRow = new QHBoxLayout();
  filterRow->setSpacing(10);
  m_logSearchEdit = new QLineEdit(page);
  m_logSearchEdit->setPlaceholderText(QStringLiteral("Search events or log lines..."));
  m_logSearchEdit->setMinimumWidth(240);
  m_logLevelCombo = new QComboBox(page);
  m_logLevelCombo->addItems({QStringLiteral("All levels"), QStringLiteral("Info"),
                             QStringLiteral("Warn"), QStringLiteral("Error")});
  m_logSessionPill = StudioTheme::makePill(QStringLiteral("Session idle"), StudioTheme::PillTone::Gray, page);
  filterRow->addWidget(m_logSearchEdit);
  filterRow->addWidget(m_logLevelCombo);
  filterRow->addStretch();
  filterRow->addWidget(m_logSessionPill);

  m_logTabWidget = new QTabWidget(page);

  // Tab 0: Boot Timeline (Split: Checkpoints list + Selected Event / Session Summary cards)
  auto *timelineTab = new QWidget(m_logTabWidget);
  auto *tlSplit = new QHBoxLayout(timelineTab);
  tlSplit->setContentsMargins(0, 6, 0, 0);
  tlSplit->setSpacing(14);

  QVBoxLayout *cpLay = nullptr;
  auto *cpCard = StudioTheme::makeCard(QStringLiteral("Boot checkpoints"), nullptr, timelineTab, &cpLay);
  cpLay->setContentsMargins(6, 6, 6, 6);
  m_timelineListWidget = new QListWidget(cpCard);
  cpLay->addWidget(m_timelineListWidget, 1);

  auto *sideCol = new QVBoxLayout();
  sideCol->setSpacing(14);

  QVBoxLayout *selEvLay = nullptr;
  auto *selEvCard = StudioTheme::makeCard(QStringLiteral("Selected event"), nullptr, timelineTab, &selEvLay);
  selEvCard->setMinimumWidth(290);
  selEvCard->setMaximumWidth(380);
  m_selectedEventTitle = new QLabel(QStringLiteral("No event selected"), selEvCard);
  m_selectedEventTitle->setStyleSheet(QStringLiteral("font-weight: 700; font-size: 14px;"));
  m_selectedEventTitle->setWordWrap(true);
  m_selectedEventDetail = new QLabel(QStringLiteral("Launch a VM to stream live boot checkpoints."), selEvCard);
  m_selectedEventDetail->setObjectName(QStringLiteral("studioMuted"));
  m_selectedEventDetail->setWordWrap(true);
  selEvLay->addWidget(m_selectedEventTitle);
  selEvLay->addWidget(m_selectedEventDetail);
  QList<QLabel*> evVals;
  selEvLay->addWidget(StudioTheme::makeKeyValueGrid(
      {{QStringLiteral("Elapsed"), QStringLiteral("—")},
       {QStringLiteral("Confidence"), QStringLiteral("—")}},
      selEvCard, &evVals));
  m_selectedEventElapsed = evVals[0];
  m_selectedEventConfidence = evVals[1];
  sideCol->addWidget(selEvCard);

  QVBoxLayout *sumLay = nullptr;
  auto *sumCard = StudioTheme::makeCard(QStringLiteral("Session summary"), nullptr, timelineTab, &sumLay);
  m_stateVmStarting = new QLabel(QStringLiteral("○ Preparing"), sumCard);
  m_stateKernelRunning = new QLabel(QStringLiteral("○ Kernel Running"), sumCard);
  m_stateUserspaceStarting = new QLabel(QStringLiteral("○ Userspace Starting"), sumCard);
  m_stateSystemServices = new QLabel(QStringLiteral("○ System Services"), sumCard);
  m_stateBootComplete = new QLabel(QStringLiteral("○ Boot Completed"), sumCard);
  sumLay->addWidget(m_stateVmStarting);
  sumLay->addWidget(m_stateKernelRunning);
  sumLay->addWidget(m_stateUserspaceStarting);
  sumLay->addWidget(m_stateSystemServices);
  sumLay->addWidget(m_stateBootComplete);

  m_bootStatsLabel = new QLabel(QStringLiteral("No active boot session."), sumCard);
  m_bootStatsLabel->setObjectName(QStringLiteral("studioMuted"));
  m_bootStatsLabel->setWordWrap(true);
  sumLay->addWidget(m_bootStatsLabel);
  sideCol->addWidget(sumCard);
  sideCol->addStretch();

  tlSplit->addWidget(cpCard, 22);
  tlSplit->addLayout(sideCol, 10);
  m_logTabWidget->addTab(timelineTab, QStringLiteral("Boot Timeline"));

  // Tab 1: Console Output
  auto *consoleTab = new QWidget(m_logTabWidget);
  auto *consoleLay = new QVBoxLayout(consoleTab);
  consoleLay->setContentsMargins(0, 6, 0, 0);
  QVBoxLayout *conCardLay = nullptr;
  auto *conCard = StudioTheme::makeCard(QStringLiteral("Console Output"), nullptr, consoleTab, &conCardLay);
  m_logsTextEdit = new QTextEdit(conCard);
  m_logsTextEdit->setReadOnly(true);
  m_logsTextEdit->document()->setMaximumBlockCount(2000);
  m_logsTextEdit->setMinimumHeight(340);
  conCardLay->addWidget(m_logsTextEdit, 1);
  consoleLay->addWidget(conCard, 1);
  m_logTabWidget->addTab(consoleTab, QStringLiteral("Console Output"));

  // Tab 2: Crash Analyzer
  auto *crashTab = new QWidget(m_logTabWidget);
  auto *crashLay = new QVBoxLayout(crashTab);
  crashLay->setContentsMargins(0, 6, 0, 0);
  QVBoxLayout *crashCardLay = nullptr;
  auto *crashCard = StudioTheme::makeCard(QStringLiteral("Crash Analyzer"), nullptr, crashTab, &crashCardLay);

  m_crashEmptyState = new QWidget(crashCard);
  auto *emptyLay = new QVBoxLayout(m_crashEmptyState);
  emptyLay->setContentsMargins(24, 36, 24, 36);
  emptyLay->setAlignment(Qt::AlignCenter);
  emptyLay->setSpacing(10);
  auto *emptyIcon = new QLabel(m_crashEmptyState);
  emptyIcon->setAlignment(Qt::AlignCenter);
  emptyIcon->setPixmap(StudioTheme::icon(QStringLiteral("health"), QColor(StudioTheme::kAccentGreen), 28).pixmap(28, 28));
  auto *emptyTitle = new QLabel(QStringLiteral("No crashes in this session"), m_crashEmptyState);
  emptyTitle->setObjectName(QStringLiteral("studioH2"));
  emptyTitle->setAlignment(Qt::AlignCenter);
  auto *emptyDesc = new QLabel(QStringLiteral("Run Boot Doctor to scan session logs for critical blockers or service loops."), m_crashEmptyState);
  emptyDesc->setObjectName(QStringLiteral("studioMuted"));
  emptyDesc->setAlignment(Qt::AlignCenter);
  auto *emptyDocBtn = StudioTheme::makeStudioButton(QStringLiteral("health"), QStringLiteral("Run Boot Doctor"), QString(), m_crashEmptyState);
  connect(emptyDocBtn, &QPushButton::clicked, this, &MainWindow::runBootDoctorAnalysis);
  emptyLay->addWidget(emptyIcon);
  emptyLay->addWidget(emptyTitle);
  emptyLay->addWidget(emptyDesc);
  emptyLay->addWidget(emptyDocBtn, 0, Qt::AlignCenter);
  crashCardLay->addWidget(m_crashEmptyState);

  m_crashAnalyzerEdit = new QTextEdit(crashCard);
  m_crashAnalyzerEdit->setReadOnly(true);
  m_crashAnalyzerEdit->setVisible(false);
  m_crashAnalyzerEdit->setMinimumHeight(320);
  crashCardLay->addWidget(m_crashAnalyzerEdit, 1);
  crashLay->addWidget(crashCard, 1);
  m_logTabWidget->addTab(crashTab, QStringLiteral("Crash Analyzer"));

  outerLay->addWidget(m_logTabWidget, 1);
  // Place filter row neatly below tab bar visually by inserting above logTabWidget:
  outerLay->insertLayout(1, filterRow);

  connect(m_logSearchEdit, &QLineEdit::textChanged, this, &MainWindow::filterLogEntries);
  connect(m_logLevelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::filterLogEntries);
  connect(m_timelineListWidget, &QListWidget::currentItemChanged, this,
          [this](QListWidgetItem *cur, QListWidgetItem *) {
            if (!cur) return;
            const QString det = cur->data(Qt::UserRole).toString();
            const QString elap = cur->data(Qt::UserRole + 1).toString();
            const QString conf = cur->data(Qt::UserRole + 2).toString();
            if (m_selectedEventTitle) m_selectedEventTitle->setText(det.isEmpty() ? cur->text() : det);
            if (m_selectedEventDetail) m_selectedEventDetail->setText(cur->text());
            if (m_selectedEventElapsed) m_selectedEventElapsed->setText(elap.isEmpty() ? QStringLiteral("—") : elap);
            if (m_selectedEventConfidence) m_selectedEventConfidence->setText(conf.isEmpty() ? QStringLiteral("—") : conf);
          });

  resetBootChecklist();

  scroll->setWidget(page);
  m_stackedWidget->addWidget(scroll);
}

void MainWindow::resetBootChecklist() {
  m_stateVmStarting->setText("○ Preparing");
  m_stateKernelRunning->setText("○ Kernel Running");
  m_stateUserspaceStarting->setText("○ Userspace Starting");
  m_stateSystemServices->setText("○ System Services");
  m_stateBootComplete->setText("○ Boot Completed");

  QString style = "color: #ADB4C0; font-size: 12px;";
  m_stateVmStarting->setStyleSheet(style);
  m_stateKernelRunning->setStyleSheet(style);
  m_stateUserspaceStarting->setStyleSheet(style);
  m_stateSystemServices->setStyleSheet(style);
  m_stateBootComplete->setStyleSheet(style);

  if (m_crashEmptyState) m_crashEmptyState->setVisible(true);
  if (m_crashAnalyzerEdit) m_crashAnalyzerEdit->setVisible(false);
  if (m_selectedEventTitle) m_selectedEventTitle->setText(QStringLiteral("No event selected"));
  if (m_selectedEventDetail) m_selectedEventDetail->setText(QStringLiteral("Launch a VM to stream live boot checkpoints."));
  if (m_selectedEventElapsed) m_selectedEventElapsed->setText(QStringLiteral("—"));
  if (m_selectedEventConfidence) m_selectedEventConfidence->setText(QStringLiteral("—"));
  if (m_bootStatsLabel) {
    m_bootStatsLabel->setText(
        (m_vmManager && m_vmManager->isVmRunning())
            ? QStringLiteral("Boot session active...")
            : QStringLiteral("No active boot session."));
  }
  if (m_logSessionPill) {
    m_logSessionPill->setText(
        (m_vmManager && m_vmManager->isVmRunning())
            ? QStringLiteral("Booting...")
            : QStringLiteral("Session idle"));
    StudioTheme::setPillTone(m_logSessionPill,
                             (m_vmManager && m_vmManager->isVmRunning())
                                 ? StudioTheme::PillTone::Blue
                                 : StudioTheme::PillTone::Gray);
  }
}

void MainWindow::filterLogEntries() {
  const QString q = m_logSearchEdit ? m_logSearchEdit->text().trimmed() : QString();
  const int levelIdx = m_logLevelCombo ? m_logLevelCombo->currentIndex() : 0;

  if (m_timelineListWidget) {
    for (int i = 0; i < m_timelineListWidget->count(); ++i) {
      QListWidgetItem *it = m_timelineListWidget->item(i);
      const int sev = it->data(Qt::UserRole + 3).toInt();
      bool levelMatch = true;
      if (levelIdx == 1) levelMatch = (sev == static_cast<int>(EventSeverity::Info));
      else if (levelIdx == 2) levelMatch = (sev == static_cast<int>(EventSeverity::Warning));
      else if (levelIdx == 3) levelMatch = (sev >= static_cast<int>(EventSeverity::Error));
      const bool textMatch = q.isEmpty() || it->text().contains(q, Qt::CaseInsensitive);
      it->setHidden(!(levelMatch && textMatch));
    }
  }

  if (m_logsTextEdit && !m_fullLogTextCache.isEmpty()) {
    QScrollBar *sb = m_logsTextEdit->verticalScrollBar();
    const bool atBottom = !sb || sb->value() >= (sb->maximum() - 8);
    if (q.isEmpty() && levelIdx == 0) {
      m_logsTextEdit->setPlainText(m_fullLogTextCache);
    } else {
      QStringList filtered;
      for (const QString &ln : m_fullLogTextCache.split('\n')) {
        bool levelMatch = true;
        if (levelIdx == 1) {
          levelMatch = ln.contains(QLatin1String("[info]"), Qt::CaseInsensitive) ||
                       ln.contains(QLatin1String("info"), Qt::CaseInsensitive);
        } else if (levelIdx == 2) {
          levelMatch = ln.contains(QLatin1String("warn"), Qt::CaseInsensitive);
        } else if (levelIdx == 3) {
          levelMatch = ln.contains(QLatin1String("err"), Qt::CaseInsensitive) ||
                       ln.contains(QLatin1String("crit"), Qt::CaseInsensitive) ||
                       ln.contains(QLatin1String("panic"), Qt::CaseInsensitive) ||
                       ln.contains(QLatin1String("fail"), Qt::CaseInsensitive);
        }
        if (!levelMatch) continue;
        if (!q.isEmpty() && !ln.contains(q, Qt::CaseInsensitive)) continue;
        filtered.append(ln);
      }
      m_logsTextEdit->setPlainText(filtered.join('\n'));
    }
    if (atBottom && sb) {
      sb->setValue(sb->maximum());
    }
  }
}

void MainWindow::exportLogsToFile() {
  const QString outPath = QFileDialog::getSaveFileName(
      this, QStringLiteral("Export Session Log"),
      QStringLiteral("emulator-session.log"),
      QStringLiteral("Log Files (*.log *.txt)"));
  if (outPath.isEmpty()) return;
  QFile out(outPath);
  if (out.open(QIODevice::WriteOnly | QIODevice::Text)) {
    const QString text = m_fullLogTextCache.isEmpty()
        ? (m_logsTextEdit ? m_logsTextEdit->toPlainText() : QString())
        : m_fullLogTextCache;
    out.write(text.toUtf8());
    setGlobalStateBadge(QStringLiteral("Exported log to %1").arg(outPath), 1);
  }
}

void MainWindow::refreshLogPanel() {
  QString combined;
  if (m_vmManager) {
    const QString serial = m_vmManager->fullLogText().trimmed();
    if (!serial.isEmpty()) {
      combined += QStringLiteral("=== GUEST SERIAL / QEMU CONSOLE ===\n") + serial +
                  QStringLiteral("\n\n");
    }
  }

  const QString logPath =
      core::RuntimeAssetManifest::runtimeDirectory() + "/logs/launcher.log";
  std::ifstream in(logPath.toStdString());
  if (in) {
    std::stringstream ss;
    ss << in.rdbuf();
    const QString hostLog = QString::fromStdString(ss.str()).trimmed();
    if (!hostLog.isEmpty()) {
      if (!combined.isEmpty()) {
        combined += QStringLiteral("=== LAUNCHER LOG ===\n");
      }
      combined += hostLog;
    }
  }

  if (combined.isEmpty()) {
    m_fullLogTextCache = QStringLiteral(
        "[System Logging Output]\nLogs will appear here after the emulator starts.");
    if (m_logsTextEdit) m_logsTextEdit->setPlainText(m_fullLogTextCache);
  } else {
    m_fullLogTextCache = combined;
    filterLogEntries();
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
  trayMenu->setAttribute(Qt::WA_TranslucentBackground);
  trayMenu->setWindowFlag(Qt::NoDropShadowWindowHint, true);

  auto *showAction = trayMenu->addAction(
      StudioTheme::icon(QStringLiteral("monitor"), QColor(StudioTheme::kAccentBlue), 16),
      QStringLiteral("Show emulator"));
  connect(showAction, &QAction::triggered, this, &MainWindow::restoreFromTray);

  m_trayPhotosAction = trayMenu->addAction(
      StudioTheme::dotIcon(QColor(QStringLiteral("#F5D0DF")), 16),
      QStringLiteral("Photos: VM stopped"));
  connect(m_trayPhotosAction, &QAction::triggered, this, [this]() {
    if (m_photosMonitor && m_vmManager && m_vmManager->isVmRunning()) {
      m_photosMonitor->pollNow();
    }
  });

  trayMenu->addSeparator();
  const bool runningNow = m_vmManager && m_vmManager->isVmRunning();
  m_trayStopVmAction = trayMenu->addAction(
      StudioTheme::icon(QStringLiteral("stop"),
                        runningNow ? QColor(StudioTheme::kAccentPink) : QColor(QStringLiteral("#7D8593")),
                        16),
      QStringLiteral("Stop VM"));
  m_trayStopVmAction->setEnabled(runningNow);
  connect(m_trayStopVmAction, &QAction::triggered, this, [this]() {
    if (m_vmManager && m_vmManager->isVmRunning()) {
      setGlobalStateBadge(QStringLiteral("Stopping virtual machine..."), 2);
      m_vmManager->stopVm();
    }
  });

  trayMenu->addSeparator();
  auto *quitAction = trayMenu->addAction(
      StudioTheme::icon(QStringLiteral("logout"), QColor(QStringLiteral("#D6DCE6")), 16),
      QStringLiteral("Quit"));
  connect(quitAction, &QAction::triggered, this, &MainWindow::close);

  m_trayIcon->setContextMenu(trayMenu);
  connect(m_trayIcon, &QSystemTrayIcon::activated, this,
          [this](QSystemTrayIcon::ActivationReason reason) {
            if (reason == QSystemTrayIcon::DoubleClick ||
                reason == QSystemTrayIcon::Trigger) {
              restoreFromTray();
            }
          });

  connect(m_photosMonitor, &PhotosUploadMonitor::adbReconnectRequested, this,
          [this]() {
            if (m_vmManager) {
              m_vmManager->requestAdbReconnect();
            }
          });
  updateTrayPhotosStatus(m_photosMonitor->currentStatus());
  m_trayIcon->show();
}

void MainWindow::updateTrayPhotosStatus(
    const PhotosUploadMonitor::Status &status) {
  const QString summary = status.formatSummary();
  if (m_trayPhotosAction) {
    m_trayPhotosAction->setText(summary);
    QColor dotColor(QStringLiteral("#F5D0DF")); // Pink for stopped / unavailable
    if (status.state == PhotosUploadMonitor::Status::State::Checking ||
        status.state == PhotosUploadMonitor::Status::State::WaitingForAdb) {
      dotColor = QColor(QStringLiteral("#8AB7FF"));
    } else if (status.state == PhotosUploadMonitor::Status::State::Available) {
      if (status.remaining > 0 && status.unhashed > 0 && status.inFlight == 0) {
        dotColor = QColor(QStringLiteral("#8AB7FF")); // Blue for hashing
      } else {
        dotColor = QColor(QStringLiteral("#A2D9C6")); // Mint green for uploading / synced
      }
    }
    m_trayPhotosAction->setIcon(StudioTheme::dotIcon(dotColor, 16));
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
    setGlobalStateBadge(QStringLiteral("Saving state and stopping VM..."), 2);
    if (m_chromeStatePill) m_chromeStatePill->repaint();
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
  setGlobalStateBadge(
      QString("Wiped %1 persistent overlay(s) for %2.")
          .arg(removed)
          .arg(romName),
      1);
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
  setGlobalStateBadge(QStringLiteral("Running AOT compilation inside guest..."), 0);
  if (!m_vmManager->triggerAotCompile()) {
    if (m_aotBtn) {
      m_aotBtn->setEnabled(m_vmManager->isVmRunning());
      m_aotBtn->setText("Optimize Apps (AOT)");
    }
    setGlobalStateBadge(QStringLiteral("Failed to start AOT compilation."), 3);
  }
}

void MainWindow::onAotFinished(bool success, const QString &summary) {
  if (m_aotBtn) {
    m_aotBtn->setEnabled(m_vmManager && m_vmManager->isVmRunning());
    m_aotBtn->setText("Optimize Apps (AOT)");
  }
  setGlobalStateBadge(summary, success ? 1 : 2);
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
  auto *scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  m_shellPanel = new IntegratedShellPanel(m_vmManager, scroll);
  scroll->setWidget(m_shellPanel);
  m_stackedWidget->addWidget(scroll);
}

void MainWindow::setupTaskManagerPage() {
  auto *scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  m_taskManager = new AndroidTaskManager(m_vmManager, scroll);
  connect(m_taskManager, &AndroidTaskManager::inspectPackageRequested, this,
          [this](const QString &packageName) {
            if (m_shellPanel) m_shellPanel->setSuggestedPackage(packageName);
            switchToPage(7);
          });
  connect(m_taskManager, &AndroidTaskManager::logcatRequested, this,
          [this](int pid, const QString &) {
            if (m_shellPanel) {
              m_shellPanel->runAdbCommandInShell(
                  QStringLiteral("logcat -d --pid=%1 | tail -n 120").arg(pid));
            }
            switchToPage(7);
          });
  scroll->setWidget(m_taskManager);
  m_stackedWidget->addWidget(scroll);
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
  if (m_detachDisplayBtn) {
    m_detachDisplayBtn->setIcon(StudioTheme::icon(QStringLiteral("dock"), QColor(QStringLiteral("#14243B")), 18));
    m_detachDisplayBtn->setToolTip(QStringLiteral("Re-dock display"));
  }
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
  if (m_detachDisplayBtn) {
    m_detachDisplayBtn->setIcon(StudioTheme::icon(QStringLiteral("open"), QColor(QStringLiteral("#14243B")), 18));
    m_detachDisplayBtn->setToolTip(QStringLiteral("Detach display"));
  }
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
    setGlobalStateBadge("Screenshot saved to " + outPath, 1);
  } else {
    setGlobalStateBadge(QStringLiteral("No framebuffer available to screenshot."), 3);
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
  const auto rep = StorageHealthChecker::inspectAll(qemuImg, sdImg, shared, mdirExe, {});
  m_lastHealthChecked = true;
  m_lastHealthText = rep.healthy
      ? QStringLiteral("Passed")
      : QStringLiteral("%1 error(s)").arg(rep.errorCount);
  updateDashboardStats();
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
  if (m_fullLogTextCache.isEmpty()) {
    refreshLogPanel();
  }
  QStringList findings;
  const QString text = !m_fullLogTextCache.isEmpty()
      ? m_fullLogTextCache
      : (m_logsTextEdit ? m_logsTextEdit->toPlainText() : QString());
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
