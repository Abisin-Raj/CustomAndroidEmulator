#pragma once
#include "core/hardware_keys.h"
#include "virtual_machine/vm_configuration_builder.h"
#include "gles_remoting/angle_host_server.h"
#include "qemu_backend/shared_display_receiver.h"
#include <QObject>
#include <QLockFile>
#include <QElapsedTimer>
#include <QByteArray>
#include <QHash>
#include <QString>
#include <QTimer>
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

class QemuLauncher;
class EventDispatcher;
class BootPipelineManager;

namespace firmware { class SmcDispatcher; }
namespace qemu_backend { 
    class SmcInterceptor; 
    class VncFrameReceiver; 
    class TapDhcpServer;
}
namespace virtual_machine {
    class SharedFolderServer;
}

class VmManager : public QObject {
    Q_OBJECT
public:
    explicit VmManager(QObject* parent = nullptr);
    ~VmManager();

    /**
     * @brief Launches the QEMU virtual machine for the specified ROM name.
     */
    bool startVm(const std::string& romName, const std::filesystem::path& romDir);
    bool startVm(const std::string& romName, const std::filesystem::path& romDir, const VmLaunchOptions& options);

    std::string activeGraphicsMode() const { return m_activeGraphicsMode; }
    int activeCpuCores() const { return m_activeCpuCores; }

    void setSharedFolderPath(const QString& path);
    QString sharedFolderPath() const { return m_sharedFolderPath; }
    void setNativeSdSharingEnabled(bool enabled) { m_nativeSdSharingEnabled = enabled; }
    void setNativeSdImagePath(const QString& path) { m_nativeSdImagePath = path; }
    void setLiveFuseSharingEnabled(bool enabled) { m_liveFuseSharingEnabled = enabled; }
    bool isLiveFuseSharingEnabled() const { return m_liveFuseSharingEnabled; }
    void setAutoLaunchPhotosEnabled(bool enabled) { m_autoLaunchPhotosEnabled = enabled; }
    bool isAutoLaunchPhotosEnabled() const { return m_autoLaunchPhotosEnabled; }
    void setLowResourceTrayMode(bool active);
    bool isLowResourceTrayMode() const { return m_lowResourceTrayMode; }
    void confirmSharedD3DZeroCopy(bool active);
    void setDisposableDevelopmentStorage(bool enabled) { m_disposableDevelopmentStorage = enabled; }
    void triggerSharedFolderSync();
    void triggerLiveFuseMount();

    /**
     * @brief Requests an asynchronous clean VM shutdown (SYS_OFF with QMP quit fallback).
     */
    void stopVm();

    /**
     * @brief Synchronously stops the running VM (SYS_OFF wait, then QMP quit, then force stop).
     */
    void stopVmBlocking(int sysOffWaitMs = 15000, int qmpWaitMs = 5000);

    /**
     * @brief Checks if QEMU is actively executing.
     */
    bool isVmRunning() const;

    bool triggerAotCompile();

    EventDispatcher* getDispatcher() const { return m_dispatcher; }
    BootPipelineManager* getPipelineManager() const { return m_pipelineManager; }

    /**
     * @brief Dispatches pointer (touch/mouse) events to the running guest VM.
     */
    void sendPointerEvent(int x, int y, uint8_t buttonMask);

    /**
     * @brief Dispatches hardware key events (Volume Up, Volume Down, Power) to the guest VM.
     */
    void sendHardwareKey(HardwareKey key, bool pressed);

    /**
     * @brief Dispatches key events to the running guest VM.
     */
    void sendKeyEvent(uint32_t keysym, bool down);
    void sendSerialCommand(const QByteArray& data);
    bool executeQmpCommand(const QString& qmpCommandJson, QString* replyOut = nullptr, int timeoutMs = 3000);
    void requestGuestProcessSnapshot();
    void requestGuestSystemSnapshot();
    void requestAdbReconnect();

    QString guestControlHost() const { return m_guestControlHost; }
    quint16 guestInputPort() const { return m_guestInputPort; }
    quint16 guestQmpPort() const { return m_activeQmpPort; }
    bool isQmpEnabled() const { return m_activeQmpEnabled; }
    int guestDisplayWidth() const { return m_guestDisplayWidth; }
    int guestDisplayHeight() const { return m_guestDisplayHeight; }
    std::filesystem::path activeRomDir() const { return m_activeRomDir; }
    std::string activeRomName() const { return m_activeRomName; }
    QString fullLogText() const { return m_fullLogText; }

signals:
    void vmStateChanged(bool running);
    void vmFinished(int exitCode);
    void aotFinished(bool success, const QString& summary);
    void liveFuseStatusChanged(const QString& status);
    void frameReady(int width, int height, int stride, const uint8_t* pixels);
    void frameBufferReady(int width, int height, int stride, const QByteArray& pixels);
    void sharedD3dFrameReady(const qemu_backend::SharedD3DFrameInfo& info);
    void serialLineReceived(const QString& line);
    void guestBootReady();
    void guestProcessSnapshotReady(const QString& rawOutput);
    void guestSystemSnapshotReady(const QString& rawOutput);

private slots:
    void onLauncherStateChanged(bool running);
    void onLauncherFinished(int exitCode);
    void onLogLineRead(const QString& line);
    void onDrmFrameCaptured(int width, int height, const QByteArray& rgbaPixels);

private:
    enum class DisplayBackendState { Vnc, Drm };
    void startDrmWorker(quint16 gdbPort, bool useStaticAdrenoScatter, bool useStaticSwiftShaderScatter);
    void stopDrmWorker();
    void tryApplyGuestStayAwakeSettings();
    void runGuestStayAwakeStep(int step);
    void finalizeGuestBootSetup();
    void continueBootAfterInitialLiveFuse();
    void stopGuestStayAwakeController();
    bool startSharedFolderServer(bool useTapDhcp);
    void stopSharedFolderServer();
    void runLiveFuseMountStep(int step);
    void sendEnsureAdbSignal();
    void reconnectAdbAsync(const QString& adbExe, const QString& adbSer, std::function<void()> onDone = {});
    void attemptAdbRootForLiveFuse();
    QString liveFuseSnapshotFilePath() const;
    void loadHostMediaSnapshot();
    void saveHostMediaSnapshot() const;
    void startLiveFuseHostWatcher();
    void stopLiveFuseHostWatcher();
    void refreshLiveFuseWatcherPaths();
    void scheduleTargetedMediaScan(bool announceIfClean = false);
    void runTargetedMediaScan(bool announceIfClean);
    void maybeAutoLaunchPhotos(uint64_t bootGen, int delayMs = 0);
    void applyGuestScreenPowerState(bool sleep);
    void applyGuestCpusetAllocation(bool trayMode);
    void preseedPhotosMediaStoreHashes(uint64_t bootGen);
    void scheduleDynamicBalloonUpdate(bool shrink, uint64_t trayGen, uint64_t vmGen);
    void teardownRuntimeConnections();
    bool tryQmpQuit(int waitMs = 5000);
    void finishStopSequence(int qmpWaitMs = 5000);

    QemuLauncher*       m_launcher       = nullptr;
    EventDispatcher*    m_dispatcher     = nullptr;
    BootPipelineManager* m_pipelineManager = nullptr;
    QThread*                        m_vncThread      = nullptr;
    qemu_backend::VncFrameReceiver* m_vncReceiver = nullptr;
    qemu_backend::SharedDisplayReceiver* m_sharedDisplayReceiver = nullptr;

    // Firmware compatibility layer — intercepts SMC calls via QEMU GDB stub
    firmware::SmcDispatcher*        m_smcDispatcher  = nullptr;
    qemu_backend::SmcInterceptor*   m_smcInterceptor = nullptr;
    qemu_backend::TapDhcpServer*    m_tapDhcpServer  = nullptr;

    std::filesystem::path m_activeRomDir;
    std::string m_activeRomName;
    std::filesystem::path m_ephemeralOverlayPath;
    std::string m_activeGraphicsMode = "swiftshader";
    int m_activeCpuCores = 4;
    bool m_isRunning = false;
    std::atomic<DisplayBackendState> m_displayBackend{DisplayBackendState::Vnc};
    std::atomic<qint64> m_lastDrmFrameMs{0};
    QTimer* m_displayFallbackTimer = nullptr;

    std::thread m_drmThread;
    std::atomic<bool> m_drmStop{false};
    std::unique_ptr<gles_remoting::AngleHostServer> m_angleServer;
    bool m_pointerDown = false;
    int m_pointerDownX = 0;
    int m_pointerDownY = 0;

    QElapsedTimer m_timer;
    QString m_fullLogText;
    class QTcpSocket* m_inputSocket      = nullptr;
    class QTimer*     m_inputRetryTimer  = nullptr;
    QElapsedTimer     m_inputConnectTimer;
    QString           m_guestControlHost = QStringLiteral("127.0.0.1");
    quint16           m_guestInputPort   = 7777;
    quint16           m_guestSyncPort    = 7778;
    QTimer*           m_stopTimeoutTimer = nullptr;
    bool              m_stopRequested    = false;
    bool              m_activeQmpEnabled = false;
    quint16           m_activeQmpPort    = 4444;
    int               m_activeMemoryMb   = 4096;
    bool              m_activeBalloonEnabled = false;
    std::atomic<uint64_t> m_trayModeGeneration{0};
    uint64_t          m_vmGeneration     = 0;
    class QProcess*   m_guestAwakeProcess = nullptr;
    QTimer*           m_guestAwakeRetryTimer = nullptr;
    QString           m_guestAwakeAdbPath;
    bool              m_guestAwakeSettingsApplied = false;
    bool              m_guestAwakeAdbMissingLogged = false;
    bool              m_guestDisplayPrefsApplied = false;
    bool              m_guestAdbRootDone = false;
    bool              m_guestClockSynced = false;
    int               m_guestClockSyncRetries = 0;
    int               m_guestDisplayWidth = 720;
    int               m_guestDisplayHeight = 1560;
    int               m_guestDisplayDensity = 293;
    bool              m_guestDisableAnimations = true;

    QString m_sharedFolderPath;
    QString m_nativeSdImagePath;
public:
    QString nativeSdImagePath() const { return m_nativeSdImagePath; }
    QString guestAdbSerial() const { return m_guestControlHost + QStringLiteral(":5555"); }
private:
    bool m_nativeSdSharingEnabled = false;
    bool m_liveFuseSharingEnabled = false;
    bool m_liveFuseMounted = false;
    bool m_liveFuseBinaryPushed = false;
    bool m_liveFusePushAttempted = false;
    bool m_bootWaitingForInitialLiveFuse = false;
    bool m_liveFuseRootInProgress = false;
    bool m_adbReconnectInFlight = false;
    qint64 m_lastAdbReconnectMs = 0;
    std::atomic<bool> m_procSnapshotInFlight{false};
    std::atomic<bool> m_sysSnapshotInFlight{false};
    int m_liveFuseRootAttempts = 0;
    qint64 m_lastLiveFuseRootAttemptMs = 0;
    QString m_liveFuseLocalSha256;
    bool m_autoLaunchPhotosEnabled = false;
    bool m_autoLaunchPhotosDone = false;
    bool m_autoLaunchPhotosInFlight = false;
    int m_autoLaunchPhotosAttempts = 0;
    bool m_lowResourceTrayMode = false;
    bool m_displayPowerJarPushed = false;
    bool m_guestDisplayOff = false;
    bool m_displayPowerAttempted = false;
    class QProcess* m_trayPowerProcess = nullptr;
    struct HostMediaEntry {
        qint64 size = 0;
        qint64 mtimeMs = 0;
    };
    QHash<QString, HostMediaEntry> m_scannedHostMediaSnapshot;
    bool m_hasHostMediaSnapshot = false;
    bool m_liveFuseSnapshotLoadedFromDisk = false;
    bool m_liveFuseSnapshotVerifiedThisBoot = false;
    bool m_liveFuseScanAnnounceClean = false;
    class QFileSystemWatcher* m_liveFuseWatcher = nullptr;
    QTimer* m_liveFuseScanTimer = nullptr;
    class QProcess* m_liveFuseScanProcess = nullptr;
    QString m_liveFuseGuestHostIp;
    quint16 m_liveFusePort = 0;
    QString m_liveFuseToken;
    QThread* m_sharedServerThread = nullptr;
    virtual_machine::SharedFolderServer* m_sharedServer = nullptr;
    class QProcess* m_liveFuseProcess = nullptr;
    QTimer* m_liveFuseRetryTimer = nullptr;
    bool m_disposableDevelopmentStorage = false;
    std::unique_ptr<QLockFile> m_storageLock;
    class QFileSystemWatcher* m_sharedWatcher = nullptr;
    class QTimer* m_sharedSyncTimer = nullptr;
    std::atomic<bool> m_sharedSyncStop{false};
    std::atomic<bool> m_sharedSyncBusy{false};
    std::atomic<bool> m_sharedSyncPending{false};
    std::atomic<bool> m_hashPreseedInFlight{false};
    bool m_allowLegacyTcpFolderSync = false;
    std::thread m_sharedSyncThread;
};
