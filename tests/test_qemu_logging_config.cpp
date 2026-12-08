#include "core/config_manager.h"
#include "qemu_backend/qemu_arguments.h"
#include "qemu_backend/qemu_detector.h"
#include <QCoreApplication>
#include <cassert>
#include <filesystem>
#include <iostream>

namespace {

int countOccurrences(const QStringList& list, const QString& value) {
    int count = 0;
    for (const auto& item : list) {
        if (item == value) {
            ++count;
        }
    }
    return count;
}

QemuConfigParameters makeBaseParams() {
    QemuConfigParameters p;
    p.cpu = "cortex-a55";
    p.machine = "virt,gic-version=3";
    p.smp = "4";
    p.memory = "4096";
    p.enableVnc = true;
    p.vncAddress = "127.0.0.1:0";
    p.displayDevice = "virtio-gpu-gl-pci";
    p.enableQmp = true;
    p.qmpPort = 4444;
    return p;
}

void testNormalMode() {
    QemuConfigParameters p = makeBaseParams();
    p.logging.mode = "normal";
    p.logging.sdhciLogLevel = 2; // Should be ignored in normal mode
    p.logging.enablePl011Capture = true;

    const QStringList args = QemuArguments::build(p);
    assert(countOccurrences(args, "-serial") == 1);
    const int serialIdx = args.indexOf("-serial");
    assert(serialIdx >= 0 && args[serialIdx + 1] == "stdio");
    assert(!args.contains("-global"));
    assert(args.contains("-qmp"));
    assert(args.contains("-vnc"));
    std::cout << "[PASS] NORMAL mode emits no diagnostic flags or extra serial\n";
}

void testDiagnosticModeAndSerialMapping() {
    QemuConfigParameters p = makeBaseParams();
    p.logging.mode = "diagnostic";
    p.logging.sdhciLogLevel = 1;
    p.logging.dispccLogLevel = 2;
    p.logging.gicLogLevel = 0; // Omitted when 0
    p.logging.ufsLogLevel = 1;
    p.logging.enablePl011Capture = true;
    p.logging.pl011CapturePath = "C:/qemu_work/kernel_dmesg.log";

    const QStringList args = QemuArguments::build(p);
    assert(args.contains("qcom-sdhci-msm.log-level=1"));
    assert(args.contains("qcom-dispcc-sm6150.log-level=2"));
    assert(!args.contains("arm-gicv3.log-level=0"));
    assert(args.contains("qcom-ufshc.log-level=1"));

    // serial_hd(0) must remain stdio, serial_hd(1) must be file:...
    assert(countOccurrences(args, "-serial") == 2);
    const int firstSerial = args.indexOf("-serial");
    const int secondSerial = args.indexOf("-serial", firstSerial + 1);
    assert(args[firstSerial + 1] == "stdio");
    assert(args[secondSerial + 1] == "file:C:/qemu_work/kernel_dmesg.log");

    // QMP and VNC remain unchanged
    const int qmpIdx = args.indexOf("-qmp");
    assert(qmpIdx >= 0 && args[qmpIdx + 1] == "tcp:127.0.0.1:4444,server,nowait");
    const int vncIdx = args.indexOf("-vnc");
    assert(vncIdx >= 0 && args[vncIdx + 1] == "127.0.0.1:0");
    std::cout << "[PASS] DIAGNOSTIC mode & PL011 serial_hd(1) mapping verified\n";
}

void testPathsWithSpacesAndInvalidConfig() {
    QemuConfigParameters p = makeBaseParams();
    p.logging.mode = "DIAGNOSTIC"; // case-insensitive normalization
    p.logging.sdhciLogLevel = 99;  // clamped to 2
    p.logging.gicLogLevel = -5;    // clamped to 0 (omitted)
    p.logging.enablePl011Capture = true;
    p.logging.pl011CapturePath = "  C:\\Users\\Test User\\My Logs\\kernel dmesg.log  ";

    QStringList args = QemuArguments::build(p);
    assert(args.contains("qcom-sdhci-msm.log-level=2"));
    assert(!args.contains("arm-gicv3.log-level=-5"));
    assert(countOccurrences(args, "-serial") == 2);
    assert(args.contains("file:C:/Users/Test User/My Logs/kernel dmesg.log"));

    // Invalid mode falls back to normal
    p.logging.mode = "invalid_mode";
    args = QemuArguments::build(p);
    assert(!args.contains("-global"));
    assert(countOccurrences(args, "-serial") == 1);

    // Unsafe path with quotes is rejected
    p.logging.mode = "diagnostic";
    p.logging.pl011CapturePath = "C:/bad\"path/kmsg.log";
    args = QemuArguments::build(p);
    assert(countOccurrences(args, "-serial") == 1);

    // Unsupported QEMU binary omits -global log-level flags
    p.logging.supportsDeviceLogLevels = false;
    p.logging.sdhciLogLevel = 1;
    args = QemuArguments::build(p);
    assert(!args.contains("-global"));

    // extraArgs cannot override or conflict with managed logging or serial settings
    p.logging.mode = "normal";
    p.logging.supportsDeviceLogLevels = true;
    p.logging.sdhciLogLevel = 0;
    p.extraArgs = "-global qcom-sdhci-msm.log-level=2 -serial file:C:/rogue.log -S";
    args = QemuArguments::build(p);
    assert(!args.contains("qcom-sdhci-msm.log-level=2"));
    assert(!args.contains("file:C:/rogue.log"));
    assert(countOccurrences(args, "-serial") == 1);
    assert(args.contains("-S"));
    std::cout << "[PASS] Paths with spaces, invalid config normalization, extraArgs guard, and binary compat verified\n";
}

void testConfigManagerDefaultsAndPersistence() {
    assert(core::ConfigManager::normalizeLoggingMode("bogus") == "normal");
    assert(core::ConfigManager::normalizeLoggingMode("Diagnostic") == "diagnostic");
    assert(core::ConfigManager::normalizeLogLevel(-1) == 0);
    assert(core::ConfigManager::normalizeLogLevel(5) == 2);

    const std::string qemuExe =
        "C:\\Users\\ABISIN RAJ\\Desktop\\Projects\\CustomAndroidQEMU\\build\\qemu-system-aarch64.exe";
    if (std::filesystem::exists(qemuExe)) {
        assert(QemuDetector::supportsDeviceLogging(qemuExe) == true);
    }
    assert(QemuDetector::supportsDeviceLogging("C:/nonexistent/qemu.exe") == false);
    std::cout << "[PASS] ConfigManager normalization and QemuDetector::supportsDeviceLogging verified\n";
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    testNormalMode();
    testDiagnosticModeAndSerialMapping();
    testPathsWithSpacesAndInvalidConfig();
    testConfigManagerDefaultsAndPersistence();
    std::cout << "ALL STAGE 5 LOGGING CONFIG TESTS PASSED\n";
    return 0;
}
