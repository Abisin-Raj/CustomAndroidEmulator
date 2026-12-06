#include "qemu_backend/qemu_arguments.h"
#include <QString>

QStringList QemuArguments::build(const QemuConfigParameters& params) {
    QStringList args;

    if (!params.biosPath.empty()) {
        args << "-L" << QString::fromStdString(params.biosPath);
    }

    args << "-M" << QString::fromStdString(params.machine);
    if (params.enableMttcg && !params.smp.empty() && params.smp != "1") {
        args << "-accel" << "tcg,thread=multi,tb-size=2048";
    }
    args << "-cpu" << QString::fromStdString(params.cpu);
    if (!params.smp.empty()) {
        args << "-smp" << QString::fromStdString(params.smp);
    }
    args << "-m" << QString::fromStdString(params.memory);

    if (params.nographic) {
        args << "-nographic";
    } else if (params.enableVnc) {
        if (!params.displayDevice.empty()) {
            if (params.displayDevice == "virtio-gpu-gl-pci") {
                args << "-device" << "virtio-gpu-gl-pci,xres=1080,yres=2340";
                args << "-display" << "sdl,gl=on";
            } else {
                args << "-device" << QString::fromStdString(params.displayDevice);
                args << "-vnc" << QString::fromStdString(params.vncAddress);
            }
        } else {
            args << "-vnc" << QString::fromStdString(params.vncAddress);
        }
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
        QString netdevArg = QString("user,id=net0,hostfwd=tcp::%1-:7777").arg(params.inputBridgeHostPort);
        args << "-netdev" << netdevArg << "-device" << "virtio-net-pci,netdev=net0";
    }

    if (params.diskImagePath.find("fast") != std::string::npos ||
        params.ramdiskPath.find("fast") != std::string::npos ||
        params.ramdiskPath.find("virtio_gpu") != std::string::npos) {
        args << "-device" << "virtio-serial-pci"
             << "-chardev" << "null,id=log0"
             << "-device" << "virtconsole,chardev=log0";
    }

    // Phase 11.2: Attach system.img and vendor.img as virtio-blk-device (MMIO)
    if (!params.systemImagePath.empty()) {
        args << "-drive" << QString("file=%1,format=raw,if=none,id=sys0,readonly=on").arg(QString::fromStdString(params.systemImagePath))
             << "-device" << "virtio-blk-device,drive=sys0";
    }
    if (!params.vendorImagePath.empty()) {
        args << "-drive" << QString("file=%1,format=raw,if=none,id=vnd0,readonly=on").arg(QString::fromStdString(params.vendorImagePath))
             << "-device" << "virtio-blk-device,drive=vnd0";
    }

    // eMMC SDHCI drive overlay
    if (!params.diskImagePath.empty()) {
        args << "-drive" << QString("file=%1,if=sd,format=qcow2,id=emmc0").arg(QString::fromStdString(params.diskImagePath));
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
        args.append(extraParts);
    }

    return args;
}
