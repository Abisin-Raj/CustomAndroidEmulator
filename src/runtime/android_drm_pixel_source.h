#pragma once

#include "pixel_source.h"
#include "ubwc_decoder.h"
#include "screen_stitching_engine.h"
#include "screen_pipeline.h"
#include "qmp_session.h"
#include <vector>
#include <string>
#include <chrono>
#include <atomic>
#include <memory>
#include <functional>

namespace emulator::runtime {

struct ScatterlistSegment {
    uint64_t gpa{0};
    size_t length{0};
    size_t buffer_offset{0};
};

struct UbwcGeometry {
    uint32_t aligned_width{1088};
    uint32_t aligned_height{2352};
    uint32_t visible_width{1080};
    uint32_t visible_height{2340};
    uint32_t bytes_per_pixel{4};

    uint32_t tile_w{16};
    uint32_t tile_h{4};
    uint32_t tile_bytes{256}; // 16 * 4 * 4

    uint32_t tiles_x{68};     // 1088 / 16
    uint32_t tiles_y{588};    // 2352 / 4
    uint32_t total_tiles{39984};

    size_t meta_header_size{77824}; // 19 * 4096
    size_t payload_size{10235904};  // 39984 * 256
    size_t total_raw_size{10313728}; // 0x9D6000
};

class AndroidDrmPixelSource : public IPixelSource {
public:
    enum class SourceMode {
        STORED_RAW_UBWC,    // Loads raw 10,313,728-byte buffer (or pre-rendered raw buffer) from file
        PM4_PIPELINE,       // Renders and stitches 85-bin frame from PM4 replay & authentic VBOs
        SYNTHETIC_UBWC,     // Generates dynamic 60fps UBWC macro-tiled frames
        LIVE_QMP_MEMORY     // Connects to live QEMU guest physical memory via QMP
    };

    explicit AndroidDrmPixelSource(SourceMode mode = SourceMode::STORED_RAW_UBWC,
                                   const std::string& raw_buffer_path = "scratch/raw_framebuffer_ubwc.bin",
                                   double target_fps = 60.0);
    ~AndroidDrmPixelSource() override;

    bool Initialize() override;
    void Shutdown() override;
    bool AcquireFrame(PixelFrame& out_frame, std::chrono::milliseconds timeout) override;

    std::string GetName() const override { return "AndroidDrmPixelSource (UBWC)"; }
    uint32_t GetDefaultWidth() const override { return geometry_.visible_width; }
    uint32_t GetDefaultHeight() const override { return geometry_.visible_height; }
    double GetTargetFps() const override { return target_fps_; }

    // UBWC De-Tiler Engine (Public static for unit testing & reuse)
    static bool DeTileUbwc(const uint8_t* raw_ubwc, size_t raw_len,
                           std::vector<uint8_t>& out_linear_bgra,
                           const UbwcGeometry& geom = UbwcGeometry(),
                           bool convert_to_bgra = true);

    // UBWC Encoder Engine (Generates macro-tiled frames for testing & validation)
    static bool EncodeLinearToUbwc(const uint8_t* linear_rgba, size_t linear_len,
                                   std::vector<uint8_t>& out_raw_ubwc,
                                   const UbwcGeometry& geom = UbwcGeometry());

    // Source configuration
    void SetRawBufferPath(const std::string& path);
    void SetMode(SourceMode mode) { mode_ = mode; }
    SourceMode GetMode() const { return mode_; }

    // QMP live guest memory configuration
    void SetQmpEndpoint(const std::string& host = "127.0.0.1", uint16_t port = 4444, uint64_t target_gpa = 0x128200000ULL);
    void SetQmpSession(std::shared_ptr<QmpSession> session, uint64_t target_gpa = 0x128200000ULL);
    void SetScatterlist(const std::vector<ScatterlistSegment>& segments);
    bool LoadScatterlistJson(const std::string& json_path);
    const std::vector<ScatterlistSegment>& GetScatterlist() const { return scatterlist_; }
    bool IsQmpConnected() const;
    uint64_t GetTargetGpa() const { return target_gpa_; }
    void SetLiveSnapshotPath(const std::string& path) { live_snapshot_path_ = path; }

    const std::string& GetLastSha256() const { return last_sha256_; }

private:
    void GenerateSyntheticUbwcFrame(std::vector<uint8_t>& out_raw, uint64_t frame_id);
    bool FetchAndDecodeLiveQmpFrame();
    bool ReadGuestBytes(uint64_t gpa, size_t size, const std::string& scratch_path,
                        std::vector<uint8_t>& out_bytes, int timeout_ms = 500) const;
    uint64_t ResolveOffsetToGpa(size_t buffer_offset) const;

    SourceMode mode_{SourceMode::STORED_RAW_UBWC};
    std::string raw_buffer_path_;
    double target_fps_{60.0};
    UbwcGeometry geometry_;

    // Live QMP session management
    std::shared_ptr<QmpSession> qmp_session_;
    std::string qmp_host_{"127.0.0.1"};
    uint16_t qmp_port_{4444};
    uint64_t target_gpa_{0x128200000ULL};
    std::vector<ScatterlistSegment> scatterlist_;
    std::string live_snapshot_path_{"scratch/live_qmp_scanout.bin"};
    uint32_t last_header_crc_{0};
    bool has_live_crc_{false};
    bool fallback_loaded_{false};

    std::atomic<bool> initialized_{false};
    uint64_t frame_counter_{0};
    std::chrono::steady_clock::time_point start_time_;
    std::chrono::steady_clock::time_point last_frame_time_;

    std::vector<uint8_t> cached_raw_buffer_;
    std::vector<uint8_t> decoded_frame_buffer_;
    std::string last_sha256_;
};

} // namespace emulator::runtime
