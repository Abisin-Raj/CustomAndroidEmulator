#include "virtual_machine/vm_manager.h"
#include "core/config_manager.h"
#include "behavior_exploration_tool/bet_system.h"
#include "boot_assets/boot_asset_loader.h"
#include "boot_events/event_dispatcher.h"
#include "boot_pipeline/boot_pipeline_manager.h"
#include "core/logger.h"
#include "core/utils.h"
#include "firmware/scm_services.h"
#include "firmware/smc_dispatcher.h"
#include "kernel_runtime/kernel_commandline.h"
#include "qemu_backend/qemu_arguments.h"
#include "qemu_backend/qemu_detector.h"
#include "qemu_backend/qemu_launcher.h"
#include "qemu_backend/smc_interceptor.h"
#include "qemu_backend/vnc_frame_receiver.h"
#include "qemu_backend/tap_dhcp_server.h"
#include "virtual_machine/shared_folder_server.h"
#include "core/runtime_asset_manifest.h"
#include "src/runtime/android_drm_pixel_source.h"
#include "src/runtime/drm_scanout_tracker.h"
#include "src/runtime/guest_input_bridge.h"
#include "src/runtime/qmp_session.h"
#include "virtual_machine/vm_configuration_builder.h"
#include "virtual_machine/android_storage_manager.h"
#include "virtual_machine/gpt_disk_builder.h"
#include "virtual_machine/vm_profile.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDateTime>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QPointer>
#include <QElapsedTimer>
#include <chrono>
#include <cstdint>
#include <deque>
#include <fstream>
#include <vector>
#include <nlohmann/json.hpp>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

quint16 configuredPort(const char* name, quint16 fallback) {
  bool ok = false;
  const uint value = qEnvironmentVariable(name).toUInt(&ok);
  return ok && value >= 1024 && value <= 65535
             ? static_cast<quint16>(value)
             : fallback;
}

std::string findQemuImgPath(const std::string &qemuExePath) {
  const QString overridePath =
      qEnvironmentVariable("CUSTOM_ANDROID_QEMU_IMG").trimmed();
  if (!overridePath.isEmpty() && QFileInfo::exists(overridePath))
    return QDir::cleanPath(overridePath).toStdString();

  if (!qemuExePath.empty()) {
    auto sibling =
        std::filesystem::path(qemuExePath).parent_path() / "qemu-img.exe";
    if (std::filesystem::exists(sibling))
      return sibling.string();
  }
  const std::vector<std::string> candidates = {
      "C:/msys64/mingw64/bin/qemu-img.exe",
      "C:/Program Files/qemu/qemu-img.exe"};
  for (const auto &c : candidates) {
    if (std::filesystem::exists(c))
      return c;
  }
  QString found = QStandardPaths::findExecutable("qemu-img");
  return found.isEmpty() ? "" : found.toStdString();
}

QString findAdbExecutable() {
  QString adb = QStandardPaths::findExecutable(QStringLiteral("adb.exe"));
  if (!adb.isEmpty()) return QDir::cleanPath(adb);
  adb = QStandardPaths::findExecutable(QStringLiteral("adb"));
  if (!adb.isEmpty()) return QDir::cleanPath(adb);
  const QString localAppData = qEnvironmentVariable("LOCALAPPDATA").trimmed();
  QStringList fallbacks;
  if (!localAppData.isEmpty()) {
    fallbacks << QDir(localAppData).filePath(QStringLiteral("Android/Sdk/platform-tools/adb.exe"));
  }
  fallbacks << QDir::home().filePath(QStringLiteral("platform-tools/adb.exe"));
  for (const QString& candidate : fallbacks) {
    if (QFileInfo::exists(candidate)) return QDir::cleanPath(candidate);
  }
  return {};
}

QString fileSha256Hex(const QString& path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return {};
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (!hash.addData(&file)) return {};
  return QString::fromLatin1(hash.result().toHex());
}

QString resolveSharedFolderFuseBinary() {
  const QString runtimeCandidate = QDir(core::RuntimeAssetManifest::runtimeDirectory())
      .filePath(QStringLiteral("shared_folder/shared_folder_fuse"));
  if (QFileInfo(runtimeCandidate).isFile()) return QDir::cleanPath(runtimeCandidate);
  const QString appDirCandidate = QDir(QCoreApplication::applicationDirPath())
      .filePath(QStringLiteral("shared_folder/shared_folder_fuse"));
  if (QFileInfo(appDirCandidate).isFile()) return QDir::cleanPath(appDirCandidate);
  return {};
}

QString resolveDisplayPowerJar() {
  const QString runtimeCandidate = QDir(core::RuntimeAssetManifest::runtimeDirectory())
      .filePath(QStringLiteral("display_power/display_power.jar"));
  if (QFileInfo(runtimeCandidate).isFile()) return QDir::cleanPath(runtimeCandidate);
  const QString appDirCandidate = QDir(QCoreApplication::applicationDirPath())
      .filePath(QStringLiteral("display_power/display_power.jar"));
  if (QFileInfo(appDirCandidate).isFile()) return QDir::cleanPath(appDirCandidate);
  return {};
}

QString posixSingleQuote(const QString& value) {
  QString escaped = value;
  escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
  return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

#ifdef Q_OS_WIN
HANDLE g_qemuCpuJob = nullptr;
DWORD g_qemuCpuJobPid = 0;

void releaseHostQemuCpuCap() {
  if (g_qemuCpuJob) {
    JOBOBJECT_CPU_RATE_CONTROL_INFORMATION info{};
    SetInformationJobObject(g_qemuCpuJob, JobObjectCpuRateControlInformation,
                            &info, sizeof(info));
    CloseHandle(g_qemuCpuJob);
    g_qemuCpuJob = nullptr;
    g_qemuCpuJobPid = 0;
  }
}
#endif

void updateHostQemuCpuCap(void *procHandle, qint64 pid, bool capActive) {
#ifdef Q_OS_WIN
  HANDLE proc = static_cast<HANDLE>(procHandle);
  const DWORD dwPid = static_cast<DWORD>(pid);
  if (!capActive) {
    releaseHostQemuCpuCap();
    return;
  }

  if (g_qemuCpuJob && g_qemuCpuJobPid != dwPid) {
    CloseHandle(g_qemuCpuJob);
    g_qemuCpuJob = nullptr;
    g_qemuCpuJobPid = 0;
  }
  if (!g_qemuCpuJob) {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
      LOG_QEMU_WARN("VmManager: CreateJobObjectW failed (err={}).",
                    static_cast<unsigned long>(GetLastError()));
      return;
    }
    if (!AssignProcessToJobObject(job, proc)) {
      LOG_QEMU_WARN("VmManager: AssignProcessToJobObject failed for PID {} (err={}).",
                    pid, static_cast<unsigned long>(GetLastError()));
      CloseHandle(job);
      return;
    }
    g_qemuCpuJob = job;
    g_qemuCpuJobPid = dwPid;
  }

  SYSTEM_INFO sysInfo{};
  GetSystemInfo(&sysInfo);
  const unsigned long logicalCpus =
      std::max<unsigned long>(1UL, sysInfo.dwNumberOfProcessors);
  // Target ~2 host logical cores while minimized to tray (12.50% on 16 threads):
  // keeps uploads moving briskly while still shaving ~1.5+ cores off uncapped.
  const DWORD rate = static_cast<DWORD>(
      std::clamp<unsigned long>((20000UL + logicalCpus / 2) / logicalCpus,
                                100UL, 10000UL));
  JOBOBJECT_CPU_RATE_CONTROL_INFORMATION info{};
  info.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE |
                      JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP;
  info.CpuRate = rate;
  if (!SetInformationJobObject(g_qemuCpuJob, JobObjectCpuRateControlInformation,
                               &info, sizeof(info))) {
    LOG_QEMU_WARN("VmManager: SetInformationJobObject CPU cap failed for PID {} (err={}).",
                  pid, static_cast<unsigned long>(GetLastError()));
    CloseHandle(g_qemuCpuJob);
    g_qemuCpuJob = nullptr;
    g_qemuCpuJobPid = 0;
    return;
  }
  LOG_QEMU_INFO("VmManager: QEMU PID {} hard CPU cap set to {}.{:02}% (~2 of {} logical cores).",
                pid, rate / 100, rate % 100, logicalCpus);
#else
  Q_UNUSED(procHandle);
  Q_UNUSED(pid);
  Q_UNUSED(capActive);
#endif
}

void applyHostQemuLowResourceMode(qint64 pid, bool lowResource) {
#ifdef Q_OS_WIN
  if (pid <= 0) {
    return;
  }
  HANDLE proc = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_SET_QUOTA |
                                PROCESS_TERMINATE,
                            FALSE, static_cast<DWORD>(pid));
  if (!proc) {
    LOG_QEMU_WARN("VmManager: OpenProcess failed for QEMU PID {} (err={}).",
                  pid, static_cast<unsigned long>(GetLastError()));
    return;
  }
  SetPriorityClass(proc, lowResource ? BELOW_NORMAL_PRIORITY_CLASS
                                     : HIGH_PRIORITY_CLASS);
  PROCESS_POWER_THROTTLING_STATE pptState{};
  pptState.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  if (lowResource) {
    pptState.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    pptState.StateMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
  } else {
    pptState.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED |
                           PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    pptState.StateMask = 0;
  }
  SetProcessInformation(proc, ProcessPowerThrottling, &pptState, sizeof(pptState));
  updateHostQemuCpuCap(proc, pid, lowResource);
  CloseHandle(proc);
  LOG_QEMU_INFO("VmManager: QEMU PID {} set to {} priority ({}).",
                pid, lowResource ? "BelowNormal" : "High",
                lowResource ? "CPU capped / EcoQoS on" : "CPU uncapped / EcoQoS off");
#else
  Q_UNUSED(pid);
  Q_UNUSED(lowResource);
#endif
}

void applyHostGuiSplitDisplayCore(bool enable) {
#ifdef Q_OS_WIN
  DWORD len = 0;
  if (!GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len) &&
      GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
    return;
  }
  std::vector<uint8_t> buf(len);
  auto *ptr = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data());
  if (!GetLogicalProcessorInformationEx(RelationProcessorCore, ptr, &len)) {
    return;
  }
  KAFFINITY allMask = 0;
  KAFFINITY displayMask = 0;
  int coreCount = 0;
  DWORD offset = 0;
  while (offset < len) {
    auto *cur = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + offset);
    if (cur->Relationship == RelationProcessorCore && cur->Processor.GroupCount >= 1) {
      const KAFFINITY m = cur->Processor.GroupMask[0].Mask;
      if (m != 0 && cur->Processor.GroupMask[0].Group == 0) {
        allMask |= m;
        displayMask = m;
        ++coreCount;
      }
    }
    if (cur->Size == 0) break;
    offset += cur->Size;
  }
  if (enable && coreCount >= 3 && displayMask != 0) {
    SetThreadAffinityMask(GetCurrentThread(), displayMask);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    LOG_QEMU_INFO("VmManager: Host Display/FrameGen GUI thread pinned to dedicated core mask 0x{:X}.",
                  static_cast<unsigned long long>(displayMask));
  } else if (allMask != 0) {
    SetThreadAffinityMask(GetCurrentThread(), allMask);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
  }
#else
  Q_UNUSED(enable);
#endif
}

} // namespace

VmManager::VmManager(QObject *parent)
    : QObject(parent), m_launcher(new QemuLauncher(this)),
      m_dispatcher(new EventDispatcher(this)),
      m_pipelineManager(new BootPipelineManager(m_dispatcher)),
      m_vncThread(new QThread(this)),
      m_vncReceiver(new qemu_backend::VncFrameReceiver(nullptr)),
      m_sharedDisplayReceiver(new qemu_backend::SharedDisplayReceiver(this)),
      m_smcDispatcher(new firmware::SmcDispatcher()), m_isRunning(false) {
  m_displayFallbackTimer = new QTimer(this);
  m_displayFallbackTimer->setInterval(500);
  connect(m_displayFallbackTimer, &QTimer::timeout, this, [this]() {
    if (!m_launcher || !m_launcher->isRunning()) {
      if (m_displayFallbackTimer) {
        m_displayFallbackTimer->stop();
      }
      return;
    }
    if (m_displayBackend.load() != DisplayBackendState::Drm) return;
    if (m_sharedDisplayReceiver &&
        (m_sharedDisplayReceiver->isConsumerZeroCopyActive() ||
         m_sharedDisplayReceiver->isActive())) {
      return;
    }
    const qint64 lastFrameMs = m_lastDrmFrameMs.load();
    const qint64 nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (lastFrameMs > 0 && nowMs - lastFrameMs > 1500) {
      m_displayBackend.store(DisplayBackendState::Vnc);
      if (m_vncReceiver && !m_lowResourceTrayMode) {
        QMetaObject::invokeMethod(m_vncReceiver, "setPaused",
                                  Qt::QueuedConnection, Q_ARG(bool, false));
      }
      LOG_QEMU_WARN(
          "VmManager: DRM frames stalled; presentation returned to the connected VNC source.");
    }
  });
  m_stopTimeoutTimer = new QTimer(this);
  m_stopTimeoutTimer->setSingleShot(true);
  connect(m_stopTimeoutTimer, &QTimer::timeout, this, [this]() {
    if (m_stopRequested && m_launcher && m_launcher->isRunning()) {
      LOG_QEMU_WARN("VmManager: Guest did not exit within 15s after SYS_OFF; requesting clean QMP quit.");
      finishStopSequence(5000);
    }
  });
  m_guestAwakeRetryTimer = new QTimer(this);
  m_guestAwakeRetryTimer->setInterval(3000);
  connect(m_guestAwakeRetryTimer, &QTimer::timeout, this, [this]() {
    if (m_guestAwakeSettingsApplied && m_guestClockSynced) {
      m_guestAwakeSettingsApplied = false;
      m_guestAwakeRetryTimer->setInterval(10000);
    }
    tryApplyGuestStayAwakeSettings();
  });
  m_liveFuseRetryTimer = new QTimer(this);
  m_liveFuseRetryTimer->setInterval(2500);
  connect(m_liveFuseRetryTimer, &QTimer::timeout, this, [this]() {
    if (m_liveFuseSharingEnabled && !m_liveFuseMounted &&
        (m_guestAdbRootDone || m_guestAwakeSettingsApplied || m_liveFuseRootAttempts > 0) &&
        m_launcher && m_launcher->isRunning()) {
      triggerLiveFuseMount();
    }
  });
  m_liveFuseScanTimer = new QTimer(this);
  m_liveFuseScanTimer->setSingleShot(true);
  m_liveFuseScanTimer->setInterval(1500);
  connect(m_liveFuseScanTimer, &QTimer::timeout, this, [this]() {
    runTargetedMediaScan(m_liveFuseScanAnnounceClean);
    m_liveFuseScanAnnounceClean = false;
  });
  m_vncReceiver->moveToThread(m_vncThread);
  connect(m_vncThread, &QThread::started, m_vncReceiver,
          &qemu_backend::VncFrameReceiver::initInThread);
  m_vncThread->start();
  m_pipelineManager->initializeDefaultDetectors();

  // Register QCOM boot SCM services (handles BOOT and INFO requests)
  m_smcDispatcher->registerService(
      std::make_unique<firmware::QcomBootService>());
  m_smcDispatcher->registerService(
      std::make_unique<firmware::QcomInfoService>());

  connect(m_launcher, &QemuLauncher::stateChanged, this,
          &VmManager::onLauncherStateChanged);
  connect(m_launcher, &QemuLauncher::finished, this,
          &VmManager::onLauncherFinished);
  connect(m_launcher, &QemuLauncher::logLineRead, this,
          &VmManager::onLogLineRead);

  // The worker publishes a one-shot notification while storing frames in a
  // latest-frame mailbox. If the UI is behind, this drops stale frames rather
  // than queueing full 8 MiB framebuffer payloads behind the UI event loop.
  connect(m_vncReceiver, &qemu_backend::VncFrameReceiver::frameAvailable,
          this, [this]() {
            int width = 0;
            int height = 0;
            int stride = 0;
            QByteArray pixels;
            if (m_vncReceiver->takeLatestFrame(width, height, stride, pixels) &&
                m_displayBackend.load() == DisplayBackendState::Vnc) {
              if (m_pipelineManager && (width * height) > (640 * 480)) {
                m_pipelineManager->advanceToState(
                    BootState::KERNEL_RUNNING, m_timer.elapsed() / 1000.0,
                    "Guest kernel & VNC display framebuffer active");
              }
              emit frameBufferReady(width, height, stride, pixels);
            }
          }, Qt::QueuedConnection);

  connect(m_sharedDisplayReceiver,
          &qemu_backend::SharedDisplayReceiver::d3dFrameAvailable,
          this, [this]() {
            qemu_backend::SharedD3DFrameInfo info;
            if (!m_sharedDisplayReceiver ||
                !m_sharedDisplayReceiver->takeLatestD3DFrame(info)) {
              return;
            }
            m_lastDrmFrameMs.store(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
            if (m_pipelineManager && (info.width * info.height) > (640U * 480U)) {
              m_pipelineManager->advanceToState(
                  BootState::KERNEL_RUNNING, m_timer.elapsed() / 1000.0,
                  "Guest kernel & D3D11 shared display active");
            }
            emit sharedD3dFrameReady(info);
          },
          Qt::QueuedConnection);

  connect(m_sharedDisplayReceiver,
          &qemu_backend::SharedDisplayReceiver::bgraFrameAvailable,
          this, [this]() {
            int w = 0, h = 0, stride = 0;
            QByteArray pixels;
            if (!m_sharedDisplayReceiver ||
                !m_sharedDisplayReceiver->takeLatestBgraFrame(w, h, stride, pixels)) {
              return;
            }
            m_lastDrmFrameMs.store(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
            if (m_sharedDisplayReceiver->isConsumerZeroCopyActive()) {
              m_sharedDisplayReceiver->setConsumerZeroCopyActive(false);
            }
            if (m_displayBackend.load() != DisplayBackendState::Drm &&
                !m_lowResourceTrayMode) {
              m_displayBackend.store(DisplayBackendState::Drm);
              if (m_vncReceiver) {
                QMetaObject::invokeMethod(m_vncReceiver, "setPaused",
                                          Qt::QueuedConnection,
                                          Q_ARG(bool, true));
              }
            }
            if (m_pipelineManager && (w * h) > (640 * 480)) {
              m_pipelineManager->advanceToState(
                  BootState::KERNEL_RUNNING, m_timer.elapsed() / 1000.0,
                  "Guest kernel & shared memory display active");
            }
            emit frameBufferReady(w, h, stride, pixels);
          },
          Qt::QueuedConnection);
}

VmManager::~VmManager() {
  stopVmBlocking(5000, 5000);
  if (m_vncThread) {
    if (m_vncReceiver) {
      QMetaObject::invokeMethod(m_vncReceiver, "disconnectFromServer",
                                Qt::BlockingQueuedConnection);
    }
    m_vncThread->quit();
    m_vncThread->wait(2000);
    delete m_vncReceiver;
    m_vncReceiver = nullptr;
  }
  delete m_pipelineManager;
  delete m_smcDispatcher;
}

bool VmManager::startVm(const std::string &romName,
                        const std::filesystem::path &romDir) {
  return startVm(romName, romDir, VmLaunchOptions::fromSettings());
}

bool VmManager::startVm(const std::string &romName,
                        const std::filesystem::path &romDir,
                        const VmLaunchOptions &options) {
  if (isVmRunning()) {
    LOG_QEMU_WARN("VmManager: Cannot launch ROM '{}'. A virtual machine is "
                  "already executing.",
                  romName);
    return false;
  }

  LOG_QEMU_INFO("VmManager: Initiating virtual machine runtime for ROM '{}' "
                "(graphics={}, cores={}, mttcg={})",
                romName, options.graphicsMode, options.cpuCores,
                options.enableMttcg);

  // 1. Locate QEMU system binary
  VmLaunchOptions launchOptions = options;
  launchOptions.nativeSdSharingEnabled = m_nativeSdSharingEnabled;
  launchOptions.nativeSdImagePath = m_nativeSdImagePath.toStdString();
  std::unique_ptr<QLockFile> selectedStorageLock;
  if (m_disposableDevelopmentStorage) {
    launchOptions.persistentMode = false;
    launchOptions.coldBoot = false;
    launchOptions.snapshotOverlayPath = "__disposable_persistent__";
    launchOptions.snapshotName.clear();
    launchOptions.mainStorageOverlayPath.clear();
  } else {
    launchOptions.mainStorageOverlayPath.clear();
  }
  std::string qemuPath = launchOptions.nativeSdSharingEnabled
                             ? QemuDetector::detectNativeSdQemuPath()
                             : QemuDetector::detectQemuPath();
  if (qemuPath.empty()) {
    LOG_QEMU_ERROR("VmManager: Launch failed. QEMU system binary "
                   "(qemu-system-aarch64) is not installed or configured.");
    return false;
  }
  if (!m_disposableDevelopmentStorage) {
    const std::string selectedMainStorage =
        core::ConfigManager::getSelectedMainStorageOverlay();
    const QString mainOverlay = selectedMainStorage.empty()
        ? AndroidStorageManager::configuredMainOverlayPath()
        : QDir::cleanPath(QString::fromStdString(selectedMainStorage));
    const std::string qemuImg = findQemuImgPath(qemuPath);
    QString storageError;
    if (!AndroidStorageManager::validateMainOverlay(
            mainOverlay, QString::fromStdString(qemuImg), &storageError)) {
      LOG_QEMU_ERROR("VmManager: Normal Android storage is unavailable: {}",
                     storageError.toStdString());
      return false;
    }
    selectedStorageLock = AndroidStorageManager::acquireExclusiveLock(
        mainOverlay, &storageError);
    if (!selectedStorageLock) {
      LOG_QEMU_ERROR("VmManager: Cannot use normal Android storage: {}",
                     storageError.toStdString());
      return false;
    }
    launchOptions.mainStorageOverlayPath = mainOverlay.toStdString();
    launchOptions.persistentMode = true;
    launchOptions.coldBoot = false;
  }
  if (launchOptions.nativeSdSharingEnabled &&
      (launchOptions.nativeSdImagePath.empty() ||
       !QFileInfo(m_nativeSdImagePath).isFile())) {
    LOG_QEMU_ERROR("VmManager: Native SD sharing is enabled but the verified "
                   "FAT16 image is missing.");
    return false;
  }

  // 2. Read boot config parameters
  std::filesystem::path configPath = romDir / "boot_config.json";
  if (!std::filesystem::exists(configPath)) {
    LOG_QEMU_ERROR("VmManager: Launch failed. ROM directory is missing "
                   "boot_config.json validation parameters.");
    return false;
  }

  uint64_t kernelOffset = 0, kernelSize = 0;
  uint64_t ramdiskOffset = 0, ramdiskSize = 0;
  std::string profileName = "generic_arm64";

  try {
    std::ifstream in(configPath);
    nlohmann::json j;
    in >> j;
    kernelOffset = j.value("kernel_offset", 0ULL);
    kernelSize = j.value("kernel_size", 0ULL);
    ramdiskOffset = j.value("ramdisk_offset", 0ULL);
    ramdiskSize = j.value("ramdisk_size", 0ULL);
    profileName = j.value("vm_profile", "generic_arm64");
  } catch (const std::exception &e) {
    LOG_QEMU_ERROR("VmManager: Failed to read boot config values: {}",
                   e.what());
    return false;
  }

  // 3. Extract boot assets in memory and write temporary boot files
  std::filesystem::path bootImgPath = romDir / "boot.img";
  if (!std::filesystem::exists(bootImgPath)) {
    LOG_QEMU_ERROR("VmManager: Launch failed. boot.img not found in: {}",
                   bootImgPath.string());
    return false;
  }

  LOG_QEMU_INFO("VmManager: Carving guest boot assets in memory...");
  std::vector<char> kernelBuffer =
      BootAssetLoader::loadBuffer(bootImgPath, kernelOffset, kernelSize);
  std::vector<char> ramdiskBuffer =
      BootAssetLoader::loadBuffer(bootImgPath, ramdiskOffset, ramdiskSize);

  if (kernelBuffer.empty()) {
    LOG_QEMU_ERROR("VmManager: Failed to load kernel bytes from boot.img.");
    return false;
  }

  std::filesystem::path tempDir = romDir / "_tmp_boot";
  std::filesystem::path tempKernelPath = tempDir / "kernel";
  std::filesystem::path tempRamdiskPath = tempDir / "ramdisk.img";

  LOG_QEMU_INFO(
      "VmManager: Preparing temporary executable directory layout in: {}",
      tempDir.string());
  std::filesystem::create_directories(tempDir);

  if (!BootAssetLoader::writeTempFile(kernelBuffer, tempKernelPath)) {
    LOG_QEMU_ERROR(
        "VmManager: Failed to write kernel to temporary boot assets.");
    BootAssetLoader::cleanTempAssets(tempDir);
    return false;
  }

  bool hasRamdisk = !ramdiskBuffer.empty();
  if (hasRamdisk) {
    if (!BootAssetLoader::writeTempFile(ramdiskBuffer, tempRamdiskPath)) {
      LOG_QEMU_WARN("VmManager: Failed to write ramdisk to temporary boot "
                    "assets. Attempting raw kernel boot.");
      hasRamdisk = false;
    }
  }

  // 4. Load hardware profile and build VM arguments
  VmProfile profile = VmProfile::loadByName(profileName);
  QemuConfigParameters params = VmConfigurationBuilder::build(
      romDir, profile, tempKernelPath.string(),
      hasRamdisk ? tempRamdiskPath.string() : "", launchOptions);
  if (!launchOptions.persistentMode &&
      launchOptions.snapshotOverlayPath == "__disposable_persistent__") {
    const std::filesystem::path initializedOverlay =
        AndroidStorageManager::developmentOverlayPath(
            QString::fromStdString(romDir.string()),
            QString::fromStdString(params.graphicsMode)).toStdString();
    if (!std::filesystem::is_regular_file(initializedOverlay)) {
      LOG_QEMU_ERROR(
          "Disposable boot refused: initialized per-ROM overlay is missing: {}",
          initializedOverlay.string());
      BootAssetLoader::cleanTempAssets(tempDir);
      return false;
    }
    params.diskImagePath = initializedOverlay.string();
    params.loadVmSnapshot.clear();
    params.baseDiskPath.clear();
    LOG_QEMU_INFO("Disposable boot backing selected: {}",
                  initializedOverlay.string());
  }
  if (params.logging.mode == "diagnostic") {
    params.logging.supportsDeviceLogLevels =
        QemuDetector::supportsDeviceLogging(qemuPath);
    if (!params.logging.supportsDeviceLogLevels) {
      LOG_QEMU_WARN("VmManager: Selected QEMU binary '{}' does not advertise "
                    "Stage 1-3 log-level QOM properties; omitting -global "
                    "log-level flags.",
                    qemuPath);
    }
  }
  m_activeGraphicsMode = params.graphicsMode;
  m_activeCpuCores = std::stoi(params.smp.empty() ? "1" : params.smp);

  // For Option B (virtio_universal) ROMs with unpacked partitions, materialize per-ROM GPT base disk
  if (params.executionMode == "virtio_universal" &&
      !std::filesystem::exists(romDir / "base_emmc.img") &&
      std::filesystem::exists(romDir / "system.img")) {
    const std::filesystem::path perRomBase = romDir / "base_emmc.img";
    std::vector<GptDiskBuilder::PartitionSpec> specs;
    auto addPart = [&](const char *partName, const char *imgName, uint64_t minMb) {
      const std::filesystem::path p = romDir / imgName;
      if (std::filesystem::exists(p)) specs.push_back({partName, p, minMb});
    };
    addPart("system", "system.img", 256);
    addPart("vendor", "vendor.img", 128);
    addPart("product", "product.img", 64);
    addPart("system_ext", "system_ext.img", 64);
    addPart("odm", "odm.img", 32);
    specs.push_back({"metadata", {}, 16});
    specs.push_back({"cache", {}, 64});
    specs.push_back({"userdata", {}, 2048});
    std::string gptErr;
    if (GptDiskBuilder::buildRawGptDisk(perRomBase, specs, &gptErr)) {
      params.baseDiskPath = perRomBase.string();
      params.useVirtioBlk = true;
      LOG_QEMU_INFO("VmManager: Built per-ROM VirtIO GPT base disk: {}", params.baseDiskPath);
    } else {
      LOG_QEMU_WARN("VmManager: Failed building per-ROM GPT base disk: {}", gptErr);
    }
  }

  // Protect master images with per-ROM persistent QCOW2 overlays (or ephemeral overlays)
  m_ephemeralOverlayPath.clear();
  const bool usesConfiguredMainStorage =
      !launchOptions.mainStorageOverlayPath.empty();
  const std::filesystem::path persistentOv = usesConfiguredMainStorage
      ? std::filesystem::path(launchOptions.mainStorageOverlayPath)
      : std::filesystem::path(AndroidStorageManager::developmentOverlayPath(
            QString::fromStdString(romDir.string()),
            QString::fromStdString(params.graphicsMode)).toStdString());
  const bool canUsePersistent =
      (usesConfiguredMainStorage || launchOptions.persistentMode) &&
      (std::filesystem::exists(persistentOv) || params.loadVmSnapshot.empty());
  if (canUsePersistent && std::filesystem::exists(persistentOv)) {
    params.loadVmSnapshot.clear();
    params.diskImagePath = persistentOv.string();
    LOG_QEMU_INFO("VmManager: Reusing {} QCOW2 storage overlay: {}",
                  usesConfiguredMainStorage ? "normal" : "development",
                  params.diskImagePath);
  } else if (canUsePersistent) {
    std::string backingPath;
    std::string backingFmt;
    if (!params.diskImagePath.empty() &&
        std::filesystem::exists(params.diskImagePath)) {
      backingPath = params.diskImagePath;
      backingFmt = "qcow2";
    } else if (!params.baseDiskPath.empty() &&
               std::filesystem::exists(params.baseDiskPath)) {
      backingPath = params.baseDiskPath;
      backingFmt = "raw";
    }
    std::string qemuImg = findQemuImgPath(qemuPath);
    if (!backingPath.empty() && !qemuImg.empty()) {
      QProcess qimgProc;
      qimgProc.start(QString::fromStdString(qemuImg),
                     {"create", "-f", "qcow2", "-b",
                      QString::fromStdString(backingPath), "-F",
                      QString::fromStdString(backingFmt),
                      QString::fromStdString(persistentOv.string())});
      if (qimgProc.waitForFinished(10000) && qimgProc.exitCode() == 0 &&
          std::filesystem::exists(persistentOv)) {
        params.diskImagePath = persistentOv.string();
        LOG_QEMU_INFO(
            "VmManager: Created persistent QCOW2 overlay backed by {}: {}",
            backingPath, params.diskImagePath);
      } else {
        LOG_QEMU_ERROR("VmManager: qemu-img failed to create persistent "
                       "overlay: {}",
                       persistentOv.string());
        BootAssetLoader::cleanTempAssets(tempDir);
        return false;
      }
    }
  } else {
  auto tsMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now().time_since_epoch())
                  .count();
  std::filesystem::path sessionOv =
      std::filesystem::path(AndroidStorageManager::sessionDirectory().toStdString()) /
      ("session_overlay_" + std::to_string(tsMs) + ".qcow2");
  std::filesystem::create_directories(sessionOv.parent_path());
  if (!params.diskImagePath.empty() &&
      std::filesystem::exists(params.diskImagePath)) {
    std::string qemuImg = findQemuImgPath(qemuPath);
    bool clonedFast = false;
    if (params.loadVmSnapshot.empty() && !qemuImg.empty()) {
      QProcess qimgProc;
      qimgProc.start(QString::fromStdString(qemuImg),
                     {"create", "-f", "qcow2", "-b",
                      QString::fromStdString(params.diskImagePath), "-F",
                      "qcow2", QString::fromStdString(sessionOv.string())});
      if (qimgProc.waitForFinished(10000) && qimgProc.exitCode() == 0 &&
          std::filesystem::exists(sessionOv)) {
        m_ephemeralOverlayPath = sessionOv;
        params.diskImagePath = sessionOv.string();
        clonedFast = true;
        LOG_QEMU_INFO(
            "VmManager: Created fast COW ephemeral overlay: {}",
            params.diskImagePath);
      }
    }
    if (!clonedFast) {
      std::error_code ec;
      std::filesystem::copy_file(
          params.diskImagePath, sessionOv,
          std::filesystem::copy_options::overwrite_existing, ec);
      if (!ec) {
        std::filesystem::permissions(sessionOv,
                                     std::filesystem::perms::owner_write |
                                         std::filesystem::perms::group_write |
                                         std::filesystem::perms::others_write,
                                     std::filesystem::perm_options::add, ec);
        m_ephemeralOverlayPath = sessionOv;
        params.diskImagePath = sessionOv.string();
        LOG_QEMU_INFO("VmManager: Cloned ephemeral snapshot overlay: {}",
                      params.diskImagePath);
        // The copied snapshot can still reference the base disk's former drive.
        // Repair only this disposable copy, preserving the baseline artifact.
        if (!qemuImg.empty() && !params.baseDiskPath.empty() &&
            std::filesystem::exists(params.baseDiskPath)) {
          QProcess info;
          info.start(QString::fromStdString(qemuImg),
                     {"info", "--output=json",
                      QString::fromStdString(sessionOv.string())});
          if (info.waitForFinished(10000) && info.exitCode() == 0) {
            const auto metadata = nlohmann::json::parse(
                info.readAllStandardOutput().toStdString(), nullptr, false);
            if (metadata.is_object() &&
                metadata.value("backing-filename-format", "") == "raw") {
              const auto backing = metadata.value("backing-filename", "");
              if (backing == "C:\\qemu_work\\emmc.img" ||
                  backing == "C:/qemu_work/emmc.img") {
                QProcess rebase;
                rebase.start(QString::fromStdString(qemuImg),
                             {"rebase", "-u", "-f", "qcow2", "-F", "raw", "-b",
                              QString::fromStdString(params.baseDiskPath),
                              QString::fromStdString(sessionOv.string())});
                if (!rebase.waitForFinished(10000) || rebase.exitCode() != 0) {
                  LOG_QEMU_ERROR("VmManager: Failed to relocate session backing file");
                  BootAssetLoader::cleanTempAssets(tempDir);
                  return false;
                }
              }
            }
          }
        }
      } else {
        LOG_QEMU_ERROR("VmManager: Failed to clone snapshot overlay ({}): "
                       "aborting to protect baseline.",
                       ec.message());
        BootAssetLoader::cleanTempAssets(tempDir);
        return false;
      }
    }
  } else if (!params.baseDiskPath.empty() &&
             std::filesystem::exists(params.baseDiskPath)) {
    std::string qemuImg = findQemuImgPath(qemuPath);
    if (!qemuImg.empty()) {
      QProcess qimgProc;
      qimgProc.start(QString::fromStdString(qemuImg),
                     {"create", "-f", "qcow2", "-b",
                      QString::fromStdString(params.baseDiskPath), "-F", "raw",
                      QString::fromStdString(sessionOv.string())});
      if (qimgProc.waitForFinished(10000) && qimgProc.exitCode() == 0 &&
          std::filesystem::exists(sessionOv)) {
        m_ephemeralOverlayPath = sessionOv;
        params.diskImagePath = sessionOv.string();
        LOG_QEMU_INFO(
            "VmManager: Created cold-boot ephemeral overlay backed by {}: {}",
            params.baseDiskPath, params.diskImagePath);
      } else {
        LOG_QEMU_ERROR("VmManager: qemu-img failed to create ephemeral "
                       "cold-boot overlay.");
        BootAssetLoader::cleanTempAssets(tempDir);
        return false;
      }
    }
  }
  }

  // Build original command line arguments before console args replacement
  QStringList originalArgs = QemuArguments::build(params);
  std::string originalFullCmd = qemuPath;
  for (const auto &arg : originalArgs) {
    originalFullCmd += " " + arg.toStdString();
  }

  // Apply kernel runtime commandline improvements
  params.cmdline = KernelCommandLine::build(params.cmdline);

  QStringList args = QemuArguments::build(params);

  // Reset boot pipeline context and session configurations
  m_pipelineManager->resetSession(romName);
  m_pipelineManager->loadSymbols(romDir.string());
  m_pipelineManager->getSession().setOriginalQemuCommandLine(originalFullCmd);

  std::string fullCmd = qemuPath;
  for (const auto &arg : args) {
    fullCmd += " " + arg.toStdString();
  }
  m_pipelineManager->getSession().setQemuCommandLine(fullCmd);

  m_fullLogText.clear();
  m_activeRomName = romName;
  m_activeRomDir = romDir;

  // 5. Configure GDB stub for SMC interception or live DRM scanout discovery
  // The interceptor requires the QCOM SCM function to be in the resolver.
  const bool isVirtioGpu = (params.displayDevice == "virtio-gpu-gl-pci");
  const bool isDrmMode = (!isVirtioGpu && (m_activeGraphicsMode == "angle_d3d11" ||
                          m_activeGraphicsMode == "swiftshader" ||
                          m_activeGraphicsMode == "adreno"));
  m_displayBackend.store(DisplayBackendState::Vnc);
  const bool isSwiftShaderLike = (m_activeGraphicsMode == "angle_d3d11" ||
                                  m_activeGraphicsMode == "swiftshader");
  const bool useFastSwiftShaderScatter =
      (isSwiftShaderLike && !launchOptions.coldBoot &&
       (launchOptions.snapshotOverlayPath.find("fast") != std::string::npos ||
        (launchOptions.snapshotOverlayPath == "auto" && m_activeCpuCores == 4 &&
         (std::filesystem::exists(QDir(AndroidStorageManager::snapshotDirectory()).filePath("emmc_overlay_angle_d3d11_fast.qcow2").toStdString()) ||
          std::filesystem::exists(QDir(AndroidStorageManager::snapshotDirectory()).filePath("emmc_overlay_swiftshader_fast.qcow2").toStdString())))) &&
       std::filesystem::exists("Z:/Projects/qemu_work/swiftshader_fast_scatterlist.json"));
  const std::string swiftshaderPlaneJson = useFastSwiftShaderScatter
      ? "Z:/Projects/qemu_work/swiftshader_fast_scatterlist.json"
      : ("Z:/Projects/qemu_work/swiftshader_" + std::to_string(m_activeCpuCores) +
         "core_scatterlist.json");
  const bool useStaticAdrenoScatter =
      (m_activeGraphicsMode == "adreno" && m_activeCpuCores == 1 &&
       !launchOptions.coldBoot &&
       std::filesystem::exists("scratch/stage1_scatterlist_result.json"));
  const bool useStaticSwiftShaderScatter =
      (isSwiftShaderLike && !launchOptions.coldBoot &&
       std::filesystem::exists(swiftshaderPlaneJson));
  bool interceptEnabled = false;
  if (isVirtioGpu) {
    // CustomAndroidQEMU provides native [QE-SCM]; virgl renders via host GPU directly.
  } else if (isDrmMode) {
    // CustomAndroidQEMU provides native [QE-SCM]; keep GDB :1294 free for
    // DrmScanoutTracker.
      if (!useStaticAdrenoScatter && !useStaticSwiftShaderScatter) {
        m_launcher->enableGdbStub(
            configuredPort("CUSTOM_ANDROID_DRM_GDB_PORT", 1294), false);
        LOG_QEMU_INFO("VmManager: Enabled GDB stub on :1294 for one-shot DRM "
                      "plane discovery; guest remains unpaused");
      }
    } else {
      const kernel_analysis::SymbolResolver &resolver =
          m_pipelineManager->getResolver();
      uint64_t scmFuncAddr =
          resolver.findSymbolAddress("qcom_scm_set_warm_boot_addr");
      if (scmFuncAddr != 0) {
        const quint16 GDB_PORT = configuredPort(
            "CUSTOM_ANDROID_SMC_GDB_PORT", 1238);

        m_launcher->enableGdbStub(GDB_PORT);

        // Destroy any previous interceptor instance
        if (m_smcInterceptor) {
          m_smcInterceptor->stop();
          delete m_smcInterceptor;
          m_smcInterceptor = nullptr;
        }

        m_smcInterceptor = new qemu_backend::SmcInterceptor(
            *m_smcDispatcher, resolver, GDB_PORT, this);

        connect(
            m_smcInterceptor, &qemu_backend::SmcInterceptor::smcIntercepted,
            [this](quint64 smcId, bool handled, quint64 returnX0) {
              LOG_QEMU_INFO(
                  "VmManager: SMC 0x{:08x} intercepted — handled={} X0=0x{:x}",
                  smcId, handled, returnX0);
            });
        interceptEnabled = true;
        LOG_QEMU_INFO("VmManager: SMC interception enabled — "
                      "qcom_scm_set_warm_boot_addr resolved at 0x{:016x}",
                      scmFuncAddr);
      } else if (isDrmMode && !useStaticAdrenoScatter) {
        m_launcher->enableGdbStub(
            configuredPort("CUSTOM_ANDROID_DRM_GDB_PORT", 1294), false);
        LOG_QEMU_INFO("VmManager: Enabled GDB stub on :1294 for one-shot DRM "
                      "plane discovery; guest remains unpaused");
      } else {
        LOG_QEMU_WARN(
            "VmManager: qcom_scm_set_warm_boot_addr not found in System.map. "
            "Running without SMC interception.");
      }
    }

    // Initialize and start Behavior Exploration Tool (BET) session
    std::filesystem::path betDbDir = core::getExecutableDir() / "logs" / "bet";
    bet::BetSystem::instance().initialize(betDbDir.string());
    bet::BetSystem::instance().startSession(romName, "5.4.x", "1.0.0");

    // 6. Spawn QEMU
    // 6b. For Windows GPU (angle_d3d11), start AngleHostServer on :7780 BEFORE QEMU
    // so QEMU SLIRP guestfwd=tcp:10.0.2.2:7780-tcp:127.0.0.1:7780 connects cleanly.
    if (params.enableGlesRemoting && m_activeGraphicsMode == "angle_d3d11") {
      m_angleServer = std::make_unique<gles_remoting::AngleHostServer>();
      if (m_angleServer->Start(7780, [this](uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba) {
            QByteArray bytes(reinterpret_cast<const char*>(rgba.data()), static_cast<qsizetype>(rgba.size()));
            QMetaObject::invokeMethod(this, "onDrmFrameCaptured", Qt::QueuedConnection,
                                      Q_ARG(int, static_cast<int>(w)),
                                      Q_ARG(int, static_cast<int>(h)),
                                      Q_ARG(QByteArray, bytes));
          })) {
        LOG_QEMU_INFO("VmManager: AngleHostServer (Windows D3D11) listening on 127.0.0.1:7780");
      } else {
        LOG_QEMU_WARN("VmManager: AngleHostServer failed to start on :7780; using DRM scanout fallback");
      }
    }

    if (m_stopTimeoutTimer) {
      m_stopTimeoutTimer->stop();
    }
    m_stopRequested = false;
    ++m_vmGeneration;
    m_activeQmpEnabled = params.enableQmp;
    m_activeQmpPort = static_cast<quint16>(params.qmpPort);
    m_activeMemoryMb = launchOptions.memoryMb > 0 ? launchOptions.memoryMb : 2048;
    m_activeBalloonEnabled = params.enableBalloon;
    ++m_trayModeGeneration;
    m_guestDisplayWidth = params.displayWidth > 0 ? params.displayWidth : 720;
    m_guestDisplayHeight = params.displayHeight > 0 ? params.displayHeight : 1560;
    m_guestDisplayDensity = launchOptions.displayDensity > 0 ? launchOptions.displayDensity : 293;
    m_guestDisableAnimations = launchOptions.disableAnimations;
    m_guestDisplayPrefsApplied = false;

    const bool useTapDhcp = params.enableInputBridge &&
                            params.networkBackend == "tap" &&
                            !params.tapAdapterName.empty() &&
                            params.tapAdapterName.find_first_of(",\r\n") == std::string::npos;
    const QString tapAdapter = QString::fromStdString(params.tapAdapterName);
    if (useTapDhcp) {
      if (!m_tapDhcpServer) {
        m_tapDhcpServer = new qemu_backend::TapDhcpServer(this);
        connect(m_tapDhcpServer, &qemu_backend::TapDhcpServer::dhcpAckSent,
                this, [this](const QHostAddress&) {
                  if (!m_isRunning || !m_launcher || !m_launcher->isRunning()) {
                    return;
                  }
                  const uint64_t ackGen = m_vmGeneration;
                  auto nudgeConnect = [this, ackGen]() {
                    if (ackGen != m_vmGeneration || !m_isRunning || !m_launcher ||
                        !m_launcher->isRunning()) {
                      return;
                    }
                    if (m_inputSocket &&
                        m_inputSocket->state() != QAbstractSocket::ConnectedState) {
                      if (m_inputSocket->state() != QAbstractSocket::UnconnectedState) {
                        m_inputSocket->abort();
                      }
                      m_inputConnectTimer.restart();
                      m_inputSocket->connectToHost(m_guestControlHost, m_guestInputPort);
                    }
                    if (m_inputRetryTimer && !m_inputRetryTimer->isActive()) {
                      m_inputRetryTimer->start();
                    }
                    tryApplyGuestStayAwakeSettings();
                  };
                  QTimer::singleShot(1000, this, nudgeConnect);
                  QTimer::singleShot(3500, this, nudgeConnect);
                });
      }
      m_tapDhcpServer->start(tapAdapter);
      const QHostAddress leaseIp = m_tapDhcpServer->clientIp();
      m_guestControlHost = leaseIp.isNull()
                               ? QStringLiteral("192.168.137.10")
                               : leaseIp.toString();
      m_guestInputPort = 7777;
      m_guestSyncPort = 7778;
      LOG_QEMU_INFO("VmManager: TAP control endpoints routed directly to {} (input={}, sync={}, adb=5555).",
                    m_guestControlHost.toStdString(), m_guestInputPort, m_guestSyncPort);
    } else {
      if (m_tapDhcpServer) {
        m_tapDhcpServer->stop();
      }
      m_guestControlHost = QStringLiteral("127.0.0.1");
      m_guestInputPort = configuredPort("CUSTOM_ANDROID_INPUT_BRIDGE_HOST_PORT", 7777);
      m_guestSyncPort = configuredPort("CUSTOM_ANDROID_INPUT_SYNC_HOST_PORT", 7778);
    }

    m_launcher->setExtraEnvironment(
        QStringLiteral("CUSTOM_ANDROID_SPLIT_CORE"),
        launchOptions.splitDisplayCore ? QStringLiteral("1") : QStringLiteral("0"));
    if (m_sharedDisplayReceiver) {
      if (!params.nographic && params.enableVnc) {
        const QString shmName = m_sharedDisplayReceiver->start();
        m_launcher->setExtraEnvironment(QStringLiteral("CUSTOM_ANDROID_SHM_DISPLAY"), shmName);
      } else {
        m_sharedDisplayReceiver->stop();
        m_launcher->setExtraEnvironment(QStringLiteral("CUSTOM_ANDROID_SHM_DISPLAY"), QString());
      }
    }

    m_timer.start();
    LOG_QEMU_INFO("VmManager: Launching QEMU with display backend='{}', VNC={}, QMP={}",
                  params.displayDevice, params.enableVnc, params.enableQmp);
    if (!m_launcher->start(qemuPath, args)) {
      if (m_sharedDisplayReceiver) {
        m_sharedDisplayReceiver->stop();
      }
      if (m_tapDhcpServer) {
        m_tapDhcpServer->stop();
      }
      if (m_angleServer) {
        m_angleServer->Stop();
        m_angleServer.reset();
      }
      LOG_QEMU_ERROR(
          "VmManager: Process launch failed. Cleaning up temporary folders...");
      BootAssetLoader::cleanTempAssets(tempDir);
      return false;
    }
    if (useTapDhcp) {
      const uint64_t launchGen = m_vmGeneration;
      QTimer::singleShot(3000, this, [this, launchGen, tapAdapter]() {
        if (launchGen == m_vmGeneration && m_launcher && m_launcher->isRunning() &&
            m_tapDhcpServer) {
          m_tapDhcpServer->start(tapAdapter);
        }
      });
    }
    LOG_QEMU_INFO("VmManager: QEMU process started {} ms after launch sequence began.",
                  m_timer.elapsed());
    m_lastDrmFrameMs.store(0);
    m_displayBackend.store(DisplayBackendState::Vnc);
    if (m_displayFallbackTimer) {
      m_displayFallbackTimer->start();
    }
    m_storageLock = std::move(selectedStorageLock);
    m_liveFuseMounted = false;
    m_liveFuseBinaryPushed = false;
    m_liveFusePushAttempted = false;
    m_bootWaitingForInitialLiveFuse = false;
    m_liveFuseRootInProgress = false;
    m_liveFuseRootAttempts = 0;
    m_lastLiveFuseRootAttemptMs = 0;
    m_liveFuseLocalSha256.clear();
    m_autoLaunchPhotosDone = false;
    m_autoLaunchPhotosInFlight = false;
    m_autoLaunchPhotosAttempts = 0;
    m_lowResourceTrayMode = false;
    applyHostQemuLowResourceMode(m_launcher->processId(), false);
    applyHostGuiSplitDisplayCore(launchOptions.splitDisplayCore);
    m_displayPowerJarPushed = false;
    m_guestDisplayOff = false;
    m_displayPowerAttempted = false;
    if (m_vncReceiver) {
      QMetaObject::invokeMethod(m_vncReceiver, "setPaused",
                                Qt::QueuedConnection, Q_ARG(bool, false));
    }
    m_scannedHostMediaSnapshot.clear();
    m_hasHostMediaSnapshot = false;
    m_liveFuseSnapshotLoadedFromDisk = false;
    m_liveFuseSnapshotVerifiedThisBoot = false;
    stopLiveFuseHostWatcher();
    if (m_liveFuseSharingEnabled) {
      loadHostMediaSnapshot();
      if (!startSharedFolderServer(useTapDhcp)) {
        emit liveFuseStatusChanged(QStringLiteral("Live share server failed to start"));
      } else {
        emit liveFuseStatusChanged(QStringLiteral("Live share server ready; waiting for Android boot..."));
      }
    } else {
      stopSharedFolderServer();
    }

    // 7. Connect VNC on its normal port or a process-scoped development port.
    if (m_vncReceiver) {
      QMetaObject::invokeMethod(m_vncReceiver, "connectToServer",
                                Qt::QueuedConnection,
                                Q_ARG(QString, "127.0.0.1"),
                                Q_ARG(quint16, configuredPort(
                                    "CUSTOM_ANDROID_VNC_TCP_PORT", 5900)));
    }

    // 7b. VirtIO-GPU uses VNC directly. Legacy DRM modes also run a capture
    // worker, but VNC reception remains independent and stays connected.
    if (isDrmMode) {
      startDrmWorker(interceptEnabled
                         ? configuredPort("CUSTOM_ANDROID_SMC_GDB_PORT", 1238)
                         : configuredPort("CUSTOM_ANDROID_DRM_GDB_PORT", 1294),
                     useStaticAdrenoScatter, useStaticSwiftShaderScatter);
    }

    // 8. Start SMC interceptor thread (connects to QEMU's GDB stub if required)
    if (interceptEnabled && m_smcInterceptor) {
      if (!m_smcInterceptor->start()) {
        LOG_QEMU_WARN("VmManager: SMC interceptor failed to start. "
                      "QEMU may hang at the warm-boot SCM call.");
      }
    }

    // 9. Schedule deferred connection to input_bridge TCP server inside the
    // guest.
    //    Port 7777 is used — NOT 5555, which the host ADB server already owns
    //    and would accept the connection before the guest boots (causing a
    //    silent false positive). The guest userspace takes ~90–150 s to reach
    //    init.rc, so we wait 90 s before the first connection attempt, then
    //    retry every 10 s until connected.
    if (!m_inputSocket) {
      m_inputSocket = new QTcpSocket(this);
      connect(m_inputSocket, &QTcpSocket::connected, this, [this]() {
        m_inputSocket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        m_inputSocket->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
        LOG_QEMU_INFO(
            "VmManager: input_bridge TCP connection established on {}:{}",
            m_guestControlHost.toStdString(), m_guestInputPort);
        if (m_inputRetryTimer)
          m_inputRetryTimer->stop();
        triggerSharedFolderSync();
      });
      connect(m_inputSocket, &QTcpSocket::errorOccurred, this,
              [this](QAbstractSocket::SocketError) {
                if (m_inputSocket)
                  LOG_QEMU_DEBUG("VmManager: input_bridge not ready yet ({}:{}), retrying in 2.5 s...",
                                 m_guestControlHost.toStdString(), m_guestInputPort);
              });
      connect(m_inputSocket, &QTcpSocket::disconnected, this, [this]() {
        // If the connection drops (e.g. QEMU restarted or TAP blip), resume fast retrying
        if (m_inputRetryTimer && m_isRunning)
          m_inputRetryTimer->start();
      });
    }
    if (!m_inputRetryTimer) {
      m_inputRetryTimer = new QTimer(this);
      m_inputRetryTimer->setInterval(2500); // fast abort/retry so a pre-DHCP SYN never stalls 40s
      connect(m_inputRetryTimer, &QTimer::timeout, this, [this]() {
        if (!m_inputSocket) return;
        const auto st = m_inputSocket->state();
        if (st == QAbstractSocket::ConnectedState) {
          m_inputRetryTimer->stop();
          return;
        }
        if (st != QAbstractSocket::UnconnectedState) {
          if (!m_inputConnectTimer.isValid() || m_inputConnectTimer.elapsed() < 2400) {
            return;
          }
          m_inputSocket->abort();
        }
        m_inputConnectTimer.restart();
        m_inputSocket->connectToHost(m_guestControlHost, m_guestInputPort);
      });
    }
    // Poll ADB early (starting at 60 s, every 3 s) so live FUSE mounts before
    // Android MediaProvider prunes empty DCIM/Shared rows during boot scan.
    const uint64_t launchGen = m_vmGeneration;
    QTimer::singleShot(60000, this, [this, launchGen]() {
      if (launchGen != m_vmGeneration || !m_isRunning || !m_launcher ||
          !m_launcher->isRunning())
        return;
      m_guestAwakeSettingsApplied = false;
      m_guestAwakeAdbMissingLogged = false;
      m_guestAdbRootDone = false;
      m_guestClockSynced = false;
      m_guestClockSyncRetries = 0;
      m_guestAwakeAdbPath = QStandardPaths::findExecutable("adb.exe");
      if (m_guestAwakeAdbPath.isEmpty())
        m_guestAwakeAdbPath = QStandardPaths::findExecutable("adb");
      if (m_guestAwakeRetryTimer) {
        m_guestAwakeRetryTimer->setInterval(3000);
        m_guestAwakeRetryTimer->start();
      }
      tryApplyGuestStayAwakeSettings();
    });
    // Wait 60 s before the first input_bridge attempt (or earlier on DHCPACK).
    QTimer::singleShot(60000, this, [this, launchGen]() {
      if (launchGen != m_vmGeneration || !m_isRunning || !m_launcher ||
          !m_launcher->isRunning())
        return;
      LOG_QEMU_INFO("VmManager: Boot delay elapsed — attempting input_bridge "
                    "connection on {}:{}",
                    m_guestControlHost.toStdString(), m_guestInputPort);
      if (m_inputSocket &&
          m_inputSocket->state() != QAbstractSocket::ConnectedState &&
          m_inputSocket->state() != QAbstractSocket::ConnectingState) {
        m_inputConnectTimer.restart();
        m_inputSocket->connectToHost(m_guestControlHost, m_guestInputPort);
      }
      if (m_inputRetryTimer && !m_inputRetryTimer->isActive())
        m_inputRetryTimer->start();
    });

    m_isRunning = true;
    m_sharedSyncStop = false;
    if (!m_sharedSyncTimer) {
      m_sharedSyncTimer = new QTimer(this);
      m_sharedSyncTimer->setInterval(3000);
      connect(m_sharedSyncTimer, &QTimer::timeout, this, [this]() {
        triggerSharedFolderSync();
      });
    }
    m_sharedSyncTimer->start();
    emit vmStateChanged(true);
    m_dispatcher->dispatchStateChange(BootState::VM_STARTING);
    if (m_pipelineManager) {
      m_pipelineManager->advanceToState(
          BootState::VM_STARTING, 0.0,
          "QEMU virtual machine started");
    }
    return true;
  }

  void VmManager::teardownRuntimeConnections() {
    if (m_stopTimeoutTimer) {
      m_stopTimeoutTimer->stop();
    }
    m_sharedSyncStop = true;
    m_sharedSyncPending = false;
    if (m_sharedSyncTimer) {
      m_sharedSyncTimer->stop();
    }
    if (m_sharedSyncThread.joinable()) {
      m_sharedSyncThread.join();
    }
    stopGuestStayAwakeController();
    stopSharedFolderServer();
    stopDrmWorker();
    if (m_angleServer) {
      m_angleServer->Stop();
      m_angleServer.reset();
    }
    m_pointerDown = false;
    if (m_inputRetryTimer) {
      m_inputRetryTimer->stop();
      // Do NOT delete — owned by QObject parent, will be cleaned up safely
    }
    if (m_inputSocket) {
      // Disconnect signals first so abort() never re-starts m_inputRetryTimer
      m_inputSocket->disconnect(this);
      m_inputSocket->abort();
      delete m_inputSocket;
      m_inputSocket = nullptr;
    }
    if (m_displayFallbackTimer) {
      m_displayFallbackTimer->stop();
    }
    m_lastDrmFrameMs.store(0);
    m_displayBackend.store(DisplayBackendState::Vnc);
    if (m_sharedDisplayReceiver) {
      m_sharedDisplayReceiver->stop();
    }
    applyHostGuiSplitDisplayCore(false);
    if (m_launcher) {
      m_launcher->clearExtraEnvironment();
    }
    if (m_vncReceiver) {
      QMetaObject::invokeMethod(m_vncReceiver, "disconnectFromServer",
                                Qt::QueuedConnection);
    }
    if (m_smcInterceptor) {
      m_smcInterceptor->stop();
    }
    if (m_tapDhcpServer) {
      m_tapDhcpServer->stop();
    }
    m_guestControlHost = QStringLiteral("127.0.0.1");
    m_guestInputPort = 7777;
    m_guestSyncPort = 7778;
  }

  bool VmManager::tryQmpQuit(int waitMs) {
    if (!m_launcher || !m_launcher->isRunning()) {
      return true;
    }
    if (!m_activeQmpEnabled) {
      return false;
    }

    const quint16 qmpPort = m_activeQmpPort != 0
                                ? m_activeQmpPort
                                : configuredPort("CUSTOM_ANDROID_QMP_PORT", 4444);
    emulator::runtime::QmpSession qmp;
    if (!qmp.Connect("127.0.0.1", qmpPort, 1500)) {
      LOG_QEMU_WARN("VmManager: Could not connect to QMP on 127.0.0.1:{} for clean quit.",
                    qmpPort);
      return false;
    }

    LOG_QEMU_INFO("VmManager: Sending QMP quit on port {} to flush block devices cleanly...",
                  qmpPort);
    qmp.ExecuteCommand("quit", "", 1500);
    qmp.Disconnect();
    return m_launcher->waitForFinished(waitMs);
  }

  void VmManager::finishStopSequence(int qmpWaitMs) {
    ++m_trayModeGeneration;
    if (m_lowResourceTrayMode) {
      m_lowResourceTrayMode = false;
      if (m_launcher && m_launcher->isRunning()) {
        applyHostQemuLowResourceMode(m_launcher->processId(), false);
      } else {
#ifdef Q_OS_WIN
        releaseHostQemuCpuCap();
#endif
      }
    }
    if (m_trayPowerProcess) {
      m_trayPowerProcess->kill();
      m_trayPowerProcess = nullptr;
    }
    if (m_vncReceiver) {
      QMetaObject::invokeMethod(m_vncReceiver, "setPaused",
                                Qt::QueuedConnection, Q_ARG(bool, false));
    }
    teardownRuntimeConnections();
    if (m_launcher && m_launcher->isRunning()) {
      if (!tryQmpQuit(qmpWaitMs) && m_launcher->isRunning()) {
        LOG_QEMU_WARN("VmManager: QMP quit did not terminate QEMU within {} ms; invoking process stop.",
                      qmpWaitMs);
        m_launcher->stop();
      }
    }
    if (!m_launcher || !m_launcher->isRunning()) {
      m_isRunning = false;
      m_stopRequested = false;
      m_storageLock.reset();
    }
  }

  void VmManager::stopVm() {
    m_sharedSyncStop = true;
    m_sharedSyncPending = false;
    if (m_sharedSyncTimer) {
      m_sharedSyncTimer->stop();
    }
    if (m_launcher && m_launcher->isRunning() && !m_stopRequested &&
        m_inputSocket &&
        m_inputSocket->state() == QAbstractSocket::ConnectedState) {
      m_stopRequested = true;
      LOG_QEMU_INFO("VmManager: Sending SYS_OFF to guest for clean /data flush...");
      m_inputSocket->write("SYS_OFF\n");
      m_inputSocket->flush();
      if (m_stopTimeoutTimer) {
        m_stopTimeoutTimer->start(15000);
      }
      return;
    }
    finishStopSequence(5000);
  }

  void VmManager::stopVmBlocking(int sysOffWaitMs, int qmpWaitMs) {
    m_sharedSyncStop = true;
    m_sharedSyncPending = false;
    if (m_sharedSyncTimer) {
      m_sharedSyncTimer->stop();
    }
    if (m_stopTimeoutTimer) {
      m_stopTimeoutTimer->stop();
    }

    if (m_launcher && m_launcher->isRunning()) {
      bool waitedForSysOff = false;
      if (!m_stopRequested && m_inputSocket &&
          m_inputSocket->state() == QAbstractSocket::ConnectedState) {
        m_stopRequested = true;
        waitedForSysOff = true;
        LOG_QEMU_INFO("VmManager: Sending SYS_OFF to guest and waiting up to {} ms for clean /data flush...",
                      sysOffWaitMs);
        m_inputSocket->write("SYS_OFF\n");
        m_inputSocket->flush();
        m_inputSocket->waitForBytesWritten(200);
        m_launcher->waitForFinished(sysOffWaitMs);
      } else if (m_stopRequested) {
        waitedForSysOff = true;
        LOG_QEMU_INFO("VmManager: Waiting up to {} ms for pending guest SYS_OFF shutdown...",
                      sysOffWaitMs);
        m_launcher->waitForFinished(sysOffWaitMs);
      }
      if (waitedForSysOff && m_launcher->isRunning()) {
        LOG_QEMU_WARN("VmManager: Guest did not exit within {} ms after SYS_OFF; requesting clean QMP quit.",
                      sysOffWaitMs);
      }
    }

    finishStopSequence(qmpWaitMs);
  }

  void VmManager::tryApplyGuestStayAwakeSettings() {
    if ((m_guestAwakeSettingsApplied && m_guestClockSynced) ||
        m_guestAwakeProcess || !m_launcher || !m_launcher->isRunning()) {
      return;
    }

    if (m_guestAwakeAdbPath.isEmpty()) {
      m_guestAwakeAdbPath = findAdbExecutable();
    }
    if (m_guestAwakeAdbPath.isEmpty()) {
      if (!m_guestAwakeAdbMissingLogged) {
        LOG_QEMU_WARN("VmManager: adb was not found; cannot set Android stay-awake settings yet.");
        m_guestAwakeAdbMissingLogged = true;
      }
      return;
    }

    if (!m_guestClockSynced) {
      runGuestStayAwakeStep(0);
    } else if (!m_guestAwakeSettingsApplied) {
      runGuestStayAwakeStep(1);
    }
  }

  void VmManager::finalizeGuestBootSetup() {
    if (m_guestAwakeRetryTimer) {
      m_guestAwakeRetryTimer->setInterval(24 * 60 * 60 * 1000);
      if (!m_guestAwakeRetryTimer->isActive())
        m_guestAwakeRetryTimer->start();
    }
    LOG_QEMU_INFO("VmManager: Guest boot setup complete (root={}, clock={}, awake={}, fuse={}).",
                  m_guestAdbRootDone ? "yes" : "no",
                  m_guestClockSynced ? "yes" : "no",
                  m_guestAwakeSettingsApplied ? "yes" : "no",
                  m_liveFuseMounted ? "yes" : "no");
    if (m_autoLaunchPhotosEnabled && !m_autoLaunchPhotosDone) {
      maybeAutoLaunchPhotos(m_vmGeneration, 0);
    }
    if (m_lowResourceTrayMode && !m_guestDisplayOff) {
      applyGuestScreenPowerState(true);
    }
    if (m_pipelineManager) {
      m_pipelineManager->advanceToState(
          BootState::BOOT_COMPLETE, m_timer.elapsed() / 1000.0,
          "Android userspace and ADB guest setup completed");
    }
    emit guestBootReady();
  }

  void VmManager::continueBootAfterInitialLiveFuse() {
    if (!m_bootWaitingForInitialLiveFuse) return;
    m_bootWaitingForInitialLiveFuse = false;
    if (!m_launcher || !m_launcher->isRunning()) return;
    if (!m_guestAwakeSettingsApplied) {
      runGuestStayAwakeStep(1);
    } else {
      finalizeGuestBootSetup();
    }
  }

  void VmManager::runGuestStayAwakeStep(int step) {
    if (m_guestAwakeProcess || !m_launcher || !m_launcher->isRunning())
      return;

    const QString adbSerial = guestAdbSerial();
    QStringList arguments;
    switch (step) {
    case 0:
      arguments << "connect" << adbSerial;
      break;
    case 1: {
      // Batch stay-awake + display prefs + verification into a single adb shell call
      // instead of 5 separate slow app_process/settings round-trips right after boot.
      const QString densityCmd = m_guestDisplayWidth == 720
                                     ? QStringLiteral("wm density reset")
                                     : QStringLiteral("wm density %1").arg(m_guestDisplayDensity);
      const QString animScale = m_guestDisableAnimations ? QStringLiteral("0") : QStringLiteral("1");
    const QString batchCmd = QStringLiteral(
        "setprop service.adb.tcp.port 5555; "
        "setprop persist.sys.usb.config adb; "
        "settings put global adb_enabled 1; "
        "settings put system screen_off_timeout 2147483647 && "
          "settings put global stay_on_while_plugged_in 7 && "
          "t=$(settings get system screen_off_timeout | tr -d '\\r') && "
          "s=$(settings get global stay_on_while_plugged_in | tr -d '\\r') && "
          "[ \"$t\" = \"2147483647\" ] && [ \"$s\" = \"7\" ] && echo 'AWAKE_OK' && "
          "((dumpsys battery set ac 1; dumpsys battery set present 1; "
          "dumpsys battery set level 100; dumpsys battery set status 5; "
          "logcat -G 64K) >/dev/null 2>&1 || true; "
          "for p in $(pidof logd logcat 2>/dev/null); do renice -n 10 $p >/dev/null 2>&1 || true; done; "
          "wm size reset && %1 && "
          "settings put global window_animation_scale %2 && "
          "settings put global transition_animation_scale %2 && "
          "settings put global animator_duration_scale %2 && echo 'PREFS_OK' || echo 'PREFS_ERR')")
          .arg(densityCmd, animScale);
      arguments << "-s" << adbSerial << "shell" << batchCmd;
      break;
    }
    case 5:
      if (m_guestClockSynced) {
        runGuestStayAwakeStep(m_guestAwakeSettingsApplied ? 10 : 1);
        return;
      }
      if (m_guestAwakeRetryTimer)
        m_guestAwakeRetryTimer->stop();
      arguments << "-s" << adbSerial << "root";
      break;
    case 6:
      arguments << "disconnect" << adbSerial;
      break;
    case 7:
      arguments << "connect" << adbSerial;
      break;
    case 8: {
      const QDateTime nowUtc = QDateTime::currentDateTimeUtc();
      const QString utcFmt = nowUtc.toString("MMddHHmmyyyy.ss");
      const int curYear = nowUtc.date().year();
      // Detach the eth0 bounce with setsid so dropping the adb TCP socket never
      // sends SIGHUP and strands eth0 DOWN before "ip link set up" executes.
      const QString syncCmd = QStringLiteral(
          "if [ \"$(id -u)\" -eq 0 ]; then echo 'ROOT_OK'; "
          "setprop ro.adb.secure 0; "
          "setprop service.adb.tcp.port 5555; "
          "setprop persist.sys.usb.config adb; "
          "setprop sys.usb.config adb; "
          "(iptables -C OUTPUT -p udp --dport 443 -j REJECT --reject-with icmp-port-unreachable >/dev/null 2>&1 || "
          "iptables -I OUTPUT -p udp --dport 443 -j REJECT --reject-with icmp-port-unreachable >/dev/null 2>&1 || true); "
          "else echo 'ROOT_NO'; fi; "
          "if [ \"$(date -u +%Y)\" -lt %1 ]; then "
          "date -u %2 && "
          "for d in /sys/class/net/eth*; do "
          "if [ \"$(cat \"$d/address\" 2>/dev/null | tr A-Z a-z)\" = \"52:54:00:12:34:56\" ]; then "
          "ifname=$(basename \"$d\"); "
          "echo 'BOUNCE_ETH0'; "
          "setsid sh -c 'sleep 1; ip link set \"$1\" down; sleep 1; ip link set \"$1\" up' _ \"$ifname\" </dev/null >/dev/null 2>&1 & "
          "fi; "
          "done; "
          "fi")
          .arg(curYear)
          .arg(utcFmt);
      arguments << "-s" << adbSerial << "shell" << syncCmd;
      break;
    }
    default:
      finalizeGuestBootSetup();
      return;
    }

    auto* process = new QProcess(this);
    m_guestAwakeProcess = process;
    process->setProcessChannelMode(QProcess::MergedChannels);
    const uint64_t stepGen = m_vmGeneration;
    connect(process,
            qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, process, step, stepGen](int exitCode, QProcess::ExitStatus status) {
              const QString output = QString::fromLocal8Bit(process->readAll());
              if (m_guestAwakeProcess == process)
                m_guestAwakeProcess = nullptr;
              process->deleteLater();

              const bool verified =
                  (step == 0)
                      ? output.contains(QStringLiteral("connected to"), Qt::CaseInsensitive)
                      : ((step != 1) ||
                         output.split(QRegularExpression("\\r?\\n"), Qt::SkipEmptyParts)
                             .contains(QStringLiteral("AWAKE_OK")));
              if (status != QProcess::NormalExit || exitCode != 0 || !verified) {
                sendEnsureAdbSignal();
                if (step >= 5) {
                  constexpr int kMaxClockSyncRetries = 8;
                  ++m_guestClockSyncRetries;
                  if (m_guestClockSyncRetries >= kMaxClockSyncRetries) {
                    LOG_QEMU_WARN("VmManager: Guest clock/root step {} failed (rc={}) after {} attempts; continuing to live mount/stay-awake/auto-launch.",
                                  step, exitCode, m_guestClockSyncRetries);
                    if (m_guestAwakeRetryTimer)
                      m_guestAwakeRetryTimer->stop();
                    m_guestClockSynced = true;
                    applyGuestCpusetAllocation(m_lowResourceTrayMode);
                    if (m_liveFuseSharingEnabled && m_liveFusePort != 0 && !m_liveFuseMounted) {
                      m_bootWaitingForInitialLiveFuse = true;
                      triggerLiveFuseMount();
                      QTimer::singleShot(25000, this, [this, stepGen]() {
                        if (stepGen == m_vmGeneration) continueBootAfterInitialLiveFuse();
                      });
                    } else if (!m_guestAwakeSettingsApplied) {
                      runGuestStayAwakeStep(1);
                    } else if (m_autoLaunchPhotosEnabled && !m_autoLaunchPhotosDone) {
                      maybeAutoLaunchPhotos(stepGen, 0);
                    }
                    return;
                  }
                  LOG_QEMU_DEBUG("VmManager: Guest clock sync step {} failed (rc={}); retry {}/{}.",
                                 step, exitCode, m_guestClockSyncRetries, kMaxClockSyncRetries);
                }
                if (m_launcher && m_launcher->isRunning() &&
                    m_guestAwakeRetryTimer &&
                    !m_guestAwakeRetryTimer->isActive())
                  m_guestAwakeRetryTimer->start();
                return;
              }
              if (step == 0) {
                if (m_pipelineManager) {
                  m_pipelineManager->advanceToState(
                      BootState::USERSPACE_STARTING, m_timer.elapsed() / 1000.0,
                      "Android ADB daemon connected");
                }
                // Elevate ADB + sync clock + mount live FUSE BEFORE slow settings/wm
                // calls so DCIM/Shared is populated ahead of MediaProvider's boot scan.
                if (!m_guestClockSynced) {
                  runGuestStayAwakeStep(5);
                } else if (!m_guestAwakeSettingsApplied) {
                  runGuestStayAwakeStep(1);
                } else {
                  finalizeGuestBootSetup();
                }
                return;
              }
              if (step == 1) {
                if (!m_guestAwakeSettingsApplied) {
                  m_guestAwakeSettingsApplied = true;
                  LOG_QEMU_INFO("VmManager: Android stay-awake settings applied and verified.");
                }
                if (m_pipelineManager) {
                  m_pipelineManager->advanceToState(
                      BootState::SYSTEM_SERVICES, m_timer.elapsed() / 1000.0,
                      "Android system services & settings provider active");
                }
                if (output.contains(QStringLiteral("PREFS_OK"))) {
                  m_guestDisplayPrefsApplied = true;
                  LOG_QEMU_INFO("VmManager: Applied guest display prefs ({}x{}, {} dpi, animations={}).",
                                m_guestDisplayWidth, m_guestDisplayHeight,
                                m_guestDisplayDensity, m_guestDisableAnimations ? "off" : "on");
                }
                if (m_guestClockSynced) {
                  finalizeGuestBootSetup();
                } else {
                  runGuestStayAwakeStep(5);
                }
                return;
              }
              if (step == 5) {
                const QString lower = output.toLower();
                if (lower.contains(QStringLiteral("cannot run as root"))) {
                  m_guestAdbRootDone = false;
                  LOG_QEMU_WARN("VmManager: adbd refused root: {}", output.trimmed().toStdString());
                  if (m_liveFuseSharingEnabled) {
                    emit liveFuseStatusChanged(QStringLiteral("Live share needs root ADB (adbd refused root)"));
                  }
                  runGuestStayAwakeStep(8);
                  return;
                }
                if (lower.contains(QStringLiteral("already running as root"))) {
                  m_guestAdbRootDone = true;
                  runGuestStayAwakeStep(8);
                  return;
                }
                m_guestAdbRootDone = false;
                QTimer::singleShot(1500, this, [this, stepGen]() {
                  if (stepGen == m_vmGeneration && m_launcher && m_launcher->isRunning()) {
                    runGuestStayAwakeStep(6);
                  }
                });
                return;
              }
              if (step >= 6) {
                m_guestClockSyncRetries = 0;
              }
              if (step == 8) {
                if (output.contains(QStringLiteral("ROOT_OK"))) {
                  m_guestAdbRootDone = true;
                } else if (output.contains(QStringLiteral("ROOT_NO"))) {
                  m_guestAdbRootDone = false;
                  LOG_QEMU_WARN("VmManager: Guest ADB is still non-root after step 5.");
                }
                const bool bouncedEth0 = output.contains(QStringLiteral("BOUNCE_ETH0"));
                m_guestClockSynced = true;
                LOG_QEMU_INFO("VmManager: Synced Android guest UTC clock for HTTPS/network validation (root={}, eth0_bounce={}).",
                              m_guestAdbRootDone ? "yes" : "no",
                              bouncedEth0 ? "yes" : "no");
                auto startPostClockBoot = [this, stepGen]() {
                  if (stepGen != m_vmGeneration || !m_launcher || !m_launcher->isRunning()) {
                    return;
                  }
                  if (m_liveFuseSharingEnabled && m_liveFusePort != 0 && !m_liveFuseMounted) {
                    m_bootWaitingForInitialLiveFuse = true;
                    triggerLiveFuseMount();
                    if (m_liveFuseRetryTimer && !m_liveFuseMounted && !m_liveFuseRetryTimer->isActive()) {
                      m_liveFuseRetryTimer->setInterval(2500);
                      m_liveFuseRetryTimer->start();
                    }
                    QTimer::singleShot(25000, this, [this, stepGen]() {
                      if (stepGen == m_vmGeneration) continueBootAfterInitialLiveFuse();
                    });
                  } else if (!m_guestAwakeSettingsApplied) {
                    runGuestStayAwakeStep(1);
                  } else {
                    finalizeGuestBootSetup();
                  }
                };
                if (bouncedEth0) {
                  // Wait for the detached down/up cycle to complete, then refresh ADB.
                  const QString adbExe = m_guestAwakeAdbPath;
                  const QString adbSer = guestAdbSerial();
                  QTimer::singleShot(4500, this, [this, adbExe, adbSer, stepGen, startPostClockBoot]() {
                    if (stepGen != m_vmGeneration || !m_launcher || !m_launcher->isRunning()) {
                      return;
                    }
                    if (adbExe.isEmpty()) {
                      startPostClockBoot();
                      return;
                    }
                    reconnectAdbAsync(adbExe, adbSer, startPostClockBoot);
                  });
                } else {
                  startPostClockBoot();
                }
                return;
              }
              runGuestStayAwakeStep(step + 1);
            });
    connect(process, &QProcess::errorOccurred, this,
            [this, process](QProcess::ProcessError error) {
              if (error != QProcess::FailedToStart ||
                  m_guestAwakeProcess != process)
                return;
              m_guestAwakeProcess = nullptr;
              process->deleteLater();
              if (m_launcher && m_launcher->isRunning() &&
                  m_guestAwakeRetryTimer &&
                  !m_guestAwakeRetryTimer->isActive())
                m_guestAwakeRetryTimer->start();
            });
    const int stepTimeoutMs = (step == 1) ? 35000 : ((step == 8) ? 15000 : 10000);
    QTimer::singleShot(stepTimeoutMs, process, [process]() {
      if (process->state() != QProcess::NotRunning)
        process->kill();
    });
    process->start(m_guestAwakeAdbPath, arguments);
  }

  void VmManager::stopGuestStayAwakeController() {
    if (m_guestAwakeRetryTimer)
      m_guestAwakeRetryTimer->stop();
    if (m_guestAwakeProcess &&
        m_guestAwakeProcess->state() != QProcess::NotRunning)
      m_guestAwakeProcess->kill();
    m_guestAwakeProcess = nullptr;
    m_guestAwakeSettingsApplied = false;
    m_guestDisplayPrefsApplied = false;
    m_guestAdbRootDone = false;
    m_guestClockSynced = false;
    m_guestClockSyncRetries = 0;
    m_bootWaitingForInitialLiveFuse = false;
    m_autoLaunchPhotosDone = false;
    m_adbReconnectInFlight = false;
    m_lastAdbReconnectMs = 0;
    m_autoLaunchPhotosInFlight = false;
    m_autoLaunchPhotosAttempts = 0;
    m_displayPowerJarPushed = false;
    m_guestDisplayOff = false;
    m_displayPowerAttempted = false;
  }

  void VmManager::sendEnsureAdbSignal() {
    if (m_inputSocket && m_inputSocket->state() == QAbstractSocket::ConnectedState) {
      m_inputSocket->write("ENSURE_ADB\n");
      m_inputSocket->flush();
    }
  }

  void VmManager::reconnectAdbAsync(const QString& adbExe, const QString& adbSer,
                                    std::function<void()> onDone) {
    if (adbExe.isEmpty() || adbSer.isEmpty() || !m_launcher || !m_launcher->isRunning()) {
      if (onDone) onDone();
      return;
    }
    const uint64_t stepGen = m_vmGeneration;
    auto* discProc = new QProcess(this);
    QTimer::singleShot(5000, discProc, [discProc]() {
      if (discProc->state() != QProcess::NotRunning) discProc->kill();
    });
    connect(discProc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, discProc, adbExe, adbSer, stepGen, onDone](int, QProcess::ExitStatus) {
              discProc->deleteLater();
              if (stepGen != m_vmGeneration || !m_launcher || !m_launcher->isRunning()) {
                if (onDone) onDone();
                return;
              }
              auto* connProc = new QProcess(this);
              QTimer::singleShot(5000, connProc, [connProc]() {
                if (connProc->state() != QProcess::NotRunning) connProc->kill();
              });
              connect(connProc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                      this, [connProc, onDone](int, QProcess::ExitStatus) {
                        connProc->deleteLater();
                        if (onDone) onDone();
                      });
              connProc->start(adbExe, QStringList() << QStringLiteral("connect") << adbSer);
            });
    discProc->start(adbExe, QStringList() << QStringLiteral("disconnect") << adbSer);
  }

  void VmManager::requestAdbReconnect() {
    if (!m_launcher || !m_launcher->isRunning() || m_adbReconnectInFlight) {
      return;
    }
    if (m_pipelineManager &&
        static_cast<int>(m_pipelineManager->getContext().currentState) <
            static_cast<int>(BootState::USERSPACE_STARTING)) {
      return;
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_lastAdbReconnectMs > 0 && (nowMs - m_lastAdbReconnectMs) < 20000) {
      return;
    }
    const QString adbExe = findAdbExecutable();
    if (adbExe.isEmpty()) {
      return;
    }
    m_lastAdbReconnectMs = nowMs;
    m_adbReconnectInFlight = true;
    const uint64_t stepGen = m_vmGeneration;
    const QString adbSer = guestAdbSerial();
    auto* stateProc = new QProcess(this);
    stateProc->setProcessChannelMode(QProcess::MergedChannels);
    QTimer::singleShot(2500, stateProc, [stateProc]() {
      if (stateProc->state() != QProcess::NotRunning) stateProc->kill();
    });
    connect(stateProc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, stateProc, adbExe, adbSer, stepGen](int exitCode, QProcess::ExitStatus status) {
              const QString stOut = QString::fromUtf8(stateProc->readAll()).trimmed().toLower();
              stateProc->deleteLater();
              if (stepGen != m_vmGeneration || !m_launcher || !m_launcher->isRunning()) {
                m_adbReconnectInFlight = false;
                return;
              }
              if (status == QProcess::NormalExit && exitCode == 0 && stOut == QStringLiteral("device")) {
                m_adbReconnectInFlight = false;
                return;
              }
              sendEnsureAdbSignal();
              LOG_QEMU_INFO("VmManager: Proactively recovering ADB connection to {} (state='{}').",
                            adbSer.toStdString(), stOut.toStdString());
              reconnectAdbAsync(adbExe, adbSer, [this]() {
                m_adbReconnectInFlight = false;
              });
            });
    stateProc->start(adbExe, QStringList() << QStringLiteral("-s") << adbSer << QStringLiteral("get-state"));
  }

  bool VmManager::startSharedFolderServer(bool useTapDhcp) {
    stopSharedFolderServer();
    const QString root = m_sharedFolderPath.trimmed();
    if (root.isEmpty() || !QFileInfo(root).isDir()) {
      LOG_QEMU_WARN("VmManager: Live FUSE sharing enabled, but shared folder '{}' does not exist.",
                    root.toStdString());
      return false;
    }

    QHostAddress bindAddr = QHostAddress::LocalHost;
    QHostAddress allowedClient = QHostAddress::LocalHost;
    QString guestHostIp = QStringLiteral("10.0.2.2");
    if (useTapDhcp && m_tapDhcpServer) {
      const QHostAddress gw = m_tapDhcpServer->gatewayIp();
      const QHostAddress cli = m_tapDhcpServer->clientIp();
      if (!gw.isNull()) {
        bindAddr = gw;
        guestHostIp = gw.toString();
      }
      if (!cli.isNull()) {
        allowedClient = cli;
      }
    }

    m_sharedServerThread = new QThread(this);
    m_sharedServer = new virtual_machine::SharedFolderServer();
    m_sharedServer->moveToThread(m_sharedServerThread);
    connect(m_sharedServerThread, &QThread::finished,
            m_sharedServer, &QObject::deleteLater);
    m_sharedServerThread->start();

    bool ok = false;
    quint16 boundPort = 0;
    QString token;
    QString error;
    QMetaObject::invokeMethod(
        m_sharedServer,
        [srv = m_sharedServer, root, bindAddr, allowedClient, &ok, &boundPort, &token, &error]() {
          ok = srv->start(root, bindAddr, 0, allowedClient, true, &error);
          if (ok) {
            boundPort = srv->serverPort();
            token = srv->authToken();
          }
        },
        Qt::BlockingQueuedConnection);

    if (!ok || boundPort == 0 || token.isEmpty()) {
      LOG_QEMU_ERROR("VmManager: SharedFolderServer failed to start: {}",
                     error.toStdString());
      stopSharedFolderServer();
      return false;
    }

    m_liveFuseGuestHostIp = guestHostIp;
    m_liveFusePort = boundPort;
    m_liveFuseToken = token;
    return true;
  }

  void VmManager::stopSharedFolderServer() {
    stopLiveFuseHostWatcher();
    if (m_liveFuseRetryTimer) {
      m_liveFuseRetryTimer->stop();
    }
    if (m_liveFuseScanTimer) {
      m_liveFuseScanTimer->stop();
    }
    if (m_liveFuseScanProcess && m_liveFuseScanProcess->state() != QProcess::NotRunning) {
      m_liveFuseScanProcess->kill();
    }
    m_liveFuseScanProcess = nullptr;
    if (m_liveFuseProcess && m_liveFuseProcess->state() != QProcess::NotRunning) {
      m_liveFuseProcess->kill();
    }
    m_liveFuseProcess = nullptr;
    m_liveFuseMounted = false;
    m_liveFuseBinaryPushed = false;
    m_liveFusePushAttempted = false;
    m_bootWaitingForInitialLiveFuse = false;
    m_liveFuseRootInProgress = false;
    m_liveFuseRootAttempts = 0;
    m_lastLiveFuseRootAttemptMs = 0;
    m_liveFuseLocalSha256.clear();
    m_scannedHostMediaSnapshot.clear();
    m_hasHostMediaSnapshot = false;
    m_liveFuseSnapshotLoadedFromDisk = false;
    m_liveFuseSnapshotVerifiedThisBoot = false;
    m_liveFuseScanAnnounceClean = false;
    m_liveFusePort = 0;
    m_liveFuseToken.clear();
    m_liveFuseGuestHostIp.clear();

    if (m_sharedServer && m_sharedServerThread) {
      QMetaObject::invokeMethod(m_sharedServer, [srv = m_sharedServer]() {
        srv->stop();
      }, Qt::BlockingQueuedConnection);
      m_sharedServer = nullptr;
    }
    if (m_sharedServerThread) {
      m_sharedServerThread->quit();
      m_sharedServerThread->wait(2000);
      delete m_sharedServerThread;
      m_sharedServerThread = nullptr;
    }
  }

  QString VmManager::liveFuseSnapshotFilePath() const {
    if (m_disposableDevelopmentStorage) return {};
    const QString root = QDir::cleanPath(m_sharedFolderPath.trimmed());
    if (root.isEmpty()) return {};
    const QString baseDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (baseDir.isEmpty()) return {};
    QDir().mkpath(baseDir);
    const QString keyMaterial = root.toLower() + QLatin1Char('|') +
                                QString::fromStdString(m_activeRomName);
    const QByteArray keyHash =
        QCryptographicHash::hash(keyMaterial.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return QDir(baseDir).filePath(
        QStringLiteral("live_fuse_snapshot_%1.json").arg(QString::fromLatin1(keyHash)));
  }

  void VmManager::loadHostMediaSnapshot() {
    m_scannedHostMediaSnapshot.clear();
    m_hasHostMediaSnapshot = false;
    m_liveFuseSnapshotLoadedFromDisk = false;
    m_liveFuseSnapshotVerifiedThisBoot = false;
    const QString path = liveFuseSnapshotFilePath();
    if (path.isEmpty() || !QFileInfo::exists(path)) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return;
    try {
      const auto json = nlohmann::json::parse(file.readAll().toStdString());
      if (json.value("version", 0) != 1 || !json.contains("entries") ||
          !json["entries"].is_object()) {
        return;
      }
      const QString savedRoot = QString::fromStdString(json.value("sharedFolder", std::string()));
      if (savedRoot.compare(QDir::cleanPath(m_sharedFolderPath.trimmed()),
                            Qt::CaseInsensitive) != 0) {
        return;
      }
      QHash<QString, HostMediaEntry> loaded;
      for (auto it = json["entries"].begin(); it != json["entries"].end(); ++it) {
        if (!it.value().is_array() || it.value().size() != 2) continue;
        HostMediaEntry entry;
        entry.size = it.value()[0].get<qint64>();
        entry.mtimeMs = it.value()[1].get<qint64>();
        loaded.insert(QString::fromStdString(it.key()), entry);
      }
      if (!loaded.isEmpty()) {
        m_scannedHostMediaSnapshot = std::move(loaded);
        m_hasHostMediaSnapshot = true;
        m_liveFuseSnapshotLoadedFromDisk = true;
        LOG_QEMU_INFO("VmManager: Loaded persisted live FUSE snapshot ({} files).",
                      m_scannedHostMediaSnapshot.size());
      }
    } catch (const std::exception& e) {
      LOG_QEMU_WARN("VmManager: Failed to parse live FUSE snapshot '{}': {}",
                    path.toStdString(), e.what());
    }
  }

  void VmManager::saveHostMediaSnapshot() const {
    const QString path = liveFuseSnapshotFilePath();
    if (path.isEmpty() || !m_hasHostMediaSnapshot) return;
    nlohmann::json root;
    root["version"] = 1;
    root["sharedFolder"] = QDir::cleanPath(m_sharedFolderPath.trimmed()).toStdString();
    nlohmann::json entries = nlohmann::json::object();
    for (auto it = m_scannedHostMediaSnapshot.constBegin();
         it != m_scannedHostMediaSnapshot.constEnd(); ++it) {
      entries[it.key().toStdString()] = nlohmann::json::array({it.value().size, it.value().mtimeMs});
    }
    root["entries"] = std::move(entries);
    const std::string dump = root.dump();
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    out.write(dump.data(), static_cast<qint64>(dump.size()));
    if (!out.commit()) {
      LOG_QEMU_WARN("VmManager: Failed to persist live FUSE snapshot to '{}'.",
                    path.toStdString());
    }
  }

  void VmManager::triggerLiveFuseMount() {
    if (!m_liveFuseSharingEnabled || !m_launcher || !m_launcher->isRunning()) {
      continueBootAfterInitialLiveFuse();
      return;
    }
    if (m_liveFusePort == 0 || m_liveFuseToken.isEmpty() || m_liveFuseGuestHostIp.isEmpty()) {
      emit liveFuseStatusChanged(QStringLiteral("Live share server is not running"));
      continueBootAfterInitialLiveFuse();
      return;
    }
    if (m_liveFuseProcess) {
      return;
    }
    // Check remote SHA-256 inside step 1 first so repeat boots skip re-pushing
    // the 710 KB shared_folder_fuse binary and mount ahead of MediaProvider.
    runLiveFuseMountStep(1);
  }

  void VmManager::runLiveFuseMountStep(int step) {
    if (m_liveFuseProcess || !m_launcher || !m_launcher->isRunning() ||
        m_liveFusePort == 0 || m_liveFuseToken.isEmpty()) {
      continueBootAfterInitialLiveFuse();
      return;
    }

    const QString adb = findAdbExecutable();
    if (adb.isEmpty()) {
      emit liveFuseStatusChanged(QStringLiteral("Live share waiting: adb.exe not found"));
      continueBootAfterInitialLiveFuse();
      return;
    }
    const QString serial = guestAdbSerial();
    auto* process = new QProcess(this);
    m_liveFuseProcess = process;
    const uint64_t stepGen = m_vmGeneration;

    QByteArray stdinPayload;
    QStringList args;
    if (step == 0) {
      const QString fuseBin = resolveSharedFolderFuseBinary();
      if (fuseBin.isEmpty()) {
        m_liveFuseProcess = nullptr;
        process->deleteLater();
        LOG_QEMU_ERROR("VmManager: Bundled shared_folder_fuse binary is missing.");
        emit liveFuseStatusChanged(QStringLiteral("Live share failed: guest binary missing"));
        continueBootAfterInitialLiveFuse();
        return;
      }
      m_liveFuseLocalSha256 = fileSha256Hex(fuseBin);
      m_liveFusePushAttempted = true;
      args << QStringLiteral("-s") << serial << QStringLiteral("push")
           << fuseBin << QStringLiteral("/data/local/tmp/shared_folder_fuse");
      emit liveFuseStatusChanged(QStringLiteral("Uploading FUSE helper to Android..."));
    } else {
      static const QRegularExpression kHexOnly(QStringLiteral("^[0-9a-f]{32,128}$"));
      static const QRegularExpression kIpOnly(QStringLiteral("^[0-9.]+$"));
      if (!kHexOnly.match(m_liveFuseToken).hasMatch() ||
          !kIpOnly.match(m_liveFuseGuestHostIp).hasMatch()) {
        m_liveFuseProcess = nullptr;
        process->deleteLater();
        emit liveFuseStatusChanged(QStringLiteral("Live share failed: invalid session config"));
        continueBootAfterInitialLiveFuse();
        return;
      }
      if (!m_liveFuseBinaryPushed && m_liveFuseLocalSha256.isEmpty()) {
        const QString fuseBin = resolveSharedFolderFuseBinary();
        if (fuseBin.isEmpty()) {
          m_liveFuseProcess = nullptr;
          process->deleteLater();
          LOG_QEMU_ERROR("VmManager: Bundled shared_folder_fuse binary is missing.");
          emit liveFuseStatusChanged(QStringLiteral("Live share failed: guest binary missing"));
          continueBootAfterInitialLiveFuse();
          return;
        }
        m_liveFuseLocalSha256 = fileSha256Hex(fuseBin);
      }
      const QString expectedSha = m_liveFuseBinaryPushed ? QString() : m_liveFuseLocalSha256;
      args << QStringLiteral("-s") << serial << QStringLiteral("shell")
           << QStringLiteral("sh");
      const QString script = QStringLiteral(
          "if [ \"$(id -u)\" -ne 0 ]; then echo 'ERR:NOT_ROOT'; exit 0; fi\n"
          "if [ -n '%4' ]; then\n"
          "  CUR_SHA=$(sha256sum /data/local/tmp/shared_folder_fuse 2>/dev/null | awk '{print $1}')\n"
          "  if [ \"$CUR_SHA\" != '%4' ]; then echo 'ERR:NEED_PUSH'; exit 0; fi\n"
          "fi\n"
          "for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do\n"
          "  if [ -d /mnt/user/0/emulated/0/DCIM ] && [ -d /mnt/pass_through/0/emulated/0/DCIM ]; then break; fi\n"
          "  sleep 0.5\n"
          "done\n"
          "if [ ! -d /mnt/user/0/emulated/0/DCIM ] || [ ! -d /mnt/pass_through/0/emulated/0/DCIM ]; then\n"
          "  echo 'ERR:STORAGE_NOT_READY'\n"
          "  exit 0\n"
          "fi\n"
          "chmod 755 /data/local/tmp/shared_folder_fuse\n"
          "if grep -q ' /mnt/hostshared fuse ' /proc/mounts && pidof shared_folder_fuse >/dev/null 2>&1; then\n"
          "  mkdir -p /mnt/user/0/emulated/0/DCIM/Shared /mnt/pass_through/0/emulated/0/DCIM/Shared 2>/dev/null || true\n"
          "  if ! grep -q ' /mnt/user/0/emulated/0/DCIM/Shared fuse ' /proc/mounts; then\n"
          "    mount --bind /mnt/hostshared /mnt/user/0/emulated/0/DCIM/Shared || { echo 'ERR:BIND_USER_FAILED'; exit 0; }\n"
          "  fi\n"
          "  if ! grep -q ' /mnt/pass_through/0/emulated/0/DCIM/Shared fuse ' /proc/mounts; then\n"
          "    mount --bind /mnt/hostshared /mnt/pass_through/0/emulated/0/DCIM/Shared || { echo 'ERR:BIND_PASS_FAILED'; exit 0; }\n"
          "  fi\n"
          "  echo 'OK:REFRESHED'\n"
          "  exit 0\n"
          "fi\n"
          "for p in /mnt/user/0/emulated/0/DCIM/Shared /mnt/pass_through/0/emulated/0/DCIM/Shared /mnt/hostshared; do\n"
          "  for i in 1 2 3 4; do umount -l \"$p\" 2>/dev/null || break; done\n"
          "done\n"
          "OLD=$(pidof shared_folder_fuse || true)\n"
          "if [ -n \"$OLD\" ]; then kill -9 $OLD 2>/dev/null || true; sleep 1; fi\n"
          "mkdir -p /mnt/hostshared /data/media/0/DCIM/Shared /mnt/user/0/emulated/0/DCIM/Shared /mnt/pass_through/0/emulated/0/DCIM/Shared\n"
          "chmod 755 /mnt/hostshared\n"
          "umask 077\n"
          "printf '%s\\n' '%1' > /data/local/tmp/.hs_tok\n"
          "setsid /data/local/tmp/shared_folder_fuse %2 %3 /mnt/hostshared < /data/local/tmp/.hs_tok >/data/local/tmp/shared_folder_fuse.log 2>&1 &\n"
          "for i in 1 2 3 4 5 6 7 8 9 10 11 12; do\n"
          "  if grep -q ' /mnt/hostshared fuse ' /proc/mounts; then break; fi\n"
          "  sleep 0.2\n"
          "done\n"
          "rm -f /data/local/tmp/.hs_tok\n"
          "if ! grep -q ' /mnt/hostshared fuse ' /proc/mounts; then\n"
          "  echo 'ERR:MOUNT_FAILED'\n"
          "  head -n 5 /data/local/tmp/shared_folder_fuse.log 2>/dev/null || true\n"
          "  exit 0\n"
          "fi\n"
          "mount --make-private /mnt/hostshared 2>/dev/null || true\n"
          "mount --bind /mnt/hostshared /mnt/user/0/emulated/0/DCIM/Shared || { echo 'ERR:BIND_USER_FAILED'; exit 0; }\n"
          "mount --bind /mnt/hostshared /mnt/pass_through/0/emulated/0/DCIM/Shared || { echo 'ERR:BIND_PASS_FAILED'; exit 0; }\n"
          "echo 'OK:MOUNTED'\n")
          .arg(m_liveFuseToken, m_liveFuseGuestHostIp)
          .arg(m_liveFusePort)
          .arg(expectedSha);
      stdinPayload = script.toUtf8();
      emit liveFuseStatusChanged(QStringLiteral("Mounting Windows folder at DCIM/Shared..."));
    }

    if (!stdinPayload.isEmpty()) {
      connect(process, &QProcess::started, this, [process, stdinPayload]() {
        process->write(stdinPayload);
        process->closeWriteChannel();
      });
    }
    connect(process,
            qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, process, step, stepGen](int exitCode, QProcess::ExitStatus status) {
              const QString out = QString::fromUtf8(process->readAllStandardOutput());
              const QString err = QString::fromUtf8(process->readAllStandardError());
              if (m_liveFuseProcess == process) m_liveFuseProcess = nullptr;
              process->deleteLater();
              if (stepGen != m_vmGeneration || !m_launcher || !m_launcher->isRunning()) {
                return;
              }
              if (status != QProcess::NormalExit || exitCode != 0) {
                if (step == 0) {
                  m_liveFusePushAttempted = false;
                }
                const QString combined = (err + out).trimmed();
                LOG_QEMU_WARN("VmManager: Live FUSE step {} failed (rc={}): {}",
                              step, exitCode, combined.toStdString());
                emit liveFuseStatusChanged(QStringLiteral("Waiting for ADB to mount DCIM/Shared..."));
                continueBootAfterInitialLiveFuse();
                const bool adbTransportLost =
                    combined.contains(QStringLiteral("offline"), Qt::CaseInsensitive) ||
                    combined.contains(QStringLiteral("not found"), Qt::CaseInsensitive) ||
                    combined.contains(QStringLiteral("closed"), Qt::CaseInsensitive) ||
                    combined.contains(QStringLiteral("refused"), Qt::CaseInsensitive) ||
                    combined.contains(QStringLiteral("cannot connect"), Qt::CaseInsensitive);
                if (adbTransportLost && !m_liveFuseRootInProgress) {
                  m_liveFuseRootInProgress = true;
                  sendEnsureAdbSignal();
                  const QString adbExe = findAdbExecutable();
                  const QString adbSer = guestAdbSerial();
                  if (!adbExe.isEmpty()) {
                    LOG_QEMU_INFO("VmManager: ADB transport dropped ({}) during live FUSE mount; reconnecting {}.",
                                  combined.left(120).toStdString(), adbSer.toStdString());
                    reconnectAdbAsync(adbExe, adbSer, [this, stepGen]() {
                      m_liveFuseRootInProgress = false;
                      if (stepGen == m_vmGeneration && m_launcher &&
                          m_launcher->isRunning() && !m_liveFuseMounted) {
                        runLiveFuseMountStep(1);
                      }
                    });
                    return;
                  }
                  m_liveFuseRootInProgress = false;
                }
                if (m_liveFuseRetryTimer && !m_liveFuseMounted && !m_liveFuseRetryTimer->isActive()) {
                  m_liveFuseRetryTimer->setInterval(15000);
                  m_liveFuseRetryTimer->start();
                }
                return;
              }
              if (step == 0) {
                m_liveFuseBinaryPushed = true;
                runLiveFuseMountStep(1);
                return;
              }
              if (out.contains(QStringLiteral("ERR:NEED_PUSH")) && !m_liveFusePushAttempted) {
                LOG_QEMU_INFO("VmManager: Guest shared_folder_fuse missing or outdated; pushing updated binary.");
                runLiveFuseMountStep(0);
                return;
              }
              if (out.contains(QStringLiteral("OK:MOUNTED")) ||
                  out.contains(QStringLiteral("OK:REFRESHED"))) {
                m_liveFuseMounted = true;
                m_liveFuseBinaryPushed = true;
                m_guestAdbRootDone = true;
                m_liveFuseRootAttempts = 0;
                if (m_liveFuseRetryTimer) m_liveFuseRetryTimer->stop();
                const bool refreshed = out.contains(QStringLiteral("OK:REFRESHED"));
                LOG_QEMU_INFO("VmManager: Live Windows folder {} at DCIM/Shared.",
                              refreshed ? "refreshed" : "mounted");
                emit liveFuseStatusChanged(
                    refreshed ? QStringLiteral("Mounted at DCIM/Shared (checking changes...)")
                              : QStringLiteral("Mounted live (read/write) at DCIM/Shared"));
                startLiveFuseHostWatcher();
                scheduleTargetedMediaScan(refreshed);
                continueBootAfterInitialLiveFuse();
                return;
              }
              LOG_QEMU_WARN("VmManager: Live FUSE mount returned: {}",
                            (out + err).trimmed().toStdString());
              if (out.contains(QStringLiteral("ERR:STORAGE_NOT_READY"))) {
                emit liveFuseStatusChanged(QStringLiteral("Waiting for Android storage to mount..."));
                if (m_liveFuseRetryTimer) m_liveFuseRetryTimer->setInterval(2500);
              } else if (out.contains(QStringLiteral("ERR:NOT_ROOT"))) {
                m_guestAdbRootDone = false;
                continueBootAfterInitialLiveFuse();
                attemptAdbRootForLiveFuse();
                return;
              } else {
                emit liveFuseStatusChanged(QStringLiteral("Mount failed (will retry): %1")
                                               .arg(out.trimmed().left(80)));
                if (m_liveFuseRetryTimer) m_liveFuseRetryTimer->setInterval(15000);
              }
              continueBootAfterInitialLiveFuse();
              if (m_liveFuseRetryTimer && !m_liveFuseMounted && !m_liveFuseRetryTimer->isActive()) {
                m_liveFuseRetryTimer->start();
              }
            });
    connect(process, &QProcess::errorOccurred, this,
            [this, process, stepGen](QProcess::ProcessError error) {
              if (error != QProcess::FailedToStart || m_liveFuseProcess != process) return;
              m_liveFuseProcess = nullptr;
              process->deleteLater();
              if (stepGen == m_vmGeneration) {
                emit liveFuseStatusChanged(QStringLiteral("Live share failed: could not start adb"));
                continueBootAfterInitialLiveFuse();
              }
            });
    QTimer::singleShot(step == 1 ? 60000 : 25000, process, [process]() {
      if (process->state() != QProcess::NotRunning) process->kill();
    });
    process->start(adb, args);
  }

  void VmManager::attemptAdbRootForLiveFuse() {
    if (!m_launcher || !m_launcher->isRunning() || m_liveFuseRootInProgress) {
      return;
    }
    constexpr int kMaxRootAttempts = 6;
    if (m_liveFuseRootAttempts >= kMaxRootAttempts) {
      emit liveFuseStatusChanged(QStringLiteral("Live share waiting: root ADB required (run 'adb root' and click Mount / Refresh)"));
      return;
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_lastLiveFuseRootAttemptMs > 0 && (nowMs - m_lastLiveFuseRootAttemptMs) < 12000) {
      emit liveFuseStatusChanged(QStringLiteral("Waiting for root ADB..."));
      if (m_liveFuseRetryTimer && !m_liveFuseMounted && !m_liveFuseRetryTimer->isActive()) {
        m_liveFuseRetryTimer->start();
      }
      return;
    }
    const QString adb = findAdbExecutable();
    if (adb.isEmpty()) {
      emit liveFuseStatusChanged(QStringLiteral("Live share waiting: adb.exe not found"));
      return;
    }
    m_liveFuseRootInProgress = true;
    ++m_liveFuseRootAttempts;
    m_lastLiveFuseRootAttemptMs = nowMs;
    const QString serial = guestAdbSerial();
    const uint64_t stepGen = m_vmGeneration;
    emit liveFuseStatusChanged(
        QStringLiteral("Enabling root ADB for DCIM/Shared (attempt %1/%2)...")
            .arg(m_liveFuseRootAttempts)
            .arg(kMaxRootAttempts));

    auto* rootProc = new QProcess(this);
    rootProc->setProcessChannelMode(QProcess::MergedChannels);
    connect(rootProc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, rootProc, adb, serial, stepGen](int exitCode, QProcess::ExitStatus status) {
              const QString out = QString::fromLocal8Bit(rootProc->readAll());
              rootProc->deleteLater();
              if (stepGen != m_vmGeneration || !m_launcher || !m_launcher->isRunning()) {
                m_liveFuseRootInProgress = false;
                return;
              }
              const QString lower = out.toLower();
              if (status != QProcess::NormalExit || exitCode != 0) {
                LOG_QEMU_WARN("VmManager: adb root for live FUSE failed (rc={}): {}",
                              exitCode, out.trimmed().toStdString());
                m_liveFuseRootInProgress = false;
                emit liveFuseStatusChanged(QStringLiteral("Waiting for root ADB..."));
                if (m_liveFuseRetryTimer && !m_liveFuseMounted && !m_liveFuseRetryTimer->isActive()) {
                  m_liveFuseRetryTimer->start();
                }
                return;
              }
              if (lower.contains(QStringLiteral("cannot run as root"))) {
                LOG_QEMU_WARN("VmManager: adbd refused root during live FUSE mount: {}",
                              out.trimmed().toStdString());
                m_liveFuseRootInProgress = false;
                if (m_liveFuseRetryTimer) m_liveFuseRetryTimer->stop();
                emit liveFuseStatusChanged(QStringLiteral("Live share blocked: adbd cannot run as root"));
                return;
              }
              if (lower.contains(QStringLiteral("already running as root"))) {
                m_guestAdbRootDone = true;
                m_liveFuseRootInProgress = false;
                runLiveFuseMountStep(m_liveFuseBinaryPushed ? 1 : 0);
                return;
              }
              // Wait for adbd to restart as root, then disconnect/connect and retry mount.
              QTimer::singleShot(2500, this, [this, adb, serial, stepGen]() {
                if (stepGen != m_vmGeneration || !m_launcher || !m_launcher->isRunning()) {
                  m_liveFuseRootInProgress = false;
                  return;
                }
                auto* discProc = new QProcess(this);
                connect(discProc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                        this, [this, discProc, adb, serial, stepGen](int, QProcess::ExitStatus) {
                          discProc->deleteLater();
                          if (stepGen != m_vmGeneration || !m_launcher || !m_launcher->isRunning()) {
                            m_liveFuseRootInProgress = false;
                            return;
                          }
                          auto* connProc = new QProcess(this);
                          connect(connProc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                                  this, [this, connProc, stepGen](int, QProcess::ExitStatus) {
                                    connProc->deleteLater();
                                    m_liveFuseRootInProgress = false;
                                    if (stepGen == m_vmGeneration && m_launcher && m_launcher->isRunning()) {
                                      runLiveFuseMountStep(m_liveFuseBinaryPushed ? 1 : 0);
                                    }
                                  });
                          connProc->start(adb, QStringList() << QStringLiteral("connect") << serial);
                        });
                discProc->start(adb, QStringList() << QStringLiteral("disconnect") << serial);
              });
            });
    QTimer::singleShot(10000, rootProc, [rootProc]() {
      if (rootProc->state() != QProcess::NotRunning) rootProc->kill();
    });
    rootProc->start(adb, QStringList() << QStringLiteral("-s") << serial << QStringLiteral("root"));
  }

  void VmManager::startLiveFuseHostWatcher() {
    if (m_sharedFolderPath.trimmed().isEmpty() || !QFileInfo(m_sharedFolderPath).isDir()) {
      return;
    }
    if (!m_liveFuseWatcher) {
      m_liveFuseWatcher = new QFileSystemWatcher(this);
      connect(m_liveFuseWatcher, &QFileSystemWatcher::directoryChanged,
              this, [this](const QString&) {
                if (m_liveFuseMounted && m_liveFuseSharingEnabled) {
                  refreshLiveFuseWatcherPaths();
                  scheduleTargetedMediaScan(false);
                }
              });
      connect(m_liveFuseWatcher, &QFileSystemWatcher::fileChanged,
              this, [this](const QString&) {
                if (m_liveFuseMounted && m_liveFuseSharingEnabled) {
                  scheduleTargetedMediaScan(false);
                }
              });
    }
    refreshLiveFuseWatcherPaths();
  }

  void VmManager::refreshLiveFuseWatcherPaths() {
    if (!m_liveFuseWatcher) return;
    const QString root = QDir::cleanPath(m_sharedFolderPath.trimmed());
    if (root.isEmpty() || !QFileInfo(root).isDir()) return;
    const QStringList existing = m_liveFuseWatcher->directories();
    QSet<QString> desired;
    desired.insert(root);
    constexpr int kMaxWatchedDirs = 128;
    QDirIterator it(root, QDir::Dirs | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext() && desired.size() < kMaxWatchedDirs) {
      const QString sub = QDir::cleanPath(it.next());
      if (!QFileInfo(sub).isSymLink()) {
        desired.insert(sub);
      }
    }
    QStringList toRemove;
    for (const QString& d : existing) {
      if (!desired.contains(d)) toRemove.append(d);
    }
    if (!toRemove.isEmpty()) m_liveFuseWatcher->removePaths(toRemove);
    QStringList toAdd;
    for (const QString& d : desired) {
      if (!existing.contains(d)) toAdd.append(d);
    }
    if (!toAdd.isEmpty()) m_liveFuseWatcher->addPaths(toAdd);
  }

  void VmManager::stopLiveFuseHostWatcher() {
    if (m_liveFuseWatcher) {
      const QStringList dirs = m_liveFuseWatcher->directories();
      if (!dirs.isEmpty()) m_liveFuseWatcher->removePaths(dirs);
      const QStringList files = m_liveFuseWatcher->files();
      if (!files.isEmpty()) m_liveFuseWatcher->removePaths(files);
    }
  }

  void VmManager::scheduleTargetedMediaScan(bool announceIfClean) {
    if (!m_liveFuseMounted || !m_liveFuseSharingEnabled) return;
    m_liveFuseScanAnnounceClean = m_liveFuseScanAnnounceClean || announceIfClean;
    if (m_liveFuseScanTimer) {
      m_liveFuseScanTimer->start();
    }
  }

  void VmManager::runTargetedMediaScan(bool announceIfClean) {
    if (!m_liveFuseMounted || !m_liveFuseSharingEnabled ||
        !m_launcher || !m_launcher->isRunning() || m_liveFuseScanProcess) {
      if (m_liveFuseScanProcess && m_liveFuseScanTimer) {
        m_liveFuseScanAnnounceClean = m_liveFuseScanAnnounceClean || announceIfClean;
        m_liveFuseScanTimer->start();
      }
      return;
    }
    const QString root = QDir::cleanPath(m_sharedFolderPath.trimmed());
    if (root.isEmpty() || !QFileInfo(root).isDir()) return;
    const QString adb = findAdbExecutable();
    if (adb.isEmpty()) return;

    QHash<QString, HostMediaEntry> current;
    QDir rootDir(root);
    QDirIterator it(root, QDir::Files | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
      const QString filePath = it.next();
      const QFileInfo fi(filePath);
      if (fi.isSymLink()) continue;
      const QString rel = QDir::fromNativeSeparators(rootDir.relativeFilePath(filePath));
      if (rel.isEmpty() || rel.contains(QLatin1Char('\n')) || rel.contains(QLatin1Char('\r'))) {
        continue;
      }
      HostMediaEntry entry;
      entry.size = fi.size();
      entry.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
      current.insert(rel, entry);
    }

    QStringList toScan;
    bool fullScan = !m_hasHostMediaSnapshot;
    if (!fullScan) {
      for (auto cit = current.constBegin(); cit != current.constEnd(); ++cit) {
        auto oldIt = m_scannedHostMediaSnapshot.constFind(cit.key());
        if (oldIt == m_scannedHostMediaSnapshot.constEnd() ||
            oldIt.value().size != cit.value().size ||
            oldIt.value().mtimeMs != cit.value().mtimeMs) {
          toScan.append(cit.key());
        }
      }
      for (auto oit = m_scannedHostMediaSnapshot.constBegin();
           oit != m_scannedHostMediaSnapshot.constEnd(); ++oit) {
        if (!current.contains(oit.key())) {
          toScan.append(oit.key());
        }
      }
      if (toScan.size() > 100) {
        fullScan = true;
      }
    }

    const bool needDbSanityCheck =
        m_liveFuseSnapshotLoadedFromDisk && !m_liveFuseSnapshotVerifiedThisBoot &&
        !current.isEmpty();

    if (!fullScan && toScan.isEmpty() && !needDbSanityCheck) {
      if (announceIfClean) {
        emit liveFuseStatusChanged(QStringLiteral("Mounted at DCIM/Shared (up to date)"));
      }
      return;
    }

    QString script;
    const QString dbCheckSnippet = QStringLiteral(
        "Q_OUT=$(content query --uri content://media/external/file --projection _id --where \"_data LIKE '/storage/emulated/0/DCIM/Shared/%' AND media_type IN (1,3)\" 2>&1)\n"
        "DB_RC=$?\n"
        "if [ $DB_RC -ne 0 ] || printf '%s' \"$Q_OUT\" | grep -qiE 'could not find provider|exception|permission denial|error while'; then\n"
        "  echo \"ERR:DB_CHECK_FAILED:$DB_RC\"\n"
        "  exit 0\n"
        "fi\n"
        "CNT=$(printf '%s\\n' \"$Q_OUT\" | grep -c '^Row:')\n");
    const QString fullScanSnippet = QStringLiteral(
        "SCAN_OUT=$(content call --uri content://media --method scan_file --arg /storage/emulated/0/DCIM/Shared 2>&1)\n"
        "SCAN_RC=$?\n"
        "if [ $SCAN_RC -ne 0 ] || printf '%s' \"$SCAN_OUT\" | grep -qiE 'could not find provider|exception|permission denial|error while calling'; then\n"
        "  echo \"ERR:SCAN_FAILED:$SCAN_RC:$SCAN_OUT\"\n"
        "  exit 0\n"
        "fi\n"
        "echo 'OK:FULL_SCAN'\n");
    if (fullScan) {
      script = fullScanSnippet;
    } else if (toScan.isEmpty() && needDbSanityCheck) {
      script = dbCheckSnippet + QStringLiteral(
          "if [ \"$CNT\" -eq 0 ]; then\n") +
          fullScanSnippet + QStringLiteral(
          "else\n"
          "  echo 'OK:VERIFIED'\n"
          "fi\n");
    } else {
      if (needDbSanityCheck) {
        script = dbCheckSnippet + QStringLiteral(
            "if [ \"$CNT\" -eq 0 ]; then\n") +
            fullScanSnippet + QStringLiteral(
            "  exit 0\n"
            "fi\n");
      }
      for (const QString& rel : toScan) {
        const QString guestPath = QStringLiteral("/storage/emulated/0/DCIM/Shared/") + rel;
        script += QStringLiteral("content call --uri content://media --method scan_file --arg ") +
                  posixSingleQuote(guestPath) + QStringLiteral(" >/dev/null 2>&1 || true\n");
      }
      script += QStringLiteral("echo 'OK:DELTA_SCAN'\n");
    }

    auto* scanProc = new QProcess(this);
    m_liveFuseScanProcess = scanProc;
    const uint64_t stepGen = m_vmGeneration;
    const int deltaCount = fullScan ? -1 : toScan.size();
    const QByteArray payload = script.toUtf8();
    connect(scanProc, &QProcess::started, this, [scanProc, payload]() {
      scanProc->write(payload);
      scanProc->closeWriteChannel();
    });
    connect(scanProc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, scanProc, current, deltaCount, stepGen](int exitCode, QProcess::ExitStatus status) {
              const QString out = QString::fromUtf8(scanProc->readAllStandardOutput());
              const QString err = QString::fromUtf8(scanProc->readAllStandardError());
              if (m_liveFuseScanProcess == scanProc) m_liveFuseScanProcess = nullptr;
              scanProc->deleteLater();
              if (stepGen != m_vmGeneration || !m_launcher || !m_launcher->isRunning()) {
                return;
              }
              const bool scanOk = (status == QProcess::NormalExit && exitCode == 0) &&
                                  (out.contains(QStringLiteral("OK:VERIFIED")) ||
                                   out.contains(QStringLiteral("OK:FULL_SCAN")) ||
                                   out.contains(QStringLiteral("OK:DELTA_SCAN")));
              if (scanOk) {
                m_scannedHostMediaSnapshot = current;
                m_hasHostMediaSnapshot = true;
                m_liveFuseSnapshotVerifiedThisBoot = true;
                if (out.contains(QStringLiteral("OK:VERIFIED"))) {
                  LOG_QEMU_INFO("VmManager: Live FUSE snapshot unchanged ({} files); skipped full MediaStore scan.",
                                current.size());
                  emit liveFuseStatusChanged(
                      QStringLiteral("Mounted live (up to date, %1 files)").arg(current.size()));
                } else if (deltaCount < 0 || out.contains(QStringLiteral("OK:FULL_SCAN"))) {
                  saveHostMediaSnapshot();
                  LOG_QEMU_INFO("VmManager: Triggered initial/bulk MediaStore scan ({} files tracked).",
                                current.size());
                  emit liveFuseStatusChanged(
                      QStringLiteral("Mounted live (read/write) at DCIM/Shared (%1 files)")
                          .arg(current.size()));
                } else {
                  saveHostMediaSnapshot();
                  LOG_QEMU_INFO("VmManager: Targeted MediaStore scan completed for {} changed file(s).",
                                deltaCount);
                  emit liveFuseStatusChanged(
                      QStringLiteral("Mounted at DCIM/Shared (scanned %1 changed file%2)")
                          .arg(deltaCount)
                          .arg(deltaCount == 1 ? "" : "s"));
                }
                preseedPhotosMediaStoreHashes(stepGen);
              } else if (scanProc->property("scanTimedOut").toBool()) {
                LOG_QEMU_WARN("VmManager: MediaStore {} scan timed out after {} s (Android may still finish scanning in the background).",
                              deltaCount < 0 ? "full" : "delta/verify",
                              scanProc->property("scanTimeoutSecs").toInt());
              } else {
                LOG_QEMU_WARN("VmManager: MediaStore scan {} failed (rc={}, status={}): {}",
                              deltaCount < 0 ? "full" : "delta/verify",
                              exitCode,
                              status == QProcess::NormalExit ? "normal" : "crash",
                              (err + out).trimmed().toStdString());
              }
            });
    const int scanTimeoutMs = (fullScan || needDbSanityCheck) ? 1800000 : 30000;
    scanProc->setProperty("scanTimeoutSecs", scanTimeoutMs / 1000);
    QTimer::singleShot(scanTimeoutMs, scanProc, [scanProc]() {
      if (scanProc->state() != QProcess::NotRunning) {
        scanProc->setProperty("scanTimedOut", true);
        scanProc->kill();
      }
    });
    scanProc->start(adb, QStringList() << QStringLiteral("-s") << guestAdbSerial()
                                       << QStringLiteral("shell") << QStringLiteral("sh"));
  }

  void VmManager::maybeAutoLaunchPhotos(uint64_t bootGen, int delayMs) {
    if (!m_autoLaunchPhotosEnabled || m_autoLaunchPhotosDone ||
        m_autoLaunchPhotosInFlight) {
      return;
    }
    constexpr int kMaxAutoLaunchAttempts = 4;
    if (m_autoLaunchPhotosAttempts >= kMaxAutoLaunchAttempts) {
      m_autoLaunchPhotosDone = true;
      return;
    }
    m_autoLaunchPhotosInFlight = true;
    ++m_autoLaunchPhotosAttempts;
    const int attempt = m_autoLaunchPhotosAttempts;
    QTimer::singleShot(qMax(0, delayMs), this, [this, bootGen, attempt]() {
      if (bootGen != m_vmGeneration || !m_autoLaunchPhotosEnabled ||
          !m_launcher || !m_launcher->isRunning()) {
        m_autoLaunchPhotosInFlight = false;
        return;
      }
      const QString adb = findAdbExecutable();
      if (adb.isEmpty()) {
        m_autoLaunchPhotosInFlight = false;
        return;
      }
      auto* proc = new QProcess(this);
      const QByteArray script = QByteArrayLiteral(
          "comp=\"$(cmd package resolve-activity --brief com.google.android.apps.photos 2>/dev/null | tail -n 1 | tr -d '\\r')\"\n"
          "case \"$comp\" in\n"
          "  com.google.android.apps.photos/*)\n"
          "    am start -n \"$comp\" >/dev/null 2>&1 && echo \"OK:$comp\" || echo 'ERR:START'\n"
          "    ;;\n"
          "  *)\n"
          "    monkey -p com.google.android.apps.photos -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1 && echo 'OK:monkey' || echo 'ERR:NOT_FOUND'\n"
          "    ;;\n"
          "esac\n");
      connect(proc, &QProcess::started, this, [proc, script]() {
        proc->write(script);
        proc->closeWriteChannel();
      });
      connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
              this, [this, proc, bootGen, attempt](int exitCode, QProcess::ExitStatus status) {
                const QString out = QString::fromUtf8(proc->readAllStandardOutput()).trimmed();
                proc->deleteLater();
                if (bootGen != m_vmGeneration) {
                  return;
                }
                m_autoLaunchPhotosInFlight = false;
                if (status == QProcess::NormalExit && exitCode == 0 && out.startsWith(QStringLiteral("OK:"))) {
                  m_autoLaunchPhotosDone = true;
                  LOG_QEMU_INFO("VmManager: Auto-launched Google Photos ({}, attempt {}).",
                                out.toStdString(), attempt);
                  return;
                }
                constexpr int kMaxAutoLaunchAttempts = 4;
                if (attempt < kMaxAutoLaunchAttempts) {
                  LOG_QEMU_WARN("VmManager: Auto-launch Google Photos attempt {}/{} failed (rc={}): {}; retrying in 5 s.",
                                attempt, kMaxAutoLaunchAttempts, exitCode, out.toStdString());
                  maybeAutoLaunchPhotos(bootGen, 5000);
                } else {
                  m_autoLaunchPhotosDone = true;
                  LOG_QEMU_WARN("VmManager: Auto-launch Google Photos failed after {} attempts (rc={}): {}",
                                kMaxAutoLaunchAttempts, exitCode, out.toStdString());
                }
              });
      QTimer::singleShot(45000, proc, [proc]() {
        if (proc->state() != QProcess::NotRunning) proc->kill();
      });
      proc->start(adb, QStringList() << QStringLiteral("-s") << guestAdbSerial()
                                     << QStringLiteral("shell") << QStringLiteral("sh"));
    });
  }

  void VmManager::confirmSharedD3DZeroCopy(bool active) {
    if (m_sharedDisplayReceiver) {
      m_sharedDisplayReceiver->setConsumerZeroCopyActive(active);
    }
    if (active) {
      m_displayBackend.store(DisplayBackendState::Drm);
      if (m_vncReceiver) {
        QMetaObject::invokeMethod(m_vncReceiver, "setPaused",
                                  Qt::QueuedConnection, Q_ARG(bool, true));
      }
    } else if (!m_lowResourceTrayMode) {
      if (m_displayBackend.load() != DisplayBackendState::Drm) {
        if (m_vncReceiver) {
          QMetaObject::invokeMethod(m_vncReceiver, "setPaused",
                                    Qt::QueuedConnection, Q_ARG(bool, false));
        }
      }
    }
  }

  void VmManager::setLowResourceTrayMode(bool active) {
    if (m_lowResourceTrayMode == active) {
      return;
    }
    m_lowResourceTrayMode = active;
    ++m_trayModeGeneration;
    if (m_vncReceiver) {
      const bool pauseVnc = active || (m_displayBackend.load() == DisplayBackendState::Drm);
      QMetaObject::invokeMethod(m_vncReceiver, "setPaused",
                                Qt::QueuedConnection, Q_ARG(bool, pauseVnc));
    }
    if (m_launcher && m_launcher->isRunning()) {
      applyHostQemuLowResourceMode(m_launcher->processId(), active);
      applyHostGuiSplitDisplayCore(!active && core::ConfigManager::getSplitDisplayCore());
    }
    if (active) {
      if (m_guestClockSynced && !m_guestDisplayOff) {
        applyGuestScreenPowerState(true);
      }
      if (m_guestClockSynced) {
        applyGuestCpusetAllocation(true);
      }
    } else {
      if (m_guestDisplayOff || m_displayPowerAttempted || m_trayPowerProcess) {
        applyGuestScreenPowerState(false);
      }
      if (m_guestClockSynced) {
        applyGuestCpusetAllocation(false);
      }
    }
  }

  void VmManager::applyGuestCpusetAllocation(bool trayMode) {
    if (!m_launcher || !m_launcher->isRunning()) {
      return;
    }
    const QString adb = findAdbExecutable();
    if (adb.isEmpty()) {
      return;
    }
    const int cores = std::clamp(m_activeCpuCores, 4, 8);
    QString topApp, bg, media;
    if (trayMode) {
      if (cores <= 4) {
        topApp = QStringLiteral("0"); bg = QStringLiteral("1-2"); media = QStringLiteral("3");
      } else if (cores <= 6) {
        topApp = QStringLiteral("0"); bg = QStringLiteral("1-4"); media = QStringLiteral("5");
      } else if (cores == 7) {
        topApp = QStringLiteral("0"); bg = QStringLiteral("1-5"); media = QStringLiteral("6");
      } else {
        topApp = QStringLiteral("0"); bg = QStringLiteral("1-5"); media = QStringLiteral("6-7");
      }
    } else {
      if (cores <= 4) {
        topApp = QStringLiteral("0-1"); bg = QStringLiteral("2"); media = QStringLiteral("3");
      } else if (cores <= 6) {
        topApp = QStringLiteral("0-2"); bg = QStringLiteral("3-4"); media = QStringLiteral("5");
      } else if (cores == 7) {
        topApp = QStringLiteral("0-3"); bg = QStringLiteral("4-5"); media = QStringLiteral("6");
      } else {
        topApp = QStringLiteral("0-3"); bg = QStringLiteral("4-5"); media = QStringLiteral("6-7");
      }
    }
    const QString cmd = QStringLiteral(
        "mkdir -p /dev/cpuset/media; "
        "echo %1 > /dev/cpuset/top-app/cpus; "
        "echo %1 > /dev/cpuset/foreground/cpus; "
        "echo %2 > /dev/cpuset/background/cpus; "
        "echo %3 > /dev/cpuset/media/cpus; "
        "echo 0 > /dev/cpuset/media/mems 2>/dev/null || true; "
        "echo %3 > /dev/cpuset/system-background/cpus; "
        "for p in $(pidof com.google.android.apps.photos:mediametadataservice com.android.providers.media.module 2>/dev/null); do "
        "echo $p > /dev/cpuset/media/tasks 2>/dev/null || true; done")
        .arg(topApp, bg, media);

    auto* proc = new QProcess(this);
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            proc, &QObject::deleteLater);
    proc->start(adb, {QStringLiteral("-s"), guestAdbSerial(), QStringLiteral("shell"), cmd});
    LOG_QEMU_INFO("VmManager: Applied dynamic cpuset ({} cores, tray={}): top-app={}, bg={}, media={}",
                  cores, trayMode ? "on" : "off",
                  topApp.toStdString(), bg.toStdString(), media.toStdString());
  }

  void VmManager::scheduleDynamicBalloonUpdate(bool shrink, uint64_t trayGen, uint64_t vmGen) {
    if (!m_activeBalloonEnabled || !m_activeQmpEnabled || m_activeQmpPort == 0 ||
        m_activeMemoryMb < 1536) {
      return;
    }
    const quint16 qmpPort = m_activeQmpPort;
    const int configuredMb = m_activeMemoryMb;
    const QString adb = shrink ? findAdbExecutable() : QString();
    const QString serial = guestAdbSerial();
    const qint64 qemuPid = m_launcher ? m_launcher->processId() : 0;

    std::thread([this, shrink, trayGen, vmGen, qmpPort, configuredMb, adb, serial, qemuPid]() {
      auto isStale = [this, trayGen, vmGen]() {
        return !m_isRunning ||
               m_trayModeGeneration.load() != trayGen ||
               m_vmGeneration != vmGen;
      };

      int targetMb = configuredMb;
      if (shrink) {
        if (adb.isEmpty() || isStale()) {
          return;
        }
        QProcess memProc;
        memProc.start(adb, QStringList() << QStringLiteral("-s") << serial
                                         << QStringLiteral("shell")
                                         << QStringLiteral("cat /proc/meminfo"));
        if (!memProc.waitForStarted(3000) || !memProc.waitForFinished(5000)) {
          memProc.kill();
          memProc.waitForFinished(1000);
          LOG_QEMU_DEBUG("VmManager: Dynamic balloon skipped (could not read /proc/meminfo).");
          return;
        }
        const QString memOut = QString::fromUtf8(memProc.readAllStandardOutput());
        qint64 memTotalKb = -1;
        qint64 memAvailKb = -1;
        const QStringList lines = memOut.split(QRegularExpression(QStringLiteral("\\r?\\n")), Qt::SkipEmptyParts);
        for (const QString& line : lines) {
          const QStringList parts = line.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
          if (parts.size() >= 2) {
            if (parts[0] == QLatin1String("MemTotal:")) memTotalKb = parts[1].toLongLong();
            else if (parts[0] == QLatin1String("MemAvailable:")) memAvailKb = parts[1].toLongLong();
          }
        }
        if (memTotalKb <= 0 || memAvailKb < 0 || memAvailKb > memTotalKb) {
          LOG_QEMU_DEBUG("VmManager: Dynamic balloon skipped (invalid /proc/meminfo values).");
          return;
        }
        const int usedMb = static_cast<int>((memTotalKb - memAvailKb) / 1024);
        constexpr int kHeadroomMb = 384;
        constexpr int kSafeFloorMb = 1280;
        targetMb = qBound(kSafeFloorMb, usedMb + kHeadroomMb, configuredMb);
        if (configuredMb - targetMb < 128) {
          LOG_QEMU_INFO("VmManager: Dynamic balloon skipped (used={} MB, target={} MB, max={} MB).",
                        usedMb, targetMb, configuredMb);
          return;
        }
        LOG_QEMU_INFO("VmManager: Dynamic balloon shrinking guest RAM (used={} MB -> target={} MB / {} MB).",
                      usedMb, targetMb, configuredMb);
      } else {
        LOG_QEMU_INFO("VmManager: Dynamic balloon restoring guest RAM to {} MB.", configuredMb);
      }

      if (isStale()) {
        return;
      }

      const uint64_t targetBytes = static_cast<uint64_t>(targetMb) * 1024ULL * 1024ULL;
      emulator::runtime::QmpSession qmp;
      if (!qmp.Connect("127.0.0.1", qmpPort, 2000)) {
        LOG_QEMU_WARN("VmManager: Dynamic balloon could not connect to QMP on port {}.", qmpPort);
        return;
      }
      const std::string args = "{\"value\": " + std::to_string(targetBytes) + "}";
      const std::string resp = qmp.ExecuteCommand("balloon", args, 3000);
      qmp.Disconnect();
      if (resp.find("\"error\"") != std::string::npos) {
        LOG_QEMU_WARN("VmManager: QMP balloon ({} MB) returned error: {}", targetMb, resp);
        return;
      }
      LOG_QEMU_INFO("VmManager: QMP balloon set to {} MB.", targetMb);

      if (shrink && qemuPid > 0) {
        // Give the guest balloon driver a moment to inflate and discard pages before trimming.
        for (int i = 0; i < 6; ++i) {
          std::this_thread::sleep_for(std::chrono::milliseconds(500));
          if (isStale()) return;
        }
#ifdef Q_OS_WIN
        HANDLE proc = OpenProcess(PROCESS_SET_QUOTA, FALSE, static_cast<DWORD>(qemuPid));
        if (proc) {
          SetProcessWorkingSetSize(proc, static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
          CloseHandle(proc);
        }
#endif
      }
    }).detach();
  }

  void VmManager::applyGuestScreenPowerState(bool sleep) {
    if (m_trayPowerProcess) {
      if (m_trayPowerProcess->state() != QProcess::NotRunning) {
        m_trayPowerProcess->kill();
      }
      m_trayPowerProcess = nullptr;
    }
    if (!m_launcher || !m_launcher->isRunning()) {
      return;
    }
    const QString adb = findAdbExecutable();
    if (adb.isEmpty()) {
      return;
    }
    const uint64_t bootGen = m_vmGeneration;
    const uint64_t trayGen = m_trayModeGeneration.load();

    if (sleep && !m_displayPowerJarPushed) {
      const QString jarPath = resolveDisplayPowerJar();
      if (jarPath.isEmpty()) {
        LOG_QEMU_WARN("VmManager: Bundled display_power.jar is missing; skipping tray display off.");
        return;
      }
      auto* pushProc = new QProcess(this);
      m_trayPowerProcess = pushProc;
      pushProc->setProcessChannelMode(QProcess::MergedChannels);
      connect(pushProc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
              this, [this, pushProc, bootGen, trayGen](int exitCode, QProcess::ExitStatus status) {
                const QString out = QString::fromUtf8(pushProc->readAll()).trimmed();
                if (m_trayPowerProcess == pushProc) {
                  m_trayPowerProcess = nullptr;
                }
                pushProc->deleteLater();
                if (bootGen != m_vmGeneration || m_trayModeGeneration.load() != trayGen ||
                    !m_lowResourceTrayMode) {
                  return;
                }
                if (status == QProcess::NormalExit && exitCode == 0) {
                  m_displayPowerJarPushed = true;
                  applyGuestScreenPowerState(true);
                } else {
                  LOG_QEMU_WARN("VmManager: Failed to push display_power.jar (rc={}): {}",
                                exitCode, out.toStdString());
                }
              });
      QTimer::singleShot(15000, pushProc, [pushProc]() {
        if (pushProc->state() != QProcess::NotRunning) pushProc->kill();
      });
      pushProc->start(adb, QStringList() << QStringLiteral("-s") << guestAdbSerial()
                                         << QStringLiteral("push") << jarPath
                                         << QStringLiteral("/data/local/tmp/display_power.jar"));
      return;
    }

    if (!sleep && !m_displayPowerJarPushed) {
      m_guestDisplayOff = false;
      m_displayPowerAttempted = false;
      return;
    }

    if (sleep) {
      // Mark before spawning adb so a timeout/kill still triggers DisplayPower 2 on restore.
      m_displayPowerAttempted = true;
    }

    auto* proc = new QProcess(this);
    m_trayPowerProcess = proc;
    proc->setProcessChannelMode(QProcess::MergedChannels);
    const QString cmd = sleep
        ? QStringLiteral(
              "dumpsys deviceidle whitelist +com.google.android.apps.photos >/dev/null 2>&1 || true; "
              "logcat -G 64K >/dev/null 2>&1 || true; "
              "echo emu_keepalive > /sys/power/wake_lock 2>/dev/null || true; "
              "settings put global stay_on_while_plugged_in 0 >/dev/null 2>&1 || true; "
              "settings put system screen_off_timeout 15000 >/dev/null 2>&1 || true; "
              "input keyevent 223 >/dev/null 2>&1 || true; "
              "for p in $(pidof com.android.providers.media.module 2>/dev/null); do "
              "ni=$(awk '{print $19}' /proc/$p/stat 2>/dev/null || echo 0); "
              "[ \"$ni\" -ge 0 ] 2>/dev/null && renice -n -5 $p >/dev/null 2>&1 || true; done; "
              "CLASSPATH=/data/local/tmp/display_power.jar app_process / DisplayPower 0")
        : QStringLiteral(
              "settings put system screen_off_timeout 2147483647 >/dev/null 2>&1 || true; "
              "settings put global stay_on_while_plugged_in 7 >/dev/null 2>&1 || true; "
              "input keyevent 224 >/dev/null 2>&1 || true; "
              "CLASSPATH=/data/local/tmp/display_power.jar app_process / DisplayPower 2");
    connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, proc, sleep, bootGen, trayGen](int exitCode, QProcess::ExitStatus status) {
              const QString out = QString::fromUtf8(proc->readAll()).trimmed();
              if (m_trayPowerProcess == proc) {
                m_trayPowerProcess = nullptr;
              }
              proc->deleteLater();
              if (bootGen != m_vmGeneration) {
                return;
              }
              if (status == QProcess::NormalExit && exitCode == 0 &&
                  out.contains(QLatin1String("SET_POWER_MODE_OK"))) {
                m_guestDisplayOff = sleep;
                if (!sleep) {
                  m_displayPowerAttempted = false;
                }
                LOG_QEMU_INFO("VmManager: Guest display power mode -> {} (SurfaceControl).",
                              sleep ? "Off" : "On");
                // If tray state flipped while this call was in flight, reconcile now.
                if (m_trayModeGeneration.load() != trayGen && m_lowResourceTrayMode != sleep) {
                  applyGuestScreenPowerState(m_lowResourceTrayMode);
                }
              } else {
                LOG_QEMU_WARN("VmManager: DisplayPower {} failed (rc={}): {}",
                              sleep ? 0 : 2, exitCode, out.toStdString());
                if (!sleep && !m_lowResourceTrayMode &&
                    m_displayPowerAttempted && m_launcher &&
                    m_launcher->isRunning()) {
                  QTimer::singleShot(3000, this, [this, bootGen, trayGen]() {
                    if (bootGen == m_vmGeneration &&
                        m_trayModeGeneration.load() == trayGen &&
                        !m_lowResourceTrayMode && m_displayPowerAttempted) {
                      const QString adbExe = findAdbExecutable();
                      if (!adbExe.isEmpty()) {
                        QProcess::startDetached(
                            adbExe, QStringList() << QStringLiteral("connect")
                                                  << guestAdbSerial());
                      }
                      applyGuestScreenPowerState(false);
                    }
                  });
                }
              }
            });
    QTimer::singleShot(90000, proc, [proc]() {
      if (proc->state() != QProcess::NotRunning) proc->kill();
    });
    proc->start(adb, QStringList() << QStringLiteral("-s") << guestAdbSerial()
                                   << QStringLiteral("shell") << cmd);
  }

  bool VmManager::isVmRunning() const {
    return m_isRunning && m_launcher->isRunning();
  }

  void VmManager::setSharedFolderPath(const QString& path) {
    QString trimmed = path.trimmed();
    if (m_sharedFolderPath == trimmed)
      return;
    m_sharedFolderPath = trimmed;
    m_sharedSyncPending = false;
    if (!m_sharedWatcher) {
      m_sharedWatcher = new QFileSystemWatcher(this);
      connect(m_sharedWatcher, &QFileSystemWatcher::directoryChanged, this,
              [this](const QString&) { triggerSharedFolderSync(); });
      connect(m_sharedWatcher, &QFileSystemWatcher::fileChanged, this,
              [this](const QString&) { triggerSharedFolderSync(); });
    }
    if (!m_sharedWatcher->directories().isEmpty()) {
      m_sharedWatcher->removePaths(m_sharedWatcher->directories());
    }
    if (!m_sharedFolderPath.isEmpty() && QFileInfo::exists(m_sharedFolderPath)) {
      m_sharedWatcher->addPath(m_sharedFolderPath);
      if (isVmRunning()) {
        triggerSharedFolderSync();
      }
    }
  }

  void VmManager::triggerSharedFolderSync() {
    if (!m_allowLegacyTcpFolderSync || m_nativeSdSharingEnabled)
      return;
    if (!m_isRunning || m_sharedFolderPath.isEmpty())
      return;
    if (!QFileInfo::exists(m_sharedFolderPath))
      return;
    bool expected = false;
    if (!m_sharedSyncBusy.compare_exchange_strong(expected, true)) {
      // Coalesce bursts into one follow-up full scan.
      m_sharedSyncPending = true;
      return;
    }
    if (m_sharedSyncThread.joinable()) {
      m_sharedSyncThread.join();
    }
    const QString rootDir = m_sharedFolderPath;
    const QString syncHost = m_guestControlHost;
    const quint16 syncPort = m_guestSyncPort;
    m_sharedSyncThread = std::thread([this, rootDir, syncHost, syncPort]() {
      bool transferFailed = false;
      QDir baseDir(rootDir);
      struct PendingFile {
        QString absPath;
        QString relPath;
        qint64 size;
      };
      QDirIterator it(rootDir, QDir::Files | QDir::NoDotAndDotDot,
                      QDirIterator::Subdirectories);
      std::deque<QString> paths;
      constexpr size_t kMaxQueuedPaths = 4096;
      constexpr size_t kMaxBatchFiles = 128;

      auto finish = [this, &transferFailed]() {
        m_sharedSyncBusy = false;
        const bool pending = m_sharedSyncPending.exchange(false);
        if (pending && !transferFailed && !m_sharedSyncStop.load()) {
          QPointer<VmManager> guarded(this);
          QMetaObject::invokeMethod(this, [guarded]() {
            if (guarded) guarded->triggerSharedFolderSync();
          }, Qt::QueuedConnection);
        }
      };

      while (!m_sharedSyncStop.load() && !transferFailed) {
        while (it.hasNext() && paths.size() < kMaxQueuedPaths &&
               !m_sharedSyncStop.load()) {
          const QString path = it.next();
          const QFileInfo info(path);
          if (info.isFile() && !info.fileName().endsWith(".tmp"))
            paths.push_back(path);
        }
        if (paths.empty())
          break;

        std::vector<PendingFile> files;
        files.reserve(kMaxBatchFiles);
        while (!paths.empty() && files.size() < kMaxBatchFiles) {
          const QString abs = std::move(paths.front());
          paths.pop_front();
          QFileInfo fi(abs);
          if (!fi.isFile())
            continue;
          const QString rel = baseDir.relativeFilePath(abs).replace('\\', '/');
          if (rel.isEmpty() || rel.startsWith("..") || rel.endsWith(".tmp"))
            continue;
          files.push_back({abs, rel, fi.size()});
        }
        if (files.empty())
          continue;

        QTcpSocket sock;
        sock.setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, 256 * 1024);
        sock.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 64 * 1024);
        sock.connectToHost(syncHost, syncPort);
        if (!sock.waitForConnected(1500)) {
          transferFailed = true;
          break;
        }
        auto writeAll = [&](const char* data, qint64 len, int timeoutMs) -> bool {
          QElapsedTimer timer;
          timer.start();
          qint64 off = 0;
          while (off < len && !m_sharedSyncStop.load()) {
            const qint64 written = sock.write(data + off, len - off);
            if (written < 0)
              return false;
            off += written;
            while (sock.bytesToWrite() > 0 && !m_sharedSyncStop.load()) {
              const int remainingMs = timeoutMs - static_cast<int>(timer.elapsed());
              if (remainingMs <= 0 ||
                  !sock.waitForBytesWritten(qMin(remainingMs, 1000))) {
                if (timer.elapsed() >= timeoutMs ||
                    sock.state() != QAbstractSocket::ConnectedState)
                  return false;
              }
            }
          }
          return off == len;
        };
        auto readLineSync = [&](int timeoutMs) -> QByteArray {
          QElapsedTimer timer;
          timer.start();
          while (!sock.canReadLine() && !m_sharedSyncStop.load()) {
            const int remainingMs = timeoutMs - static_cast<int>(timer.elapsed());
            if (remainingMs <= 0)
              return {};
            if (!sock.waitForReadyRead(qMin(remainingMs, 1000)) &&
                (timer.elapsed() >= timeoutMs ||
                 sock.state() != QAbstractSocket::ConnectedState))
              return {};
          }
          return sock.canReadLine() ? sock.readLine() : QByteArray{};
        };

        for (const auto& f : files) {
          if (m_sharedSyncStop.load())
            break;
          const QByteArray statCmd =
              QString("STAT %1 %2\n").arg(f.size).arg(f.relPath).toUtf8();
          if (!writeAll(statCmd.constData(), statCmd.size(), 3000)) {
            LOG_QEMU_WARN("VmManager: Shared sync STAT write failed for '{}'",
                          f.relPath.toStdString());
            transferFailed = true;
            break;
          }
          // The guest may be finishing bounded post-commit work before it
          // parses the next command. Keep this wait cancellable, but tolerate
          // the measured multi-second tail instead of abandoning the scan.
          const QByteArray resp = readLineSync(15000);
          if (resp.isEmpty()) {
            LOG_QEMU_WARN("VmManager: Shared sync STAT timeout for '{}'",
                          f.relPath.toStdString());
            transferFailed = true;
            break;
          }
          if (resp.startsWith("HAVE"))
            continue;
          if (!resp.startsWith("NEED")) {
            transferFailed = true;
            break;
          }
          QFile file(f.absPath);
          if (!file.open(QIODevice::ReadOnly))
            continue;
          const QByteArray putCmd =
              QString("PUT %1 %2\n").arg(f.size).arg(f.relPath).toUtf8();
          if (!writeAll(putCmd.constData(), putCmd.size(), 3000)) {
            transferFailed = true;
            break;
          }
          QByteArray buf(65536, Qt::Uninitialized);
          qint64 remaining = f.size;
          while (remaining > 0 && !m_sharedSyncStop.load()) {
            const qint64 chunk = file.read(buf.data(), qMin<qint64>(buf.size(), remaining));
            if (chunk <= 0 || !writeAll(buf.constData(), chunk, 10000)) {
              transferFailed = true;
              break;
            }
            remaining -= chunk;
          }
          if (transferFailed || remaining != 0) {
            transferFailed = true;
            break;
          }
          const QByteArray putResp = readLineSync(120000);
          if (putResp.startsWith("OK")) {
            LOG_QEMU_INFO("VmManager: Synced '{}' ({} bytes) -> /sdcard/Download/{}",
                          f.relPath.toStdString(), f.size, f.relPath.toStdString());
          } else {
            LOG_QEMU_WARN("VmManager: Failed syncing '{}': {}",
                          f.relPath.toStdString(), putResp.trimmed().toStdString());
            transferFailed = true;
            break;
          }
        }
        sock.disconnectFromHost();
      }
      finish();
    });
  }

  bool VmManager::triggerAotCompile() {
    if (!isVmRunning()) {
      return false;
    }
    const QString controlHost = m_guestControlHost;
    const quint16 inputPort = m_guestInputPort;
    LOG_QEMU_INFO("VmManager: Triggering guest AOT_COMPILE via {}:{}...",
                  controlHost.toStdString(), inputPort);
    std::thread([this, controlHost, inputPort]() {
      QTcpSocket sock;
      sock.connectToHost(controlHost, inputPort);
      if (!sock.waitForConnected(5000)) {
        LOG_QEMU_ERROR("VmManager: AOT_COMPILE failed to connect to input_bridge on {}:{}",
                       controlHost.toStdString(), inputPort);
        QMetaObject::invokeMethod(
            this,
            [this, controlHost, inputPort]() {
              emit aotFinished(
                  false,
                  QString("Could not connect to guest input_bridge on %1:%2.")
                      .arg(controlHost)
                      .arg(inputPort));
            },
            Qt::QueuedConnection);
        return;
      }
      sock.write("AOT_COMPILE\n");
      sock.flush();
      sock.waitForBytesWritten(2000);

      QByteArray allOut;
      bool done = false;
      while (!done && m_isRunning) {
        if (sock.waitForReadyRead(5000)) {
          QByteArray chunk = sock.readAll();
          allOut.append(chunk);
          if (allOut.contains("---AOT_DONE---")) {
            done = true;
            break;
          }
        } else if (sock.state() != QAbstractSocket::ConnectedState) {
          break;
        }
      }
      LOG_QEMU_INFO("VmManager: AOT_COMPILE finished (done={}, bytes={}).", done,
                    allOut.size());
      QMetaObject::invokeMethod(
          this,
          [this, done]() {
            emit aotFinished(
                done,
                done ? "AOT compilation completed and synced to persistent /data."
                     : "AOT compilation connection closed before completion.");
          },
          Qt::QueuedConnection);
    }).detach();
    return true;
  }

  void VmManager::sendPointerEvent(int x, int y, uint8_t buttonMask) {
    if (m_vncReceiver) {
      QMetaObject::invokeMethod(m_vncReceiver, "sendPointerEvent",
                                Qt::QueuedConnection, Q_ARG(int, x),
                                Q_ARG(int, y), Q_ARG(uint8_t, buttonMask));
    }

    const bool pressed = (buttonMask != 0);
    bool sentViaTcp = false;
    if (m_inputSocket &&
        m_inputSocket->state() == QAbstractSocket::ConnectedState) {
      // input_bridge creates /dev/uinput with fixed absmax 720x1560; scale from
      // the active framebuffer resolution so lower-res upscaled modes stay accurate.
      const int touchX = (m_guestDisplayWidth > 0 && m_guestDisplayWidth != 720)
                             ? qBound(0, (x * 720) / m_guestDisplayWidth, 719)
                             : x;
      const int touchY = (m_guestDisplayHeight > 0 && m_guestDisplayHeight != 1560)
                             ? qBound(0, (y * 1560) / m_guestDisplayHeight, 1559)
                             : y;
      auto pktBytes =
          emulator::runtime::GuestInputTranslator::EncodeTouchPacket(touchX, touchY,
                                                                     pressed);
      QByteArray pkt(reinterpret_cast<const char *>(pktBytes.data()),
                     static_cast<int>(pktBytes.size()));
      m_inputSocket->write(pkt);
      m_inputSocket->flush();
      sentViaTcp = true;
    }

    if (m_launcher && !sentViaTcp) {
      const bool isDrmMode = (m_activeGraphicsMode == "angle_d3d11" ||
                              m_activeGraphicsMode == "swiftshader" ||
                              m_activeGraphicsMode == "adreno");
      if (isDrmMode) {
        if (pressed && !m_pointerDown) {
          m_pointerDown = true;
          m_pointerDownX = x;
          m_pointerDownY = y;
        } else if (!pressed && m_pointerDown) {
          m_pointerDown = false;
          std::string shellCmd =
              emulator::runtime::GuestInputTranslator::FormatAndroidTapOrSwipe(
                  m_pointerDownX, m_pointerDownY, x, y);
          m_launcher->writeData(QByteArray::fromStdString(shellCmd));
        }
      } else {
        auto pktBytes =
            emulator::runtime::GuestInputTranslator::EncodeTouchPacket(x, y,
                                                                       pressed);
        QByteArray pkt(reinterpret_cast<const char *>(pktBytes.data()),
                       static_cast<int>(pktBytes.size()));
        m_launcher->writeData(pkt);
      }
    }
  }

  void VmManager::sendHardwareKey(HardwareKey key, bool pressed) {
    int linuxCode = 0;
    uint32_t vncKeysym = 0;
    const char *keyName = "UNKNOWN";
    int fallbackAndroidKeycode = -1;

    switch (key) {
    case HardwareKey::VolumeUp:
      linuxCode = 115;    // KEY_VOLUMEUP
      vncKeysym = 0xff52; // XK_Up -> Q_KEY_CODE_UP / VOLUMEUP
      keyName = "VolumeUp";
      fallbackAndroidKeycode = 24;
      break;
    case HardwareKey::VolumeDown:
      linuxCode = 114;    // KEY_VOLUMEDOWN
      vncKeysym = 0xff54; // XK_Down -> Q_KEY_CODE_DOWN / VOLUMEDOWN
      keyName = "VolumeDown";
      fallbackAndroidKeycode = 25;
      break;
    case HardwareKey::Power:
      linuxCode = 116;    // KEY_POWER
      vncKeysym = 0xff0d; // XK_Return -> Q_KEY_CODE_RET / POWER
      keyName = "Power";
      fallbackAndroidKeycode = 26;
      break;
    case HardwareKey::Back:
      linuxCode = 158;    // KEY_BACK
      vncKeysym = 0xff1b; // XK_Escape -> KEY_BACK
      keyName = "Back";
      fallbackAndroidKeycode = 4;
      break;
    case HardwareKey::Home:
      linuxCode = 172;    // KEY_HOMEPAGE
      vncKeysym = 0xff50; // XK_Home
      keyName = "Home";
      fallbackAndroidKeycode = 3;
      break;
    case HardwareKey::Recents:
      linuxCode = 580;    // KEY_APPSELECT
      keyName = "Recents";
      fallbackAndroidKeycode = 187;
      break;
    case HardwareKey::NotificationShade:
      keyName = "NotificationShade";
      if (pressed) {
        if (m_inputSocket &&
            m_inputSocket->state() == QAbstractSocket::ConnectedState) {
          m_inputSocket->write("NAV_NOTIF\n");
          m_inputSocket->flush();
        } else if (m_launcher) {
          m_launcher->writeData("cmd statusbar expand-notifications\n");
        }
      }
      return;
    case HardwareKey::RotateScreen:
      keyName = "RotateScreen";
      if (pressed) {
        const QString adb = findAdbExecutable();
        if (!adb.isEmpty()) {
          const QString serial = guestAdbSerial();
          QProcess::startDetached(adb, {
              QStringLiteral("-s"), serial, QStringLiteral("shell"),
              QStringLiteral("settings put system accelerometer_rotation 0 && "
                             "r=$(settings get system user_rotation | tr -d '\\r'); "
                             "if [ \"$r\" = \"1\" ]; then settings put system user_rotation 0; "
                             "else settings put system user_rotation 1; fi")});
        }
      }
      return;
    case HardwareKey::Screenshot:
      return;
    }

    if (vncKeysym != 0 && m_vncReceiver) {
      QMetaObject::invokeMethod(m_vncReceiver, "sendKeyEvent",
                                Qt::QueuedConnection,
                                Q_ARG(uint32_t, vncKeysym),
                                Q_ARG(bool, pressed));
    }

    if (linuxCode != 0) {
      // Primary path: send single-character command to input_bridge via TCP.
      // The socket is managed by startVm() with a retry timer, so it should be
      // connected once the guest userspace is up (~60 s after boot).
      bool sentViaTcp = false;
      if (m_inputSocket &&
          m_inputSocket->state() == QAbstractSocket::ConnectedState) {
        if (pressed) {
          if (key == HardwareKey::VolumeUp)
            m_inputSocket->write("U\n");
          else if (key == HardwareKey::VolumeDown)
            m_inputSocket->write("D\n");
          else if (key == HardwareKey::Power)
            m_inputSocket->write("P\n");
          else if (key == HardwareKey::Back)
            m_inputSocket->write("B\n");
          else if (key == HardwareKey::Home)
            m_inputSocket->write("EV_KEY 172 1\n");
          else if (key == HardwareKey::Recents)
            m_inputSocket->write("EV_KEY 580 1\n");
        } else {
          // Release: send EV_KEY <code> 0 so input_bridge can generate the
          // release event
          m_inputSocket->write(
              QString("EV_KEY %1 0\n").arg(linuxCode).toUtf8());
        }
        m_inputSocket->flush();
        sentViaTcp = true;
      }

      // Fallback path: write shell keyevent on serial console in DRM modes, or
      // input_bridge char in RAMFB mode.
      if (!sentViaTcp && m_launcher && pressed) {
        const bool isDrmMode = (m_activeGraphicsMode == "angle_d3d11" ||
                                m_activeGraphicsMode == "swiftshader" ||
                                m_activeGraphicsMode == "adreno");
        if (isDrmMode) {
          int androidKc = emulator::runtime::GuestInputTranslator::
              MapLinuxKeyToAndroidKeyCode(static_cast<uint16_t>(linuxCode));
          if (androidKc < 0) androidKc = fallbackAndroidKeycode;
          if (androidKc >= 0) {
            m_launcher->writeData(
                QString("input keyevent %1\n").arg(androidKc).toUtf8());
          }
        } else {
          if (key == HardwareKey::VolumeUp)
            m_launcher->writeData("U\n");
          else if (key == HardwareKey::VolumeDown)
            m_launcher->writeData("D\n");
          else if (key == HardwareKey::Power)
            m_launcher->writeData("P\n");
          else if (key == HardwareKey::Back)
            m_launcher->writeData("B\n");
          else if (key == HardwareKey::Home)
            m_launcher->writeData("H\n");
          else if (key == HardwareKey::Recents)
            m_launcher->writeData("R\n");
        }
      }

      LOG_QEMU_INFO(
          "VmManager: HardwareKey [{}] -> Linux EV_KEY {} {} (tcp={})", keyName,
          linuxCode, pressed ? "PRESS" : "RELEASE", sentViaTcp);
    }
  }

  void VmManager::sendSerialCommand(const QByteArray& data) {
    if (m_launcher && m_launcher->isRunning() && !data.isEmpty()) {
      m_launcher->writeData(data);
    }
  }

  bool VmManager::executeQmpCommand(const QString& qmpCommandJson, QString* replyOut, int timeoutMs) {
    if (!m_activeQmpEnabled || !isVmRunning()) {
      if (replyOut) *replyOut = QStringLiteral("QMP is not active.");
      return false;
    }
    QTcpSocket sock;
    sock.connectToHost(QStringLiteral("127.0.0.1"), m_activeQmpPort);
    if (!sock.waitForConnected(timeoutMs)) {
      if (replyOut) *replyOut = sock.errorString();
      return false;
    }
    if (!sock.waitForReadyRead(timeoutMs)) {
      if (replyOut) *replyOut = QStringLiteral("Timed out waiting for QMP greeting.");
      return false;
    }
    sock.readAll();
    sock.write("{\"execute\":\"qmp_capabilities\"}\n");
    sock.flush();
    if (sock.waitForReadyRead(timeoutMs)) {
      sock.readAll();
    }
    const QByteArray payload = qmpCommandJson.trimmed().toUtf8() + "\n";
    sock.write(payload);
    sock.flush();
    QByteArray resp;
    if (sock.waitForReadyRead(timeoutMs)) {
      resp = sock.readAll();
    }
    sock.disconnectFromHost();
    if (replyOut) *replyOut = QString::fromUtf8(resp).trimmed();
    return !resp.isEmpty();
  }

  void VmManager::requestGuestProcessSnapshot() {
    if (!isVmRunning()) {
      emit guestProcessSnapshotReady(QString());
      return;
    }
    if (m_procSnapshotInFlight.exchange(true)) {
      return;
    }
    const QString controlHost = m_guestControlHost;
    const quint16 inputPort = m_guestInputPort;
    QPointer<VmManager> guard(this);
    std::thread([guard, controlHost, inputPort]() {
      QString collected;
      {
        QTcpSocket sock;
        sock.connectToHost(controlHost, inputPort);
        if (sock.waitForConnected(2000)) {
          sock.write("STAT_PROC\n");
          sock.flush();
          QElapsedTimer timer;
          timer.start();
          while (timer.elapsed() < 3000) {
            if (sock.waitForReadyRead(300)) {
              collected += QString::fromUtf8(sock.readAll());
              if (collected.contains(QStringLiteral("PROC_STAT_END"))) {
                break;
              }
            } else if (sock.state() != QAbstractSocket::ConnectedState) {
              break;
            }
          }
          sock.disconnectFromHost();
          if (sock.state() != QAbstractSocket::UnconnectedState) {
            sock.waitForDisconnected(500);
          }
        }
      }
      if (guard) {
        guard->m_procSnapshotInFlight.store(false);
        QMetaObject::invokeMethod(guard, [guard, collected]() {
          if (guard) {
            emit guard->guestProcessSnapshotReady(collected);
          }
        }, Qt::QueuedConnection);
      }
    }).detach();
  }

  void VmManager::requestGuestSystemSnapshot() {
    if (!isVmRunning()) {
      emit guestSystemSnapshotReady(QString());
      return;
    }
    if (m_sysSnapshotInFlight.exchange(true)) {
      return;
    }
    const QString controlHost = m_guestControlHost;
    const quint16 inputPort = m_guestInputPort;
    QPointer<VmManager> guard(this);
    std::thread([guard, controlHost, inputPort]() {
      QString collected;
      {
        QTcpSocket sock;
        sock.connectToHost(controlHost, inputPort);
        if (sock.waitForConnected(1500)) {
          sock.write("STAT_MEM\n");
          sock.flush();
          QElapsedTimer timer;
          timer.start();
          while (timer.elapsed() < 1500) {
            if (sock.waitForReadyRead(250)) {
              collected += QString::fromUtf8(sock.readAll());
              if (collected.contains(QStringLiteral("PROC_STAT_END"))) {
                break;
              }
            } else if (sock.state() != QAbstractSocket::ConnectedState) {
              break;
            }
          }
          sock.disconnectFromHost();
          if (sock.state() != QAbstractSocket::UnconnectedState) {
            sock.waitForDisconnected(300);
          }
        }
      }
      if (guard) {
        guard->m_sysSnapshotInFlight.store(false);
        QMetaObject::invokeMethod(guard, [guard, collected]() {
          if (guard) {
            emit guard->guestSystemSnapshotReady(collected);
          }
        }, Qt::QueuedConnection);
      }
    }).detach();
  }

  static int keysymToLinuxEvKey(uint32_t keysym) {
    switch (keysym) {
    case 0xff08: return 14;  // KEY_BACKSPACE
    case 0xff09: return 15;  // KEY_TAB
    case 0xff0d: return 28;  // KEY_ENTER
    case 0xff1b: return 158; // KEY_BACK
    case 0xffff: return 111; // KEY_DELETE
    case 0xff51: return 105; // KEY_LEFT
    case 0xff52: return 103; // KEY_UP
    case 0xff53: return 106; // KEY_RIGHT
    case 0xff54: return 108; // KEY_DOWN
    case 0xffe1: return 42;  // KEY_LEFTSHIFT
    case 0xffe3: return 29;  // KEY_LEFTCTRL
    case 0xffe5: return 58;  // KEY_CAPSLOCK
    case 0xffe9: return 56;  // KEY_LEFTALT
    case ' ':    return 57;  // KEY_SPACE
    case '-': case '_': return 12;  // KEY_MINUS
    case '=': case '+': return 13;  // KEY_EQUAL
    case '[': case '{': return 26;  // KEY_LEFTBRACE
    case ']': case '}': return 27;  // KEY_RIGHTBRACE
    case ';': case ':': return 39;  // KEY_SEMICOLON
    case '\'': case '"': return 40; // KEY_APOSTROPHE
    case '`': case '~': return 41;  // KEY_GRAVE
    case '\\': case '|': return 43; // KEY_BACKSLASH
    case ',': case '<': return 51;  // KEY_COMMA
    case '.': case '>': return 52;  // KEY_DOT
    case '/': case '?': return 53;  // KEY_SLASH
    case '!': return 2;  // KEY_1
    case '@': return 3;  // KEY_2
    case '#': return 4;  // KEY_3
    case '$': return 5;  // KEY_4
    case '%': return 6;  // KEY_5
    case '^': return 7;  // KEY_6
    case '&': return 8;  // KEY_7
    case '*': return 9;  // KEY_8
    case '(': return 10; // KEY_9
    case ')': return 11; // KEY_0
    default: break;
    }
    if (keysym >= '1' && keysym <= '9') return 2 + static_cast<int>(keysym - '1');
    if (keysym == '0') return 11;
    uint32_t low = (keysym >= 'A' && keysym <= 'Z') ? (keysym + 32) : keysym;
    static const char* kAlphaMap = "qwertyuiop\0\0\0\0asdfghjkl\0\0\0\0\0zxcvbnm";
    // Map lowercase ASCII a-z to Linux QWERTY scancodes
    switch (low) {
    case 'q': return 16; case 'w': return 17; case 'e': return 18; case 'r': return 19;
    case 't': return 20; case 'y': return 21; case 'u': return 22; case 'i': return 23;
    case 'o': return 24; case 'p': return 25;
    case 'a': return 30; case 's': return 31; case 'd': return 32; case 'f': return 33;
    case 'g': return 34; case 'h': return 35; case 'j': return 36; case 'k': return 37;
    case 'l': return 38;
    case 'z': return 44; case 'x': return 45; case 'c': return 46; case 'v': return 47;
    case 'b': return 48; case 'n': return 49; case 'm': return 50;
    default: return 0;
    }
  }

  void VmManager::sendKeyEvent(uint32_t keysym, bool down) {
    const int evKey = keysymToLinuxEvKey(keysym);
    if (evKey > 0 && m_inputSocket &&
        m_inputSocket->state() == QAbstractSocket::ConnectedState) {
      m_inputSocket->write(
          QString("EV_KEY %1 %2\n").arg(evKey).arg(down ? 1 : 0).toUtf8());
      m_inputSocket->flush();
    } else if (m_vncReceiver) {
      QMetaObject::invokeMethod(m_vncReceiver, "sendKeyEvent",
                                Qt::QueuedConnection, Q_ARG(uint32_t, keysym),
                                Q_ARG(bool, down));
    }
  }

  void VmManager::onLogLineRead(const QString &line) {
    double elapsed = m_timer.elapsed() / 1000.0;
    std::string lineStr = line.toStdString();
    bet::BetSystem::instance().pushLogLine(lineStr);

    std::string annotated = m_pipelineManager->processLogLine(lineStr, elapsed);
    m_fullLogText += QString::fromStdString(annotated) + "\n";
    emit serialLineReceived(line);
  }

  void VmManager::onLauncherStateChanged(bool running) {
    if (!running) {
      m_isRunning = false;
      m_stopRequested = false;
      ++m_vmGeneration;
      teardownRuntimeConnections();
      m_storageLock.reset();
      LOG_QEMU_INFO("VmManager: VM execution finished. Releasing active "
                    "session locks...");

      // Export boot session statistics logs
      std::filesystem::path logsDir = core::getExecutableDir() / "logs";

      // Populate final session results and metadata
      double elapsed = m_timer.elapsed() / 1000.0;
      m_pipelineManager->getSession().setDuration(elapsed);

      BootState finalState = m_pipelineManager->getContext().currentState;
      std::string stateStr = "VM_STARTING";
      switch (finalState) {
      case BootState::VM_STARTING:
        stateStr = "VM_STARTING";
        break;
      case BootState::KERNEL_LOADING:
        stateStr = "KERNEL_LOADING";
        break;
      case BootState::KERNEL_RUNNING:
        stateStr = "KERNEL_RUNNING";
        break;
      case BootState::USERSPACE_STARTING:
        stateStr = "USERSPACE_STARTING";
        break;
      case BootState::SYSTEM_SERVICES:
        stateStr = "SYSTEM_SERVICES";
        break;
      case BootState::BOOT_COMPLETE:
        stateStr = "BOOT_COMPLETE";
        break;
      case BootState::EMULATION_FAILED:
        stateStr = "EMULATION_FAILED";
        break;
      }
      m_pipelineManager->getSession().setLastState(stateStr);

      std::string outcome = "Unknown";
      if (finalState == BootState::BOOT_COMPLETE) {
        outcome = "Success";
      } else if (m_pipelineManager->getSession().getPanicCount() > 0) {
        outcome = "Kernel Panic";
      } else {
        outcome = "Failed / Closed early";
      }
      m_pipelineManager->getSession().setFinalResult(outcome);

      std::string panicReason = "";
      for (const auto &ev : m_pipelineManager->getSession().getTimeline()) {
        if (ev.type == BootEventType::KernelPanic) {
          panicReason = ev.details;
          if (ev.metadata.count("suggested_cause")) {
            panicReason += " (" + ev.metadata.at("suggested_cause") + ")";
          }
          break;
        }
      }
      m_pipelineManager->getSession().setPanicReason(panicReason);

      m_pipelineManager->getSession().writeLogFile(logsDir.string(),
                                                   m_fullLogText.toStdString());
      m_pipelineManager->getSession().writeJsonSummary(logsDir.string());
      m_pipelineManager->getSession().writeQemuCmdFile(logsDir.string());

      // End Behavior Exploration Tool (BET) session
      bet::BetSystem::instance().endSession(outcome);

      // Clean up temporary boot files & ephemeral overlay
      if (!m_ephemeralOverlayPath.empty()) {
        std::error_code ec;
        std::filesystem::remove(m_ephemeralOverlayPath, ec);
        m_ephemeralOverlayPath.clear();
      }
      if (!m_activeRomDir.empty()) {
        std::filesystem::path tempDir = m_activeRomDir / "_tmp_boot";
        BootAssetLoader::cleanTempAssets(tempDir);
        m_activeRomDir.clear();
      }

      emit vmStateChanged(false);
    }
  }

  void VmManager::onLauncherFinished(int exitCode) {
    emit vmFinished(exitCode);
  }

  void VmManager::onDrmFrameCaptured(int width, int height,
                                     const QByteArray &rgbaPixels) {
    if (rgbaPixels.isEmpty())
      return;
    if (m_pipelineManager) {
      m_pipelineManager->advanceToState(
          BootState::KERNEL_RUNNING, m_timer.elapsed() / 1000.0,
          "Guest kernel & DRM display scanout active");
    }
    emit frameReady(width, height, width * 4,
                    reinterpret_cast<const uint8_t *>(rgbaPixels.constData()));
  }

  void VmManager::startDrmWorker(quint16 gdbPort, bool useStaticAdrenoScatter, bool useStaticSwiftShaderScatter) {
    stopDrmWorker();
    m_sharedSyncStop = true;
    if (m_sharedSyncTimer) {
      m_sharedSyncTimer->stop();
    }
    if (m_sharedSyncThread.joinable()) {
      m_sharedSyncThread.join();
    }
    m_drmStop.store(false);

    m_drmThread = std::thread([this, gdbPort, useStaticAdrenoScatter, useStaticSwiftShaderScatter]() {
      auto qmp = std::make_shared<emulator::runtime::QmpSession>();
      for (int i = 0; i < 120 && !m_drmStop.load(); ++i) {
      if (qmp->Connect("127.0.0.1",
                       configuredPort("CUSTOM_ANDROID_QMP_PORT", 4444), 500)) {
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
      }
      if (m_drmStop.load() || !qmp->IsConnected()) {
        LOG_QEMU_WARN(
            "VmManager: QMP session did not connect on configured port {} for DRM scanout.",
            configuredPort("CUSTOM_ANDROID_QMP_PORT", 4444));
        return;
      }
      const auto initialStatus = qmp->QueryStatus(1000);
      if (initialStatus.valid) {
        LOG_QEMU_INFO(
            "VmManager: QMP connected; startup runstate status='{}', running={}, singlestep={}",
            initialStatus.status, initialStatus.running,
            initialStatus.singlestep);
      } else {
        LOG_QEMU_WARN(
            "VmManager: QMP connected, but query-status failed immediately after QEMU start.");
      }

      emulator::runtime::AndroidDrmPixelSource drmSrc(
          emulator::runtime::AndroidDrmPixelSource::SourceMode::LIVE_QMP_MEMORY,
          "", 30.0);
      drmSrc.SetOutputPixelFormat(emulator::runtime::PixelFormat::RGBA8888);
      drmSrc.SetQmpSession(qmp, 0x128200000ULL);
      drmSrc.SetLiveSnapshotPath("scratch/vm_manager_drm_scanout.bin");

      auto tracker =
          std::make_shared<emulator::runtime::DrmScanoutTracker>("scratch");
      const bool useFastScatter =
          ((m_activeGraphicsMode == "swiftshader" || m_activeGraphicsMode == "angle_d3d11") &&
           std::filesystem::exists("Z:/Projects/qemu_work/swiftshader_fast_scatterlist.json") &&
           m_activeCpuCores == 4 &&
           (core::ConfigManager::getSelectedSnapshotOverlay().find("fast") != std::string::npos ||
            (core::ConfigManager::getSelectedSnapshotOverlay() == "auto" &&
             std::filesystem::exists(QDir(AndroidStorageManager::snapshotDirectory()).filePath("emmc_overlay_swiftshader_fast.qcow2").toStdString()))));
      const std::string ssPlaneJson = useFastScatter
          ? "Z:/Projects/qemu_work/swiftshader_fast_scatterlist.json"
          : ("Z:/Projects/qemu_work/swiftshader_" + std::to_string(m_activeCpuCores) +
             "core_scatterlist.json");
      if (useStaticAdrenoScatter &&
          drmSrc.LoadScatterlistJson(
              "scratch/stage1_scatterlist_result.json")) {
        LOG_QEMU_INFO("VmManager: Loaded static Adreno scatterlist for "
                      "fast-resume DRM scanout.");
      } else if (useStaticSwiftShaderScatter &&
                 tracker->LoadPlaneStateJson(ssPlaneJson, drmSrc)) {
        drmSrc.SetScanoutTracker(tracker);
        LOG_QEMU_INFO("VmManager: Loaded SwiftShader plane & scatterlist for "
                      "fast-resume DRM scanout.");
      } else {
        drmSrc.SetScanoutTracker(tracker);
        LOG_QEMU_INFO(
            "VmManager: DRM scanout discovery started asynchronously; it does not gate Android boot.");
        LOG_QEMU_INFO(
            "VmManager: Discovering active DRM scanout plane via GDB :{}...",
            gdbPort);
        const int discoveryTimeoutSeconds =
            qEnvironmentVariableIntValue("CUSTOM_ANDROID_DRM_DEBUG_LONG_TIMEOUT") == 1
                ? 900
                : 5;
        LOG_QEMU_INFO(
            "VmManager: DRM discovery timeout is {} seconds{}.",
            discoveryTimeoutSeconds,
            discoveryTimeoutSeconds == 900 ? " (explicit debug mode)" : "");
        const bool discovered = tracker->DiscoverWithGdb(
            "127.0.0.1", gdbPort, *qmp, drmSrc, discoveryTimeoutSeconds,
            &m_drmStop);
        if (discovered) {
          LOG_QEMU_INFO(
              "VmManager: Active DRM scanout plane discovered successfully.");
        } else {
          LOG_QEMU_WARN(
              "VmManager: DRM scanout discovery timed out on GDB :{}.",
              gdbPort);
        }
      }

      const auto postDiscoveryStatus = qmp->QueryStatus(1000);
      if (postDiscoveryStatus.valid) {
        LOG_QEMU_INFO(
            "VmManager: QMP runstate after DRM discovery: status='{}', running={}, singlestep={}",
            postDiscoveryStatus.status, postDiscoveryStatus.running,
            postDiscoveryStatus.singlestep);
      } else {
        LOG_QEMU_WARN(
            "VmManager: QMP query-status failed after DRM discovery.");
      }

      if (!drmSrc.Initialize()) {
        return;
      }

      std::string lastNonZeroSha;
      emulator::runtime::PixelFrame frame;
      while (!m_drmStop.load()) {
        if (drmSrc.AcquireFrame(frame, std::chrono::milliseconds(50)) &&
            frame.is_valid && !frame.data.empty()) {
          m_lastDrmFrameMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now().time_since_epoch()).count());
          bool hasNonZero = false;
          const size_t step = std::max<size_t>(1, frame.data.size() / 4096);
          for (size_t i = 0; i < frame.data.size(); i += step) {
            if (frame.data[i] != 0) {
              hasNonZero = true;
              break;
            }
          }
          if (hasNonZero && frame.sha256 != lastNonZeroSha) {
            lastNonZeroSha = frame.sha256;
            // Switch presentation to DRM only after a valid frame. VNC keeps
            // receiving in the background as a recovery source.
            m_displayBackend.store(DisplayBackendState::Drm);
            QByteArray payload(
                reinterpret_cast<const char *>(frame.data.data()),
                static_cast<int>(frame.data.size()));
            QMetaObject::invokeMethod(
                this, "onDrmFrameCaptured", Qt::QueuedConnection,
                Q_ARG(int, static_cast<int>(frame.width)),
                Q_ARG(int, static_cast<int>(frame.height)),
                Q_ARG(QByteArray, payload));
          }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
      }
      drmSrc.Shutdown();
    });
  }

  void VmManager::stopDrmWorker() {
    m_drmStop.store(true);
    if (m_drmThread.joinable()) {
      m_drmThread.join();
    }
  }

  void VmManager::preseedPhotosMediaStoreHashes(uint64_t bootGen) {
    if (m_hashPreseedInFlight.exchange(true)) {
      return;
    }
    const QString adb = findAdbExecutable();
    const QString serial = guestAdbSerial();
    const QString hostRoot = QDir::cleanPath(m_sharedFolderPath.trimmed());
    if (adb.isEmpty() || serial.isEmpty() || hostRoot.isEmpty() ||
        !QFileInfo(hostRoot).isDir()) {
      m_hashPreseedInFlight.store(false);
      return;
    }

    std::thread([this, bootGen, adb, serial, hostRoot]() {
      struct Guard {
        std::atomic<bool>& flag;
        ~Guard() { flag.store(false); }
      } guard{m_hashPreseedInFlight};

      if (bootGen != m_vmGeneration || !m_launcher || !m_launcher->isRunning()) {
        return;
      }

      const QString queryScript = QStringLiteral(
          "prefs='/data/data/com.google.android.apps.photos/shared_prefs/photos.backup.backup_prefs.xml'; "
          "mse='/data/data/com.google.android.apps.photos/databases/media_store_extras'; "
          "[ -f \"$prefs\" ] && [ -f \"$mse\" ] || exit 0; "
          "acct=$(sed -n 's/.*name=\"backup_prefs_account_id\" value=\"\\([0-9][0-9]*\\)\".*/\\1/p' \"$prefs\" | head -n 1); "
          "db=\"/data/data/com.google.android.apps.photos/databases/gphotos${acct}.db\"; "
          "[ -f \"$db\" ] || exit 0; "
          "sqlite3 \"file:${mse}?mode=ro\" \"ATTACH 'file:${db}?mode=ro' AS gp; "
          "SELECT lm.media_store_id || '|' || lm.filepath FROM gp.local_media lm "
          "LEFT JOIN media_store_extension m ON lm.media_store_id = m.id "
          "WHERE lm.filepath LIKE '/storage/emulated/0/DCIM/Shared/%' "
          "AND (m.fingerprint IS NULL OR m.fingerprint = '');\"");

      QProcess listProc;
      listProc.setProcessChannelMode(QProcess::MergedChannels);
      listProc.start(adb, QStringList() << QStringLiteral("-s") << serial
                                        << QStringLiteral("shell") << queryScript);
      if (!listProc.waitForFinished(30000) || listProc.exitCode() != 0) {
        return;
      }

      const QString prefix = QStringLiteral("/storage/emulated/0/DCIM/Shared/");
      const QStringList lines = QString::fromUtf8(listProc.readAll())
                                    .split(QRegularExpression(QStringLiteral("\\r?\\n")),
                                           Qt::SkipEmptyParts);
      if (lines.isEmpty()) {
        return;
      }

      QString sql;
      sql.reserve(lines.size() * 140);
      sql.append(QStringLiteral("PRAGMA busy_timeout=5000;\nBEGIN IMMEDIATE;\n"));
      int seeded = 0;

      for (const QString& line : lines) {
        if (bootGen != m_vmGeneration) {
          return;
        }
        const int sep = line.indexOf(QLatin1Char('|'));
        if (sep <= 0) {
          continue;
        }
        bool idOk = false;
        const qint64 mediaStoreId = line.left(sep).toLongLong(&idOk);
        const QString guestPath = line.mid(sep + 1).trimmed();
        if (!idOk || !guestPath.startsWith(prefix)) {
          continue;
        }
        const QString relPath = guestPath.mid(prefix.size());
        const QString hostPath = QDir(hostRoot).filePath(relPath);
        QFile f(hostPath);
        if (!f.open(QIODevice::ReadOnly)) {
          continue;
        }
        QCryptographicHash hasher(QCryptographicHash::Sha1);
        QByteArray buf(65536, Qt::Uninitialized);
        while (!f.atEnd()) {
          const qint64 n = f.read(buf.data(), buf.size());
          if (n <= 0) break;
          hasher.addData(QByteArrayView(buf.constData(), n));
        }
        const QByteArray sha1Hex = hasher.result().toHex().toUpper();
        const qint64 fileSize = f.size();
        sql.append(QStringLiteral(
                       "INSERT INTO media_store_extension(id, date_modified, populated_columns, fingerprint, fingerprint_size) "
                       "VALUES(%1, 0, 0, X'%2', %3) "
                       "ON CONFLICT(id) DO UPDATE SET fingerprint=X'%2', fingerprint_size=%3;\n")
                       .arg(mediaStoreId)
                       .arg(QString::fromLatin1(sha1Hex))
                       .arg(fileSize));
        ++seeded;
      }

      if (seeded == 0 || bootGen != m_vmGeneration) {
        return;
      }
      sql.append(QStringLiteral("COMMIT;\n"));

      QProcess applyProc;
      applyProc.setProcessChannelMode(QProcess::MergedChannels);
      applyProc.start(adb, QStringList()
                               << QStringLiteral("-s") << serial
                               << QStringLiteral("shell")
                               << QStringLiteral("sqlite3 /data/data/com.google.android.apps.photos/databases/media_store_extras"));
      if (applyProc.waitForStarted(5000)) {
        applyProc.write(sql.toUtf8());
        applyProc.closeWriteChannel();
        if (applyProc.waitForFinished(60000) && applyProc.exitCode() == 0) {
          LOG_QEMU_INFO("VmManager: Host pre-seeded {} SHA-1 fingerprint(s) into media_store_extras.",
                        seeded);
        }
      }
    }).detach();
  }
