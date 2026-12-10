#pragma once
#include <string>

class QemuDetector {
public:
    /**
     * @brief Finds the path to the qemu-system-aarch64 executable.
     *        It checks the local settings, search in the environment PATH,
     *        and scans common folders on Windows.
     * @return Absolute path to the binary, or empty if not found.
     */
    static std::string detectQemuPath();
    static std::string detectNativeSdQemuPath();

    /**
     * @brief Probes the QEMU binary to verify whether Stage 1-3 device
     *        log-level QOM properties (e.g., qcom-sdhci-msm.log-level,
     *        arm-gicv3.log-level) are supported.
     */
    static bool supportsDeviceLogging(const std::string& qemuPath);
};
