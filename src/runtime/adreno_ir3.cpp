#include "adreno_ir3.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace adreno::gpu {

namespace {

constexpr float kFlutTable[12] = {
    0.0f,        // 0: 0.0
    0.5f,        // 1: 0.5
    1.0f,        // 2: 1.0
    2.0f,        // 3: 2.0
    2.7182818f,  // 4: e
    3.1415927f,  // 5: pi
    0.3183099f,  // 6: 1/pi
    0.6931472f,  // 7: 1/log2(e) = ln(2)
    1.4426950f,  // 8: log2(e)
    0.3010300f,  // 9: 1/log2(10)
    3.3219281f,  // 10: log2(10)
    4.0f         // 11: 4.0
};

inline bool IsHalfType(uint8_t cat1_type) {
    return cat1_type == 0 || cat1_type == 2 || cat1_type == 4 || cat1_type == 6 || cat1_type == 7;
}

inline int32_t SignExtend11(uint32_t v) {
    v &= 0x7FFu;
    if (v & 0x400u) return static_cast<int32_t>(v | 0xFFFFF800u);
    return static_cast<int32_t>(v);
}

inline int32_t SignExtend10(uint32_t v) {
    v &= 0x3FFu;
    if (v & 0x200u) return static_cast<int32_t>(v | 0xFFFFFC00u);
    return static_cast<int32_t>(v);
}

Ir3Operand DecodeMultisrc(uint16_t raw, bool full, bool is_repeat_inc) {
    Ir3Operand op;
    op.is_repeat_inc = is_repeat_inc;
    uint32_t mode = (raw >> 11) & 0x7u;
    uint32_t absneg = (raw >> 14) & 0x3u;
    op.abs_mod = (absneg == 2 || absneg == 3);
    op.neg_mod = (absneg == 1 || absneg == 3);
    op.is_half = !full;

    if (mode == 0) {
        op.kind = Ir3Operand::Kind::GPR;
        op.reg_scalar = raw & 0xFFu;
    } else if (mode == 1) {
        bool is_const = ((raw >> 10) & 1u) != 0;
        op.kind = is_const ? Ir3Operand::Kind::REL_CONST : Ir3Operand::Kind::REL_GPR;
        op.imm_s32 = SignExtend10(raw & 0x3FFu);
    } else if (mode == 2 || mode == 3) {
        op.kind = Ir3Operand::Kind::CONST;
        op.reg_scalar = raw & 0x7FFu;
    } else if (mode == 4) {
        op.kind = Ir3Operand::Kind::IMMED_INT;
        op.imm_s32 = SignExtend11(raw & 0x7FFu);
        op.imm_u32 = static_cast<uint32_t>(op.imm_s32);
    } else if (mode == 5) {
        op.kind = Ir3Operand::Kind::FLUT;
        op.is_half = ((raw >> 10) & 1u) != 0;
        op.imm_u32 = raw & 0x3FFu;
    } else {
        op.kind = Ir3Operand::Kind::GPR;
        op.reg_scalar = raw & 0xFFu;
    }
    return op;
}

Ir3Operand DecodeCat3Src(uint16_t raw, bool is_alt, bool full, bool neg, bool is_repeat_inc) {
    Ir3Operand op;
    op.is_half = !full;
    op.neg_mod = neg;
    op.is_repeat_inc = is_repeat_inc;

    if (is_alt) {
        if (raw & (1u << 12)) {
            if (raw & (1u << 11)) {
                if (raw & (1u << 10)) {
                    op.kind = Ir3Operand::Kind::FLUT;
                    op.imm_u32 = raw & 0x3FFu;
                } else {
                    op.kind = Ir3Operand::Kind::IMMED_INT;
                    op.imm_s32 = SignExtend10(raw & 0x3FFu);
                    op.imm_u32 = static_cast<uint32_t>(op.imm_s32);
                }
            } else {
                op.kind = Ir3Operand::Kind::REL_CONST;
                op.imm_s32 = SignExtend10(raw & 0x3FFu);
            }
        } else {
            if (raw & (1u << 11)) {
                op.kind = Ir3Operand::Kind::REL_GPR;
                op.imm_s32 = SignExtend10(raw & 0x3FFu);
            } else {
                op.kind = Ir3Operand::Kind::GPR;
                op.reg_scalar = raw & 0xFFu;
            }
        }
    } else {
        if (raw & (1u << 12)) {
            op.kind = Ir3Operand::Kind::CONST;
            op.reg_scalar = raw & 0x7FFu;
        } else if (raw & (1u << 11)) {
            bool is_const = ((raw >> 10) & 1u) != 0;
            op.kind = is_const ? Ir3Operand::Kind::REL_CONST : Ir3Operand::Kind::REL_GPR;
            op.imm_s32 = SignExtend10(raw & 0x3FFu);
        } else {
            op.kind = Ir3Operand::Kind::GPR;
            op.reg_scalar = raw & 0xFFu;
        }
    }
    return op;
}

inline float ClampSat(float v, bool sat) {
    if (!sat) return v;
    if (std::isnan(v) || v < 0.0f) return 0.0f;
    return v > 1.0f ? 1.0f : v;
}

inline float ApplyAbsNeg(float v, const Ir3Operand& op) {
    if (op.abs_mod) v = std::fabs(v);
    if (op.neg_mod) v = -v;
    return v;
}

template <typename T>
inline bool EvalCond(uint8_t cond, T a, T b) {
    switch (cond) {
        case 0: return a < b;
        case 1: return a <= b;
        case 2: return a > b;
        case 3: return a >= b;
        case 4: return a == b;
        case 5: return a != b;
        default: return false;
    }
}

} // namespace

uint16_t Ir3Vm::FloatToHalf(float f) {
    uint32_t x = 0;
    std::memcpy(&x, &f, 4);
    uint32_t sign = (x >> 31) & 0x1u;
    int32_t exp_f32 = static_cast<int32_t>((x >> 23) & 0xFFu);
    uint32_t mant_f32 = x & 0x7FFFFFu;

    if (exp_f32 == 255) {
        if (mant_f32 != 0) {
            uint32_t nan_mant = mant_f32 >> 13;
            if (nan_mant == 0) nan_mant = 0x200u;
            return static_cast<uint16_t>((sign << 15) | 0x7C00u | nan_mant);
        }
        return static_cast<uint16_t>((sign << 15) | 0x7C00u);
    }
    if (exp_f32 == 0 && mant_f32 == 0) {
        return static_cast<uint16_t>(sign << 15);
    }
    int32_t exp = exp_f32 - 127 + 15;
    if (exp >= 31) {
        return static_cast<uint16_t>((sign << 15) | 0x7C00u);
    }
    if (exp <= 0) {
        if (exp < -10) return static_cast<uint16_t>(sign << 15);
        uint32_t m = (mant_f32 | 0x800000u) >> (1 - exp);
        uint32_t rb = (m >> 12) & 1u;
        uint32_t sb = m & 0xFFFu;
        uint32_t rm = m >> 13;
        if (rb && (sb != 0 || (rm & 1u))) rm++;
        return static_cast<uint16_t>((sign << 15) | rm);
    }
    uint32_t rb = (mant_f32 >> 12) & 1u;
    uint32_t sb = mant_f32 & 0xFFFu;
    uint32_t rm = mant_f32 >> 13;
    int32_t rexp = exp;
    if (rb && (sb != 0 || (rm & 1u))) {
        rm++;
        if (rm == 0x400u) {
            rm = 0;
            rexp++;
            if (rexp >= 31) return static_cast<uint16_t>((sign << 15) | 0x7C00u);
        }
    }
    return static_cast<uint16_t>((sign << 15) | (static_cast<uint32_t>(rexp) << 10) | rm);
}

float Ir3Vm::HalfToFloat(uint16_t h) {
    uint32_t sign = (h >> 15) & 0x1u;
    uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x3FFu;
    uint32_t x = 0;
    if (exp == 0) {
        if (mant == 0) {
            x = sign << 31;
        } else {
            int32_t e = -14;
            while ((mant & 0x400u) == 0) {
                mant <<= 1;
                e--;
            }
            mant &= ~0x400u;
            x = (sign << 31) | (static_cast<uint32_t>(e + 127) << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        x = (sign << 31) | 0x7F800000u | (mant << 13);
    } else {
        x = (sign << 31) | ((exp - 15 + 127) << 23) | (mant << 13);
    }
    float f = 0.0f;
    std::memcpy(&f, &x, 4);
    return f;
}

void Ir3ExecContext::SetConstFloat(uint32_t vec_idx, uint32_t comp, float val) {
    uint32_t idx = (vec_idx << 2) | (comp & 3u);
    if (idx < kMaxConstScalars) {
        std::memcpy(&const_u32[idx], &val, 4);
    }
}

void Ir3ExecContext::SetConstU32(uint32_t vec_idx, uint32_t comp, uint32_t val) {
    uint32_t idx = (vec_idx << 2) | (comp & 3u);
    if (idx < kMaxConstScalars) {
        const_u32[idx] = val;
    }
}

void Ir3ExecContext::SetConstVec4(uint32_t vec_idx, const float v[4]) {
    for (uint32_t c = 0; c < 4; ++c) SetConstFloat(vec_idx, c, v[c]);
}

float Ir3ExecContext::GetConstFloat(uint32_t scalar_idx) const {
    if (scalar_idx >= kMaxConstScalars) return 0.0f;
    float f = 0.0f;
    std::memcpy(&f, &const_u32[scalar_idx], 4);
    return f;
}

uint32_t Ir3ExecContext::GetConstU32(uint32_t scalar_idx) const {
    if (scalar_idx >= kMaxConstScalars) return 0;
    return const_u32[scalar_idx];
}

Ir3Program Ir3Vm::DecodeProgram(const uint8_t* bytes, size_t byte_len,
                                bool merged_regs, bool constant_demotion) {
    Ir3Program prog;
    prog.merged_regs = merged_regs;
    prog.constant_demotion = constant_demotion;
    if (!bytes || byte_len < 8) return prog;

    const size_t total_qwords = byte_len / 8;
    int max_branch_target = 0;

    for (size_t idx = 0; idx < total_qwords; ++idx) {
        uint64_t w = 0;
        std::memcpy(&w, bytes + idx * 8, 8);

        Ir3Insn ins;
        ins.raw = w;
        ins.cat = static_cast<uint8_t>((w >> 61) & 7u);
        ins.sy = ((w >> 60) & 1u) != 0;
        ins.jp = ((w >> 59) & 1u) != 0;

        switch (ins.cat) {
            case 0: {
                ins.opc = static_cast<uint8_t>(((w >> 55) & 0xFu) | (((w >> 49) & 1u) << 4));
                ins.cat0_immed = static_cast<int32_t>(w & 0xFFFFFFFFu);
                if (ins.opc == 23) { // shps
                    prog.prolog_start = static_cast<int>(idx);
                    int tgt = static_cast<int>(idx) + ins.cat0_immed;
                    if (tgt > prog.main_start) prog.main_start = tgt;
                    if (tgt > max_branch_target) max_branch_target = tgt;
                } else if (ins.opc == 24) { // shpe
                    prog.prolog_end = static_cast<int>(idx);
                    if (static_cast<int>(idx) + 1 > prog.main_start) {
                        prog.main_start = static_cast<int>(idx) + 1;
                    }
                } else if (ins.opc == 1 || ins.opc == 2 || ins.opc == 3) { // br / jump / call
                    int tgt = static_cast<int>(idx) + ins.cat0_immed;
                    if (tgt > max_branch_target && tgt < static_cast<int>(total_qwords)) {
                        max_branch_target = tgt;
                    }
                }
                break;
            }
            case 1: {
                ins.opc = static_cast<uint8_t>((w >> 57) & 3u);
                uint8_t src_mode = static_cast<uint8_t>((w >> 53) & 3u);
                ins.cat1_src_type = static_cast<uint8_t>((w >> 50) & 7u);
                ins.dst_rel = ((w >> 49) & 1u) != 0;
                ins.cat1_dst_type = static_cast<uint8_t>((w >> 46) & 7u);
                bool src_r = ((w >> 43) & 1u) != 0;
                ins.rpt = static_cast<uint8_t>((w >> 40) & 3u);
                ins.dst_scalar = static_cast<uint32_t>((w >> 32) & 0xFFu);
                ins.dst_half = IsHalfType(ins.cat1_dst_type);

                Ir3Operand s0;
                s0.is_half = IsHalfType(ins.cat1_src_type);
                s0.is_repeat_inc = src_r;
                uint32_t sbits = static_cast<uint32_t>(w & 0xFFFFFFFFu);
                if (src_mode == 0) {
                    if (sbits & (1u << 11)) {
                        s0.kind = ((sbits >> 10) & 1u) ? Ir3Operand::Kind::REL_CONST : Ir3Operand::Kind::REL_GPR;
                        s0.imm_s32 = SignExtend10(sbits & 0x3FFu);
                    } else {
                        s0.kind = Ir3Operand::Kind::GPR;
                        s0.reg_scalar = sbits & 0xFFu;
                    }
                } else if (src_mode == 1) {
                    s0.kind = Ir3Operand::Kind::CONST;
                    s0.reg_scalar = sbits & 0x7FFu;
                } else {
                    s0.kind = Ir3Operand::Kind::IMMED_U32;
                    s0.imm_u32 = sbits;
                    s0.imm_s32 = static_cast<int32_t>(sbits);
                }
                ins.srcs[0] = s0;
                ins.num_srcs = 1;
                break;
            }
            case 2: {
                ins.opc = static_cast<uint8_t>((w >> 53) & 0x3Fu);
                ins.full = ((w >> 52) & 1u) != 0;
                bool src2_r = ((w >> 51) & 1u) != 0;
                ins.cond = static_cast<uint8_t>((w >> 48) & 7u);
                ins.ei = ((w >> 47) & 1u) != 0;
                bool dst_conv = ((w >> 46) & 1u) != 0;
                bool src1_r = ((w >> 43) & 1u) != 0;
                ins.sat = ((w >> 42) & 1u) != 0;
                ins.rpt = static_cast<uint8_t>((w >> 40) & 3u);
                ins.dst_scalar = static_cast<uint32_t>((w >> 32) & 0xFFu);
                ins.dst_half = (ins.full == dst_conv);
                uint16_t s1_raw = static_cast<uint16_t>(w & 0xFFFFu);
                uint16_t s2_raw = static_cast<uint16_t>((w >> 16) & 0xFFFFu);
                ins.srcs[0] = DecodeMultisrc(s1_raw, ins.full, src1_r);
                ins.srcs[1] = DecodeMultisrc(s2_raw, ins.full, src2_r);
                ins.num_srcs = 2;
                break;
            }
            case 3: {
                ins.opc = static_cast<uint8_t>((w >> 55) & 0xFu);
                bool is_alt = ((w >> 13) & 1u) != 0;
                bool bit42 = ((w >> 42) & 1u) != 0;
                bool dst_conv = ((w >> 46) & 1u) != 0;
                ins.full = is_alt ? bit42 : ((ins.opc & 1u) != 0);
                ins.sat = is_alt ? false : bit42;
                ins.dst_half = (ins.full == dst_conv);
                ins.rpt = static_cast<uint8_t>((w >> 40) & 3u);
                ins.dst_scalar = static_cast<uint32_t>((w >> 32) & 0xFFu);
                bool s1_r = ((w >> 43) & 1u) != 0;
                bool s2_r = ((w >> 15) & 1u) != 0;
                bool s3_r = ((w >> 29) & 1u) != 0;
                bool s1_neg = ((w >> 14) & 1u) != 0;
                bool s2_neg = ((w >> 30) & 1u) != 0;
                bool s3_neg = ((w >> 31) & 1u) != 0;

                ins.srcs[0] = DecodeCat3Src(static_cast<uint16_t>(w & 0x1FFFu), is_alt, ins.full, s1_neg, s1_r);

                Ir3Operand s2;
                s2.kind = Ir3Operand::Kind::GPR;
                s2.reg_scalar = static_cast<uint32_t>((w >> 47) & 0xFFu);
                s2.is_half = !ins.full;
                s2.neg_mod = s2_neg;
                s2.is_repeat_inc = s2_r;
                ins.srcs[1] = s2;

                ins.srcs[2] = DecodeCat3Src(static_cast<uint16_t>((w >> 16) & 0x1FFFu), is_alt, ins.full, s3_neg, s3_r);
                ins.num_srcs = 3;
                break;
            }
            case 4: {
                ins.opc = static_cast<uint8_t>((w >> 53) & 0x3Fu);
                ins.full = ((w >> 52) & 1u) != 0;
                bool dst_conv = ((w >> 46) & 1u) != 0;
                bool src1_r = ((w >> 43) & 1u) != 0;
                ins.sat = ((w >> 42) & 1u) != 0;
                ins.rpt = static_cast<uint8_t>((w >> 40) & 3u);
                ins.dst_scalar = static_cast<uint32_t>((w >> 32) & 0xFFu);
                ins.dst_half = (ins.full == dst_conv);
                ins.srcs[0] = DecodeMultisrc(static_cast<uint16_t>(w & 0xFFFFu), ins.full, src1_r);
                ins.num_srcs = 1;
                break;
            }
            case 5: {
                ins.opc = static_cast<uint8_t>((w >> 54) & 0x1Fu);
                ins.cat5_s2en = ((w >> 53) & 1u) != 0;
                ins.cat5_type = static_cast<uint8_t>((w >> 44) & 7u);
                ins.wrmask = static_cast<uint8_t>((w >> 40) & 0xFu);
                ins.dst_scalar = static_cast<uint32_t>((w >> 32) & 0xFFu);
                ins.cat5_tex = static_cast<uint8_t>((w >> 25) & 0x7Fu);
                ins.cat5_samp = static_cast<uint8_t>((w >> 21) & 0xFu);
                ins.cat5_s1_full = (w & 1u) != 0;
                ins.dst_half = (ins.cat5_type == 0 || ins.cat5_type == 2 || ins.cat5_type == 4);
                Ir3Operand s0;
                s0.kind = Ir3Operand::Kind::GPR;
                s0.reg_scalar = static_cast<uint32_t>((w >> 1) & 0xFFu);
                s0.is_half = !ins.cat5_s1_full;
                ins.srcs[0] = s0;
                if (ins.cat5_s2en) {
                    Ir3Operand s1;
                    s1.kind = Ir3Operand::Kind::GPR;
                    s1.reg_scalar = static_cast<uint32_t>((w >> 12) & 0xFFu);
                    s1.is_half = false;
                    ins.srcs[1] = s1;
                    ins.num_srcs = 2;
                } else {
                    ins.num_srcs = 1;
                }
                break;
            }
            case 6: {
                ins.opc = static_cast<uint8_t>((w >> 54) & 0x1Fu);
                ins.cat1_src_type = static_cast<uint8_t>((w >> 49) & 7u);
                ins.dst_scalar = static_cast<uint32_t>((w >> 32) & 0x1FFu);
                ins.rpt = static_cast<uint8_t>((w >> 24) & 7u); // size count for stc
                Ir3Operand s0;
                s0.kind = Ir3Operand::Kind::GPR;
                s0.reg_scalar = static_cast<uint32_t>((w >> 1) & 0xFFu);
                s0.is_half = IsHalfType(ins.cat1_src_type);
                ins.srcs[0] = s0;
                ins.num_srcs = 1;
                break;
            }
            default:
                break;
        }

        prog.insns.push_back(ins);
        if (ins.cat == 0 && ins.opc == 6 && static_cast<int>(idx) >= prog.main_start &&
            static_cast<int>(idx) >= max_branch_target) {
            break;
        }
    }

    prog.valid = !prog.insns.empty();
    return prog;
}

float Ir3Vm::GetGprFloat(uint32_t scalar_idx) const {
    uint32_t bits = GetGprU32(scalar_idx);
    float f = 0.0f;
    std::memcpy(&f, &bits, 4);
    return f;
}

uint32_t Ir3Vm::GetGprU32(uint32_t scalar_idx) const {
    if (scalar_idx < gpr_u32_.size()) return gpr_u32_[scalar_idx];
    return 0;
}

float Ir3Vm::GetHalfGprFloat(uint32_t scalar_idx) const {
    return HalfToFloat(GetHalfGprRaw(scalar_idx));
}

uint16_t Ir3Vm::GetHalfGprRaw(uint32_t scalar_idx) const {
    if (scalar_idx >= 256) return 0;
    if (!merged_regs_) return separate_h_u16_[scalar_idx];
    uint32_t word_idx = scalar_idx >> 1;
    uint32_t word = gpr_u32_[word_idx];
    return (scalar_idx & 1u) ? static_cast<uint16_t>(word >> 16)
                             : static_cast<uint16_t>(word & 0xFFFFu);
}

void Ir3Vm::SetGprFloat(uint32_t scalar_idx, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, 4);
    SetGprU32(scalar_idx, bits);
}

void Ir3Vm::SetGprU32(uint32_t scalar_idx, uint32_t v) {
    if (scalar_idx < gpr_u32_.size()) {
        if ((scalar_idx >> 2) == 61) {
            addr_a0_x_ = static_cast<int32_t>(v);
        }
        gpr_u32_[scalar_idx] = v;
    }
}

void Ir3Vm::SetHalfGprFloat(uint32_t scalar_idx, float v) {
    SetHalfGprRaw(scalar_idx, FloatToHalf(v));
}

void Ir3Vm::SetHalfGprRaw(uint32_t scalar_idx, uint16_t h) {
    if (scalar_idx >= 256) return;
    if ((scalar_idx >> 2) == 61) {
        addr_a0_x_ = static_cast<int16_t>(h);
    }
    if (!merged_regs_) {
        separate_h_u16_[scalar_idx] = h;
        return;
    }
    uint32_t word_idx = scalar_idx >> 1;
    if (scalar_idx & 1u) {
        gpr_u32_[word_idx] = (gpr_u32_[word_idx] & 0x0000FFFFu) | (static_cast<uint32_t>(h) << 16);
    } else {
        gpr_u32_[word_idx] = (gpr_u32_[word_idx] & 0xFFFF0000u) | static_cast<uint32_t>(h);
    }
}

float Ir3Vm::ReadFloatOperand(const Ir3Operand& op, uint32_t rpt_off, bool is_half_alu,
                              const Ir3ExecContext& ctx) const {
    uint32_t off = op.is_repeat_inc ? rpt_off : 0u;
    float v = 0.0f;
    switch (op.kind) {
        case Ir3Operand::Kind::GPR: {
            uint32_t sid = op.reg_scalar + off;
            v = (op.is_half || is_half_alu) ? GetHalfGprFloat(sid) : GetGprFloat(sid);
            break;
        }
        case Ir3Operand::Kind::CONST: {
            uint32_t sid = op.reg_scalar + off;
            if ((op.is_half || is_half_alu) && !ctx.constant_demotion) {
                uint32_t word = ctx.GetConstU32(sid >> 1);
                uint16_t h = (sid & 1u) ? static_cast<uint16_t>(word >> 16) : static_cast<uint16_t>(word & 0xFFFFu);
                v = HalfToFloat(h);
            } else {
                v = ctx.GetConstFloat(sid);
                if (op.is_half || is_half_alu) v = HalfToFloat(FloatToHalf(v));
            }
            break;
        }
        case Ir3Operand::Kind::REL_GPR: {
            int32_t sid = addr_a0_x_ + op.imm_s32 + static_cast<int32_t>(off);
            if (sid >= 0) {
                v = (op.is_half || is_half_alu) ? GetHalfGprFloat(static_cast<uint32_t>(sid))
                                                : GetGprFloat(static_cast<uint32_t>(sid));
            }
            break;
        }
        case Ir3Operand::Kind::REL_CONST: {
            int32_t sid = addr_a0_x_ + op.imm_s32 + static_cast<int32_t>(off);
            if (sid >= 0) {
                v = ctx.GetConstFloat(static_cast<uint32_t>(sid));
                if (op.is_half || is_half_alu) v = HalfToFloat(FloatToHalf(v));
            }
            break;
        }
        case Ir3Operand::Kind::IMMED_INT:
            v = static_cast<float>(op.imm_s32);
            break;
        case Ir3Operand::Kind::IMMED_U32:
            if (op.is_half || is_half_alu) {
                v = HalfToFloat(static_cast<uint16_t>(op.imm_u32 & 0xFFFFu));
            } else {
                std::memcpy(&v, &op.imm_u32, 4);
            }
            break;
        case Ir3Operand::Kind::FLUT:
            v = (op.imm_u32 < 12) ? kFlutTable[op.imm_u32] : 0.0f;
            break;
    }
    return ApplyAbsNeg(v, op);
}

uint32_t Ir3Vm::ReadUIntOperand(const Ir3Operand& op, uint32_t rpt_off, bool is_half_alu,
                                const Ir3ExecContext& ctx) const {
    uint32_t off = op.is_repeat_inc ? rpt_off : 0u;
    uint32_t v = 0;
    switch (op.kind) {
        case Ir3Operand::Kind::GPR: {
            uint32_t sid = op.reg_scalar + off;
            v = (op.is_half || is_half_alu) ? GetHalfGprRaw(sid) : GetGprU32(sid);
            break;
        }
        case Ir3Operand::Kind::CONST: {
            uint32_t sid = op.reg_scalar + off;
            v = ctx.GetConstU32(sid);
            if (op.is_half || is_half_alu) v &= 0xFFFFu;
            break;
        }
        case Ir3Operand::Kind::REL_GPR: {
            int32_t sid = addr_a0_x_ + op.imm_s32 + static_cast<int32_t>(off);
            if (sid >= 0) {
                v = (op.is_half || is_half_alu) ? GetHalfGprRaw(static_cast<uint32_t>(sid))
                                                : GetGprU32(static_cast<uint32_t>(sid));
            }
            break;
        }
        case Ir3Operand::Kind::REL_CONST: {
            int32_t sid = addr_a0_x_ + op.imm_s32 + static_cast<int32_t>(off);
            if (sid >= 0) v = ctx.GetConstU32(static_cast<uint32_t>(sid));
            break;
        }
        case Ir3Operand::Kind::IMMED_INT:
        case Ir3Operand::Kind::IMMED_U32:
            v = op.imm_u32;
            break;
        case Ir3Operand::Kind::FLUT:
            v = op.imm_u32;
            break;
    }
    if (op.neg_mod) {
        v = static_cast<uint32_t>(-static_cast<int32_t>(v));
    }
    return v;
}

int32_t Ir3Vm::ReadIntOperand(const Ir3Operand& op, uint32_t rpt_off, bool is_half_alu,
                              const Ir3ExecContext& ctx) const {
    uint32_t off = op.is_repeat_inc ? rpt_off : 0u;
    int32_t v = 0;
    switch (op.kind) {
        case Ir3Operand::Kind::GPR: {
            uint32_t sid = op.reg_scalar + off;
            v = (op.is_half || is_half_alu)
                    ? static_cast<int32_t>(static_cast<int16_t>(GetHalfGprRaw(sid)))
                    : static_cast<int32_t>(GetGprU32(sid));
            break;
        }
        case Ir3Operand::Kind::CONST:
            v = static_cast<int32_t>(ctx.GetConstU32(op.reg_scalar + off));
            if (op.is_half || is_half_alu) v = static_cast<int16_t>(v & 0xFFFF);
            break;
        case Ir3Operand::Kind::IMMED_INT:
            v = op.imm_s32;
            break;
        case Ir3Operand::Kind::IMMED_U32:
            v = (op.is_half || is_half_alu) ? static_cast<int16_t>(op.imm_u32 & 0xFFFFu) : op.imm_s32;
            break;
        default:
            v = static_cast<int32_t>(ReadUIntOperand(op, rpt_off, is_half_alu, ctx));
            break;
    }
    if (op.abs_mod && v < 0) v = -v;
    if (op.neg_mod) v = -v;
    return v;
}

void Ir3Vm::WriteFloatDst(uint32_t dst_scalar, bool dst_half, float val, bool sat) {
    float c = ClampSat(val, sat);
    if ((dst_scalar >> 2) == 62) return; // null sink register r62
    if (dst_half) {
        SetHalfGprFloat(dst_scalar, c);
    } else {
        SetGprFloat(dst_scalar, c);
    }
}

void Ir3Vm::WriteBitsDst(uint32_t dst_scalar, bool dst_half, uint32_t bits) {
    if ((dst_scalar >> 2) == 62) return;
    if (dst_half) {
        SetHalfGprRaw(dst_scalar, static_cast<uint16_t>(bits & 0xFFFFu));
    } else {
        SetGprU32(dst_scalar, bits);
    }
}

bool Ir3Vm::ExecuteProlog(const Ir3Program& prog, Ir3ExecContext& ctx) {
    if (!prog.valid || prog.prolog_start < 0 || prog.prolog_end < prog.prolog_start) {
        return true;
    }
    Ir3Vm vm;
    vm.merged_regs_ = prog.merged_regs;
    return vm.RunRange(prog, prog.prolog_start, prog.prolog_end + 1, ctx, ctx, true);
}

bool Ir3Vm::ExecuteVertex(const Ir3Program& prog, Ir3ExecContext& ctx) {
    if (!prog.valid) return false;
    merged_regs_ = prog.merged_regs;
    gpr_u32_ = ctx.initial_gpr_u32;
    separate_h_u16_.fill(0);
    pred_mask_ = 0;
    addr_a0_x_ = 0;
    killed_ = false;
    return RunRange(prog, prog.main_start, static_cast<int>(prog.insns.size()), ctx, ctx, false);
}

bool Ir3Vm::ExecuteFragment(const Ir3Program& prog,
                            const Ir3ExecContext& ctx,
                            uint32_t ij_regid,
                            uint32_t xycoord_regid,
                            uint32_t out_regid,
                            bool out_half,
                            float out_rgba[4],
                            bool* out_killed) {
    if (!prog.valid) return false;
    merged_regs_ = prog.merged_regs;
    gpr_u32_.fill(0);
    separate_h_u16_.fill(0);
    pred_mask_ = 0;
    addr_a0_x_ = 0;
    killed_ = false;

    if (ij_regid < 252) {
        SetGprFloat(ij_regid, ctx.bary_i);
        SetGprFloat(ij_regid + 1, ctx.bary_j);
    }
    if (xycoord_regid < 252) {
        SetGprFloat(xycoord_regid, ctx.frag_coord[0]);
        SetGprFloat(xycoord_regid + 1, ctx.frag_coord[1]);
        SetGprFloat(xycoord_regid + 2, ctx.frag_coord[2]);
        SetGprFloat(xycoord_regid + 3, ctx.frag_coord[3]);
    }

    Ir3ExecContext dummy_mutable;
    bool ok = RunRange(prog, prog.main_start, static_cast<int>(prog.insns.size()), dummy_mutable, ctx, false);
    if (out_killed) *out_killed = killed_;
    if (killed_) {
        out_rgba[0] = out_rgba[1] = out_rgba[2] = out_rgba[3] = 0.0f;
        return ok;
    }

    for (uint32_t c = 0; c < 4; ++c) {
        out_rgba[c] = out_half ? GetHalfGprFloat(out_regid + c) : GetGprFloat(out_regid + c);
    }
    return ok;
}

bool Ir3Vm::RunRange(const Ir3Program& prog,
                     int start_pc,
                     int end_pc,
                     Ir3ExecContext& mutable_ctx,
                     const Ir3ExecContext& const_ctx,
                     bool allow_stc) {
    const int n_insns = static_cast<int>(prog.insns.size());
    int pc = std::max(0, start_pc);
    int limit = std::min(end_pc, n_insns);
    int steps = 0;
    constexpr int kMaxSteps = 4096;

    while (pc < limit && steps < kMaxSteps) {
        ++steps;
        const Ir3Insn& ins = prog.insns[pc];

        switch (ins.cat) {
            case 0: {
                switch (ins.opc) {
                    case 0: // nop
                    case 21: // getone
                    case 23: // shps
                        ++pc;
                        break;
                    case 24: // shpe
                    case 4:  // ret
                    case 6:  // end
                        return true;
                    case 5: // kill
                        killed_ = true;
                        return true;
                    case 1: { // br
                        bool p = ((pred_mask_ & 1u) != 0);
                        pc = p ? (pc + ins.cat0_immed) : (pc + 1);
                        break;
                    }
                    case 2: // jump
                        pc = pc + ins.cat0_immed;
                        break;
                    default:
                        ++pc;
                        break;
                }
                continue;
            }
            case 1: { // mov / cov
                bool src_half = IsHalfType(ins.cat1_src_type);
                bool dst_half = IsHalfType(ins.cat1_dst_type);
                bool src_float = (ins.cat1_src_type == 0 || ins.cat1_src_type == 1);
                bool dst_float = (ins.cat1_dst_type == 0 || ins.cat1_dst_type == 1);
                bool src_signed = (ins.cat1_src_type == 4 || ins.cat1_src_type == 5 || ins.cat1_src_type == 7);
                bool dst_signed = (ins.cat1_dst_type == 4 || ins.cat1_dst_type == 5 || ins.cat1_dst_type == 7);

                for (uint32_t r = 0; r <= ins.rpt; ++r) {
                    uint32_t dst_sid = ins.dst_rel
                                           ? static_cast<uint32_t>(std::max<int32_t>(0, addr_a0_x_ + static_cast<int32_t>(ins.dst_scalar) + static_cast<int32_t>(r)))
                                           : (ins.dst_scalar + r);
                    if (ins.cat1_src_type == ins.cat1_dst_type) {
                        if (src_float) {
                            float f = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            WriteFloatDst(dst_sid, dst_half, f, false);
                        } else {
                            uint32_t bits = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, dst_half, bits);
                        }
                    } else if (src_float && dst_float) {
                        float f = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                        WriteFloatDst(dst_sid, dst_half, f, false);
                    } else if (!src_float && dst_float) {
                        float f = src_signed
                                      ? static_cast<float>(ReadIntOperand(ins.srcs[0], r, src_half, const_ctx))
                                      : static_cast<float>(ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx));
                        WriteFloatDst(dst_sid, dst_half, f, false);
                    } else if (src_float && !dst_float) {
                        float f = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                        uint32_t out_bits = dst_signed ? static_cast<uint32_t>(static_cast<int32_t>(f))
                                                       : static_cast<uint32_t>(std::max(0.0f, f));
                        WriteBitsDst(dst_sid, dst_half, out_bits);
                    } else {
                        uint32_t bits = src_signed
                                            ? static_cast<uint32_t>(ReadIntOperand(ins.srcs[0], r, src_half, const_ctx))
                                            : ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                        WriteBitsDst(dst_sid, dst_half, bits);
                    }
                }
                break;
            }
            case 2: {
                const bool src_half = !ins.full;
                if (ins.opc == 57) { // bary.f / flat.b
                    bool is_flat = ((ins.raw >> 50) & 1u) != 0;
                    uint32_t base_slot = (ins.srcs[0].kind == Ir3Operand::Kind::IMMED_INT ||
                                          ins.srcs[0].kind == Ir3Operand::Kind::IMMED_U32)
                                             ? static_cast<uint32_t>(ins.srcs[0].imm_u32 & 0xFFu)
                                             : (ins.srcs[0].reg_scalar & 0xFFu);
                    uint32_t ij_sid = ins.srcs[1].reg_scalar;
                    float i_w = GetGprFloat(ij_sid);
                    float j_w = GetGprFloat(ij_sid + 1);
                    float w0 = 1.0f - i_w - j_w;

                    for (uint32_t r = 0; r <= ins.rpt; ++r) {
                        uint32_t slot = base_slot + (ins.srcs[0].is_repeat_inc ? r : 0u);
                        float val = 0.0f;
                        if (slot < const_ctx.vpc_scalar_count && const_ctx.vpc_v0) {
                            if (is_flat) {
                                val = const_ctx.vpc_v0[slot];
                            } else {
                                float v0 = const_ctx.vpc_v0[slot];
                                float v1 = const_ctx.vpc_v1 ? const_ctx.vpc_v1[slot] : v0;
                                float v2 = const_ctx.vpc_v2 ? const_ctx.vpc_v2[slot] : v0;
                                val = w0 * v0 + i_w * v1 + j_w * v2;
                            }
                        }
                        if (is_flat) {
                            uint32_t raw_b = 0;
                            std::memcpy(&raw_b, &val, 4);
                            WriteBitsDst(ins.dst_scalar + r, ins.dst_half, raw_b);
                        } else {
                            WriteFloatDst(ins.dst_scalar + r, ins.dst_half, val, false);
                        }
                    }
                    break;
                }

                for (uint32_t r = 0; r <= ins.rpt; ++r) {
                    uint32_t dst_sid = ins.dst_scalar + r;
                    switch (ins.opc) {
                        case 0: { // add.f
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            float b = ReadFloatOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteFloatDst(dst_sid, ins.dst_half, a + b, ins.sat);
                            break;
                        }
                        case 1: { // min.f
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            float b = ReadFloatOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteFloatDst(dst_sid, ins.dst_half, std::fmin(a, b), ins.sat);
                            break;
                        }
                        case 2: { // max.f
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            float b = ReadFloatOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteFloatDst(dst_sid, ins.dst_half, std::fmax(a, b), ins.sat);
                            break;
                        }
                        case 3: { // mul.f
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            float b = ReadFloatOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteFloatDst(dst_sid, ins.dst_half, a * b, ins.sat);
                            break;
                        }
                        case 4: { // sign.f
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            float s = (a > 0.0f) ? 1.0f : ((a < 0.0f) ? -1.0f : 0.0f);
                            WriteFloatDst(dst_sid, ins.dst_half, s, ins.sat);
                            break;
                        }
                        case 5: { // cmps.f (returns 0 or 1; p0 stores in pred_mask_)
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            float b = ReadFloatOperand(ins.srcs[1], r, src_half, const_ctx);
                            bool res = EvalCond(ins.cond, a, b);
                            if ((dst_sid >> 2) == 63) {
                                uint32_t bit = 1u << (dst_sid & 3u);
                                if (res) pred_mask_ |= bit;
                                else pred_mask_ &= ~bit;
                            } else {
                                WriteBitsDst(dst_sid, ins.dst_half, res ? 1u : 0u);
                            }
                            break;
                        }
                        case 6: { // absneg.f
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            WriteFloatDst(dst_sid, ins.dst_half, a, ins.sat);
                            break;
                        }
                        case 9: { // floor.f
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            WriteFloatDst(dst_sid, ins.dst_half, std::floor(a), ins.sat);
                            break;
                        }
                        case 10: { // ceil.f
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            WriteFloatDst(dst_sid, ins.dst_half, std::ceil(a), ins.sat);
                            break;
                        }
                        case 11:
                        case 12: { // rndne.f / rndaz.f
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            WriteFloatDst(dst_sid, ins.dst_half, std::round(a), ins.sat);
                            break;
                        }
                        case 13: { // trunc.f
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            WriteFloatDst(dst_sid, ins.dst_half, std::trunc(a), ins.sat);
                            break;
                        }
                        case 16: { // add.u
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, a + b);
                            break;
                        }
                        case 17: { // add.s
                            int32_t a = ReadIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            int32_t b = ReadIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, static_cast<uint32_t>(a + b));
                            break;
                        }
                        case 18: { // sub.u
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, a - b);
                            break;
                        }
                        case 19: { // sub.s
                            int32_t a = ReadIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            int32_t b = ReadIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, static_cast<uint32_t>(a - b));
                            break;
                        }
                        case 20: { // cmps.u
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            bool res = EvalCond(ins.cond, a, b);
                            if ((dst_sid >> 2) == 63) {
                                uint32_t bit = 1u << (dst_sid & 3u);
                                if (res) pred_mask_ |= bit; else pred_mask_ &= ~bit;
                            } else {
                                WriteBitsDst(dst_sid, ins.dst_half, res ? 1u : 0u);
                            }
                            break;
                        }
                        case 21: { // cmps.s
                            int32_t a = ReadIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            int32_t b = ReadIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            bool res = EvalCond(ins.cond, a, b);
                            if ((dst_sid >> 2) == 63) {
                                uint32_t bit = 1u << (dst_sid & 3u);
                                if (res) pred_mask_ |= bit; else pred_mask_ &= ~bit;
                            } else {
                                WriteBitsDst(dst_sid, ins.dst_half, res ? 1u : 0u);
                            }
                            break;
                        }
                        case 22: { // min.u
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, std::min(a, b));
                            break;
                        }
                        case 23: { // min.s
                            int32_t a = ReadIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            int32_t b = ReadIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, static_cast<uint32_t>(std::min(a, b)));
                            break;
                        }
                        case 24: { // max.u
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, std::max(a, b));
                            break;
                        }
                        case 25: { // max.s
                            int32_t a = ReadIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            int32_t b = ReadIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, static_cast<uint32_t>(std::max(a, b)));
                            break;
                        }
                        case 26: { // absneg.s
                            int32_t a = ReadIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, static_cast<uint32_t>(a));
                            break;
                        }
                        case 28: { // and.b
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, a & b);
                            break;
                        }
                        case 29: { // or.b
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, a | b);
                            break;
                        }
                        case 30: { // not.b
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, ~a);
                            break;
                        }
                        case 31: { // xor.b
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, a ^ b);
                            break;
                        }
                        case 48: { // mul.u24
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, false, const_ctx) & 0xFFFFFFu;
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, false, const_ctx) & 0xFFFFFFu;
                            WriteBitsDst(dst_sid, ins.dst_half, a * b);
                            break;
                        }
                        case 49: { // mul.s24
                            int32_t a = ReadIntOperand(ins.srcs[0], r, false, const_ctx);
                            int32_t b = ReadIntOperand(ins.srcs[1], r, false, const_ctx);
                            WriteBitsDst(dst_sid, ins.dst_half, static_cast<uint32_t>(a * b));
                            break;
                        }
                        case 54: { // shl.b
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx) & 31u;
                            WriteBitsDst(dst_sid, ins.dst_half, a << b);
                            break;
                        }
                        case 55: { // shr.b
                            uint32_t a = ReadUIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx) & 31u;
                            WriteBitsDst(dst_sid, ins.dst_half, a >> b);
                            break;
                        }
                        case 56: { // ashr.b
                            int32_t a = ReadIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            uint32_t b = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx) & 31u;
                            WriteBitsDst(dst_sid, ins.dst_half, static_cast<uint32_t>(a >> b));
                            break;
                        }
                        default:
                            break;
                    }
                }
                break;
            }
            case 3: {
                const bool src_half = !ins.full;
                struct StagedCat3 {
                    uint32_t sid;
                    bool is_float;
                    bool half;
                    bool sat;
                    float f;
                    uint32_t u;
                } staged[4]{};
                uint32_t n_staged = 0;

                for (uint32_t r = 0; r <= ins.rpt && n_staged < 4u; ++r) {
                    uint32_t dst_sid = ins.dst_scalar + r;
                    switch (ins.opc) {
                        case 6: // mad.f16
                        case 7: { // mad.f32
                            float a = ReadFloatOperand(ins.srcs[0], r, src_half, const_ctx);
                            float b = ReadFloatOperand(ins.srcs[1], r, src_half, const_ctx);
                            float c = ReadFloatOperand(ins.srcs[2], r, src_half, const_ctx);
                            staged[n_staged++] = {dst_sid, true, ins.dst_half, ins.sat, a * b + c, 0u};
                            break;
                        }
                        case 4: // mad.u24
                        case 0: // mad.u16
                        case 2: // mad.s16
                        case 5: { // mad.s24
                            int32_t a = ReadIntOperand(ins.srcs[0], r, src_half, const_ctx);
                            int32_t b = ReadIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            int32_t c = ReadIntOperand(ins.srcs[2], r, src_half, const_ctx);
                            staged[n_staged++] = {dst_sid, false, ins.dst_half, false, 0.0f, static_cast<uint32_t>(a * b + c)};
                            break;
                        }
                        case 8:  // sel.b16
                        case 9:  // sel.b32
                        case 10: // sel.s16
                        case 11: { // sel.s32
                            uint32_t cond_v = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            const Ir3Operand& chosen = (cond_v != 0) ? ins.srcs[2] : ins.srcs[0];
                            uint32_t out_b = ReadUIntOperand(chosen, r, src_half, const_ctx);
                            staged[n_staged++] = {dst_sid, false, ins.dst_half, false, 0.0f, out_b};
                            break;
                        }
                        case 12: // sel.f16
                        case 13: { // sel.f32
                            uint32_t cond_v = ReadUIntOperand(ins.srcs[1], r, src_half, const_ctx);
                            const Ir3Operand& chosen = (cond_v != 0) ? ins.srcs[2] : ins.srcs[0];
                            float out_f = ReadFloatOperand(chosen, r, src_half, const_ctx);
                            staged[n_staged++] = {dst_sid, true, ins.dst_half, ins.sat, out_f, 0u};
                            break;
                        }
                        default:
                            break;
                    }
                }
                // Commit after all repeats read pre-instruction operands (matches A6xx ALU write latency)
                for (uint32_t i = 0; i < n_staged; ++i) {
                    if (staged[i].is_float) {
                        WriteFloatDst(staged[i].sid, staged[i].half, staged[i].f, staged[i].sat);
                    } else {
                        WriteBitsDst(staged[i].sid, staged[i].half, staged[i].u);
                    }
                }
                break;
            }
            case 4: { // SFU
                bool sfu_half = !ins.full || ins.opc >= 9;
                for (uint32_t r = 0; r <= ins.rpt; ++r) {
                    float a = ReadFloatOperand(ins.srcs[0], r, sfu_half, const_ctx);
                    float res = 0.0f;
                    switch (ins.opc) {
                        case 0: res = (a != 0.0f) ? (1.0f / a) : 0.0f; break; // rcp
                        case 1:
                        case 9: res = (a > 0.0f) ? (1.0f / std::sqrt(a)) : 0.0f; break; // rsq / hrsq
                        case 2:
                        case 10: res = (a > 0.0f) ? std::log2(a) : -128.0f; break; // log2 / hlog2
                        case 3:
                        case 11: res = std::exp2(a); break; // exp2 / hexp2
                        case 4: res = std::sin(a); break;
                        case 5: res = std::cos(a); break;
                        case 6: res = (a >= 0.0f) ? std::sqrt(a) : 0.0f; break;
                        default: break;
                    }
                    WriteFloatDst(ins.dst_scalar + r, ins.dst_half || ins.opc >= 9, res, ins.sat);
                }
                break;
            }
            case 5: { // Texture sample (sam, isam, saml, etc.)
                if (ins.opc == 3 || ins.opc == 4 || ins.opc == 5 || ins.opc == 0) {
                    float u = ins.cat5_s1_full ? GetGprFloat(ins.srcs[0].reg_scalar)
                                               : GetHalfGprFloat(ins.srcs[0].reg_scalar);
                    float v = ins.cat5_s1_full ? GetGprFloat(ins.srcs[0].reg_scalar + 1)
                                               : GetHalfGprFloat(ins.srcs[0].reg_scalar + 1);
                    float rgba[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                    if (const_ctx.sample_fn && *const_ctx.sample_fn) {
                        (*const_ctx.sample_fn)(ins.cat5_samp, ins.cat5_tex, u, v, rgba);
                    }
                    uint32_t out_idx = ins.dst_scalar;
                    for (uint32_t c = 0; c < 4; ++c) {
                        if (ins.wrmask & (1u << c)) {
                            WriteFloatDst(out_idx++, ins.dst_half, rgba[c], false);
                        }
                    }
                }
                break;
            }
            case 6: {
                if (ins.opc == 28 && allow_stc) { // stc
                    bool src_half = IsHalfType(ins.cat1_src_type);
                    uint32_t count = ins.rpt == 0 ? 1u : static_cast<uint32_t>(ins.rpt);
                    if (src_half) {
                        // 16-bit stc packs low half then high half into c[dst]
                        for (uint32_t i = 0; i < count; ++i) {
                            uint16_t h = GetHalfGprRaw(ins.srcs[0].reg_scalar + i);
                            uint32_t c_idx = ins.dst_scalar + (i >> 1);
                            if (c_idx < Ir3ExecContext::kMaxConstScalars) {
                                if (i & 1u) {
                                    mutable_ctx.const_u32[c_idx] =
                                        (mutable_ctx.const_u32[c_idx] & 0x0000FFFFu) | (static_cast<uint32_t>(h) << 16);
                                } else {
                                    mutable_ctx.const_u32[c_idx] =
                                        (mutable_ctx.const_u32[c_idx] & 0xFFFF0000u) | static_cast<uint32_t>(h);
                                }
                            }
                        }
                    } else {
                        for (uint32_t i = 0; i < count; ++i) {
                            if (ins.dst_scalar + i < Ir3ExecContext::kMaxConstScalars) {
                                mutable_ctx.const_u32[ins.dst_scalar + i] =
                                    GetGprU32(ins.srcs[0].reg_scalar + i);
                            }
                        }
                    }
                }
                break;
            }
            default:
                break;
        }
        ++pc;
    }
    return true;
}

} // namespace adreno::gpu
