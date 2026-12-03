#pragma once

#include "adreno_ir3.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace adreno::gpu {

/**
 * Callback reading arbitrary guest physical memory ranges on demand.
 */
using GuestMemReadFn = std::function<bool(uint64_t gpa, size_t size, std::vector<uint8_t>& out)>;

/**
 * Decoded Adreno A6xx VFD_FETCH / VFD_DECODE / VFD_DEST_CNTL vertex attribute slot.
 */
struct VfdAttribState {
    uint64_t base_gpa{0};
    uint32_t buf_size{0};
    uint32_t stride{0};
    uint32_t fetch_idx{0};
    uint32_t byte_offset{0};
    uint8_t format{0};
    uint8_t swap{0};
    bool instanced{false};
    uint8_t dst_regid{0};
    uint8_t writemask{0xF};
};

/**
 * Decoded A6XX_TEX_CONST + A6XX_TEX_SAMP descriptor pair.
 */
struct TextureDescriptor {
    uint8_t tile_mode{0};  // 0 = linear, 3 = TILE6_3
    bool srgb{false};
    uint8_t swiz[4]{0, 1, 2, 3}; // X, Y, Z, W, ZERO(4), ONE(5)
    uint8_t format{0};
    uint8_t swap{0};       // 0=WZYX, 1=ZYXW, 2=XYZW, 3=YXWZ
    uint32_t width{0};
    uint32_t height{0};
    uint32_t pitch_bytes{0};
    uint64_t base_gpa{0};
    uint64_t flag_gpa{0};
    bool has_flags{false};
    uint8_t tex_type{1};
    // Sampler fields
    bool bilinear{true};
    uint8_t wrap_s{2}; // clamp-to-edge default
    uint8_t wrap_t{2};
    bool valid{false};
};

/**
 * Decoded A6xx RB_MRT_BLEND_CONTROL state.
 */
struct MrtBlendState {
    bool blend_enable{false};
    uint8_t rop_code{0xC};
    uint8_t component_enable{0xF};
    uint8_t rgb_src_factor{1};
    uint8_t rgb_op{0};
    uint8_t rgb_dst_factor{0};
    uint8_t alpha_src_factor{1};
    uint8_t alpha_op{0};
    uint8_t alpha_dst_factor{0};
    uint8_t color_format{0x30};
    uint8_t color_swap{0};
};

/**
 * Render target statistics returned by AdrenoGpuRenderer::ExecuteSubmission.
 */
struct GpuRenderStats {
    uint32_t ib_packets_executed{0};
    uint32_t sds_groups_executed{0};
    uint32_t draw_calls{0};
    uint32_t triangles_rendered{0};
    uint64_t pixels_shaded{0};
    uint64_t last_blit_dst_gpa{0};
    uint32_t last_blit_dst_info{0};
    uint32_t render_width{0};
    uint32_t render_height{0};
    bool rendered_any_draw{false};
    bool has_scanout_blit{false};
};

/**
 * General Adreno A6xx PM4 + IR3 software GPU execution engine.
 * Walks recursive IB1 -> IB2 -> SDS PM4 streams, resolves VFD/VS/VPC/FS/Tex/Blend
 * hardware state registers directly from memory, rasterizes triangles, executes
 * IR3 vertex/fragment programs, and composites into a linear RGBA8888 / BGRA8888 target.
 */
class AdrenoGpuRenderer {
public:
    explicit AdrenoGpuRenderer(uint32_t target_w = 1080, uint32_t target_h = 2340);

    void SetTargetDimensions(uint32_t w, uint32_t h);
    uint32_t TargetWidth() const { return target_w_; }
    uint32_t TargetHeight() const { return target_h_; }

    /**
     * Configure guest physical memory reader callback and clear transient caches.
     */
    void SetGuestMemReader(GuestMemReadFn reader);

    /**
     * Register a static offline memory region (for unit tests and offline captures).
     */
    void MapMemory(uint64_t gpa, std::vector<uint8_t> data);
    void ClearMappedMemory();

    /**
     * Clear the current color framebuffer to transparent black (or custom RGBA).
     */
    void ClearFramebuffer(uint8_t r = 0, uint8_t g = 0, uint8_t b = 0, uint8_t a = 0);

    /**
     * Configure optional scissor override (e.g. for single-bin rendering).
     * Pass disabled=false to clip strictly to [x, x+w) x [y, y+h).
     */
    void SetScissorOverride(bool enabled, uint32_t x = 0, uint32_t y = 0, uint32_t w = 0, uint32_t h = 0);

    /**
     * Reset all A6xx register/shader/constant/texture state before a new submission.
     */
    void ResetGpuState();

    /**
     * Execute a full PM4 command buffer stream (IB1 at gpa, size_dwords).
     * Automatically recurses into CP_INDIRECT_BUFFER (IB2) and CP_SET_DRAW_STATE (SDS).
     */
    GpuRenderStats ExecuteSubmission(uint64_t ib1_gpa, uint32_t size_dwords, bool clear_fb = true);

    /**
     * Execute raw PM4 command words directly from memory.
     */
    GpuRenderStats ExecutePm4Dwords(const uint32_t* dwords, size_t count, bool clear_fb = true);

    /**
     * Access rendered linear color buffer in RGBA8888 or BGRA8888 order.
     */
    const std::vector<uint8_t>& FramebufferRgba() const { return fb_rgba_; }
    std::vector<uint8_t> FramebufferBgra() const;
    std::vector<uint8_t> FramebufferAbgr() const;

    /**
     * Extract sub-rectangle [bx, bx+bw) x [by, by+bh) in ABGR8888 byte order
     * (compatible with ScreenStitchingEngine::BlitTile).
     */
    std::vector<uint8_t> ExtractTileAbgr(uint32_t bx, uint32_t by, uint32_t bw, uint32_t bh) const;

    /**
     * Direct A615 TILE6_3 32bpp texel address computation for 16x4 microtiles
     * with bank swizzle (verified against live 452x149 FMT6_8_8_8_8_UNORM surface).
     */
    static size_t ComputeTile63ByteOffset(uint32_t x, uint32_t y, uint32_t pitch_bytes);

private:
    struct A6xxState {
        // VFD
        uint32_t vfd_fetch_cnt{0};
        uint32_t vfd_decode_cnt{0};
        std::array<VfdAttribState, 32> vfd_fetch{};
        std::array<VfdAttribState, 32> vfd_decode{};

        // Viewport & Scissor
        float vp_xoff{540.0f}, vp_xscale{540.0f};
        float vp_yoff{1170.0f}, vp_yscale{-1170.0f};
        float vp_zoff{0.5f}, vp_zscale{0.5f};
        bool vp_set{false};

        int32_t sc_min_x{0}, sc_min_y{0}, sc_max_x{0}, sc_max_y{0};
        bool sc_set{false};

        // Raster / Cull
        uint32_t gras_su_cntl{0};

        // VS / VPC / FS linkage
        uint32_t sp_vs_ctrl0{0x00100100u};
        uint32_t sp_vs_out[16]{};
        uint32_t sp_vs_vpc_dst[8]{};
        uint64_t sp_vs_obj_start{0};

        uint32_t vpc_vs_pack{0};
        uint32_t vpc_cntl_0{0};

        uint32_t sp_fs_ctrl0{0x85504100u};
        uint64_t sp_fs_obj_start{0};
        uint32_t sp_fs_output[8]{};
        bool sp_fs_output_set{false};
        uint32_t sp_fs_output_cnt{1};
        uint32_t hlsq_ctrl2{0xFCFCFCFCu};
        uint32_t hlsq_ctrl3{0xFCFCFC00u};
        uint32_t hlsq_ctrl4{0xFCFCFCFCu};
        uint32_t sp_mode_control{1u};

        // Render backend & resolve
        MrtBlendState mrt0{};
        uint64_t rb_mrt0_base{0};
        uint32_t rb_mrt0_pitch{0};
        uint32_t rb_blit_dst_info{0};
        uint64_t rb_blit_dst_gpa{0};
        uint32_t rb_blit_dst_pitch{0};

        // Bound shader binaries & contexts
        Ir3Program vs_prog{};
        Ir3Program fs_prog{};
        uint64_t bound_vs_gpa{0};
        uint64_t bound_fs_gpa{0};
        Ir3ExecContext vs_ctx{};
        Ir3ExecContext fs_ctx{};
        bool fs_prolog_dirty{true};

        // Textures & samplers (FS stage)
        std::array<TextureDescriptor, 16> fs_tex{};
        std::array<uint32_t, 64> fs_samp_dwords{};
    };

    uint32_t target_w_{1080};
    uint32_t target_h_{2340};
    std::vector<uint8_t> fb_rgba_;
    bool scissor_override_enabled_{false};
    uint32_t scissor_ovr_x_{0}, scissor_ovr_y_{0}, scissor_ovr_w_{0}, scissor_ovr_h_{0};

    GuestMemReadFn mem_reader_;
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> mapped_regions_;
    std::unordered_map<uint64_t, std::vector<uint8_t>> frame_mem_cache_;
    std::unordered_map<uint64_t, Ir3Program> shader_cache_;

    A6xxState state_;
    GpuRenderStats stats_;

    bool ReadGuestMemory(uint64_t gpa, size_t size, std::vector<uint8_t>& out);
    const std::vector<uint8_t>* GetCachedResource(uint64_t gpa, size_t min_bytes);
    const Ir3Program* LoadShaderProgram(uint64_t gpa, bool merged_regs, bool const_demotion);

    void ProcessPm4Stream(const uint32_t* dwords, size_t count, int depth);
    void HandleType4Write(uint32_t reg, uint32_t value);
    void HandleLoadState6(const uint32_t* payload, uint32_t payload_len);
    void HandleSetDrawState(const uint32_t* payload, uint32_t payload_len, int depth);
    void HandleDrawIndxOffset(const uint32_t* payload, uint32_t payload_len);

    void SampleTexture(uint32_t samp_idx, uint32_t tex_idx, float u, float v, float out_rgba[4]);
    void FetchTexelRaw(const TextureDescriptor& tex, const std::vector<uint8_t>& bytes,
                       int32_t tx, int32_t ty, float out_rgba[4]) const;

    void ExecuteVertexFetchAndShader(uint32_t vertex_index, uint32_t instance_index,
                                     std::vector<float>& out_vpc, float out_pos[4]);
    void RasterizeTriangle(const std::vector<float>& v0_vpc, const float p0_clip[4],
                           const std::vector<float>& v1_vpc, const float p1_clip[4],
                           const std::vector<float>& v2_vpc, const float p2_clip[4]);
    void BlendAndStorePixel(int32_t px, int32_t py, const float src0[4], const float src1[4]);
};

} // namespace adreno::gpu
