#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

namespace adreno::gpu {

/**
 * Decoded operand for an Adreno A6xx IR3 instruction.
 */
struct Ir3Operand {
    enum class Kind : uint8_t {
        GPR,
        CONST,
        REL_GPR,
        REL_CONST,
        IMMED_INT,
        IMMED_U32,
        FLUT
    };

    Kind kind{Kind::GPR};
    bool is_half{false};
    bool is_repeat_inc{false};
    bool abs_mod{false};
    bool neg_mod{false};
    uint32_t reg_scalar{0}; // scalar index = (vec << 2) | comp
    int32_t imm_s32{0};
    uint32_t imm_u32{0};
};

/**
 * Decoded single 64-bit Adreno A6xx IR3 instruction.
 */
struct Ir3Insn {
    uint64_t raw{0};
    uint8_t cat{0};
    uint8_t opc{0};
    uint8_t rpt{0};
    uint8_t cond{0};
    uint8_t wrmask{0xF};
    uint8_t cat1_src_type{1};
    uint8_t cat1_dst_type{1};
    uint8_t cat5_samp{0};
    uint8_t cat5_tex{0};
    uint8_t cat5_type{0};
    bool cat5_s1_full{true};
    bool cat5_s2en{false};
    bool full{true};
    bool dst_half{false};
    bool dst_rel{false};
    bool sat{false};
    bool jp{false};
    bool sy{false};
    bool ei{false};
    uint32_t dst_scalar{0}; // for cat6 stc, this holds const scalar index
    int32_t cat0_immed{0};
    Ir3Operand srcs[3]{};
    uint8_t num_srcs{0};
};

/**
 * Parsed immutable Adreno A6xx IR3 shader program + constant defaults.
 */
struct Ir3Program {
    std::vector<Ir3Insn> insns;
    int prolog_start{-1};
    int prolog_end{-1};
    int main_start{0};
    bool merged_regs{true};
    bool constant_demotion{true};
    bool valid{false};
};

/**
 * Texture sampling callback signature:
 * Given sampler idx, texture idx, normalized (u, v), writes linear (r, g, b, a) in out_rgba[4].
 */
using SampleTexFn = std::function<void(uint32_t samp_idx, uint32_t tex_idx, float u, float v, float out_rgba[4])>;

/**
 * Constant RAM + VPC varying context shared across pixels of a draw call.
 */
struct Ir3ExecContext {
    static constexpr size_t kMaxConstScalars = 1024; // 256 vec4 constants
    static constexpr size_t kMaxVpcScalars = 128;    // 32 vec4 varying locations

    std::array<uint32_t, kMaxConstScalars> const_u32{};
    bool constant_demotion{true};
    bool merged_regs{true};

    // Per-vertex attributes / per-fragment barycentric inputs:
    float bary_i{0.0f};
    float bary_j{0.0f};
    float frag_coord[4]{0.0f, 0.0f, 0.0f, 1.0f}; // x, y, z, 1/w

    // Triangle vertex VPC arrays: [vertex 0..2][vpc_scalar]
    const float* vpc_v0{nullptr};
    const float* vpc_v1{nullptr};
    const float* vpc_v2{nullptr};
    float inv_w0{1.0f};
    float inv_w1{1.0f};
    float inv_w2{1.0f};
    size_t vpc_scalar_count{0};

    // Vertex input registers loaded by VFD (scalar index -> raw 32-bit value)
    std::array<uint32_t, 256> initial_gpr_u32{};

    // Sampler callback (for fragment Cat5 instructions)
    const SampleTexFn* sample_fn{nullptr};

    void SetConstFloat(uint32_t vec_idx, uint32_t comp, float val);
    void SetConstU32(uint32_t vec_idx, uint32_t comp, uint32_t val);
    void SetConstVec4(uint32_t vec_idx, const float v[4]);
    float GetConstFloat(uint32_t scalar_idx) const;
    uint32_t GetConstU32(uint32_t scalar_idx) const;
};

/**
 * Lightweight stack-allocatable Adreno A6xx IR3 VM execution state.
 */
class Ir3Vm {
public:
    static uint16_t FloatToHalf(float f);
    static float HalfToFloat(uint16_t h);

    static Ir3Program DecodeProgram(const uint8_t* bytes, size_t byte_len,
                                    bool merged_regs = true,
                                    bool constant_demotion = true);

    /**
     * Execute the shader prolog (shps .. shpe) once per draw call to fold
     * uniform expressions into ctx.const_u32 via `stc`.
     */
    static bool ExecuteProlog(const Ir3Program& prog, Ir3ExecContext& ctx);

    /**
     * Execute vertex shader for one vertex (VFD inputs come from ctx.initial_gpr_u32).
     * Final register file state stays accessible on this VM instance.
     */
    bool ExecuteVertex(const Ir3Program& prog, Ir3ExecContext& ctx);

    /**
     * Execute fragment shader for one fragment.
     * Preloads (bary_i, bary_j) into ij_regid and FragCoord into xycoord_regid,
     * runs starting at prog.main_start, and extracts MRT[0] output from out_regid.
     */
    bool ExecuteFragment(const Ir3Program& prog,
                         const Ir3ExecContext& ctx,
                         uint32_t ij_regid,
                         uint32_t xycoord_regid,
                         uint32_t out_regid,
                         bool out_half,
                         float out_rgba[4],
                         bool* out_killed = nullptr);

    float GetGprFloat(uint32_t scalar_idx) const;
    uint32_t GetGprU32(uint32_t scalar_idx) const;
    float GetHalfGprFloat(uint32_t scalar_idx) const;
    uint16_t GetHalfGprRaw(uint32_t scalar_idx) const;

    void SetGprFloat(uint32_t scalar_idx, float v);
    void SetGprU32(uint32_t scalar_idx, uint32_t v);
    void SetHalfGprFloat(uint32_t scalar_idx, float v);
    void SetHalfGprRaw(uint32_t scalar_idx, uint16_t h);

private:
    bool merged_regs_{true};
    std::array<uint32_t, 256> gpr_u32_{};
    std::array<uint16_t, 256> separate_h_u16_{};
    uint32_t pred_mask_{0};
    int32_t addr_a0_x_{0};
    bool killed_{false};

    bool RunRange(const Ir3Program& prog,
                  int start_pc,
                  int end_pc,
                  Ir3ExecContext& mutable_ctx,
                  const Ir3ExecContext& const_ctx,
                  bool allow_stc);

    float ReadFloatOperand(const Ir3Operand& op, uint32_t rpt_off, bool is_half_alu,
                           const Ir3ExecContext& ctx) const;
    int32_t ReadIntOperand(const Ir3Operand& op, uint32_t rpt_off, bool is_half_alu,
                           const Ir3ExecContext& ctx) const;
    uint32_t ReadUIntOperand(const Ir3Operand& op, uint32_t rpt_off, bool is_half_alu,
                             const Ir3ExecContext& ctx) const;
    void WriteFloatDst(uint32_t dst_scalar, bool dst_half, float val, bool sat);
    void WriteBitsDst(uint32_t dst_scalar, bool dst_half, uint32_t bits);
};

} // namespace adreno::gpu
