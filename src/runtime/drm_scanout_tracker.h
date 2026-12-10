#pragma once

#include "android_drm_pixel_source.h"
#include "qmp_session.h"
#include <cstdint>
#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace emulator::runtime {

struct DiscoveredPlaneInfo {
    uint64_t phys_offset{0x40000000ULL};
    uint64_t crtc_ptr{0};
    uint64_t plane_ptr{0};
    uint32_t plane_idx{0};
    uint64_t last_fb_ptr{0};
    AndroidDrmPixelSource::ScanoutConfig scanout_config;
    std::vector<ScatterlistSegment> scatterlist;
};

// Tracks live SM6150 SDE DRM primary display plane and swapchain framebuffers.
// Uses a one-shot GDB breakpoint at sde_crtc_atomic_begin to locate the active
// plane pointer on cold boot, then tracks framebuffer swaps purely via QMP pmemsave.
class DrmScanoutTracker {
public:
    explicit DrmScanoutTracker(std::string scratch_dir = "scratch");

    bool DiscoverWithGdb(const std::string& gdb_host,
                         uint16_t gdb_port,
                         QmpSession& qmp,
                         AndroidDrmPixelSource& source,
                         int wait_seconds = 120,
                         const std::atomic<bool>* cancel = nullptr);

    bool PollAndConfigureActiveFb(QmpSession& qmp, AndroidDrmPixelSource& source);
    bool LoadPlaneStateJson(const std::string& json_path, AndroidDrmPixelSource& source);

    bool IsDiscovered() const;
    DiscoveredPlaneInfo GetDiscoveredPlane() const;
    void Reset();

    static bool IsLinearKva(uint64_t va);
    static bool IsKernelImageVa(uint64_t va);
    uint64_t KvaToPhys(uint64_t va) const;
    uint64_t PagePtrToPhys(uint64_t page_ptr, uint32_t sg_offset) const;

private:
    struct FbDescriptor {
        uint64_t fb_ptr{0};
        AndroidDrmPixelSource::ScanoutConfig config;
        std::vector<ScatterlistSegment> scatterlist;
        bool valid{false};
    };

    bool ReadPhysBytes(QmpSession& qmp, uint64_t gpa, size_t size, std::vector<uint8_t>& out);
    bool ReadPhysU32(QmpSession& qmp, uint64_t gpa, uint32_t& out);
    bool ReadPhysU64(QmpSession& qmp, uint64_t gpa, uint64_t& out);
    bool ReadKvaU32(QmpSession& qmp, uint64_t kva, uint32_t& out);
    bool ReadKvaU64(QmpSession& qmp, uint64_t kva, uint64_t& out);

    bool ParseFramebuffer(QmpSession& qmp, uint64_t fb_ptr, FbDescriptor& out_desc);
    bool SelectActivePlaneFromCrtc(QmpSession& qmp, uint64_t crtc_ptr, DiscoveredPlaneInfo& out_info);

    std::string scratch_dir_;
    mutable std::mutex mutex_;
    bool discovered_{false};
    DiscoveredPlaneInfo plane_;
    std::unordered_map<uint64_t, FbDescriptor> fb_cache_;
};

} // namespace emulator::runtime
