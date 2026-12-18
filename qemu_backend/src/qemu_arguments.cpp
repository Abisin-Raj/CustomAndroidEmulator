#include "qemu_backend/qemu_arguments.h"
#include "core/runtime_asset_manifest.h"
#include <QCoreApplication>
#include <QDir>
#include <QString>
#include <algorithm>
#include <cctype>

std::string QemuArguments::normalizeLoggingMode(const std::string& mode) {
    std::string lower = mode;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return (lower == "diagnostic") ? "diagnostic" : "normal";
}

int QemuArguments::normalizeLogLevel(int level) {
    return std::clamp(level, 0, 2);
}

std::string QemuArguments::sanitizeSerialFilePath(const std::string& path) {
    std::string out = path;
    while (!out.empty() && std::isspace(static_cast<unsigned char>(out.front()))) {
        out.erase(out.begin());
    }
    while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back()))) {
        out.pop_back();
    }
    if (out.empty()) {
        return "";
    }
    if (out.find('"') != std::string::npos ||
        out.find('\n') != std::string::npos ||
        out.find('\r') != std::string::npos) {
        return "";
    }
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

QStringList QemuArguments::build(const QemuConfigParameters& params) {
    QStringList args;

    if (!params.biosPath.empty()) {
        args << "-L" << QString::fromStdString(params.biosPath);
    }

    args << "-M" << QString::fromStdString(params.machine);
    const int tbSizeMb = (params.tcgTbSizeMb >= 256 && params.tcgTbSizeMb <= 4096)
                             ? params.tcgTbSizeMb
                             : 1024;
    if (params.enableMttcg && !params.smp.empty() && params.smp != "1") {
        args << "-accel" << QString("tcg,thread=multi,tb-size=%1").arg(tbSizeMb);
    } else if (params.tcgTbSizeMb > 0) {
        args << "-accel" << QString("tcg,tb-size=%1").arg(tbSizeMb);
    }
    args << "-cpu" << QString::fromStdString(params.cpu);
    if (!params.smp.empty()) {
        args << "-smp" << QString::fromStdString(params.smp);
    }
    args << "-m" << QString::fromStdString(params.memory);
    if (params.enableBalloon) {
        args << "-device" << "virtio-balloon-pci,id=balloon0,deflate-on-oom=on";
    }

    if (params.nographic) {
        args << "-nographic";
    } else if (params.enableVnc) {
        if (!params.displayDevice.empty()) {
            if (params.displayDevice == "virtio-gpu-gl-pci") {
                const int w = params.displayWidth > 0 ? params.displayWidth : 720;
                const int h = params.displayHeight > 0 ? params.displayHeight : 1560;
                args << "-device" << QString("virtio-gpu-gl-pci,xres=%1,yres=%2").arg(w).arg(h);
                args << "-display" << "egl-headless";
            } else {
                args << "-device" << QString::fromStdString(params.displayDevice);
            }
        }
        args << "-vnc" << QString::fromStdString(params.vncAddress);
    }

    if (!params.kernelPath.empty()) {
        args << "-kernel" << QString::fromStdString(params.kernelPath);
    }

    if (!params.ramdiskPath.empty()) {
        args << "-initrd" << QString::fromStdString(params.ramdiskPath);
    }

    if (!params.dtbPath.empty()) {
        args << "-dtb" << QString::fromStdString(params.dtbPath);
    }


    // Redirect serial logs to stdio, and tell guest kernel to output to the virt serial controller
    if (!params.cmdline.empty()) {
        args << "-append" << QString::fromStdString(params.cmdline);
    } else {
        args << "-append" << "console=ttyAMA0 earlycon=pl011,0x09000000 printk.devkmsg=on";
    }

    args << "-serial" << "stdio";

    // Stage 5: Runtime logging configuration (NORMAL mode emits no extra logging)
    const std::string loggingMode = normalizeLoggingMode(params.logging.mode);
    if (loggingMode == "diagnostic") {
        if (params.logging.supportsDeviceLogLevels) {
            const int sdhciLevel = normalizeLogLevel(params.logging.sdhciLogLevel);
            const int dispccLevel = normalizeLogLevel(params.logging.dispccLogLevel);
            const int gicLevel = normalizeLogLevel(params.logging.gicLogLevel);
            const int ufsLevel = normalizeLogLevel(params.logging.ufsLogLevel);
            if (sdhciLevel > 0) {
                args << "-global" << QString("qcom-sdhci-msm.log-level=%1").arg(sdhciLevel);
            }
            if (dispccLevel > 0) {
                args << "-global" << QString("qcom-dispcc-sm6150.log-level=%1").arg(dispccLevel);
            }
            if (gicLevel > 0) {
                args << "-global" << QString("arm-gicv3.log-level=%1").arg(gicLevel);
            }
            if (ufsLevel > 0) {
                args << "-global" << QString("qcom-ufshc.log-level=%1").arg(ufsLevel);
            }
        }

        if (params.logging.enablePl011Capture) {
            const std::string capturePath = sanitizeSerialFilePath(params.logging.pl011CapturePath);
            if (!capturePath.empty()) {
                // serial_hd(0) is Qualcomm GENI UART (-serial stdio);
                // serial_hd(1) is PL011 UART0 (0x09000000).
                args << "-serial" << QString("file:%1").arg(QString::fromStdString(capturePath));
            }
        }
    }

    // MMIO trace: log every guest access to an unmapped/unimplemented region.
    // NOTE: -d unimp only captures what QEMU considers "unimplemented". If the
    // target range is mapped as silent RAM, use GDB Z2 watchpoints as fallback.
    if (params.enableMmioTrace) {
        args << "-d" << "int,unimp,guest_errors" << "-D" << "qemu_trace.log";
    }


    // DTB dump: QEMU writes its generated DTB to disk and exits.
    // Decompile with: dtc -I dtb -O dts qemu_generated.dtb
    if (params.enableDtbDump) {
        args << "-dumpdtb" << "qemu_generated.dtb";
    }

    // Network: user-mode + host-to-guest port forwarding for input_bridge TCP server.
    // input_bridge inside the guest listens on :7777. We forward host port
    // params.inputBridgeHostPort → guest :7777 so the Qt host can send key events.
    if (params.enableInputBridge) {
        const bool useTap = params.networkBackend == "tap" &&
                            !params.tapAdapterName.empty() &&
                            params.tapAdapterName.find_first_of(",\r\n") == std::string::npos;
        if (useTap) {
            const QString adapter = QString::fromStdString(params.tapAdapterName);
            // Use a single TAP NIC in TAP mode. Adding a second restricted SLIRP
            // control NIC causes Android netd to install `lookup eth0` for fwmark 0
            // (sending replies to 10.0.2.2 out TAP instead of SLIRP) and makes
            // EthernetTracker flap on eth1. The host connects directly to the
            // guest TAP lease IP (e.g. 192.168.137.10) for :7777/:7778/:5555.
            args << "-netdev" << QString("tap,id=net0,ifname=%1").arg(adapter)
                 << "-device" << "virtio-net-pci,netdev=net0,mac=52:54:00:12:34:56";
        } else {
            const QString netdevArg = QString("user,id=net0,hostfwd=tcp::%1-:7777,hostfwd=tcp::%2-:7778,hostfwd=tcp::5555-:5555,hostfwd=tcp::%3-:7779")
                                          .arg(params.inputBridgeHostPort)
                                          .arg(params.inputSyncHostPort)
                                          .arg(params.notificationHostPort);
            args << "-netdev" << netdevArg
                 << "-device" << "virtio-net-pci,netdev=net0";
        }
    }

#ifndef CUSTOM_ANDROID_NO_LOGGING
    if (params.diskImagePath.find("fast") != std::string::npos ||
        params.ramdiskPath.find("fast") != std::string::npos ||
        params.ramdiskPath.find("virtio_gpu") != std::string::npos) {
        QDir appDir(core::RuntimeAssetManifest::runtimeDirectory());
        appDir.mkpath("logs");
        const QString guestLogPath = QDir::fromNativeSeparators(
            appDir.filePath("logs/guest_logcat.log"));
        args << "-device" << "virtio-serial-pci"
             << "-chardev" << QString("file,id=log0,path=%1").arg(guestLogPath)
             << "-device" << "virtconsole,chardev=log0";
    }
#endif

    // Phase 11.2: Attach system.img and vendor.img as virtio-blk-device (MMIO)
    if (!params.systemImagePath.empty()) {
        args << "-drive" << QString("file=%1,format=raw,if=none,id=sys0,readonly=on").arg(QString::fromStdString(params.systemImagePath))
             << "-device" << "virtio-blk-device,drive=sys0";
    }
    if (!params.vendorImagePath.empty()) {
        args << "-drive" << QString("file=%1,format=raw,if=none,id=vnd0,readonly=on").arg(QString::fromStdString(params.vendorImagePath))
             << "-device" << "virtio-blk-device,drive=vnd0";
    }

    // Primary eMMC / VirtIO block storage
    if (!params.diskImagePath.empty()) {
        if (params.useVirtioBlk) {
            args << "-drive" << QString("file=%1,if=none,format=qcow2,id=emmc0,cache=writeback,aio=threads").arg(QString::fromStdString(params.diskImagePath))
                 << "-device" << "virtio-blk-pci,drive=emmc0";
        } else {
            args << "-drive" << QString("file=%1,if=sd,index=0,format=qcow2,id=emmc0,cache=writeback,aio=threads").arg(QString::fromStdString(params.diskImagePath));
        }
    }

    // The SD-card model enforces guest write protection. The block backend
    // stays writable because this QEMU version rejects readonly SD backends.
    if (!params.removableSdImagePath.empty()) {
        args << "-drive" << QString("file=%1,if=sd,index=1,format=raw,id=sd1,cache=writeback,aio=threads")
                                  .arg(QString::fromStdString(params.removableSdImagePath));
    }

    // Instant checkpoint resume
    if (!params.loadVmSnapshot.empty()) {
        args << "-loadvm" << QString::fromStdString(params.loadVmSnapshot);
    }

    if (params.enableQmp) {
        args << "-qmp" << QString("tcp:127.0.0.1:%1,server,nowait").arg(params.qmpPort);
    }

    if (!params.extraArgs.empty()) {
        QString extra = QString::fromStdString(params.extraArgs);
        QStringList extraParts = extra.split(' ', Qt::SkipEmptyParts);
        auto isManagedLogGlobal = [](const QString& val) {
            return val.startsWith("qcom-sdhci-msm.log-level=") ||
                   val.startsWith("qcom-dispcc-sm6150.log-level=") ||
                   val.startsWith("arm-gicv3.log-level=") ||
                   val.startsWith("qcom-ufshc.log-level=");
        };
        for (int i = 0; i < extraParts.size(); ++i) {
            const QString& tok = extraParts[i];
            if (tok == "-serial") {
                if (i + 1 < extraParts.size()) {
                    ++i; // Skip conflicting -serial <arg>
                }
                continue;
            }
            if (tok == "-global" && i + 1 < extraParts.size() &&
                isManagedLogGlobal(extraParts[i + 1])) {
                ++i; // Skip conflicting -global <dev>.log-level=...
                continue;
            }
            args << tok;
        }
    }

    return args;
}
