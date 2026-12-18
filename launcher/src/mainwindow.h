#pragma once

#include <QButtonGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QEvent>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QListWidget>
#include <QMainWindow>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QStringList>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextEdit>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <functional>
#include <memory>

#include "boot_events/event_types.h"
#include "photos_upload_monitor.h"
#include "rom_manager/rom_manager.h"
#include "virtual_machine/vm_manager.h"

namespace StudioTheme {
class StudioSparklineWidget;
class StudioStatCard;
}

class AndroidTaskManager;
class DetachedDisplayWindow;
class QHBoxLayout;
class IntegratedShellPanel;
class NavigationPathRunner;
class WindowsNotificationBridge;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    void autoLaunchRom(const QString& romName);

protected:
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;

private slots:
    // Navigation
    void switchToPage(int index);

    // ROM actions
    void onInstallRomClicked();
    void onLaunchClicked();
    void onRemoveClicked();
    void onWipeDataClicked();
    void onRefreshClicked();
    void onRomInfoClicked();
    void updateSelectedRomInspector();

    // Custom QEMU / Storage / SD Path Handlers
    void onBrowseQemuClicked();
    void onBrowseSharedFolderClicked();
    void onBrowseSdStorageClicked();
    void onChangeSdStorageLocationClicked();
    void updateSdStorageMetrics();
    void onOpenSharedFolderClicked();
    void onCancelSdPreparationClicked();
    void onRecreateSdCardClicked();

    // Switchable Graphics & Multi-Core Hardware Controls
    void onGraphicsModeChanged(int index);
    void onCpuCoresChanged(int index);
    void onDisplayResolutionChanged(int index);
    void onDisableAnimationsToggled(bool checked);
    void onMttcgToggled(bool checked);
    void onSplitDisplayCoreToggled(bool checked);
    void onNetworkBackendChanged(int index);
    void onTapAdapterNameChanged();
    void onMemoryChanged(int index);
    void onTbSizeChanged(int index);
    void onFrameGenModeChanged(int index);
    void onRebootVmClicked();
    void onLoggingSettingsChanged();
    void onBrowsePl011CaptureClicked();
    void onSnapshotChanged(int index);
    void refreshSnapshotsList();
    void onUseSelectedSnapshotClicked();
    void updateSelectedSnapshotInspector();
    void onUseSelectedOverlayClicked();
    void updateSelectedOverlayInspector();

    // VM State Slot Callbacks
    void onVmStateChanged(bool running);
    void onAotOptimizeClicked();
    void onAotFinished(bool success, const QString& summary);

    // Boot Pipeline Real-time Callbacks
    void onBootEventDispatched(const BootEvent& event);
    void onBootStateChanged(BootState state);

    // Helpers to update page content
    void refreshLogPanel();
    void filterLogEntries();
    void exportLogsToFile();
    void updateDashboardStats();
    void showWindowsDrivesDialog();
    void showWindowsHardwareDialog();

private:
    struct SnapshotEntry {
        QString fileName;
        QString fullPath;
        QString tag;
        QString vmSize;
        QString date;
    };

    struct HostDriveInfo {
        QString driveLetter;
        QString label;
        qint64 freeGb = 0;
        qint64 totalGb = 0;
        int usedPercent = 0;
    };

    void setupUi();
    void setupSystemTray();
    void hideToTray();
    void restoreFromTray();
    void updateTrayPhotosStatus(const PhotosUploadMonitor::Status& status);
    void setupDashboardPage();
    void setupDisplayPage();
    void setupRomsPage();
    void setupSnapshotsPage();
    void setupOverlaysPage();
    void refreshOverlayInventory();
    void setupSettingsPage();
    void setupLogsPage();
    void setupShellsPage();
    void setupTaskManagerPage();
    void detachDisplayViewport();
    void reDockDisplayViewport();
    void captureDisplayScreenshot();
    void openStorageHealthDialog();
    void openRamdiskPreInitDialog();
    void openNavigationPathsDialog();
    void runBootDoctorAnalysis();
    void triggerNavigationPathsForEvent(const QString& triggerName);

    void loadRomsList();
    void resetBootChecklist();
    void syncHardwareControlsFromConfig();
    void updateLaunchSummary();
    void updateSharedFolderControlsEnabled();
    bool importSharedFolderToPersistentStorage(const QString& sourceDirectory,
                                              const QString& overlayPath,
                                              const QString& qemuImgPath,
                                              const std::function<void(const QString&)>& progress,
                                              QString* error);
    void setHardwareControlsEnabled(bool enabled);
    void processNextSnapshotFile();
    void completeSnapshotScan();
    void requestRomLaunch(const QString& romName, const QString& romDir,
                          bool showErrors = true,
                          bool internalStorageAlreadyImported = false);
    void launchRomNow(const QString& romName, const QString& romDir,
                      bool showErrors);

    QList<HostDriveInfo> collectHostDrives() const;
    void refreshDashboardPartitions(const std::vector<RomMetadata>& roms);
    void refreshDashboardDrives(const QList<HostDriveInfo>& drives);
    void setGlobalStateBadge(const QString& text, int toneIndex = -1);
    void attachStatusPillToPage(int index);

    std::unique_ptr<RomManager> m_romManager;
    VmManager* m_vmManager = nullptr;
    class DisplayViewport* m_displayViewport = nullptr;
    class HardwareButtonWidget* m_hardwareButtonWidget = nullptr;

    // Chrome & Rail Shell
    QLabel* m_chromeStatePill = nullptr;
    QButtonGroup* m_railGroup = nullptr;
    QList<QFrame*> m_railIndicators;
    QStackedWidget* m_stackedWidget = nullptr;

    // Page 0: Dashboard
    StudioTheme::StudioStatCard* m_statRomsCard = nullptr;
    StudioTheme::StudioStatCard* m_statDrivesCard = nullptr;
    StudioTheme::StudioStatCard* m_statHardwareCard = nullptr;
    StudioTheme::StudioStatCard* m_statHealthCard = nullptr;
    QLabel* m_dashPartPill = nullptr;
    QVBoxLayout* m_dashPartitionsHost = nullptr;
    QLabel* m_dashDrivesPill = nullptr;
    QVBoxLayout* m_dashDrivesHost = nullptr;
    QLabel* m_dashRomPill = nullptr;
    QLabel* m_dashRomTitleLabel = nullptr;
    QLabel* m_dashRomSubLabel = nullptr;
    QList<QLabel*> m_dashRomSpecValues;
    QLabel* m_dashRuntimePill = nullptr;
    QLabel* m_dashStoragePathLabel = nullptr;
    QLabel* m_dashBootModeLabel = nullptr;
    QComboBox* m_dashGraphicsCombo = nullptr;
    QComboBox* m_dashCoresCombo = nullptr;
    QComboBox* m_dashSnapshotCombo = nullptr;
    QPushButton* m_dashLaunchBtn = nullptr;

    // Page 1: Display
    QLabel* m_displaySubtitleLabel = nullptr;
    QComboBox* m_displayGraphicsCombo = nullptr;
    QComboBox* m_displayCoresCombo = nullptr;
    QComboBox* m_displayFrameGenCombo = nullptr;
    QLabel* m_displayResPill = nullptr;
    QLabel* m_displayFpsLabel = nullptr;
    QPushButton* m_displayLaunchBtn = nullptr;
    QPushButton* m_aotBtn = nullptr;
    QPushButton* m_detachDisplayBtn = nullptr;
    QHBoxLayout* m_displayContainerLayout = nullptr;
    DetachedDisplayWindow* m_detachedDisplayWindow = nullptr;
    QLabel* m_displayActPill = nullptr;
    QLabel* m_displayCpuNowLabel = nullptr;
    StudioTheme::StudioSparklineWidget* m_displayCpuSpark = nullptr;
    QLabel* m_displayFgLabel = nullptr;
    QLabel* m_displayMemLabel = nullptr;
    QLabel* m_displayMemPill = nullptr;
    QList<double> m_displayCpuHistory;
    QTimer* m_displayTelemetryTimer = nullptr;
    quint64 m_displayPrevBusyJiffies = 0;
    quint64 m_displayPrevTotalJiffies = 0;

    QLabel* m_inspectStatePill = nullptr;
    QLabel* m_inspectKeyLabel = nullptr;
    QLabel* m_inspectCodeLabel = nullptr;
    QLabel* m_inspectIrqLabel = nullptr;
    QLabel* m_inspectStatusLabel = nullptr;

    // Page 2: ROMs
    QTableWidget* m_romsTable = nullptr;
    QLabel* m_romCountLabel = nullptr;
    QLabel* m_romSpecTitleLabel = nullptr;
    QLabel* m_romSpecSubLabel = nullptr;
    QList<QLabel*> m_romSpecValues;
    QPushButton* m_launchBtn = nullptr;
    QPushButton* m_removeBtn = nullptr;
    QPushButton* m_wipeDataBtn = nullptr;
    QPushButton* m_infoBtn = nullptr;

    // Page 3: Snapshots
    QTableWidget* m_snapshotsTable = nullptr;
    QPushButton* m_refreshSnapshotsBtn = nullptr;
    QPushButton* m_useSnapshotBtn = nullptr;
    QLabel* m_snapshotStatusLabel = nullptr;
    QList<QLabel*> m_snapDetailValues;
    QStringList m_snapshotScanFiles;
    QList<SnapshotEntry> m_snapshotEntries;
    int m_snapshotScanIndex = 0;
    int m_snapshotScanFileCount = 0;
    QProcess* m_snapshotScanProcess = nullptr;

    // Page 4: Overlays
    QCheckBox* m_customStorageDirectoryCheckBox = nullptr;
    QLineEdit* m_storageDirectoryLineEdit = nullptr;
    QPushButton* m_browseStorageDirectoryBtn = nullptr;
    QLabel* m_overlayPathsLabel = nullptr;
    QLabel* m_overlayCountPill = nullptr;
    QTableWidget* m_overlayInventoryTable = nullptr;
    QList<QLabel*> m_overlayDetailValues;
    QPushButton* m_useOverlayBtn = nullptr;

    // Page 5: Settings
    QButtonGroup* m_settingsNavGroup = nullptr;
    QStackedWidget* m_settingsStack = nullptr;
    QLineEdit* m_qemuPathLineEdit = nullptr;
    QPushButton* m_browseQemuBtn = nullptr;
    QLineEdit* m_sharedFolderLineEdit = nullptr;
    QPushButton* m_browseSharedBtn = nullptr;
    QPushButton* m_openSharedBtn = nullptr;
    QLineEdit* m_sdStoragePathLineEdit = nullptr;
    QLabel* m_sdStorageMetricsLabel = nullptr;
    QPushButton* m_browseSdStorageBtn = nullptr;
    QPushButton* m_changeSdStorageBtn = nullptr;
    QCheckBox* m_nativeSdSharingCheckBox = nullptr;
    QCheckBox* m_syncToInternalStorageCheckBox = nullptr;
    QCheckBox* m_liveFuseSharingCheckBox = nullptr;
    QCheckBox* m_autoLaunchPhotosCheckBox = nullptr;
    QCheckBox* m_lowResourceTrayCheckBox = nullptr;
    QCheckBox* m_windowsNotifBridgeCheckBox = nullptr;
    QLabel* m_liveFuseStatusLabel = nullptr;
    QPushButton* m_refreshLiveFuseBtn = nullptr;
    QComboBox* m_storageModeCombo = nullptr;
    QLabel* m_mainStoragePathLabel = nullptr;
    QLabel* m_nativeSdStatusLabel = nullptr;
    QProgressBar* m_nativeSdProgressBar = nullptr;
    QPushButton* m_cancelSdPreparationBtn = nullptr;
    QPushButton* m_recreateSdCardBtn = nullptr;
    bool m_nativeSdSyncPending = false;
    class SdCardImagePreparer* m_sdImagePreparer = nullptr;
    QThread* m_internalStorageImportThread = nullptr;
    QString m_pendingRomName;
    QString m_pendingRomDir;
    QComboBox* m_settingsGraphicsCombo = nullptr;
    QComboBox* m_settingsCoresCombo = nullptr;
    QComboBox* m_settingsResolutionCombo = nullptr;
    QComboBox* m_settingsFrameGenCombo = nullptr;
    QCheckBox* m_disableAnimationsCheckBox = nullptr;
    QComboBox* m_settingsRamCombo = nullptr;
    QComboBox* m_settingsTbSizeCombo = nullptr;
    QComboBox* m_settingsNetworkCombo = nullptr;
    QLineEdit* m_tapAdapterNameEdit = nullptr;
    QComboBox* m_settingsSnapshotCombo = nullptr;
    QComboBox* m_loggingModeCombo = nullptr;
    QComboBox* m_sdhciLogLevelCombo = nullptr;
    QComboBox* m_dispccLogLevelCombo = nullptr;
    QComboBox* m_gicLogLevelCombo = nullptr;
    QComboBox* m_ufsLogLevelCombo = nullptr;
    QCheckBox* m_pl011CaptureCheckBox = nullptr;
    QLineEdit* m_pl011CapturePathEdit = nullptr;
    QPushButton* m_browsePl011CaptureBtn = nullptr;
    QCheckBox* m_mttcgCheckBox = nullptr;
    QCheckBox* m_splitDisplayCoreCheckBox = nullptr;
    QLabel* m_settingsBootStrategyLabel = nullptr;
    QPushButton* m_rebootVmBtn = nullptr;
    QString m_activeRomName;
    QString m_activeRomDir;
    bool m_rebootRequested = false;

    // Page 6: Logs
    QLineEdit* m_logSearchEdit = nullptr;
    QComboBox* m_logLevelCombo = nullptr;
    QLabel* m_logSessionPill = nullptr;
    QListWidget* m_timelineListWidget = nullptr;
    QLabel* m_selectedEventTitle = nullptr;
    QLabel* m_selectedEventDetail = nullptr;
    QLabel* m_selectedEventElapsed = nullptr;
    QLabel* m_selectedEventConfidence = nullptr;
    QTextEdit* m_logsTextEdit = nullptr;
    QTextEdit* m_crashAnalyzerEdit = nullptr;
    QWidget* m_crashEmptyState = nullptr;
    QTabWidget* m_logTabWidget = nullptr;
    QString m_fullLogTextCache;

    // Check states checklist labels
    QLabel* m_stateVmStarting = nullptr;
    QLabel* m_stateKernelRunning = nullptr;
    QLabel* m_stateUserspaceStarting = nullptr;
    QLabel* m_stateSystemServices = nullptr;
    QLabel* m_stateBootComplete = nullptr;
    QLabel* m_bootStatsLabel = nullptr;

    // System Tray & Google Photos Upload Monitor
    QSystemTrayIcon* m_trayIcon = nullptr;
    QAction* m_trayPhotosAction = nullptr;
    QAction* m_trayStopVmAction = nullptr;
    PhotosUploadMonitor* m_photosMonitor = nullptr;
    bool m_shownTrayHint = false;

    // Integrated tools & bridges
    IntegratedShellPanel* m_shellPanel = nullptr;
    AndroidTaskManager* m_taskManager = nullptr;
    WindowsNotificationBridge* m_notificationBridge = nullptr;
    NavigationPathRunner* m_navPathRunner = nullptr;
    bool m_lastHealthChecked = false;
    QString m_lastHealthText = QStringLiteral("Ready");
};
