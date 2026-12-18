#pragma once
#include <string>
#include <vector>
#include <QStringList>

struct QemuLoggingConfig {
    std::string mode = "normal"; // "normal" or "diagnostic"
    int sdhciLogLevel = 0;       // qcom-sdhci-msm.log-level
    int dispccLogLevel = 0;      // qcom-dispcc-sm6150.log-level
    int gicLogLevel = 0;         // arm-gicv3.log-level
    int ufsLogLevel = 0;         // qcom-ufshc.log-level
    bool enablePl011Capture = false;
    std::string pl011CapturePath = "Z:/Projects/qemu_work/kernel_dmesg.log";
    bool supportsDeviceLogLevels = true;
};

struct QemuConfigParameters {
    std::string cpu = "cortex-a53";
    std::string machine = "virt";
    std::string memory = "1024M";
    std::string kernelPath;
    std::string ramdiskPath;
    std::string dtbPath;
    std::string cmdline;
    std::string extraArgs;
    bool nographic      = false;
    bool enableVnc      = true;
    std::string vncAddress = "127.0.0.1:0";
    std::string displayDevice = "ramfb";
    int displayWidth = 720;
    int displayHeight = 1560;
    // When true, appends -d unimp,guest_errors -D qemu_trace.log to observe
    // guest accesses to unmapped/unimplemented MMIO regions.
    bool enableMmioTrace = false;
    // When true, appends -dumpdtb qemu_generated.dtb so QEMU writes its
    // auto-generated DTB to disk for inspection and CPU reg comparison.
    bool enableDtbDump   = false;
    // When true, adds -netdev user,id=net0,hostfwd=tcp::<hostPort>-:7777 -device virtio-net-pci,netdev=net0
    // so the Qt host can TCP-connect to input_bridge inside the guest on port 7777.
    // Port 7777 is used instead of 5555 (which is claimed by the Android ADB server on the host).
    bool enableInputBridge  = true;
    int  inputBridgeHostPort = 7777;
    int inputSyncHostPort = 7778;
    int notificationHostPort = 7779;
    std::string executionMode = "auto"; // "auto", "soc_emulated", "virtio_universal"
    bool useVirtioBlk = false;
    // Block drives for Android partitions (Phase 11.2)
    std::string systemImagePath;
    std::string vendorImagePath;
    // eMMC disk image overlay & BIOS
    std::string biosPath = "Z:/Projects/CustomAndroidQEMU/pc-bios";
    std::string smp = "1";
    bool enableMttcg = false;
    int tcgTbSizeMb = 1024;
    bool enableBalloon = false;
    bool enableQmp = false;
    int qmpPort = 4444;
    std::string graphicsMode = "angle_d3d11";
    std::string networkBackend = "user";
    std::string tapAdapterName = "OpenVPN TAP-Windows6";
    bool enableGlesRemoting = false;
    int glesRemotingPort = 7780;
    std::string baseDiskPath;
    std::string diskImagePath;
    // Optional removable card attached to the second Qualcomm SDHCI host.
    std::string removableSdImagePath;
    std::string loadVmSnapshot;
    QemuLoggingConfig logging;
};

class QemuArguments {
public:
    /**
     * @brief Generates the command-line argument list for QEMU matching the configuration parameters.
     */
    static QStringList build(const QemuConfigParameters& params);

    static std::string normalizeLoggingMode(const std::string& mode);
    static int normalizeLogLevel(int level);
    static std::string sanitizeSerialFilePath(const std::string& path);
};
