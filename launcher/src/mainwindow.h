#pragma once

#include <QMainWindow>
#include <QListWidget>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTextEdit>
#include <QLabel>
#include <QPushButton>
#include <QLineEdit>
#include <QTabWidget>
#include <QComboBox>
#include <QCheckBox>
#include <QProgressBar>
#include <QCloseEvent>
#include <QEvent>
#include <QList>
#include <QProcess>
#include <QSystemTrayIcon>
#include <QThread>
#include <QStringList>
#include <functional>
#include <memory>
#include "photos_upload_monitor.h"
#include "rom_manager/rom_manager.h"
#include "virtual_machine/vm_manager.h"
#include "boot_events/event_types.h"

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
    void onSidebarSelectionChanged(QListWidgetItem* current, QListWidgetItem* previous);
    
    // ROM actions
    void onInstallRomClicked();
    void onLaunchClicked();
    void onRemoveClicked();
    void onWipeDataClicked();
    void onRefreshClicked();
    void onRomInfoClicked();
    
    // Custom QEMU Path Browser
    void onBrowseQemuClicked();
    void onBrowseSharedFolderClicked();
    void onBrowseSdStorageClicked();
    void onChangeSdStorageLocationClicked();
    void updateSdStorageMetrics();
    void onOpenSharedFolderClicked();
    void onCancelSdPreparationClicked();
    void onSynchronizeSdClicked();
    void onRecreateSdCardClicked();

    // Switchable Graphics & Multi-Core Hardware Controls
    void onGraphicsModeChanged(int index);
    void onCpuCoresChanged(int index);
    void onDisplayResolutionChanged(int index);
    void onDisableAnimationsToggled(bool checked);
    void onMttcgToggled(bool checked);
    void onNetworkBackendChanged(int index);
    void onTapAdapterNameChanged();
    void onMemoryChanged(int index);
    void onRebootVmClicked();
    void onLoggingSettingsChanged();
    void onBrowsePl011CaptureClicked();
    void onSnapshotChanged(int index);
    void refreshSnapshotsList();
    void onUseSelectedSnapshotClicked();
    void onUseSelectedOverlayClicked();

    // VM State Slot Callbacks
    void onVmStateChanged(bool running);
    void onAotOptimizeClicked();
    void onAotFinished(bool success, const QString& summary);

    // Boot Pipeline Real-time Callbacks
    void onBootEventDispatched(const BootEvent& event);
    void onBootStateChanged(BootState state);

    // Helpers to update page content
    void refreshLogPanel();
    void updateDashboardStats();

private:
    struct SnapshotEntry {
        QString fileName;
        QString fullPath;
        QString tag;
        QString vmSize;
        QString date;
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

    std::unique_ptr<RomManager> m_romManager;
    VmManager* m_vmManager = nullptr;
    class DisplayViewport* m_displayViewport = nullptr;
    class HardwareButtonWidget* m_hardwareButtonWidget = nullptr;
    
    // UI components
    QListWidget* m_sidebarList = nullptr;
    QStackedWidget* m_stackedWidget = nullptr;
    
    // Page 1: Dashboard
    QLabel* m_dashTotalRomsLabel = nullptr;
    QLabel* m_dashSummaryText = nullptr;
    QLabel* m_dashBootModeLabel = nullptr;
    QComboBox* m_dashGraphicsCombo = nullptr;
    QComboBox* m_dashCoresCombo = nullptr;
    QComboBox* m_dashSnapshotCombo = nullptr;
    QPushButton* m_dashLaunchBtn = nullptr;
    
    // Page 2: Display
    QComboBox* m_displayGraphicsCombo = nullptr;
    QComboBox* m_displayCoresCombo = nullptr;
    QTableWidget* m_romsTable = nullptr;
    QLabel* m_romCountLabel = nullptr;
    QPushButton* m_launchBtn = nullptr;
    QPushButton* m_removeBtn = nullptr;
    QPushButton* m_wipeDataBtn = nullptr;
    QPushButton* m_infoBtn = nullptr;
    QPushButton* m_displayLaunchBtn = nullptr;
    QPushButton* m_aotBtn = nullptr;
    QPushButton* m_detachDisplayBtn = nullptr;
    QLabel* m_displayFpsLabel = nullptr;
    QHBoxLayout* m_displayContainerLayout = nullptr;
    DetachedDisplayWindow* m_detachedDisplayWindow = nullptr;
    
    // Page 3: Settings
    QLineEdit* m_qemuPathLineEdit = nullptr;
    QPushButton* m_browseQemuBtn = nullptr;
    QLineEdit* m_sharedFolderLineEdit = nullptr;
    QPushButton* m_browseSharedBtn = nullptr;
    QPushButton* m_openSharedBtn = nullptr;
    QLineEdit* m_sdStoragePathLineEdit = nullptr;
    QLabel* m_sdStorageMetricsLabel = nullptr;
    QPushButton* m_browseSdStorageBtn = nullptr;
    QPushButton* m_changeSdStorageBtn = nullptr;
    QPushButton* m_moveSdStorageBtn = nullptr;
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
    QPushButton* m_syncSdBtn = nullptr;
    QPushButton* m_recreateSdCardBtn = nullptr;
    bool m_nativeSdSyncPending = false;
    class SdCardImagePreparer* m_sdImagePreparer = nullptr;
    QThread* m_internalStorageImportThread = nullptr;
    QString m_pendingRomName;
    QString m_pendingRomDir;
    QComboBox* m_settingsGraphicsCombo = nullptr;
    QComboBox* m_settingsCoresCombo = nullptr;
    QComboBox* m_settingsResolutionCombo = nullptr;
    QCheckBox* m_disableAnimationsCheckBox = nullptr;
    QComboBox* m_settingsRamCombo = nullptr;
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
    QLabel* m_settingsBootStrategyLabel = nullptr;
    QPushButton* m_rebootVmBtn = nullptr;
    QString m_activeRomName;
    QString m_activeRomDir;
    bool m_rebootRequested = false;

    // Page: Snapshots
    QTableWidget* m_snapshotsTable = nullptr;
    QPushButton* m_refreshSnapshotsBtn = nullptr;
    QPushButton* m_useSnapshotBtn = nullptr;
    QLabel* m_snapshotStatusLabel = nullptr;
    QStringList m_snapshotScanFiles;
    QList<SnapshotEntry> m_snapshotEntries;
    int m_snapshotScanIndex = 0;
    int m_snapshotScanFileCount = 0;
    QProcess* m_snapshotScanProcess = nullptr;

    // Page: Overlays
    QCheckBox* m_customStorageDirectoryCheckBox = nullptr;
    QLineEdit* m_storageDirectoryLineEdit = nullptr;
    QPushButton* m_browseStorageDirectoryBtn = nullptr;
    QLabel* m_overlayPathsLabel = nullptr;
    QTableWidget* m_overlayInventoryTable = nullptr;
    QPushButton* m_useOverlayBtn = nullptr;

    // Page 4: Logs (Split layout)
    QListWidget* m_timelineListWidget = nullptr;
    QTextEdit* m_logsTextEdit = nullptr;
    QTextEdit* m_crashAnalyzerEdit = nullptr;
    QTabWidget* m_logTabWidget = nullptr;

    // Check states checklist labels
    QLabel* m_stateVmStarting = nullptr;
    QLabel* m_stateKernelRunning = nullptr;
    QLabel* m_stateUserspaceStarting = nullptr;
    QLabel* m_stateSystemServices = nullptr;
    QLabel* m_stateBootComplete = nullptr;
    QLabel* m_bootStatsLabel = nullptr;
    
    // Status Bar
    QLabel* m_statusLabel = nullptr;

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
};
