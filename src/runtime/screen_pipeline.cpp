#include "screen_pipeline.h"
#include "sha256_util.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace adreno {

namespace {

inline uint32_t MakePkt4(uint32_t reg, uint32_t len) {
    return (4u << 28) | ((reg & 0x3FFFFu) << 8) | (len & 0x7Fu);
}

inline uint32_t MakePkt7(uint32_t opcode, uint32_t len) {
    return (7u << 28) | ((opcode & 0x7Fu) << 16) | (len & 0x7FFFu);
}

uint32_t PngCrc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

uint32_t PngAdler32(const uint8_t* data, size_t len) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void WriteBe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void AppendPngChunk(std::vector<uint8_t>& out, const char tag[4], const std::vector<uint8_t>& data) {
    WriteBe32(out, static_cast<uint32_t>(data.size()));
    size_t tag_pos = out.size();
    out.insert(out.end(), tag, tag + 4);
    out.insert(out.end(), data.begin(), data.end());
    uint32_t crc = PngCrc32(out.data() + tag_pos, 4 + data.size());
    WriteBe32(out, crc);
}

} // namespace

ScreenPipeline::ScreenPipeline(uint32_t screen_w, uint32_t screen_h)
    : screen_w_(screen_w),
      screen_h_(screen_h),
      hardware_bins_(ScreenStitchingEngine::HardwareBinTable()),
      renderer_(screen_w, screen_h) {
    // Authentic VBO coordinates observed at 0xff600100 (Epoch 3)
    static constexpr float kPosNdc[6][2] = {
        {-0.422222f, -0.062393f},
        { 0.414815f, -0.062393f},
        { 0.414815f,  0.064957f},
        {-0.422222f, -0.062393f},
        { 0.414815f,  0.064957f},
        {-0.422222f,  0.064957f}
    };
    static constexpr float kUvs[6][2] = {
        {0.0f, 1.0f},
        {1.0f, 1.0f},
        {1.0f, 0.0f},
        {0.0f, 1.0f},
        {1.0f, 0.0f},
        {0.0f, 0.0f}
    };

    for (size_t i = 0; i < 6; ++i) {
        quad_.vertices[i].x_ndc = kPosNdc[i][0];
        quad_.vertices[i].y_ndc = kPosNdc[i][1];
        quad_.vertices[i].u = kUvs[i][0];
        quad_.vertices[i].v = kUvs[i][1];
    }
    RecomputeQuadMetrics();
}

void ScreenPipeline::RecomputeQuadMetrics() {
    const float vp_x = static_cast<float>(screen_w_) * 0.5f;
    const float vp_y = static_cast<float>(screen_h_) * 0.5f;

    float min_sx = 1e9f, max_sx = -1e9f;
    float min_sy = 1e9f, max_sy = -1e9f;

    for (auto& v : quad_.vertices) {
        v.screen_x = vp_x + v.x_ndc * vp_x;
        v.screen_y = vp_y - v.y_ndc * vp_y;
        min_sx = std::min(min_sx, v.screen_x);
        max_sx = std::max(max_sx, v.screen_x);
        min_sy = std::min(min_sy, v.screen_y);
        max_sy = std::max(max_sy, v.screen_y);
    }

    quad_.min_screen_x = min_sx;
    quad_.max_screen_x = max_sx;
    quad_.min_screen_y = min_sy;
    quad_.max_screen_y = max_sy;

    quad_.min_pixel_x = std::max<int32_t>(0, static_cast<int32_t>(std::floor(min_sx + 0.5f)));
    quad_.max_pixel_x = std::min<int32_t>(static_cast<int32_t>(screen_w_) - 1,
                                          static_cast<int32_t>(std::ceil(max_sx - 0.5f)) - 1);
    if (max_sx - min_sx > 0.0f && static_cast<float>(quad_.max_pixel_x) + 0.5f < max_sx) {
        quad_.max_pixel_x = std::min<int32_t>(static_cast<int32_t>(screen_w_) - 1,
                                              static_cast<int32_t>(std::floor(max_sx - 0.5f)));
    }

    quad_.min_pixel_y = std::max<int32_t>(0, static_cast<int32_t>(std::floor(min_sy + 0.5f)));
    quad_.max_pixel_y = std::min<int32_t>(static_cast<int32_t>(screen_h_) - 1,
                                          static_cast<int32_t>(std::floor(max_sy - 0.5f)));

    quad_.width_px = (quad_.max_pixel_x >= quad_.min_pixel_x)
                         ? static_cast<uint32_t>(quad_.max_pixel_x - quad_.min_pixel_x + 1)
                         : 0u;
    quad_.height_px = (quad_.max_pixel_y >= quad_.min_pixel_y)
                          ? static_cast<uint32_t>(quad_.max_pixel_y - quad_.min_pixel_y + 1)
                          : 0u;
    quad_.total_covered_pixels = quad_.width_px * quad_.height_px;
}

bool ScreenPipeline::LoadVbo(const std::string& vbo_path) {
    std::ifstream f(vbo_path, std::ios::binary);
    if (!f.is_open()) return false;
    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return LoadVboFromMemory(buf.data(), buf.size());
}

bool ScreenPipeline::LoadVboFromMemory(const uint8_t* data, size_t size) {
    if (!data || size < 96) return false;
    for (size_t i = 0; i < 6; ++i) {
        float x = 0.0f, y = 0.0f;
        std::memcpy(&x, data + i * 8, 4);
        std::memcpy(&y, data + i * 8 + 4, 4);
        quad_.vertices[i].x_ndc = x;
        quad_.vertices[i].y_ndc = y;
    }
    for (size_t i = 0; i < 6; ++i) {
        float u = 0.0f, v = 0.0f;
        std::memcpy(&u, data + 48 + i * 8, 4);
        std::memcpy(&v, data + 48 + i * 8 + 4, 4);
        quad_.vertices[i].u = u;
        quad_.vertices[i].v = v;
    }
    RecomputeQuadMetrics();
    return true;
}

void ScreenPipeline::SetGuestMemReader(adreno::gpu::GuestMemReadFn reader) {
    renderer_.SetGuestMemReader(std::move(reader));
}

void ScreenPipeline::MapMemory(uint64_t gpa, std::vector<uint8_t> data) {
    renderer_.MapMemory(gpa, std::move(data));
}

void ScreenPipeline::ClearMappedMemory() {
    renderer_.ClearMappedMemory();
    custom_ib1_gpa_ = 0;
    custom_ib1_dwords_ = 0;
}

void ScreenPipeline::SetCommandStream(uint64_t ib1_gpa, uint32_t size_dwords) {
    custom_ib1_gpa_ = ib1_gpa;
    custom_ib1_dwords_ = size_dwords;
}

std::vector<uint32_t> ScreenPipeline::BuildQuadPm4Stream(uint64_t vbo_pos_gpa, uint64_t vbo_uv_gpa,
                                                           uint64_t vs_gpa, uint64_t fs_gpa, uint64_t cbuf_gpa) const {
    auto fbits = [](float f) -> uint32_t {
        uint32_t u = 0;
        std::memcpy(&u, &f, 4);
        return u;
    };

    std::vector<uint32_t> pm4;
    // Viewport
    pm4.push_back(MakePkt4(0x8010u, 6));
    pm4.push_back(fbits(static_cast<float>(screen_w_) * 0.5f));
    pm4.push_back(fbits(static_cast<float>(screen_w_) * 0.5f));
    pm4.push_back(fbits(static_cast<float>(screen_h_) * 0.5f));
    pm4.push_back(fbits(-static_cast<float>(screen_h_) * 0.5f));
    pm4.push_back(fbits(0.5f));
    pm4.push_back(fbits(0.5f));

    // VFD setup
    pm4.push_back(MakePkt4(0xA000u, 1));
    pm4.push_back(0x00000202u);

    pm4.push_back(MakePkt4(0xA010u, 8));
    pm4.push_back(static_cast<uint32_t>(vbo_pos_gpa & 0xFFFFFFFFu));
    pm4.push_back(static_cast<uint32_t>(vbo_pos_gpa >> 32));
    pm4.push_back(48u);
    pm4.push_back(8u);
    pm4.push_back(static_cast<uint32_t>(vbo_uv_gpa & 0xFFFFFFFFu));
    pm4.push_back(static_cast<uint32_t>(vbo_uv_gpa >> 32));
    pm4.push_back(48u);
    pm4.push_back(8u);

    pm4.push_back(MakePkt4(0xA090u, 4));
    pm4.push_back(0xC6700000u); // FMT6_32_32_FLOAT idx=0
    pm4.push_back(1u);
    pm4.push_back(0xC6700001u); // FMT6_32_32_FLOAT idx=1
    pm4.push_back(1u);

    pm4.push_back(MakePkt4(0xA0D0u, 2));
    pm4.push_back(0x0000002Fu); // r0.z, mask=0xf -> (x,y,0,1)
    pm4.push_back(0x00000003u); // r0.x, mask=0x3 -> (u,v)

    // SP VS -> VPC
    pm4.push_back(MakePkt4(0x9301u, 1));
    pm4.push_back(0x00FF0206u); // stride=6, posloc=2
    pm4.push_back(MakePkt4(0xA803u, 1));
    pm4.push_back(0x0F020300u); // A=r0.xy(0x3), B=r0.z..r1.y(0xf)
    pm4.push_back(MakePkt4(0xA813u, 1));
    pm4.push_back(0x00000200u); // OUTLOC0=0, OUTLOC1=2

    // Load VS (passthrough end) & FS (IR3 shader reading c0.xyzw)
    pm4.push_back(MakePkt7(50u, 3)); // CP_LOAD_STATE6_GEOM
    pm4.push_back((1u << 22) | (0x8u << 18) | (2u << 16) | (0u << 14));
    pm4.push_back(static_cast<uint32_t>(vs_gpa & 0xFFFFFFFFu));
    pm4.push_back(static_cast<uint32_t>(vs_gpa >> 32));

    pm4.push_back(MakePkt7(52u, 3)); // CP_LOAD_STATE6_FRAG
    pm4.push_back((1u << 22) | (0xCu << 18) | (2u << 16) | (0u << 14));
    pm4.push_back(static_cast<uint32_t>(fs_gpa & 0xFFFFFFFFu));
    pm4.push_back(static_cast<uint32_t>(fs_gpa >> 32));

    pm4.push_back(MakePkt7(52u, 3)); // CP_LOAD_STATE6_FRAG ST6_CONSTANTS c0
    pm4.push_back((1u << 22) | (0xCu << 18) | (2u << 16) | (1u << 14));
    pm4.push_back(static_cast<uint32_t>(cbuf_gpa & 0xFFFFFFFFu));
    pm4.push_back(static_cast<uint32_t>(cbuf_gpa >> 32));

    // SP_FS_OUTPUT[0]: r0.x full precision (bit 8 = 0)
    pm4.push_back(MakePkt4(0xA98Eu, 1));
    pm4.push_back(0x00000000u);

    // RB_MRT[0] blend disabled (exact write)
    pm4.push_back(MakePkt4(0x8820u, 2));
    pm4.push_back(0x00000780u); // component_enable = 0xf, blend = 0
    pm4.push_back(0x00000000u);

    // CP_DRAW_INDX_OFFSET: TRILIST(4), AUTO_INDEX(2 << 6 = 0x80), 6 verts
    pm4.push_back(MakePkt7(56u, 3));
    pm4.push_back(0x00000084u);
    pm4.push_back(1u);
    pm4.push_back(6u);

    return pm4;
}

void ScreenPipeline::PrepareDefaultGpuScene(adreno::gpu::AdrenoGpuRenderer& target,
                                            std::vector<uint32_t>& out_pm4) const {
    constexpr uint64_t kPosGpa  = 0x50000100ULL;
    constexpr uint64_t kUvGpa   = 0x50000140ULL;
    constexpr uint64_t kVsGpa   = 0x50000200ULL;
    constexpr uint64_t kFsGpa   = 0x50000300ULL;
    constexpr uint64_t kConstGpa= 0x50000400ULL;

    std::vector<uint8_t> pos_bytes(48, 0), uv_bytes(48, 0);
    for (size_t i = 0; i < 6; ++i) {
        std::memcpy(pos_bytes.data() + i * 8, &quad_.vertices[i].x_ndc, 4);
        std::memcpy(pos_bytes.data() + i * 8 + 4, &quad_.vertices[i].y_ndc, 4);
        std::memcpy(uv_bytes.data() + i * 8, &quad_.vertices[i].u, 4);
        std::memcpy(uv_bytes.data() + i * 8 + 4, &quad_.vertices[i].v, 4);
    }

    // VS passthrough: end
    std::vector<uint8_t> vs_bytes(8, 0);
    uint64_t vs_end = 0x0300000000000000ULL;
    std::memcpy(vs_bytes.data(), &vs_end, 8);

    // FS: (rpt3)mov.f32f32 r0.x, (r)c0.x; end
    std::vector<uint8_t> fs_bytes(16, 0);
    uint64_t fs_insns[2] = {
        0x20244B0000000000ULL, // mov.f32f32 (rpt3) r0.x, (r)c0.x
        0x0300000000000000ULL  // end
    };
    std::memcpy(fs_bytes.data(), fs_insns, 16);

    // Constant c0: surface fill color from Epoch 3 draw state
    float c0[4] = {138.0f / 255.0f, 180.0f / 255.0f, 248.0f / 255.0f, 1.0f};
    std::vector<uint8_t> const_bytes(16, 0);
    std::memcpy(const_bytes.data(), c0, 16);

    target.MapMemory(kPosGpa, std::move(pos_bytes));
    target.MapMemory(kUvGpa, std::move(uv_bytes));
    target.MapMemory(kVsGpa, std::move(vs_bytes));
    target.MapMemory(kFsGpa, std::move(fs_bytes));
    target.MapMemory(kConstGpa, std::move(const_bytes));

    out_pm4 = BuildQuadPm4Stream(kPosGpa, kUvGpa, kVsGpa, kFsGpa, kConstGpa);
}

std::vector<ActiveBinInfo> ScreenPipeline::ClassifyActiveBins() const {
    std::vector<ActiveBinInfo> result;
    if (quad_.max_pixel_x < quad_.min_pixel_x || quad_.max_pixel_y < quad_.min_pixel_y) {
        return result;
    }

    for (const auto& b : hardware_bins_) {
        int32_t bx0 = static_cast<int32_t>(b.x);
        int32_t by0 = static_cast<int32_t>(b.y);
        int32_t bx1 = static_cast<int32_t>(b.x + b.w) - 1;
        int32_t by1 = static_cast<int32_t>(b.y + b.h) - 1;

        int32_t ix0 = std::max(bx0, quad_.min_pixel_x);
        int32_t ix1 = std::min(bx1, quad_.max_pixel_x);
        int32_t iy0 = std::max(by0, quad_.min_pixel_y);
        int32_t iy1 = std::min(by1, quad_.max_pixel_y);

        if (ix0 <= ix1 && iy0 <= iy1) {
            ActiveBinInfo info;
            info.bin_index = b.bin_index;
            info.row = b.bin_index / 5u;
            info.col = b.bin_index % 5u;
            info.bin_x = b.x;
            info.bin_y = b.y;
            info.bin_w = b.w;
            info.bin_h = b.h;
            info.isect_x0 = ix0;
            info.isect_x1 = ix1;
            info.isect_y0 = iy0;
            info.isect_y1 = iy1;
            info.covered_pixels = static_cast<uint32_t>((ix1 - ix0 + 1) * (iy1 - iy0 + 1));
            result.push_back(info);
        }
    }
    return result;
}

std::vector<uint8_t> ScreenPipeline::RenderBin(uint32_t bin_index) const {
    if (bin_index >= hardware_bins_.size()) return {};
    const auto& b = hardware_bins_[bin_index];

    if (HasCustomCommandStream()) {
        adreno::gpu::AdrenoGpuRenderer local = renderer_;
        local.SetScissorOverride(true, b.x, b.y, b.w, b.h);
        local.ExecuteSubmission(custom_ib1_gpa_, custom_ib1_dwords_, true);
        return local.ExtractTileAbgr(b.x, b.y, b.w, b.h);
    }

    std::vector<uint32_t> pm4;
    PrepareDefaultGpuScene(renderer_, pm4);
    renderer_.SetScissorOverride(true, b.x, b.y, b.w, b.h);
    renderer_.ExecutePm4Dwords(pm4.data(), pm4.size(), true);
    renderer_.SetScissorOverride(false);
    return renderer_.ExtractTileAbgr(b.x, b.y, b.w, b.h);
}

adreno::gpu::GpuRenderStats ScreenPipeline::ExecuteGpuFrameRgba(uint64_t ib1_gpa, uint32_t size_dwords,
                                                                std::vector<uint8_t>& out_visible_rgba) {
    renderer_.SetScissorOverride(false);
    auto gst = renderer_.ExecuteSubmission(ib1_gpa, size_dwords, true);
    out_visible_rgba = renderer_.FramebufferRgba();
    return gst;
}

adreno::gpu::GpuRenderStats ScreenPipeline::ExecuteGpuFrameBgra(uint64_t ib1_gpa, uint32_t size_dwords,
                                                                std::vector<uint8_t>& out_visible_bgra) {
    renderer_.SetScissorOverride(false);
    auto gst = renderer_.ExecuteSubmission(ib1_gpa, size_dwords, true);
    out_visible_bgra = renderer_.FramebufferBgra();
    return gst;
}

ScreenPipelineStats ScreenPipeline::RenderFullFrame(ScreenStitchingEngine& stitching_engine,
                                                    std::vector<uint8_t>& out_visible_rgba) {
    ScreenPipelineStats stats;
    stats.total_bins = static_cast<uint32_t>(hardware_bins_.size());

    for (const auto& b : hardware_bins_) {
        stitching_engine.AddBin(b);
    }

    renderer_.SetScissorOverride(false);
    adreno::gpu::GpuRenderStats gpu_stats;
    if (HasCustomCommandStream()) {
        gpu_stats = renderer_.ExecuteSubmission(custom_ib1_gpa_, custom_ib1_dwords_, true);
    } else {
        std::vector<uint32_t> pm4;
        PrepareDefaultGpuScene(renderer_, pm4);
        gpu_stats = renderer_.ExecutePm4Dwords(pm4.data(), pm4.size(), true);
    }

    for (const auto& b : hardware_bins_) {
        std::vector<uint8_t> tile = renderer_.ExtractTileAbgr(b.x, b.y, b.w, b.h);
        bool any_nz = false;
        for (size_t i = 0; i + 3 < tile.size(); i += 4) {
            if (tile[i] != 0 || tile[i + 1] != 0 || tile[i + 2] != 0 || tile[i + 3] != 0) {
                any_nz = true;
                stats.total_covered_pixels++;
            }
        }
        if (any_nz) {
            stats.active_bins++;
        } else {
            stats.clear_only_bins++;
        }
        stitching_engine.BlitTile(b.bin_index, tile);
    }

    stats.total_shaded_fragments = gpu_stats.pixels_shaded;
    stats.total_blend_ops = gpu_stats.pixels_shaded;
    out_visible_rgba = stitching_engine.CropToVisible();
    stats.sha256_stitched_aligned = stitching_engine.ComputeSHA256();
    stats.sha256_visible_frame = emulator::runtime::ComputeSha256(out_visible_rgba.data(), out_visible_rgba.size());
    stats.success = (out_visible_rgba.size() == static_cast<size_t>(screen_w_) * screen_h_ * 4u);
    return stats;
}

ScreenPipelineStats ScreenPipeline::RenderFullFrameBgra(ScreenStitchingEngine& stitching_engine,
                                                        std::vector<uint8_t>& out_visible_bgra) {
    ScreenPipelineStats stats;
    std::vector<uint8_t> rgba_unused;
    stats = RenderFullFrame(stitching_engine, rgba_unused);
    out_visible_bgra = stitching_engine.CropToVisibleBgra();
    stats.sha256_visible_frame = emulator::runtime::ComputeSha256(out_visible_bgra.data(), out_visible_bgra.size());
    return stats;
}

bool ScreenPipeline::SavePNG(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgba_data) {
    if (!rgba_data || width == 0 || height == 0) return false;

    const size_t row_bytes = static_cast<size_t>(width) * 4u + 1u;
    std::vector<uint8_t> raw_scanlines(row_bytes * height);
    for (uint32_t y = 0; y < height; ++y) {
        size_t dst_row = static_cast<size_t>(y) * row_bytes;
        raw_scanlines[dst_row] = 0; // filter None
        std::memcpy(&raw_scanlines[dst_row + 1], rgba_data + static_cast<size_t>(y) * width * 4u, width * 4u);
    }

    // Wrap raw scanlines in uncompressed zlib stream
    std::vector<uint8_t> zlib_data;
    zlib_data.push_back(0x78);
    zlib_data.push_back(0x01);
    size_t pos = 0;
    while (pos < raw_scanlines.size()) {
        uint16_t chunk_len = static_cast<uint16_t>(std::min<size_t>(65535u, raw_scanlines.size() - pos));
        bool last = (pos + chunk_len >= raw_scanlines.size());
        zlib_data.push_back(last ? 0x01 : 0x00);
        zlib_data.push_back(static_cast<uint8_t>(chunk_len & 0xFFu));
        zlib_data.push_back(static_cast<uint8_t>((chunk_len >> 8) & 0xFFu));
        uint16_t nlen = static_cast<uint16_t>(~chunk_len);
        zlib_data.push_back(static_cast<uint8_t>(nlen & 0xFFu));
        zlib_data.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFFu));
        zlib_data.insert(zlib_data.end(), raw_scanlines.begin() + pos, raw_scanlines.begin() + pos + chunk_len);
        pos += chunk_len;
    }
    WriteBe32(zlib_data, PngAdler32(raw_scanlines.data(), raw_scanlines.size()));

    std::vector<uint8_t> png = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<uint8_t> ihdr;
    WriteBe32(ihdr, width);
    WriteBe32(ihdr, height);
    ihdr.push_back(8); ihdr.push_back(6); ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
    AppendPngChunk(png, "IHDR", ihdr);
    AppendPngChunk(png, "IDAT", zlib_data);
    AppendPngChunk(png, "IEND", {});

    std::ofstream out(path, std::ios::binary);
    if (!out.is_open()) return false;
    out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return out.good();
}

} // namespace adreno
