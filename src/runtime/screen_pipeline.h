#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include "adreno_gpu_renderer.h"
#include "screen_stitching_engine.h"

namespace adreno {

// Vertex loaded from authentic VBO (0xff600100)
struct ScreenVertex {
    float x_ndc = 0.0f;
    float y_ndc = 0.0f;
    float screen_x = 0.0f;
    float screen_y = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
};

// 6-vertex quad composed of two triangles
struct ScreenQuad {
    std::array<ScreenVertex, 6> vertices;
    float min_screen_x = 0.0f, max_screen_x = 0.0f;
    float min_screen_y = 0.0f, max_screen_y = 0.0f;
    int32_t min_pixel_x = 0, max_pixel_x = 0;
    int32_t min_pixel_y = 0, max_pixel_y = 0;
    uint32_t width_px = 0;
    uint32_t height_px = 0;
    uint32_t total_covered_pixels = 0;
};

// Active bin classification metadata
struct ActiveBinInfo {
    uint32_t bin_index = 0;
    uint32_t row = 0;
    uint32_t col = 0;
    uint32_t bin_x = 0, bin_y = 0;
    uint32_t bin_w = 0, bin_h = 0;
    int32_t isect_x0 = 0, isect_x1 = 0;
    int32_t isect_y0 = 0, isect_y1 = 0;
    uint32_t covered_pixels = 0;
};

// Pipeline execution metrics
struct ScreenPipelineStats {
    uint32_t total_bins = 85;
    uint32_t active_bins = 0;
    uint32_t clear_only_bins = 0;
    uint64_t total_covered_pixels = 0;
    uint64_t total_shaded_fragments = 0;
    uint64_t total_blend_ops = 0;
    std::string sha256_stitched_aligned;
    std::string sha256_visible_frame;
    bool success = false;
};

class ScreenPipeline {
public:
    explicit ScreenPipeline(uint32_t screen_w = 1080, uint32_t screen_h = 2340);

    // Ingest authentic VBO dump from disk or memory
    bool LoadVbo(const std::string& vbo_path);
    bool LoadVboFromMemory(const uint8_t* data, size_t size);

    // General Adreno A6xx PM4 + IR3 GPU command-stream execution bindings
    void SetGuestMemReader(adreno::gpu::GuestMemReadFn reader);
    void MapMemory(uint64_t gpa, std::vector<uint8_t> data);
    void ClearMappedMemory();
    void SetCommandStream(uint64_t ib1_gpa, uint32_t size_dwords);
    bool HasCustomCommandStream() const { return custom_ib1_gpa_ != 0 && custom_ib1_dwords_ > 0; }
    adreno::gpu::AdrenoGpuRenderer& GpuRenderer() { return renderer_; }

    // Execute an arbitrary PM4 IB1 submission directly to RGBA8888 / BGRA8888
    adreno::gpu::GpuRenderStats ExecuteGpuFrameRgba(uint64_t ib1_gpa, uint32_t size_dwords,
                                                    std::vector<uint8_t>& out_visible_rgba);
    adreno::gpu::GpuRenderStats ExecuteGpuFrameBgra(uint64_t ib1_gpa, uint32_t size_dwords,
                                                    std::vector<uint8_t>& out_visible_bgra);

    // Access parsed quad geometry
    const ScreenQuad& GetQuad() const { return quad_; }

    // Intersect the 85-bin hardware grid against quad bounding box
    std::vector<ActiveBinInfo> ClassifyActiveBins() const;

    // Render a single bin into a local GMEM tile buffer (bin.w * bin.h * 4 bytes, ABGR8888)
    std::vector<uint8_t> RenderBin(uint32_t bin_index) const;

    // Execute full 85-bin pipeline: clears, renders, resolves, and stitches all tiles (RGBA output)
    ScreenPipelineStats RenderFullFrame(ScreenStitchingEngine& stitching_engine,
                                        std::vector<uint8_t>& out_visible_rgba);

    // Execute full 85-bin pipeline: clears, renders, resolves, and stitches all tiles (Windows BGRA output)
    ScreenPipelineStats RenderFullFrameBgra(ScreenStitchingEngine& stitching_engine,
                                            std::vector<uint8_t>& out_visible_bgra);

    // Helper: Export visible RGBA buffer to valid PNG
    static bool SavePNG(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgba_data);

private:
    void RecomputeQuadMetrics();
    std::vector<uint32_t> BuildQuadPm4Stream(uint64_t vbo_pos_gpa, uint64_t vbo_uv_gpa,
                                             uint64_t vs_gpa, uint64_t fs_gpa, uint64_t cbuf_gpa) const;
    void PrepareDefaultGpuScene(adreno::gpu::AdrenoGpuRenderer& target, std::vector<uint32_t>& out_pm4) const;

    uint32_t screen_w_;
    uint32_t screen_h_;
    ScreenQuad quad_;
    std::vector<ScreenBin> hardware_bins_;
    mutable adreno::gpu::AdrenoGpuRenderer renderer_;
    uint64_t custom_ib1_gpa_{0};
    uint32_t custom_ib1_dwords_{0};
};

} // namespace adreno
