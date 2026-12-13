# QEMU Virtualization Integration

This document outlines how CustomAndroidEmulator configures and spawns the QEMU emulator backend on Windows.

---

## 1. Path Discovery Sequence

The `QemuDetector` checks the following sources in order to locate the target `qemu-system-aarch64` binary:
1. **User Custom Configuration**: Reads custom path written to `settings.json` via the Settings UI tab.
2. **Environment Path**: Queries the system `%PATH%` environment variable.
3. **MSYS2 Standard Directory**: Checks `C:\msys64\mingw64\bin\qemu-system-aarch64.exe`.
4. **Program Files Standard Directory**: Checks `C:\Program Files\qemu\qemu-system-aarch64.exe`.

---

## 2. Argument Construction Parameters

To boot generic Android kernels, QEMU is run with parameters mapped by `QemuArguments::build`:

| Flag | Purpose | Source / Mapping |
| --- | --- | --- |
| `-M` | Guest Machine Board Type | Profile `machine` parameter (e.g. `virt`) |
| `-cpu` | Virtual Processor Architecture | Profile `cpu` parameter (e.g. `cortex-a53`) |
| `-m` | RAM Memory size | Profile `memory` parameter (e.g. `1024M`) |
| `-kernel` | Kernel Binary Image File | Extracted temporary physical kernel |
| `-initrd` | Ramdisk Filesystem Image File | Extracted temporary physical ramdisk (if present) |
| `-serial` | Redirect QEMU serial output | Always set to `mon:stdio` for console piping |
| `-append` | Kernel Commandline options | Extracted boot image cmdline augmented by logger flags |
| `-nographic` | Disable display windows | Always enabled for CLI logs capture |

The launcher defaults to QEMU's `user` network backend and the VirtIO NIC. The Settings page can select the experimental Windows TAP backend and set its adapter name (`network_backend` and `tap_adapter_name` in `settings.json`). TAP mode attaches the primary VirtIO NIC to the named TAP adapter. A second restricted user-mode backend retains localhost forwards for the input bridge, input sync, and ADB. It is restricted so Android cannot select it for Internet; TAP remains the only Internet-capable NIC.

For TAP Internet access, a signed TAP-Windows6 adapter must be installed and connected to the host network, for example through Windows Internet Connection Sharing from Wi-Fi to the exact TAP adapter selected in Settings. Configure sharing from an elevated Windows session. If TAP lacks DHCP or a route, Android will have no Internet until that host configuration is fixed; the restricted user-mode NIC remains available only for localhost port forwards. TAP throughput is workload and host dependent; compare it with user mode using the same guest and test endpoint before treating it as an improvement. The current packaged QEMU 9.1 build supports `tap` and `user`, but not `passt`.

---

## 3. Kernel Commandline Augmentations

To force guest kernel prints to be emitted to QEMU's stdout (which our launchers capture in real-time), `KernelCommandLine::build` automatically appends these tracing variables if they are missing:
* **`console=ttyAMA0`**: Directs early console output stream to QEMU's serial virtual console.
* **`earlycon=pl011,0x09000000`**: Tells earlycon to map to standard PrimeCell PL011 UART registers on virt machine boards.
* **`printk.devkmsg=on`**: Enables system init logger output prints.
