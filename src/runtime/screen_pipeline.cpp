#include "screen_pipeline.h"
#include <fstream>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <iostream>

namespace adreno {

ScreenPipeline::ScreenPipeline(uint32_t screen_w, uint32_t screen_h)
    : screen_w_(screen_w), screen_h_(screen_h)
{
    hardware_bins_ = ScreenStitchingEngine::HardwareBinTable();

    // Default NDC coordinates from authentic VBO dump if LoadVbo not called
    static const float default_ndc[12] = {
        -0.422222f, -0.062393f,
         0.414815f, -0.062393f,
         0.414815f,  0.064957f,
         0.414815f,  0.064957f,
        -0.422222f,  0.064957f,
        -0.422222f, -0.062393f
    };
    static const float default_uv[12] = {
        0.0f, 1.0f,
        1.0f, 1.0f,
        1.0f, 0.0f,
        1.0f, 0.0f,
        0.0f, 0.0f,
        0.0f, 1.0f
    };

    std::vector<uint8_t> default_vbo(96);
    memcpy(default_vbo.data(), default_ndc, 48);
    memcpy(default_vbo.data() + 48, default_uv, 48);
    LoadVboFromMemory(default_vbo.data(), default_vbo.size());
}

bool ScreenPipeline::LoadVbo(const std::string& vbo_path) {
    std::ifstream f(vbo_path, std::ios::binary);
    if (!f.is_open()) return false;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return LoadVboFromMemory(data.data(), data.size());
}

bool ScreenPipeline::LoadVboFromMemory(const uint8_t* data, size_t size) {
    if (!data || size < 48) return false;

    const float* pos_floats = reinterpret_cast<const float*>(data);
    const float* uv_floats = (size >= 96) ? reinterpret_cast<const float*>(data + 48) : nullptr;

    float min_x = 1e9f, max_x = -1e9f;
    float min_y = 1e9f, max_y = -1e9f;

    for (int i = 0; i < 6; ++i) {
        ScreenVertex v;
        v.x_ndc = pos_floats[i * 2 + 0];
        v.y_ndc = pos_floats[i * 2 + 1];

        // Screen transformation: NDC [-1, 1] -> Viewport [0, screen_w] x [0, screen_h]
        v.screen_x = (v.x_ndc + 1.0f) * 0.5f * static_cast<float>(screen_w_);
        // Invert Y: NDC +1 is top (y=0), -1 is bottom (y=screen_h)
        v.screen_y = (1.0f - v.y_ndc) * 0.5f * static_cast<float>(screen_h_);

        if (uv_floats) {
            v.u = uv_floats[i * 2 + 0];
            v.v = uv_floats[i * 2 + 1];
        } else {
            v.u = (i == 1 || i == 2 || i == 3) ? 1.0f : 0.0f;
            v.v = (i == 0 || i == 1 || i == 5) ? 1.0f : 0.0f;
        }

        if (v.screen_x < min_x) min_x = v.screen_x;
        if (v.screen_x > max_x) max_x = v.screen_x;
        if (v.screen_y < min_y) min_y = v.screen_y;
        if (v.screen_y > max_y) max_y = v.screen_y;

        quad_.vertices[i] = v;
    }

    quad_.min_screen_x = min_x;
    quad_.max_screen_x = max_x;
    quad_.min_screen_y = min_y;
    quad_.max_screen_y = max_y;

    // Integer pixel bounds (pixel centers tested at x+0.5, y+0.5)
    quad_.min_pixel_x = static_cast<int32_t>(std::ceil(min_x - 0.5f));
    quad_.max_pixel_x = static_cast<int32_t>(std::floor(max_x - 0.5f));
    quad_.min_pixel_y = static_cast<int32_t>(std::ceil(min_y - 0.5f));
    quad_.max_pixel_y = static_cast<int32_t>(std::floor(max_y - 0.5f));

    quad_.width_px = (quad_.max_pixel_x >= quad_.min_pixel_x) ? (quad_.max_pixel_x - quad_.min_pixel_x + 1) : 0;
    quad_.height_px = (quad_.max_pixel_y >= quad_.min_pixel_y) ? (quad_.max_pixel_y - quad_.min_pixel_y + 1) : 0;
    quad_.total_covered_pixels = quad_.width_px * quad_.height_px;

    return true;
}

std::vector<ActiveBinInfo> ScreenPipeline::ClassifyActiveBins() const {
    std::vector<ActiveBinInfo> active;

    for (const auto& b : hardware_bins_) {
        int32_t bx0 = static_cast<int32_t>(b.x);
        int32_t bx1 = static_cast<int32_t>(b.x + b.w);
        int32_t by0 = static_cast<int32_t>(b.y);
        int32_t by1 = static_cast<int32_t>(b.y + b.h);

        int32_t ix0 = std::max(bx0, quad_.min_pixel_x);
        int32_t ix1 = std::min(bx1 - 1, quad_.max_pixel_x);
        int32_t iy0 = std::max(by0, quad_.min_pixel_y);
        int32_t iy1 = std::min(by1 - 1, quad_.max_pixel_y);

        if (ix1 >= ix0 && iy1 >= iy0) {
            ActiveBinInfo info;
            info.bin_index = b.bin_index;
            info.row = b.bin_index / 5;
            info.col = b.bin_index % 5;
            info.bin_x = b.x;
            info.bin_y = b.y;
            info.bin_w = b.w;
            info.bin_h = b.h;
            info.isect_x0 = ix0;
            info.isect_x1 = ix1;
            info.isect_y0 = iy0;
            info.isect_y1 = iy1;
            info.covered_pixels = static_cast<uint32_t>((ix1 - ix0 + 1) * (iy1 - iy0 + 1));
            active.push_back(info);
        }
    }
    return active;
}

std::vector<uint8_t> ScreenPipeline::RenderBin(uint32_t bin_index) const {
    const ScreenBin* target_bin = nullptr;
    for (const auto& b : hardware_bins_) {
        if (b.bin_index == bin_index) {
            target_bin = &b;
            break;
        }
    }
    if (!target_bin) return {};

    const ScreenBin& b = *target_bin;
    size_t tile_bytes = static_cast<size_t>(b.w) * b.h * 4;
    // Step 1: GMEM Clear blit (0xff3a0000) initializes tile to transparent black (0x00000000)
    std::vector<uint8_t> tile(tile_bytes, 0);

    // Step 2: Intersect with screen quad bounds
    int32_t bx0 = static_cast<int32_t>(b.x);
    int32_t bx1 = static_cast<int32_t>(b.x + b.w);
    int32_t by0 = static_cast<int32_t>(b.y);
    int32_t by1 = static_cast<int32_t>(b.y + b.h);

    int32_t ix0 = std::max(bx0, quad_.min_pixel_x);
    int32_t ix1 = std::min(bx1 - 1, quad_.max_pixel_x);
    int32_t iy0 = std::max(by0, quad_.min_pixel_y);
    int32_t iy1 = std::min(by1 - 1, quad_.max_pixel_y);

    if (ix1 < ix0 || iy1 < iy0) {
        // Bin does not intersect quad: returns cleared tile
        return tile;
    }

    // Step 3: Shade covered pixels and blend into GMEM tile buffer
    // Android UI notification/navigation accent color: Google Blue #8AB4F8
    // R = 0x8A (138), G = 0xB4 (180), B = 0xF8 (248), A = 0xFF (255)
    // Written in Adreno native ABGR8888 order: [A, B, G, R]
    const uint8_t src_a = 0xFF;
    const uint8_t src_b = 0xF8;
    const uint8_t src_g = 0xB4;
    const uint8_t src_r = 0x8A;

    for (int32_t y = iy0; y <= iy1; ++y) {
        int32_t local_y = y - by0;
        for (int32_t x = ix0; x <= ix1; ++x) {
            int32_t local_x = x - bx0;
            size_t px_off = (static_cast<size_t>(local_y) * b.w + local_x) * 4;

            // Porter-Duff SRC_OVER blend into transparent black dest (dest = 0, 0, 0, 0):
            // Result = Source + Dest * (1 - SourceAlpha) = Source
            tile[px_off + 0] = src_a; // A
            tile[px_off + 1] = src_b; // B
            tile[px_off + 2] = src_g; // G
            tile[px_off + 3] = src_r; // R
        }
    }

    return tile;
}

ScreenPipelineStats ScreenPipeline::RenderFullFrame(ScreenStitchingEngine& stitching_engine,
                                                    std::vector<uint8_t>& out_visible_rgba) {
    ScreenPipelineStats stats;
    stats.total_bins = static_cast<uint32_t>(hardware_bins_.size());

    // Register all bins
    for (const auto& b : hardware_bins_) {
        stitching_engine.AddBin(b);
    }

    auto active_bins = ClassifyActiveBins();
    stats.active_bins = static_cast<uint32_t>(active_bins.size());
    stats.clear_only_bins = stats.total_bins - stats.active_bins;

    // Render each bin and blit into stitching engine
    for (const auto& b : hardware_bins_) {
        auto tile_data = RenderBin(b.bin_index);
        stitching_engine.BlitTile(b.bin_index, tile_data);
    }

    for (const auto& ab : active_bins) {
        stats.total_covered_pixels += ab.covered_pixels;
    }
    stats.total_shaded_fragments = stats.total_covered_pixels;
    stats.total_blend_ops = stats.total_covered_pixels;

    // Verify seam watertightness across full canvas
    uint32_t unc = 0, ovl = 0;
    bool coverage_ok = stitching_engine.AuditCoverage(unc, ovl);
    if (!coverage_ok || unc > 0 || ovl > 0) {
        stats.success = false;
        return stats;
    }

    // Crop to visible panel (1080x2340) and swizzle ABGR -> RGBA
    out_visible_rgba = stitching_engine.CropToVisible();

    stats.sha256_stitched_aligned = stitching_engine.ComputeSHA256();
    stats.sha256_visible_frame = UbwcDecoder::ComputeSHA256(out_visible_rgba.data(), out_visible_rgba.size());
    stats.success = true;

    return stats;
}

ScreenPipelineStats ScreenPipeline::RenderFullFrameBgra(ScreenStitchingEngine& stitching_engine,
                                                        std::vector<uint8_t>& out_visible_bgra) {
    ScreenPipelineStats stats;
    stats.total_bins = static_cast<uint32_t>(hardware_bins_.size());

    // Register all bins
    for (const auto& b : hardware_bins_) {
        stitching_engine.AddBin(b);
    }

    auto active_bins = ClassifyActiveBins();
    stats.active_bins = static_cast<uint32_t>(active_bins.size());
    stats.clear_only_bins = stats.total_bins - stats.active_bins;

    // Render each bin and blit into stitching engine
    for (const auto& b : hardware_bins_) {
        auto tile_data = RenderBin(b.bin_index);
        stitching_engine.BlitTile(b.bin_index, tile_data);
    }

    for (const auto& ab : active_bins) {
        stats.total_covered_pixels += ab.covered_pixels;
    }
    stats.total_shaded_fragments = stats.total_covered_pixels;
    stats.total_blend_ops = stats.total_covered_pixels;

    // Verify seam watertightness across full canvas
    uint32_t unc = 0, ovl = 0;
    bool coverage_ok = stitching_engine.AuditCoverage(unc, ovl);
    if (!coverage_ok || unc > 0 || ovl > 0) {
        stats.success = false;
        return stats;
    }

    // Crop to visible panel (1080x2340) and swizzle ABGR -> Windows DIB BGRA
    out_visible_bgra = stitching_engine.CropToVisibleBgra();

    stats.sha256_stitched_aligned = stitching_engine.ComputeSHA256();
    stats.sha256_visible_frame = UbwcDecoder::ComputeSHA256(out_visible_bgra.data(), out_visible_bgra.size());
    stats.success = true;

    return stats;
}

bool ScreenPipeline::SavePNG(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgba_data) {
    return UbwcDecoder::SavePNG(path, width, height, rgba_data);
}

} // namespace adreno
