#include "drm_scanout_tracker.h"
#include "src/gdb/gdb_session.h"
#include "core/logger.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace emulator::runtime {

namespace {

constexpr uint64_t kCommitHookVa = 0xffffff8008a4f750ULL;   // sde_crtc_atomic_begin
constexpr uint64_t kMemstartAddrVa = 0xffffff800a3bda48ULL; // memstart_addr
constexpr uint64_t kImageBaseVa = 0xffffff8008080000ULL;    // ARM64 nokaslr _text + TEXT_OFFSET
constexpr uint64_t kImageBasePhys = 0x40080000ULL;
constexpr uint64_t kLinearKvaBase = 0xffffffc000000000ULL;
constexpr uint64_t kVmemmapStart = 0xffffffbf00000000ULL;

// SM6150 4.14 kernel struct offsets verified against kernel_kgsl_d8_8.img
constexpr uint64_t kOffCrtcDev = 0x00;
constexpr uint64_t kOffCrtcState = 0x690;
constexpr uint64_t kOffCrtcStatePlaneMask = 0x0c;
constexpr uint64_t kOffDevPlaneList = 0x368;
constexpr uint64_t kOffPlaneHeadDelta = 8;
constexpr uint64_t kOffPlaneIndex = 0x4cc;
constexpr uint64_t kOffPlaneState = 0x4d8;
constexpr uint64_t kOffPlaneStateFb = 0x10;
constexpr uint64_t kOffFbFormatInfo = 0x48;
constexpr uint64_t kOffFbPitch0 = 0x58;
constexpr uint64_t kOffFbModifier = 0x78;
constexpr uint64_t kOffFbWidth = 0x80;
constexpr uint64_t kOffFbHeight = 0x84;
constexpr uint64_t kOffFbGem0 = 0xd0;
constexpr uint64_t kOffGemSgt = 0x130;
constexpr uint64_t kOffSgtSgl = 0x00;
constexpr uint64_t kOffSgtNents = 0x08;
constexpr size_t kSizeofScatterlist = 32;

uint32_t ReadLe32(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

uint64_t ReadLe64(const uint8_t* p) {
    uint64_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

} // namespace

DrmScanoutTracker::DrmScanoutTracker(std::string scratch_dir)
    : scratch_dir_(std::move(scratch_dir)) {
    std::error_code ec;
    std::filesystem::create_directories(scratch_dir_, ec);
}

bool DrmScanoutTracker::IsLinearKva(uint64_t va) {
    return va >= kLinearKvaBase && va < 0xffffffff00000000ULL;
}

bool DrmScanoutTracker::IsKernelImageVa(uint64_t va) {
    return va >= kImageBaseVa && va < kImageBaseVa + 0x04000000ULL;
}

uint64_t DrmScanoutTracker::KvaToPhys(uint64_t va) const {
    if (IsLinearKva(va)) {
        return (va - kLinearKvaBase) + plane_.phys_offset;
    }
    if (IsKernelImageVa(va)) {
        return (va - kImageBaseVa) + kImageBasePhys;
    }
    return 0;
}

uint64_t DrmScanoutTracker::PagePtrToPhys(uint64_t page_ptr, uint32_t sg_offset) const {
    if (page_ptr < kVmemmapStart) {
        return 0;
    }
    uint64_t pfn = (page_ptr - kVmemmapStart) / 64ULL;
    uint64_t gpa = plane_.phys_offset + (pfn << 12) + sg_offset;
    if (gpa < plane_.phys_offset || gpa >= plane_.phys_offset + 0x180000000ULL) {
        return 0;
    }
    return gpa;
}

bool DrmScanoutTracker::ReadPhysBytes(QmpSession& qmp, uint64_t gpa, size_t size, std::vector<uint8_t>& out) {
    if (gpa == 0 || size == 0 || !qmp.IsConnected()) {
        return false;
    }
    const std::string dump_path = (std::filesystem::path(scratch_dir_) / "drm_tracker_probe.bin").string();
    if (!qmp.PmemSave(gpa, size, dump_path, 1000)) {
        return false;
    }
    std::ifstream f(dump_path, std::ios::binary);
    if (!f.is_open()) {
        return false;
    }
    out.resize(size);
    f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
    return f.gcount() == static_cast<std::streamsize>(size);
}

bool DrmScanoutTracker::ReadPhysU32(QmpSession& qmp, uint64_t gpa, uint32_t& out) {
    std::vector<uint8_t> buf;
    if (!ReadPhysBytes(qmp, gpa, 4, buf)) return false;
    out = ReadLe32(buf.data());
    return true;
}

bool DrmScanoutTracker::ReadPhysU64(QmpSession& qmp, uint64_t gpa, uint64_t& out) {
    std::vector<uint8_t> buf;
    if (!ReadPhysBytes(qmp, gpa, 8, buf)) return false;
    out = ReadLe64(buf.data());
    return true;
}

bool DrmScanoutTracker::ReadKvaU32(QmpSession& qmp, uint64_t kva, uint32_t& out) {
    uint64_t gpa = KvaToPhys(kva);
    if (gpa == 0) return false;
    return ReadPhysU32(qmp, gpa, out);
}

bool DrmScanoutTracker::ReadKvaU64(QmpSession& qmp, uint64_t kva, uint64_t& out) {
    uint64_t gpa = KvaToPhys(kva);
    if (gpa == 0) return false;
    return ReadPhysU64(qmp, gpa, out);
}

bool DrmScanoutTracker::ParseFramebuffer(QmpSession& qmp, uint64_t fb_ptr, FbDescriptor& out_desc) {
    if (!IsLinearKva(fb_ptr)) {
        return false;
    }

    // Batch-read 0xf8 bytes of msm_framebuffer / drm_framebuffer in one pmemsave call
    std::vector<uint8_t> fb_raw;
    if (!ReadPhysBytes(qmp, KvaToPhys(fb_ptr), 0xf8, fb_raw)) {
        return false;
    }

    uint64_t fmt_info_ptr = ReadLe64(fb_raw.data() + kOffFbFormatInfo);
    uint32_t pitch0 = ReadLe32(fb_raw.data() + kOffFbPitch0);
    uint64_t modifier = ReadLe64(fb_raw.data() + kOffFbModifier);
    uint32_t width = ReadLe32(fb_raw.data() + kOffFbWidth);
    uint32_t height = ReadLe32(fb_raw.data() + kOffFbHeight);
    uint64_t gem_ptr = ReadLe64(fb_raw.data() + kOffFbGem0);

    if (width < 480 || height < 800 || pitch0 < width * 4 || !IsLinearKva(gem_ptr)) {
        return false;
    }

    uint32_t fourcc = 0x34324241U; // Default 'AB24' (RGBA_8888 LE)
    if (KvaToPhys(fmt_info_ptr) != 0) {
        uint32_t read_fcc = 0;
        if (ReadKvaU32(qmp, fmt_info_ptr, read_fcc) && read_fcc != 0) {
            fourcc = read_fcc;
        }
    }

    uint64_t sgt_ptr = 0;
    if (!ReadKvaU64(qmp, gem_ptr + kOffGemSgt, sgt_ptr) || !IsLinearKva(sgt_ptr)) {
        return false;
    }

    std::vector<uint8_t> sgt_raw;
    if (!ReadPhysBytes(qmp, KvaToPhys(sgt_ptr), 16, sgt_raw)) {
        return false;
    }
    uint64_t sgl_head = ReadLe64(sgt_raw.data() + kOffSgtSgl);
    uint32_t nents = ReadLe32(sgt_raw.data() + kOffSgtNents);
    if (!IsLinearKva(sgl_head) || nents == 0 || nents > 4096) {
        return false;
    }

    std::vector<ScatterlistSegment> segs;
    segs.reserve(nents);
    uint64_t cur_sg = sgl_head;
    size_t running_off = 0;

    for (uint32_t step = 0; step < 4096 && segs.size() < nents; ++step) {
        if (!IsLinearKva(cur_sg)) break;
        std::vector<uint8_t> sg_raw;
        if (!ReadPhysBytes(qmp, KvaToPhys(cur_sg), kSizeofScatterlist, sg_raw)) {
            return false;
        }
        uint64_t plink = ReadLe64(sg_raw.data() + 0x00);
        uint32_t sg_off = ReadLe32(sg_raw.data() + 0x08);
        uint32_t sg_len = ReadLe32(sg_raw.data() + 0x0c);

        bool is_chain = (plink & 1ULL) != 0;
        bool is_end = (plink & 2ULL) != 0;
        uint64_t page_ptr = plink & ~3ULL;

        if (is_chain) {
            cur_sg = page_ptr;
            continue;
        }

        uint64_t seg_gpa = PagePtrToPhys(page_ptr, sg_off);
        if (seg_gpa == 0 || sg_len == 0) {
            return false;
        }

        if (!segs.empty() &&
            segs.back().gpa + segs.back().length == seg_gpa &&
            segs.back().buffer_offset + segs.back().length == running_off) {
            segs.back().length += sg_len;
        } else {
            segs.push_back(ScatterlistSegment{seg_gpa, sg_len, running_off});
        }
        running_off += sg_len;

        if (is_end) {
            break;
        }
        cur_sg += kSizeofScatterlist;
    }

    if (segs.empty()) {
        return false;
    }

    AndroidDrmPixelSource::ScanoutConfig cfg;
    cfg.is_ubwc = (modifier & 1ULL) != 0;
    cfg.visible_width = width;
    cfg.visible_height = height;
    cfg.pitch_bytes = pitch0;
    cfg.fourcc = fourcc;
    if (cfg.is_ubwc) {
        cfg.aligned_width = std::max(width, pitch0 / 4);
        cfg.aligned_height = std::max<uint32_t>(height, ((height + 15) / 16) * 16);
        if (width == 1080 && height == 2340) {
            cfg.aligned_width = 1088;
            cfg.aligned_height = 2352;
        }
    } else {
        cfg.aligned_width = pitch0 / 4;
        cfg.aligned_height = height;
    }

    if (running_off < cfg.ExpectedRawBytes()) {
        return false;
    }

    out_desc.fb_ptr = fb_ptr;
    out_desc.config = cfg;
    out_desc.scatterlist = std::move(segs);
    out_desc.valid = true;
    return true;
}

bool DrmScanoutTracker::SelectActivePlaneFromCrtc(QmpSession& qmp,
                                                  uint64_t crtc_ptr,
                                                  DiscoveredPlaneInfo& out_info) {
    if (!IsLinearKva(crtc_ptr)) {
        return false;
    }

    uint64_t memstart = 0;
    if (ReadKvaU64(qmp, kMemstartAddrVa, memstart) &&
        (memstart & 0x3FFFFFFFULL) == 0 &&
        memstart >= 0x40000000ULL &&
        memstart <= 0xC0000000ULL) {
        plane_.phys_offset = memstart;
    } else {
        plane_.phys_offset = 0x40000000ULL;
    }

    uint64_t dev_ptr = 0;
    uint64_t crtc_state_ptr = 0;
    if (!ReadKvaU64(qmp, crtc_ptr + kOffCrtcDev, dev_ptr) || !IsLinearKva(dev_ptr)) {
        return false;
    }
    if (!ReadKvaU64(qmp, crtc_ptr + kOffCrtcState, crtc_state_ptr) || !IsLinearKva(crtc_state_ptr)) {
        return false;
    }

    uint32_t plane_mask = 0;
    ReadKvaU32(qmp, crtc_state_ptr + kOffCrtcStatePlaneMask, plane_mask);

    uint64_t head = dev_ptr + kOffDevPlaneList;
    uint64_t cur_node = 0;
    if (!ReadKvaU64(qmp, head, cur_node) || !IsLinearKva(cur_node)) {
        return false;
    }

    bool found_candidate = false;
    int best_score = -1;
    DiscoveredPlaneInfo best_info;
    best_info.phys_offset = plane_.phys_offset;
    best_info.crtc_ptr = crtc_ptr;

    for (int iter = 0; iter < 32 && cur_node != head && IsLinearKva(cur_node); ++iter) {
        uint64_t next_node = 0;
        if (!ReadKvaU64(qmp, cur_node, next_node)) {
            break;
        }

        uint64_t plane_ptr = cur_node - kOffPlaneHeadDelta;
        uint32_t plane_idx = 0;
        uint64_t plane_state = 0;
        if (ReadKvaU32(qmp, plane_ptr + kOffPlaneIndex, plane_idx) &&
            ReadKvaU64(qmp, plane_ptr + kOffPlaneState, plane_state) &&
            IsLinearKva(plane_state)) {
            uint64_t st_fb = 0;
            bool active_in_mask = (plane_mask == 0) || ((plane_mask & (1U << (plane_idx & 31))) != 0);
            if (active_in_mask &&
                ReadKvaU64(qmp, plane_state + kOffPlaneStateFb, st_fb) &&
                IsLinearKva(st_fb)) {
                FbDescriptor fb_desc;
                if (ParseFramebuffer(qmp, st_fb, fb_desc)) {
                    int score = static_cast<int>(plane_idx);
                    if (fb_desc.config.visible_width >= 1000 && fb_desc.config.visible_height >= 1900) {
                        score += 1000;
                    }
                    if (!found_candidate || score > best_score) {
                        best_score = score;
                        best_info.plane_ptr = plane_ptr;
                        best_info.plane_idx = plane_idx;
                        best_info.last_fb_ptr = st_fb;
                        best_info.scanout_config = fb_desc.config;
                        best_info.scatterlist = fb_desc.scatterlist;
                        fb_cache_[st_fb] = fb_desc;
                        found_candidate = true;
                    }
                }
            }
        }

        cur_node = next_node;
    }

    if (!found_candidate) {
        return false;
    }
    out_info = std::move(best_info);
    return true;
}

bool DrmScanoutTracker::DiscoverWithGdb(const std::string& gdb_host,
                                        uint16_t gdb_port,
                                        QmpSession& qmp,
                                        AndroidDrmPixelSource& source,
                                        int wait_seconds,
                                        const std::atomic<bool>* cancel) {
    if (!qmp.IsConnected()) {
        return false;
    }

    emulator::gdb::GdbSession gdb;
    bool gdb_ok = false;
    for (int retry = 0; retry < 10; ++retry) {
        if (gdb.Connect(gdb_host, gdb_port)) {
            gdb_ok = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (!gdb_ok) {
        LOG_QEMU_WARN("DrmScanoutTracker: GDB connection to {}:{} failed; scanout discovery is skipped.",
                      gdb_host, gdb_port);
        return false;
    }
    LOG_QEMU_INFO("DrmScanoutTracker: GDB connected on :{}; installing DRM discovery breakpoint.",
                  gdb_port);

    uint64_t hit_crtc_ptr = 0;
    gdb.GetBreakpointManager().SetHitCallback(
        [&](const emulator::gdb::BreakpointInfo&, const emulator::gdb::RegisterSnapshot& regs) {
            if (!regs.x_regs.empty()) {
                hit_crtc_ptr = regs.x_regs[0];
            }
        });

    // Use Z0 (software BP) so QEMU TCG catches sde_crtc commit regardless of which core runs it.
    if (!gdb.AddBreakpoint("sde_crtc_atomic_begin", kCommitHookVa, "One-shot active DRM plane discovery", true)) {
        LOG_QEMU_WARN("DrmScanoutTracker: Could not install DRM discovery breakpoint on :{}.",
                      gdb_port);
        gdb.Disconnect();
        return false;
    }
    LOG_QEMU_INFO("DrmScanoutTracker: DRM discovery breakpoint installed; guest execution continues while waiting.");

    bool found = false;
    // Poll GDB in short intervals so VM shutdown can cancel even an explicit
    // long diagnostic discovery without leaving a worker blocked for minutes.
    constexpr int per_hit_wait = 1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(std::max(1, wait_seconds));

    while ((!cancel || !cancel->load()) &&
           std::chrono::steady_clock::now() < deadline) {
        hit_crtc_ptr = 0;
        auto stop = gdb.ContinueUntilStop(per_hit_wait);
        if (!stop.pc.has_value()) {
            // Re-arm Z0 so TCG translation blocks across all vCPUs catch sde_crtc_atomic_begin.
            gdb.Interrupt();
            gdb.RemoveBreakpoint("sde_crtc_atomic_begin", true);
            gdb.AddBreakpoint("sde_crtc_atomic_begin", kCommitHookVa, "One-shot active DRM plane discovery", true);
            continue;
        }
        if (stop.pc.value() != kCommitHookVa || !IsLinearKva(hit_crtc_ptr)) {
            if (stop.pc.value() == kCommitHookVa) {
                gdb.StepPastBreakpoint(kCommitHookVa, true);
            }
            continue;
        }

        DiscoveredPlaneInfo candidate;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            fb_cache_.clear();
            found = SelectActivePlaneFromCrtc(qmp, hit_crtc_ptr, candidate);
            if (found) {
                plane_ = candidate;
                discovered_ = true;
            }
        }

        if (found) {
            source.SetScanoutConfig(candidate.scanout_config);
            source.SetScatterlist(candidate.scatterlist);
            std::cout << "[+] DrmScanoutTracker: Discovered plane-" << candidate.plane_idx
                      << " @ 0x" << std::hex << candidate.plane_ptr
                      << " (" << std::dec << candidate.scanout_config.visible_width << "x"
                      << candidate.scanout_config.visible_height
                      << ", pitch=" << candidate.scanout_config.pitch_bytes
                      << ", " << (candidate.scanout_config.is_ubwc ? "UBWC" : "LINEAR")
                      << ", segs=" << candidate.scatterlist.size() << ")\n";
            break;
        }

        gdb.StepPastBreakpoint(kCommitHookVa, true);
    }

    if (!found && (!cancel || !cancel->load())) {
        gdb.Interrupt();
        LOG_QEMU_WARN("DrmScanoutTracker: DRM discovery deadline expired after {} seconds.",
                      wait_seconds);
    } else if (!found) {
        gdb.Interrupt();
        LOG_QEMU_INFO("DrmScanoutTracker: DRM discovery cancelled during shutdown.");
    } else {
        LOG_QEMU_INFO("DrmScanoutTracker: DRM scanout discovery completed.");
    }
    gdb.RemoveBreakpoint("sde_crtc_atomic_begin", true);
    gdb.ContinueAsync();
    gdb.Disconnect();
    return found;
}

bool DrmScanoutTracker::PollAndConfigureActiveFb(QmpSession& qmp, AndroidDrmPixelSource& source) {
    if (!qmp.IsConnected()) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!discovered_ || !IsLinearKva(plane_.plane_ptr)) {
        return false;
    }

    uint64_t plane_state = 0;
    uint64_t st_fb = 0;
    if (!ReadKvaU64(qmp, plane_.plane_ptr + kOffPlaneState, plane_state) || !IsLinearKva(plane_state)) {
        return false;
    }
    if (!ReadKvaU64(qmp, plane_state + kOffPlaneStateFb, st_fb) || !IsLinearKva(st_fb)) {
        return false;
    }

    if (st_fb == plane_.last_fb_ptr) {
        return true;
    }

    FbDescriptor desc;
    auto it = fb_cache_.find(st_fb);
    if (it != fb_cache_.end() && it->second.valid) {
        desc = it->second;
    } else {
        if (!ParseFramebuffer(qmp, st_fb, desc) || !desc.valid) {
            return false;
        }
        if (fb_cache_.size() > 16) {
            fb_cache_.clear();
        }
        fb_cache_[st_fb] = desc;
    }

    plane_.last_fb_ptr = st_fb;
    plane_.scanout_config = desc.config;
    plane_.scatterlist = desc.scatterlist;
    source.SetScanoutConfig(desc.config);
    source.SetScatterlist(desc.scatterlist);
    return true;
}

bool DrmScanoutTracker::LoadPlaneStateJson(const std::string& json_path, AndroidDrmPixelSource& source) {
    if (!source.LoadScatterlistJson(json_path)) {
        return false;
    }

    std::ifstream file(json_path);
    if (!file.is_open()) {
        return false;
    }

    auto parse_u64 = [](const nlohmann::json& j, const char* key, uint64_t fallback) -> uint64_t {
        if (!j.contains(key)) return fallback;
        const auto& val = j[key];
        if (val.is_string()) {
            try {
                return std::stoull(val.get<std::string>(), nullptr, 0);
            } catch (...) {
                return fallback;
            }
        }
        if (val.is_number_unsigned()) return val.get<uint64_t>();
        if (val.is_number_integer() && val.get<int64_t>() >= 0) return static_cast<uint64_t>(val.get<int64_t>());
        return fallback;
    };

    try {
        nlohmann::json j = nlohmann::json::parse(file);
        uint64_t plane_ptr = parse_u64(j, "plane_ptr", 0);
        uint64_t phys_offset = parse_u64(j, "phys_offset", 0x40000000ULL);
        uint64_t crtc_ptr = parse_u64(j, "crtc_ptr", 0);
        uint64_t fb_ptr = parse_u64(j, "fb_ptr", 0);
        uint32_t plane_idx = static_cast<uint32_t>(parse_u64(j, "plane_idx", 0));

        if (!IsLinearKva(plane_ptr) || source.GetScatterlist().empty()) {
            return false;
        }

        std::lock_guard<std::mutex> lock(mutex_);
        plane_ = DiscoveredPlaneInfo{};
        plane_.phys_offset = phys_offset;
        plane_.crtc_ptr = crtc_ptr;
        plane_.plane_ptr = plane_ptr;
        plane_.plane_idx = plane_idx;
        plane_.last_fb_ptr = fb_ptr;
        plane_.scanout_config = source.GetScanoutConfig();
        plane_.scatterlist = source.GetScatterlist();
        discovered_ = true;

        fb_cache_.clear();
        if (IsLinearKva(fb_ptr)) {
            FbDescriptor desc;
            desc.fb_ptr = fb_ptr;
            desc.config = plane_.scanout_config;
            desc.scatterlist = plane_.scatterlist;
            desc.valid = true;
            fb_cache_[fb_ptr] = std::move(desc);
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool DrmScanoutTracker::IsDiscovered() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return discovered_;
}

DiscoveredPlaneInfo DrmScanoutTracker::GetDiscoveredPlane() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return plane_;
}

void DrmScanoutTracker::Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    discovered_ = false;
    plane_ = DiscoveredPlaneInfo{};
    fb_cache_.clear();
}

} // namespace emulator::runtime
