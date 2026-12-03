#include "adreno_gpu_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace adreno::gpu {

namespace {

// A6xx PM4 Type-7 opcode constants verified against adreno_pm4.xml
constexpr uint32_t kPm4OpLoadState6Geom = 50;
constexpr uint32_t kPm4OpLoadState6Frag = 52;
constexpr uint32_t kPm4OpLoadState6     = 54;
constexpr uint32_t kPm4OpDrawIndxOffset = 56;
constexpr uint32_t kPm4OpDrawAuto       = 57;
constexpr uint32_t kPm4OpIndirectBuffer = 63;
constexpr uint32_t kPm4OpSetDrawState   = 67;
constexpr uint32_t kPm4OpBlit           = 44;

inline float Clamp01(float v) {
    if (std::isnan(v) || v < 0.0f) return 0.0f;
    return v > 1.0f ? 1.0f : v;
}

inline uint8_t QuantizeUnorm8(float v) {
    float c = Clamp01(v) * 255.0f + 0.5f;
    int32_t iv = static_cast<int32_t>(c);
    if (iv < 0) return 0;
    if (iv > 255) return 255;
    return static_cast<uint8_t>(iv);
}

inline float SrgbToLinear(float s) {
    if (s <= 0.04045f) return s / 12.92f;
    return std::pow((s + 0.055f) / 1.055f, 2.4f);
}

inline float LinearToSrgb(float l) {
    if (l <= 0.0031308f) return l * 12.92f;
    return 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f;
}

void ApplyColorSwap(uint8_t swap, float in[4]) {
    float t0 = in[0], t1 = in[1], t2 = in[2], t3 = in[3];
    switch (swap & 3u) {
        case 0: // WZYX -> RGBA
            break;
        case 1: // ZYXW -> BGRA
            in[0] = t2; in[1] = t1; in[2] = t0; in[3] = t3;
            break;
        case 2: // XYZW -> ABGR
            in[0] = t3; in[1] = t2; in[2] = t1; in[3] = t0;
            break;
        case 3: // YXWZ -> ARGB
            in[0] = t1; in[1] = t0; in[2] = t3; in[3] = t2;
            break;
    }
}

void ApplyTexSwizzle(const uint8_t swiz[4], const float raw[4], float out[4]) {
    for (int i = 0; i < 4; ++i) {
        switch (swiz[i]) {
            case 0: out[i] = raw[0]; break;
            case 1: out[i] = raw[1]; break;
            case 2: out[i] = raw[2]; break;
            case 3: out[i] = raw[3]; break;
            case 4: out[i] = 0.0f; break;
            case 5: out[i] = 1.0f; break;
            default: out[i] = raw[i]; break;
        }
    }
}

int32_t WrapCoord(int32_t c, int32_t size, uint8_t mode) {
    if (size <= 0) return 0;
    switch (mode) {
        case 0: { // REPEAT
            int32_t m = c % size;
            return m < 0 ? (m + size) : m;
        }
        case 2: { // MIRROR_REPEAT
            int32_t period = 2 * size;
            int32_t m = c % period;
            if (m < 0) m += period;
            return (m >= size) ? (period - 1 - m) : m;
        }
        case 1: // CLAMP_TO_EDGE
        default:
            if (c < 0) return 0;
            if (c >= size) return size - 1;
            return c;
    }
}

float EvalBlendFactor(uint8_t factor, float src_c, float dst_c, float src_a, float dst_a, float src1_a) {
    switch (factor) {
        case 0: return 0.0f;                     // ZERO
        case 1: return 1.0f;                     // ONE
        case 4: return src_c;                    // SRC_COLOR
        case 5: return 1.0f - src_c;             // ONE_MINUS_SRC_COLOR
        case 6: return src_a;                    // SRC_ALPHA
        case 7: return 1.0f - src_a;             // ONE_MINUS_SRC_ALPHA
        case 8: return dst_a;                    // DST_ALPHA
        case 9: return 1.0f - dst_a;             // ONE_MINUS_DST_ALPHA
        case 10: return dst_c;                   // DST_COLOR
        case 11: return 1.0f - dst_c;            // ONE_MINUS_DST_COLOR
        case 12: return std::fmin(src_a, 1.0f - dst_a); // SRC_ALPHA_SATURATE
        case 22: return src1_a;                  // SRC1_ALPHA
        case 23: return 1.0f - src1_a;           // ONE_MINUS_SRC1_ALPHA
        default: return 0.0f;
    }
}

float ApplyBlendOp(uint8_t op, float s_term, float d_term) {
    switch (op) {
        case 0: return s_term + d_term;               // ADD
        case 1: return s_term - d_term;               // SUBTRACT
        case 2: return d_term - s_term;               // REVSUBTRACT
        case 3: return std::fmin(s_term, d_term);     // MIN
        case 4: return std::fmax(s_term, d_term);     // MAX
        default: return s_term + d_term;
    }
}

float EdgeFunction(float ax, float ay, float bx, float by, float px, float py) {
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

void DecodeVfdAttribute(const VfdAttribState& dec, const uint8_t* ptr, size_t avail, float out_val[4]) {
    out_val[0] = 0.0f;
    out_val[1] = 0.0f;
    out_val[2] = 0.0f;
    out_val[3] = 1.0f;

    if (!ptr || avail == 0) return;

    switch (dec.format) {
        case 0x02: // A8_UNORM
            out_val[3] = ptr[0] / 255.0f;
            break;
        case 0x03: // 8_UNORM
            out_val[0] = ptr[0] / 255.0f;
            break;
        case 0x0F: // 8_8_UNORM
            if (avail >= 2) {
                out_val[0] = ptr[0] / 255.0f;
                out_val[1] = ptr[1] / 255.0f;
            }
            break;
        case 0x17: // 16_FLOAT
            if (avail >= 2) {
                uint16_t h = 0;
                std::memcpy(&h, ptr, 2);
                out_val[0] = Ir3Vm::HalfToFloat(h);
            }
            break;
        case 0x21: // 8_8_8_UNORM
            if (avail >= 3) {
                out_val[0] = ptr[0] / 255.0f;
                out_val[1] = ptr[1] / 255.0f;
                out_val[2] = ptr[2] / 255.0f;
            }
            break;
        case 0x30: // 8_8_8_8_UNORM
        case 0x31: // 8_8_8_X8_UNORM
            if (avail >= 4) {
                out_val[0] = ptr[0] / 255.0f;
                out_val[1] = ptr[1] / 255.0f;
                out_val[2] = ptr[2] / 255.0f;
                out_val[3] = (dec.format == 0x31) ? 1.0f : (ptr[3] / 255.0f);
                ApplyColorSwap(dec.swap, out_val);
            }
            break;
        case 0x45: // 16_16_FLOAT
            if (avail >= 4) {
                uint16_t h[2]{};
                std::memcpy(h, ptr, 4);
                out_val[0] = Ir3Vm::HalfToFloat(h[0]);
                out_val[1] = Ir3Vm::HalfToFloat(h[1]);
            }
            break;
        case 0x4A: // 32_FLOAT
            if (avail >= 4) {
                std::memcpy(&out_val[0], ptr, 4);
            }
            break;
        case 0x5A: // 16_16_16_FLOAT
            if (avail >= 6) {
                uint16_t h[3]{};
                std::memcpy(h, ptr, 6);
                out_val[0] = Ir3Vm::HalfToFloat(h[0]);
                out_val[1] = Ir3Vm::HalfToFloat(h[1]);
                out_val[2] = Ir3Vm::HalfToFloat(h[2]);
            }
            break;
        case 0x62: // 16_16_16_16_FLOAT
            if (avail >= 8) {
                uint16_t h[4]{};
                std::memcpy(h, ptr, 8);
                for (int i = 0; i < 4; ++i) out_val[i] = Ir3Vm::HalfToFloat(h[i]);
            }
            break;
        case 0x67: // 32_32_FLOAT
            if (avail >= 8) {
                std::memcpy(out_val, ptr, 8);
            }
            break;
        case 0x74: // 32_32_32_FLOAT
            if (avail >= 12) {
                std::memcpy(out_val, ptr, 12);
            }
            break;
        case 0x82: // 32_32_32_32_FLOAT
            if (avail >= 16) {
                std::memcpy(out_val, ptr, 16);
            }
            break;
        default:
            break;
    }
}

TextureDescriptor DecodeTexConst(const uint32_t dw[16]) {
    TextureDescriptor t;
    t.tile_mode = static_cast<uint8_t>(dw[0] & 0x3u);
    t.srgb = ((dw[0] >> 2) & 1u) != 0;
    t.swiz[0] = static_cast<uint8_t>((dw[0] >> 4) & 0x7u);
    t.swiz[1] = static_cast<uint8_t>((dw[0] >> 7) & 0x7u);
    t.swiz[2] = static_cast<uint8_t>((dw[0] >> 10) & 0x7u);
    t.swiz[3] = static_cast<uint8_t>((dw[0] >> 13) & 0x7u);
    t.format = static_cast<uint8_t>((dw[0] >> 22) & 0xFFu);
    t.swap = static_cast<uint8_t>((dw[0] >> 30) & 0x3u);

    t.width = dw[1] & 0x7FFFu;
    t.height = (dw[1] >> 15) & 0x7FFFu;

    uint32_t pitchalign = dw[2] & 0xFu;
    t.pitch_bytes = (dw[2] >> 7) & 0x3FFFFFu;
    uint32_t min_pitch = 64u << pitchalign;
    if (t.pitch_bytes < min_pitch) {
        t.pitch_bytes = min_pitch;
    }
    t.tex_type = static_cast<uint8_t>((dw[2] >> 29) & 0x7u);

    // Base GPA in A6XX_TEX_CONST: dw[4] (LO), dw[5][16:0] (HI)
    // Upper bits dw[5][31:17] encode DEPTH/metadata (e.g. 0x00020000 -> DEPTH=1).
    t.base_gpa = static_cast<uint64_t>(dw[4]) | (static_cast<uint64_t>(dw[5] & 0x1FFFFu) << 32);

    t.flag_gpa = static_cast<uint64_t>(dw[7]);
    t.has_flags = (dw[7] >= 0x40000000u);
    t.valid = (t.width > 0 && t.height > 0 && t.base_gpa != 0);
    return t;
}

} // namespace

AdrenoGpuRenderer::AdrenoGpuRenderer(uint32_t target_w, uint32_t target_h)
    : target_w_(target_w), target_h_(target_h) {
    fb_rgba_.assign(static_cast<size_t>(target_w_) * target_h_ * 4, 0);
    ResetGpuState();
}

void AdrenoGpuRenderer::SetTargetDimensions(uint32_t w, uint32_t h) {
    target_w_ = w;
    target_h_ = h;
    fb_rgba_.assign(static_cast<size_t>(target_w_) * target_h_ * 4, 0);
}

void AdrenoGpuRenderer::SetGuestMemReader(GuestMemReadFn reader) {
    mem_reader_ = std::move(reader);
    frame_mem_cache_.clear();
}

void AdrenoGpuRenderer::MapMemory(uint64_t gpa, std::vector<uint8_t> data) {
    for (auto& kv : mapped_regions_) {
        if (kv.first == gpa) {
            kv.second = std::move(data);
            frame_mem_cache_.erase(gpa);
            return;
        }
    }
    mapped_regions_.emplace_back(gpa, std::move(data));
    frame_mem_cache_.erase(gpa);
}

void AdrenoGpuRenderer::ClearMappedMemory() {
    mapped_regions_.clear();
    frame_mem_cache_.clear();
    shader_cache_.clear();
}

void AdrenoGpuRenderer::ClearFramebuffer(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    size_t px_count = static_cast<size_t>(target_w_) * target_h_;
    fb_rgba_.resize(px_count * 4);
    for (size_t i = 0; i < px_count; ++i) {
        fb_rgba_[i * 4 + 0] = r;
        fb_rgba_[i * 4 + 1] = g;
        fb_rgba_[i * 4 + 2] = b;
        fb_rgba_[i * 4 + 3] = a;
    }
}

void AdrenoGpuRenderer::SetScissorOverride(bool enabled, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    scissor_override_enabled_ = enabled;
    scissor_ovr_x_ = x;
    scissor_ovr_y_ = y;
    scissor_ovr_w_ = w;
    scissor_ovr_h_ = h;
}

void AdrenoGpuRenderer::ResetGpuState() {
    state_ = A6xxState{};
    state_.vp_xoff = static_cast<float>(target_w_) * 0.5f;
    state_.vp_xscale = static_cast<float>(target_w_) * 0.5f;
    state_.vp_yoff = static_cast<float>(target_h_) * 0.5f;
    state_.vp_yscale = -static_cast<float>(target_h_) * 0.5f;
    state_.vs_ctx.merged_regs = true;
    state_.vs_ctx.constant_demotion = true;
    state_.fs_ctx.merged_regs = true;
    state_.fs_ctx.constant_demotion = true;
}

size_t AdrenoGpuRenderer::ComputeTile63ByteOffset(uint32_t x, uint32_t y, uint32_t pitch_bytes) {
    // Verified bit-exact against captured 452x149 FMT6_8_8_8_8_UNORM (PITCH=2048B)
    uint32_t px = x & 15u;
    uint32_t py = y & 3u;
    uint32_t p = (px & 1u) | ((py & 1u) << 1) | (((px >> 1) & 1u) << 2)
               | (((py >> 1) & 1u) << 3) | (((px >> 2) & 1u) << 4) | (((px >> 3) & 1u) << 5);

    uint32_t xt = x >> 4;
    uint32_t yt = y >> 2;
    uint32_t x0 = xt & 1u;
    uint32_t x1 = (xt >> 1) & 1u;
    uint32_t y0 = yt & 1u;
    uint32_t y1 = (yt >> 1) & 1u;

    uint32_t lo3 = (y0 << 2) | ((y1 ^ y0) << 1) | y1;
    if (x1) lo3 ^= 2u;
    if (x0) lo3 ^= 7u;

    uint32_t col32 = xt >> 1;
    uint32_t band16 = y >> 4;
    uint32_t num_col32 = std::max<uint32_t>(1u, pitch_bytes / 128u);
    if ((band16 & 1u) && num_col32 >= 16u && (col32 ^ 8u) < num_col32) {
        col32 ^= 8u;
    }

    uint32_t tile_idx = (band16 * num_col32 + col32) * 8u + lo3;
    return static_cast<size_t>(tile_idx) * 256u + static_cast<size_t>(p) * 4u;
}

bool AdrenoGpuRenderer::ReadGuestMemory(uint64_t gpa, size_t size, std::vector<uint8_t>& out) {
    if (size == 0) return false;
    for (const auto& kv : mapped_regions_) {
        uint64_t base = kv.first;
        const auto& buf = kv.second;
        if (gpa >= base && gpa < base + buf.size()) {
            size_t off = static_cast<size_t>(gpa - base);
            size_t avail = std::min(size, buf.size() - off);
            out.assign(buf.begin() + off, buf.begin() + off + avail);
            return true;
        }
    }
    if (mem_reader_) {
        return mem_reader_(gpa, size, out);
    }
    return false;
}

const std::vector<uint8_t>* AdrenoGpuRenderer::GetCachedResource(uint64_t gpa, size_t min_bytes) {
    if (gpa == 0) return nullptr;
    auto it = frame_mem_cache_.find(gpa);
    if (it != frame_mem_cache_.end() && it->second.size() >= min_bytes) {
        return &it->second;
    }
    std::vector<uint8_t> buf;
    if (!ReadGuestMemory(gpa, min_bytes, buf) || buf.empty()) {
        return nullptr;
    }
    auto res = frame_mem_cache_.emplace(gpa, std::move(buf));
    if (!res.second) {
        res.first->second = std::move(buf);
    }
    return &res.first->second;
}

const Ir3Program* AdrenoGpuRenderer::LoadShaderProgram(uint64_t gpa, bool merged_regs, bool const_demotion) {
    if (gpa == 0) return nullptr;
    auto it = shader_cache_.find(gpa);
    if (it != shader_cache_.end()) {
        return &it->second;
    }
    const auto* bytes = GetCachedResource(gpa, 1024);
    if (!bytes) {
        bytes = GetCachedResource(gpa, 256);
    }
    if (!bytes || bytes->size() < 8) return nullptr;

    Ir3Program prog = Ir3Vm::DecodeProgram(bytes->data(), bytes->size(), merged_regs, const_demotion);
    auto ins = shader_cache_.emplace(gpa, std::move(prog));
    return &ins.first->second;
}

GpuRenderStats AdrenoGpuRenderer::ExecuteSubmission(uint64_t ib1_gpa, uint32_t size_dwords, bool clear_fb) {
    stats_ = GpuRenderStats{};
    stats_.render_width = target_w_;
    stats_.render_height = target_h_;
    if (clear_fb) {
        ClearFramebuffer(0, 0, 0, 0);
    }
    frame_mem_cache_.clear();
    shader_cache_.clear();
    ResetGpuState();

    if (ib1_gpa == 0 || size_dwords == 0 || size_dwords > 262144u) {
        return stats_;
    }
    const auto* buf = GetCachedResource(ib1_gpa, static_cast<size_t>(size_dwords) * 4u);
    if (!buf || buf->size() < 4) {
        return stats_;
    }

    size_t actual_dw = std::min<size_t>(size_dwords, buf->size() / 4);
    std::vector<uint32_t> dwords(actual_dw);
    std::memcpy(dwords.data(), buf->data(), actual_dw * 4);

    stats_.ib_packets_executed++;
    ProcessPm4Stream(dwords.data(), dwords.size(), 0);
    stats_.last_blit_dst_gpa = state_.rb_blit_dst_gpa;
    stats_.last_blit_dst_info = state_.rb_blit_dst_info;
    stats_.rendered_any_draw = (stats_.draw_calls > 0);
    return stats_;
}

GpuRenderStats AdrenoGpuRenderer::ExecutePm4Dwords(const uint32_t* dwords, size_t count, bool clear_fb) {
    stats_ = GpuRenderStats{};
    stats_.render_width = target_w_;
    stats_.render_height = target_h_;
    if (clear_fb) {
        ClearFramebuffer(0, 0, 0, 0);
    }
    ResetGpuState();

    if (!dwords || count == 0) {
        return stats_;
    }
    ProcessPm4Stream(dwords, count, 0);
    stats_.last_blit_dst_gpa = state_.rb_blit_dst_gpa;
    stats_.last_blit_dst_info = state_.rb_blit_dst_info;
    stats_.rendered_any_draw = (stats_.draw_calls > 0);
    return stats_;
}

void AdrenoGpuRenderer::ProcessPm4Stream(const uint32_t* dwords, size_t count, int depth) {
    if (!dwords || depth > 4) return;

    size_t idx = 0;
    while (idx < count) {
        uint32_t hdr = dwords[idx];
        if (hdr == 0x00000000u || hdr == 0xAAAAAAAAu || hdr == 0xFFFFFFFFu) {
            ++idx;
            continue;
        }
        uint32_t type = hdr >> 28;
        if (type == 4u) {
            uint32_t reg_base = (hdr >> 8) & 0x3FFFFu;
            uint32_t cnt = hdr & 0x7Fu;
            if (idx + 1 + cnt > count) break;
            for (uint32_t k = 0; k < cnt; ++k) {
                HandleType4Write(reg_base + k, dwords[idx + 1 + k]);
            }
            idx += 1 + cnt;
        } else if (type == 7u) {
            uint32_t opcode = (hdr >> 16) & 0x7Fu;
            uint32_t len = hdr & 0x7FFFu;
            if (idx + 1 + len > count) break;
            const uint32_t* pl = dwords + idx + 1;

            switch (opcode) {
                case kPm4OpIndirectBuffer:
                    if (len >= 3) {
                        uint64_t child_gpa = static_cast<uint64_t>(pl[0]) |
                                             (static_cast<uint64_t>(pl[1]) << 32);
                        uint32_t child_dw = pl[2];
                        if (child_gpa >= 0x40000000ULL && child_dw > 0 && child_dw <= 65536u) {
                            const auto* child = GetCachedResource(child_gpa, static_cast<size_t>(child_dw) * 4u);
                            if (child && child->size() >= 4) {
                                size_t n_dw = std::min<size_t>(child_dw, child->size() / 4);
                                std::vector<uint32_t> child_words(n_dw);
                                std::memcpy(child_words.data(), child->data(), n_dw * 4);
                                stats_.ib_packets_executed++;
                                ProcessPm4Stream(child_words.data(), child_words.size(), depth + 1);
                            }
                        }
                    }
                    break;
                case kPm4OpSetDrawState:
                    HandleSetDrawState(pl, len, depth);
                    break;
                case kPm4OpLoadState6Geom:
                case kPm4OpLoadState6Frag:
                case kPm4OpLoadState6:
                    HandleLoadState6(pl, len);
                    break;
                case kPm4OpDrawIndxOffset:
                case kPm4OpDrawAuto:
                    HandleDrawIndxOffset(pl, len);
                    break;
                case kPm4OpBlit:
                default:
                    break;
            }
            idx += 1 + len;
        } else {
            ++idx;
        }
    }
}

void AdrenoGpuRenderer::HandleType4Write(uint32_t reg, uint32_t value) {
    if (reg == 0xA000u) {
        state_.vfd_fetch_cnt = value & 0x3Fu;
        state_.vfd_decode_cnt = (value >> 8) & 0x3Fu;
    } else if (reg >= 0xA010u && reg < 0xA090u) {
        uint32_t slot = (reg - 0xA010u) / 4u;
        uint32_t field = (reg - 0xA010u) % 4u;
        if (slot < 32) {
            if (field == 0) state_.vfd_fetch[slot].base_gpa = (state_.vfd_fetch[slot].base_gpa & ~0xFFFFFFFFULL) | value;
            else if (field == 1) state_.vfd_fetch[slot].base_gpa = (state_.vfd_fetch[slot].base_gpa & 0xFFFFFFFFULL) | (static_cast<uint64_t>(value) << 32);
            else if (field == 2) state_.vfd_fetch[slot].buf_size = value;
            else if (field == 3) state_.vfd_fetch[slot].stride = value & 0xFFFu;
        }
    } else if (reg >= 0xA090u && reg < 0xA0D0u) {
        uint32_t slot = (reg - 0xA090u) / 2u;
        uint32_t field = (reg - 0xA090u) % 2u;
        if (slot < 32 && field == 0) {
            state_.vfd_decode[slot].fetch_idx = value & 0x1Fu;
            state_.vfd_decode[slot].byte_offset = (value >> 5) & 0xFFFu;
            state_.vfd_decode[slot].instanced = ((value >> 17) & 1u) != 0;
            state_.vfd_decode[slot].format = static_cast<uint8_t>((value >> 20) & 0xFFu);
            state_.vfd_decode[slot].swap = static_cast<uint8_t>((value >> 28) & 0x3u);
        }
    } else if (reg >= 0xA0D0u && reg < 0xA0F0u) {
        uint32_t slot = reg - 0xA0D0u;
        if (slot < 32) {
            state_.vfd_decode[slot].writemask = static_cast<uint8_t>(value & 0xFu);
            state_.vfd_decode[slot].dst_regid = static_cast<uint8_t>((value >> 4) & 0xFFu);
        }
    } else if (reg >= 0x8010u && reg <= 0x8015u) {
        float fv = 0.0f;
        std::memcpy(&fv, &value, 4);
        state_.vp_set = true;
        switch (reg - 0x8010u) {
            case 0: state_.vp_xoff = fv; break;
            case 1: state_.vp_xscale = fv; break;
            case 2: state_.vp_yoff = fv; break;
            case 3: state_.vp_yscale = fv; break;
            case 4: state_.vp_zoff = fv; break;
            case 5: state_.vp_zscale = fv; break;
        }
    } else if (reg == 0x8090u) {
        state_.gras_su_cntl = value;
    } else if (reg == 0x80F0u) {
        state_.sc_min_x = static_cast<int32_t>(value & 0xFFFFu);
        state_.sc_min_y = static_cast<int32_t>((value >> 16) & 0xFFFFu);
        state_.sc_set = true;
    } else if (reg == 0x80F1u) {
        state_.sc_max_x = static_cast<int32_t>(value & 0xFFFFu);
        state_.sc_max_y = static_cast<int32_t>((value >> 16) & 0xFFFFu);
        state_.sc_set = true;
    } else if (reg == 0xA800u) {
        state_.sp_vs_ctrl0 = value;
        state_.vs_ctx.merged_regs = ((value >> 20) & 1u) != 0;
    } else if (reg == 0xA802u) {
        // SP_VS_OUTPUT_CNTL OUT[5:0]
    } else if (reg >= 0xA803u && reg < 0xA813u) {
        state_.sp_vs_out[reg - 0xA803u] = value;
    } else if (reg >= 0xA813u && reg < 0xA81Bu) {
        state_.sp_vs_vpc_dst[reg - 0xA813u] = value;
    } else if (reg == 0xA81Cu) {
        state_.sp_vs_obj_start = (state_.sp_vs_obj_start & ~0xFFFFFFFFULL) | value;
    } else if (reg == 0xA81Du) {
        state_.sp_vs_obj_start = (state_.sp_vs_obj_start & 0xFFFFFFFFULL) | (static_cast<uint64_t>(value) << 32);
    } else if (reg == 0x9301u) {
        state_.vpc_vs_pack = value;
    } else if (reg == 0x9304u) {
        state_.vpc_cntl_0 = value;
    } else if (reg == 0xA980u) {
        state_.sp_fs_ctrl0 = value;
        state_.fs_ctx.merged_regs = ((value >> 20) & 1u) != 0;
    } else if (reg == 0xA983u) {
        state_.sp_fs_obj_start = (state_.sp_fs_obj_start & ~0xFFFFFFFFULL) | value;
    } else if (reg == 0xA984u) {
        state_.sp_fs_obj_start = (state_.sp_fs_obj_start & 0xFFFFFFFFULL) | (static_cast<uint64_t>(value) << 32);
    } else if (reg == 0xA98Du) {
        state_.sp_fs_output_cnt = value & 0xFu;
    } else if (reg >= 0xA98Eu && reg < 0xA996u) {
        state_.sp_fs_output[reg - 0xA98Eu] = value;
        state_.sp_fs_output_set = true;
    } else if (reg == 0xB984u) {
        state_.hlsq_ctrl3 = value;
    } else if (reg == 0xB985u) {
        state_.hlsq_ctrl4 = value;
    } else if (reg == 0xAB00u) {
        state_.sp_mode_control = value;
        bool dem = (value & 1u) != 0;
        state_.vs_ctx.constant_demotion = dem;
        state_.fs_ctx.constant_demotion = dem;
    } else if (reg == 0x8820u) {
        state_.mrt0.blend_enable = (value & 1u) != 0;
        state_.mrt0.rop_code = static_cast<uint8_t>((value >> 3) & 0xFu);
        state_.mrt0.component_enable = static_cast<uint8_t>((value >> 7) & 0xFu);
    } else if (reg == 0x8821u) {
        state_.mrt0.rgb_src_factor   = static_cast<uint8_t>(value & 0x1Fu);
        state_.mrt0.rgb_op           = static_cast<uint8_t>((value >> 5) & 0x7u);
        state_.mrt0.rgb_dst_factor   = static_cast<uint8_t>((value >> 8) & 0x1Fu);
        state_.mrt0.alpha_src_factor = static_cast<uint8_t>((value >> 16) & 0x1Fu);
        state_.mrt0.alpha_op         = static_cast<uint8_t>((value >> 21) & 0x7u);
        state_.mrt0.alpha_dst_factor = static_cast<uint8_t>((value >> 24) & 0x1Fu);
    } else if (reg == 0x8822u) {
        state_.mrt0.color_format = static_cast<uint8_t>(value & 0xFFu);
        state_.mrt0.color_swap   = static_cast<uint8_t>((value >> 13) & 0x3u);
    } else if (reg == 0x8823u) {
        state_.rb_mrt0_pitch = (value & 0x3FFu) << 6;
    } else if (reg == 0x8825u) {
        state_.rb_mrt0_base = (state_.rb_mrt0_base & ~0xFFFFFFFFULL) | value;
    } else if (reg == 0x8826u) {
        state_.rb_mrt0_base = (state_.rb_mrt0_base & 0xFFFFFFFFULL) | (static_cast<uint64_t>(value) << 32);
    } else if (reg == 0x88D7u) {
        state_.rb_blit_dst_info = value;
    } else if (reg == 0x88D8u) {
        state_.rb_blit_dst_gpa = (state_.rb_blit_dst_gpa & ~0xFFFFFFFFULL) | value;
        if (value == 0x13000u) stats_.has_scanout_blit = true;
    } else if (reg == 0x88D9u) {
        state_.rb_blit_dst_gpa = (state_.rb_blit_dst_gpa & 0xFFFFFFFFULL) | (static_cast<uint64_t>(value) << 32);
    } else if (reg == 0x88DAu) {
        state_.rb_blit_dst_pitch = value;
    }
}

void AdrenoGpuRenderer::HandleSetDrawState(const uint32_t* pl, uint32_t len, int depth) {
    for (uint32_t i = 0; i + 2 < len; i += 3) {
        uint32_t ctrl = pl[i];
        uint32_t cnt = ctrl & 0xFFFFu;
        bool disable = ((ctrl >> 17) & 1u) != 0;
        bool disable_all = ((ctrl >> 18) & 1u) != 0;
        uint32_t pass_bits = (ctrl >> 20) & 0x7u;
        if (disable || disable_all || cnt == 0) continue;
        // Skip BINNING-only SDS groups (BINNING=1, GMEM=0, SYSMEM=0) so they never
        // clobber the rendering shader or state
        if (pass_bits == 1u) continue;

        uint64_t gpa = static_cast<uint64_t>(pl[i + 1]) | (static_cast<uint64_t>(pl[i + 2]) << 32);
        if (gpa >= 0x40000000ULL && cnt <= 4096u) {
            const auto* buf = GetCachedResource(gpa, static_cast<size_t>(cnt) * 4u);
            if (buf && buf->size() >= 4) {
                size_t n_dw = std::min<size_t>(cnt, buf->size() / 4);
                std::vector<uint32_t> sds_words(n_dw);
                std::memcpy(sds_words.data(), buf->data(), n_dw * 4);
                stats_.sds_groups_executed++;
                ProcessPm4Stream(sds_words.data(), sds_words.size(), depth + 1);
            }
        }
    }
}

void AdrenoGpuRenderer::HandleLoadState6(const uint32_t* pl, uint32_t len) {
    if (len < 3) return;
    uint32_t w0 = pl[0];
    uint32_t dst_off = w0 & 0x3FFFu;
    uint32_t st_type = (w0 >> 14) & 0x3u;  // 0=SHADER/SAMP, 1=CONST/TEX_CONST, 2=UBO, 3=IBO
    uint32_t st_src  = (w0 >> 16) & 0x3u;  // 0=DIRECT, 2=INDIRECT
    uint32_t st_blk  = (w0 >> 18) & 0xFu;  // 0=VS_TEX, 4=FS_TEX, 8=VS_SHADER, 12=FS_SHADER
    uint32_t units   = w0 >> 22;

    std::vector<uint8_t> direct_bytes;
    const std::vector<uint8_t>* data = nullptr;
    uint64_t src_gpa = static_cast<uint64_t>(pl[1]) | (static_cast<uint64_t>(pl[2]) << 32);

    if (st_src == 0u) {
        if (len > 3) {
            size_t b = static_cast<size_t>(len - 3) * 4u;
            direct_bytes.resize(b);
            std::memcpy(direct_bytes.data(), pl + 3, b);
            data = &direct_bytes;
        }
    } else if (st_src == 2u && src_gpa >= 0x40000000ULL) {
        size_t req_bytes = std::max<size_t>(64u, static_cast<size_t>(std::max(1u, units)) * 64u);
        if (st_type == 1u && (st_blk == 0x8u || st_blk == 0xCu)) {
            req_bytes = std::max<size_t>(16u, static_cast<size_t>(std::max(1u, units)) * 16u);
        } else if (st_type == 0u && (st_blk == 0x8u || st_blk == 0xCu)) {
            req_bytes = 1024u;
        }
        data = GetCachedResource(src_gpa, req_bytes);
    }

    if (st_blk == 0x8u || st_blk == 0xCu) { // VS_SHADER or FS_SHADER
        bool is_fs = (st_blk == 0xCu);
        if (st_type == 0u) { // ST6_SHADER
            uint64_t shd_gpa = src_gpa;
            if (shd_gpa >= 0x40000000ULL) {
                bool mreg = is_fs ? state_.fs_ctx.merged_regs : state_.vs_ctx.merged_regs;
                bool cdem = is_fs ? state_.fs_ctx.constant_demotion : state_.vs_ctx.constant_demotion;
                const Ir3Program* prog = LoadShaderProgram(shd_gpa, mreg, cdem);
                if (prog && prog->valid) {
                    if (is_fs) {
                        state_.fs_prog = *prog;
                        state_.bound_fs_gpa = shd_gpa;
                        state_.fs_prolog_dirty = true;
                    } else {
                        state_.vs_prog = *prog;
                        state_.bound_vs_gpa = shd_gpa;
                    }
                }
            }
        } else if (st_type == 1u && data) { // ST6_CONSTANTS
            Ir3ExecContext& ctx = is_fs ? state_.fs_ctx : state_.vs_ctx;
            size_t max_u32 = data->size() / 4u;
            size_t vec4_limit = std::min<size_t>(max_u32, static_cast<size_t>(std::max(1u, units)) * 4u);
            size_t base_scalar = static_cast<size_t>(dst_off) * 4u;
            for (size_t s = 0; s < vec4_limit && (base_scalar + s) < Ir3ExecContext::kMaxConstScalars; ++s) {
                uint32_t v = 0;
                std::memcpy(&v, data->data() + s * 4u, 4);
                ctx.const_u32[base_scalar + s] = v;
            }
            if (is_fs) state_.fs_prolog_dirty = true;
        }
    } else if (st_blk == 0x4u && data) { // SB6_FS_TEX
        if (st_type == 0u) { // Sampler state (16 bytes per sampler)
            size_t max_dw = std::min<size_t>(data->size() / 4u, 64u - dst_off * 4u);
            for (size_t k = 0; k < max_dw; ++k) {
                std::memcpy(&state_.fs_samp_dwords[dst_off * 4u + k], data->data() + k * 4u, 4);
            }
        } else if (st_type == 1u) { // A6XX_TEX_CONST (64 bytes per texture)
            size_t cnt_tex = std::max<size_t>(1u, units);
            for (size_t t = 0; t < cnt_tex && (dst_off + t) < 16u; ++t) {
                size_t byte_off = t * 64u;
                if (byte_off + 64u <= data->size()) {
                    uint32_t dw[16]{};
                    std::memcpy(dw, data->data() + byte_off, 64);
                    TextureDescriptor desc = DecodeTexConst(dw);
                    if (desc.valid) {
                        uint32_t s_dw0 = state_.fs_samp_dwords[(dst_off + t) * 4u];
                        uint8_t mag = static_cast<uint8_t>((s_dw0 >> 1) & 3u);
                        uint8_t minf = static_cast<uint8_t>((s_dw0 >> 3) & 3u);
                        desc.bilinear = (mag == 1u || minf == 1u);
                        desc.wrap_s = static_cast<uint8_t>((s_dw0 >> 5) & 7u);
                        desc.wrap_t = static_cast<uint8_t>((s_dw0 >> 8) & 7u);
                        state_.fs_tex[dst_off + t] = desc;
                    }
                }
            }
        }
    }
}

void AdrenoGpuRenderer::FetchTexelRaw(const TextureDescriptor& tex,
                                      const std::vector<uint8_t>& bytes,
                                      int32_t tx, int32_t ty,
                                      float out_rgba[4]) const {
    out_rgba[0] = out_rgba[1] = out_rgba[2] = 0.0f;
    out_rgba[3] = 1.0f;
    if (!tex.valid || bytes.empty()) return;

    int32_t x = WrapCoord(tx, static_cast<int32_t>(tex.width), tex.wrap_s);
    int32_t y = WrapCoord(ty, static_cast<int32_t>(tex.height), tex.wrap_t);

    size_t byte_off = 0;
    if (tex.tile_mode == 3u) {
        byte_off = ComputeTile63ByteOffset(static_cast<uint32_t>(x), static_cast<uint32_t>(y), tex.pitch_bytes);
    } else {
        uint32_t bpp = (tex.format == 0x02u || tex.format == 0x03u) ? 1u : (tex.format == 0x0Eu ? 2u : 4u);
        byte_off = static_cast<size_t>(y) * tex.pitch_bytes + static_cast<size_t>(x) * bpp;
    }

    float raw[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    if (tex.format == 0x02u && byte_off < bytes.size()) { // A8_UNORM
        raw[0] = raw[1] = raw[2] = 0.0f;
        raw[3] = bytes[byte_off] / 255.0f;
    } else if (tex.format == 0x03u && byte_off < bytes.size()) { // R8_UNORM
        raw[0] = bytes[byte_off] / 255.0f;
    } else if (tex.format == 0x0Eu && byte_off + 1 < bytes.size()) { // RGB565
        uint16_t p = static_cast<uint16_t>(bytes[byte_off]) | (static_cast<uint16_t>(bytes[byte_off + 1]) << 8);
        raw[0] = ((p >> 11) & 0x1Fu) / 31.0f;
        raw[1] = ((p >> 5) & 0x3Fu) / 63.0f;
        raw[2] = (p & 0x1Fu) / 31.0f;
        raw[3] = 1.0f;
    } else if (byte_off + 3 < bytes.size()) { // 8_8_8_8_UNORM / 8_8_8_X8_UNORM
        raw[0] = bytes[byte_off + 0] / 255.0f;
        raw[1] = bytes[byte_off + 1] / 255.0f;
        raw[2] = bytes[byte_off + 2] / 255.0f;
        raw[3] = (tex.format == 0x31u) ? 1.0f : (bytes[byte_off + 3] / 255.0f);
        ApplyColorSwap(tex.swap, raw);
    }

    if (tex.srgb) {
        raw[0] = SrgbToLinear(raw[0]);
        raw[1] = SrgbToLinear(raw[1]);
        raw[2] = SrgbToLinear(raw[2]);
    }
    ApplyTexSwizzle(tex.swiz, raw, out_rgba);
}

void AdrenoGpuRenderer::SampleTexture(uint32_t samp_idx, uint32_t tex_idx, float u, float v, float out_rgba[4]) {
    out_rgba[0] = out_rgba[1] = out_rgba[2] = 0.0f;
    out_rgba[3] = 1.0f;
    if (tex_idx >= 16) return;
    const TextureDescriptor& tex = state_.fs_tex[tex_idx];
    if (!tex.valid) return;

    uint32_t aligned_h = (tex.tile_mode == 3u) ? ((tex.height + 31u) & ~31u) : tex.height;
    size_t tex_bytes_needed = static_cast<size_t>(std::max<uint32_t>(tex.pitch_bytes, tex.width * 4u)) *
                              std::max<uint32_t>(1u, aligned_h);
    const auto* bytes = GetCachedResource(tex.base_gpa, tex_bytes_needed);
    if (!bytes || bytes->empty()) return;

    bool bilinear = tex.bilinear;
    if (samp_idx < 16) {
        uint32_t sdw = state_.fs_samp_dwords[samp_idx * 4u];
        bilinear = (((sdw >> 1) & 3u) == 1u || ((sdw >> 3) & 3u) == 1u);
    }

    float px = u * static_cast<float>(tex.width) - 0.5f;
    float py = v * static_cast<float>(tex.height) - 0.5f;
    if (!bilinear) {
        int32_t tx = static_cast<int32_t>(std::floor(u * static_cast<float>(tex.width)));
        int32_t ty = static_cast<int32_t>(std::floor(v * static_cast<float>(tex.height)));
        FetchTexelRaw(tex, *bytes, tx, ty, out_rgba);
        return;
    }

    int32_t x0 = static_cast<int32_t>(std::floor(px));
    int32_t y0 = static_cast<int32_t>(std::floor(py));
    float fx = px - static_cast<float>(x0);
    float fy = py - static_cast<float>(y0);

    float c00[4], c10[4], c01[4], c11[4];
    FetchTexelRaw(tex, *bytes, x0, y0, c00);
    FetchTexelRaw(tex, *bytes, x0 + 1, y0, c10);
    FetchTexelRaw(tex, *bytes, x0, y0 + 1, c01);
    FetchTexelRaw(tex, *bytes, x0 + 1, y0 + 1, c11);

    for (int i = 0; i < 4; ++i) {
        float top = c00[i] * (1.0f - fx) + c10[i] * fx;
        float bot = c01[i] * (1.0f - fx) + c11[i] * fx;
        out_rgba[i] = top * (1.0f - fy) + bot * fy;
    }
}

void AdrenoGpuRenderer::ExecuteVertexFetchAndShader(uint32_t vertex_index, uint32_t instance_index,
                                                    std::vector<float>& out_vpc, float out_pos[4]) {
    state_.vs_ctx.initial_gpr_u32.fill(0);

    uint32_t n_attr = std::min<uint32_t>(state_.vfd_decode_cnt, 32u);
    for (uint32_t a = 0; a < n_attr; ++a) {
        const VfdAttribState& dec = state_.vfd_decode[a];
        if (dec.fetch_idx >= 32) continue;
        const VfdAttribState& fetch = state_.vfd_fetch[dec.fetch_idx];
        if (fetch.base_gpa == 0) continue;

        uint32_t elem_idx = dec.instanced ? instance_index : vertex_index;
        size_t elem_off = static_cast<size_t>(elem_idx) * fetch.stride + dec.byte_offset;
        size_t needed = std::max<size_t>(fetch.buf_size, elem_off + 16u);
        const auto* vbuf = GetCachedResource(fetch.base_gpa, needed);
        if (!vbuf || elem_off >= vbuf->size()) continue;

        float val[4]{};
        DecodeVfdAttribute(dec, vbuf->data() + elem_off, vbuf->size() - elem_off, val);
        uint32_t out_slot = dec.dst_regid;
        for (int comp = 0; comp < 4; ++comp) {
            if (dec.writemask & (1u << comp)) {
                if (out_slot < 256) {
                    std::memcpy(&state_.vs_ctx.initial_gpr_u32[out_slot], &val[comp], 4);
                }
                ++out_slot;
            }
        }
    }

    Ir3Vm vs_vm;
    if (state_.vs_prog.valid) {
        vs_vm.ExecuteVertex(state_.vs_prog, state_.vs_ctx);
    } else {
        for (size_t i = 0; i < 256; ++i) {
            vs_vm.SetGprU32(static_cast<uint32_t>(i), state_.vs_ctx.initial_gpr_u32[i]);
        }
    }

    // Export VS GPRs -> VPC scalar array via SP_VS_OUT[i] and SP_VS_VPC_DST[j]
    out_vpc.assign(Ir3ExecContext::kMaxVpcScalars, 0.0f);
    uint32_t max_vpc_scalar = 0;

    for (uint32_t entry = 0; entry < 32; ++entry) {
        uint32_t reg_idx = entry >> 1;
        uint32_t reg_val = state_.sp_vs_out[reg_idx];
        uint32_t shift = (entry & 1u) ? 16u : 0u;
        uint32_t regid = (reg_val >> shift) & 0xFFu;
        uint32_t compmask = (reg_val >> (shift + 8u)) & 0xFu;
        if (compmask == 0 || regid == 0xFCu || regid == 0xFFu) continue;

        uint32_t vpc_word = state_.sp_vs_vpc_dst[entry >> 2];
        uint32_t outloc = (vpc_word >> ((entry & 3u) * 8u)) & 0xFFu;
        if (outloc >= Ir3ExecContext::kMaxVpcScalars) continue;

        uint32_t src_cursor = regid;
        uint32_t dst_cursor = outloc;
        for (uint32_t c = 0; c < 4; ++c) {
            if (compmask & (1u << c)) {
                if (dst_cursor < Ir3ExecContext::kMaxVpcScalars) {
                    out_vpc[dst_cursor] = vs_vm.GetGprFloat(src_cursor);
                    if (dst_cursor + 1 > max_vpc_scalar) max_vpc_scalar = dst_cursor + 1;
                }
                ++dst_cursor;
            }
            ++src_cursor;
        }
    }

    uint32_t posloc = (state_.vpc_vs_pack >> 8) & 0xFFu;
    if (state_.vpc_vs_pack == 0 || posloc == 0xFFu) {
        // Fallback: use highest OUTLOC from SP_VS_VPC_DST
        posloc = 0;
        for (int entry = 0; entry < 32; ++entry) {
            uint32_t reg_val = state_.sp_vs_out[entry >> 1];
            uint32_t shift = (entry & 1u) ? 16u : 0u;
            uint32_t compmask = (reg_val >> (shift + 8u)) & 0xFu;
            if (compmask == 0) continue;
            uint32_t outloc = (state_.sp_vs_vpc_dst[entry >> 2] >> ((entry & 3u) * 8u)) & 0xFFu;
            if (outloc < Ir3ExecContext::kMaxVpcScalars && outloc >= posloc) posloc = outloc;
        }
    }

    out_pos[0] = (posloc + 0 < out_vpc.size()) ? out_vpc[posloc + 0] : 0.0f;
    out_pos[1] = (posloc + 1 < out_vpc.size()) ? out_vpc[posloc + 1] : 0.0f;
    out_pos[2] = (posloc + 2 < out_vpc.size()) ? out_vpc[posloc + 2] : 0.0f;
    out_pos[3] = (posloc + 3 < out_vpc.size()) ? out_vpc[posloc + 3] : 1.0f;
    if (std::fabs(out_pos[3]) < 1e-6f) out_pos[3] = 1.0f;
}

void AdrenoGpuRenderer::BlendAndStorePixel(int32_t px, int32_t py, const float src0[4], const float src1[4]) {
    if (px < 0 || py < 0 || static_cast<uint32_t>(px) >= target_w_ || static_cast<uint32_t>(py) >= target_h_) {
        return;
    }
    size_t idx = (static_cast<size_t>(py) * target_w_ + static_cast<size_t>(px)) * 4u;
    float dst[4] = {
        fb_rgba_[idx + 0] / 255.0f,
        fb_rgba_[idx + 1] / 255.0f,
        fb_rgba_[idx + 2] / 255.0f,
        fb_rgba_[idx + 3] / 255.0f
    };

    float sr = src0[0], sg = src0[1], sb = src0[2], sa = src0[3];
    if (state_.mrt0.color_format == 0x31u) { // FMT6_8_8_8_X8_UNORM
        sa = 1.0f;
    }

    float out_c[4] = {sr, sg, sb, sa};
    if (state_.mrt0.blend_enable) {
        float src1_a = (state_.sp_fs_output_cnt >= 2) ? src1[3] : sa;
        float fr_s = EvalBlendFactor(state_.mrt0.rgb_src_factor, sr, dst[0], sa, dst[3], src1_a);
        float fg_s = EvalBlendFactor(state_.mrt0.rgb_src_factor, sg, dst[1], sa, dst[3], src1_a);
        float fb_s = EvalBlendFactor(state_.mrt0.rgb_src_factor, sb, dst[2], sa, dst[3], src1_a);
        float fr_d = EvalBlendFactor(state_.mrt0.rgb_dst_factor, sr, dst[0], sa, dst[3], src1_a);
        float fg_d = EvalBlendFactor(state_.mrt0.rgb_dst_factor, sg, dst[1], sa, dst[3], src1_a);
        float fb_d = EvalBlendFactor(state_.mrt0.rgb_dst_factor, sb, dst[2], sa, dst[3], src1_a);

        float fa_s = EvalBlendFactor(state_.mrt0.alpha_src_factor, sa, dst[3], sa, dst[3], src1_a);
        float fa_d = EvalBlendFactor(state_.mrt0.alpha_dst_factor, sa, dst[3], sa, dst[3], src1_a);

        out_c[0] = ApplyBlendOp(state_.mrt0.rgb_op, sr * fr_s, dst[0] * fr_d);
        out_c[1] = ApplyBlendOp(state_.mrt0.rgb_op, sg * fg_s, dst[1] * fg_d);
        out_c[2] = ApplyBlendOp(state_.mrt0.rgb_op, sb * fb_s, dst[2] * fb_d);
        out_c[3] = ApplyBlendOp(state_.mrt0.alpha_op, sa * fa_s, dst[3] * fa_d);
    }

    uint8_t mask = state_.mrt0.component_enable;
    if (mask & 1u) fb_rgba_[idx + 0] = QuantizeUnorm8(out_c[0]);
    if (mask & 2u) fb_rgba_[idx + 1] = QuantizeUnorm8(out_c[1]);
    if (mask & 4u) fb_rgba_[idx + 2] = QuantizeUnorm8(out_c[2]);
    if (mask & 8u) fb_rgba_[idx + 3] = QuantizeUnorm8(out_c[3]);
}

void AdrenoGpuRenderer::RasterizeTriangle(const std::vector<float>& v0_vpc, const float p0_clip[4],
                                          const std::vector<float>& v1_vpc, const float p1_clip[4],
                                          const std::vector<float>& v2_vpc, const float p2_clip[4]) {
    float inv_w0 = 1.0f / p0_clip[3];
    float inv_w1 = 1.0f / p1_clip[3];
    float inv_w2 = 1.0f / p2_clip[3];

    float sx0 = state_.vp_xoff + (p0_clip[0] * inv_w0) * state_.vp_xscale;
    float sy0 = state_.vp_yoff + (p0_clip[1] * inv_w0) * state_.vp_yscale;
    float sz0 = state_.vp_zoff + (p0_clip[2] * inv_w0) * state_.vp_zscale;

    float sx1 = state_.vp_xoff + (p1_clip[0] * inv_w1) * state_.vp_xscale;
    float sy1 = state_.vp_yoff + (p1_clip[1] * inv_w1) * state_.vp_yscale;
    float sz1 = state_.vp_zoff + (p1_clip[2] * inv_w1) * state_.vp_zscale;

    float sx2 = state_.vp_xoff + (p2_clip[0] * inv_w2) * state_.vp_xscale;
    float sy2 = state_.vp_yoff + (p2_clip[1] * inv_w2) * state_.vp_yscale;
    float sz2 = state_.vp_zoff + (p2_clip[2] * inv_w2) * state_.vp_zscale;

    float area = EdgeFunction(sx0, sy0, sx1, sy1, sx2, sy2);
    if (std::fabs(area) < 1e-6f) return;

    // Backface culling if configured in GRAS_SU_CNTL (bit 0 = CULL_FRONT, bit 1 = CULL_BACK, bit 2 = FRONT_CW)
    bool cull_front = (state_.gras_su_cntl & 1u) != 0;
    bool cull_back = (state_.gras_su_cntl & 2u) != 0;
    bool front_cw = (state_.gras_su_cntl & 4u) != 0;
    bool is_front = front_cw ? (area < 0.0f) : (area > 0.0f);
    if ((is_front && cull_front) || (!is_front && cull_back)) return;

    int32_t min_x = static_cast<int32_t>(std::floor(std::min({sx0, sx1, sx2})));
    int32_t max_x = static_cast<int32_t>(std::ceil(std::max({sx0, sx1, sx2})));
    int32_t min_y = static_cast<int32_t>(std::floor(std::min({sy0, sy1, sy2})));
    int32_t max_y = static_cast<int32_t>(std::ceil(std::max({sy0, sy1, sy2})));

    int32_t clip_min_x = 0, clip_min_y = 0;
    int32_t clip_max_x = static_cast<int32_t>(target_w_) - 1;
    int32_t clip_max_y = static_cast<int32_t>(target_h_) - 1;

    if (state_.sc_set) {
        clip_min_x = std::max(clip_min_x, state_.sc_min_x);
        clip_min_y = std::max(clip_min_y, state_.sc_min_y);
        clip_max_x = std::min(clip_max_x, state_.sc_max_x);
        clip_max_y = std::min(clip_max_y, state_.sc_max_y);
    }
    if (scissor_override_enabled_) {
        clip_min_x = std::max(clip_min_x, static_cast<int32_t>(scissor_ovr_x_));
        clip_min_y = std::max(clip_min_y, static_cast<int32_t>(scissor_ovr_y_));
        clip_max_x = std::min(clip_max_x, static_cast<int32_t>(scissor_ovr_x_ + scissor_ovr_w_) - 1);
        clip_max_y = std::min(clip_max_y, static_cast<int32_t>(scissor_ovr_y_ + scissor_ovr_h_) - 1);
    }

    min_x = std::max(min_x, clip_min_x);
    min_y = std::max(min_y, clip_min_y);
    max_x = std::min(max_x, clip_max_x);
    max_y = std::min(max_y, clip_max_y);
    if (min_x > max_x || min_y > max_y) return;

    stats_.triangles_rendered++;

    uint32_t ij_regid = state_.hlsq_ctrl3 & 0xFFu;
    uint32_t xycoord_regid = (state_.hlsq_ctrl4 >> 16) & 0xFFu;
    uint32_t out0_regid = state_.sp_fs_output_set ? (state_.sp_fs_output[0] & 0xFFu) : 0u;
    bool out0_half = state_.sp_fs_output_set ? (((state_.sp_fs_output[0] >> 8) & 1u) != 0) : true;
    uint32_t out1_regid = (state_.sp_fs_output_set && state_.sp_fs_output_cnt >= 2)
                              ? (state_.sp_fs_output[1] & 0xFFu)
                              : 0xFCu;
    bool out1_half = state_.sp_fs_output_set ? (((state_.sp_fs_output[1] >> 8) & 1u) != 0) : true;

    SampleTexFn tex_cb = [this](uint32_t s, uint32_t t, float u, float v, float rgba[4]) {
        this->SampleTexture(s, t, u, v, rgba);
    };

    Ir3ExecContext frag_ctx = state_.fs_ctx;
    frag_ctx.vpc_v0 = v0_vpc.data();
    frag_ctx.vpc_v1 = v1_vpc.data();
    frag_ctx.vpc_v2 = v2_vpc.data();
    frag_ctx.inv_w0 = inv_w0;
    frag_ctx.inv_w1 = inv_w1;
    frag_ctx.inv_w2 = inv_w2;
    frag_ctx.vpc_scalar_count = std::min({v0_vpc.size(), v1_vpc.size(), v2_vpc.size()});
    frag_ctx.sample_fn = &tex_cb;

    const float sign = (area > 0.0f) ? 1.0f : -1.0f;
    const float abs_area = std::fabs(area);
    const float eps = -1e-6f * abs_area;

    Ir3Vm fs_vm;
    for (int32_t py = min_y; py <= max_y; ++py) {
        float cy = static_cast<float>(py) + 0.5f;
        for (int32_t px = min_x; px <= max_x; ++px) {
            float cx = static_cast<float>(px) + 0.5f;
            float e0 = EdgeFunction(sx1, sy1, sx2, sy2, cx, cy) * sign;
            float e1 = EdgeFunction(sx2, sy2, sx0, sy0, cx, cy) * sign;
            float e2 = EdgeFunction(sx0, sy0, sx1, sy1, cx, cy) * sign;
            if (e0 < eps || e1 < eps || e2 < eps) continue;

            float l0 = e0 / abs_area;
            float l1 = e1 / abs_area;
            float l2 = e2 / abs_area;

            // Perspective-correct barycentric weights for vertices (1, 2) -> (i, j)
            float pw0 = l0 * inv_w0;
            float pw1 = l1 * inv_w1;
            float pw2 = l2 * inv_w2;
            float pw_sum = pw0 + pw1 + pw2;
            if (std::fabs(pw_sum) < 1e-8f) continue;

            frag_ctx.bary_i = pw1 / pw_sum;
            frag_ctx.bary_j = pw2 / pw_sum;
            frag_ctx.frag_coord[0] = cx;
            frag_ctx.frag_coord[1] = cy;
            frag_ctx.frag_coord[2] = l0 * sz0 + l1 * sz1 + l2 * sz2;
            frag_ctx.frag_coord[3] = pw_sum;

            float src0[4] = {1.0f, 1.0f, 1.0f, 1.0f};
            float src1[4] = {1.0f, 1.0f, 1.0f, 1.0f};
            bool killed = false;

            if (state_.fs_prog.valid) {
                fs_vm.ExecuteFragment(state_.fs_prog, frag_ctx, ij_regid, xycoord_regid,
                                      out0_regid, out0_half, src0, &killed);
                if (killed) continue;
                if (out1_regid < 252u) {
                    for (uint32_t c = 0; c < 4; ++c) {
                        src1[c] = out1_half ? fs_vm.GetHalfGprFloat(out1_regid + c)
                                            : fs_vm.GetGprFloat(out1_regid + c);
                    }
                }
            } else {
                src0[0] = 0.0f; src0[1] = 0.0f; src0[2] = 0.0f; src0[3] = 0.0f;
            }

            stats_.pixels_shaded++;
            BlendAndStorePixel(px, py, src0, src1);
        }
    }
}

void AdrenoGpuRenderer::HandleDrawIndxOffset(const uint32_t* pl, uint32_t len) {
    if (len < 3) return;
    // Lazy-load shaders if SP_*_OBJ_START was set via PKT4 without ST6_SHADER
    if (!state_.vs_prog.valid && state_.sp_vs_obj_start >= 0x40000000ULL) {
        if (const auto* p = LoadShaderProgram(state_.sp_vs_obj_start, state_.vs_ctx.merged_regs, state_.vs_ctx.constant_demotion)) {
            state_.vs_prog = *p;
        }
    }
    if (!state_.fs_prog.valid && state_.sp_fs_obj_start >= 0x40000000ULL) {
        if (const auto* p = LoadShaderProgram(state_.sp_fs_obj_start, state_.fs_ctx.merged_regs, state_.fs_ctx.constant_demotion)) {
            state_.fs_prog = *p;
            state_.fs_prolog_dirty = true;
        }
    }

    if (state_.fs_prog.valid && state_.fs_prolog_dirty) {
        Ir3Vm::ExecuteProlog(state_.fs_prog, state_.fs_ctx);
        state_.fs_prolog_dirty = false;
    }

    uint32_t initiator = pl[0];
    uint32_t prim_type = initiator & 0x3Fu;
    uint32_t src_sel   = (initiator >> 6) & 0x3u;
    uint32_t idx_size_code = (initiator >> 10) & 0x3u; // 0=16b, 1=32b, 2=8b

    uint32_t num_instances = std::max(1u, pl[1]);
    uint32_t num_indices   = pl[2];
    uint32_t first_index   = (len >= 4) ? pl[3] : 0u;
    if (num_indices == 0 || num_indices > 1000000u) return;

    stats_.draw_calls++;

    // Build index list
    std::vector<uint32_t> indices;
    if (src_sel == 0u && len >= 6) { // DMA index buffer
        uint64_t ib_gpa = static_cast<uint64_t>(pl[4]) | (static_cast<uint64_t>(pl[5]) << 32);
        uint32_t elem_bytes = (idx_size_code == 1u) ? 4u : (idx_size_code == 2u ? 1u : 2u);
        size_t req_bytes = static_cast<size_t>(first_index + num_indices) * elem_bytes;
        const auto* ib_buf = GetCachedResource(ib_gpa, req_bytes);
        if (!ib_buf) return;

        indices.reserve(num_indices);
        for (uint32_t i = 0; i < num_indices; ++i) {
            size_t off = static_cast<size_t>(first_index + i) * elem_bytes;
            if (off + elem_bytes > ib_buf->size()) break;
            if (elem_bytes == 4u) {
                uint32_t v = 0;
                std::memcpy(&v, ib_buf->data() + off, 4);
                indices.push_back(v);
            } else if (elem_bytes == 2u) {
                uint16_t v = 0;
                std::memcpy(&v, ib_buf->data() + off, 2);
                indices.push_back(v);
            } else {
                indices.push_back((*ib_buf)[off]);
            }
        }
    } else { // AUTO_INDEX (src_sel == 2) or IMMEDIATE fallback
        indices.resize(num_indices);
        for (uint32_t i = 0; i < num_indices; ++i) indices[i] = first_index + i;
    }

    for (uint32_t inst = 0; inst < num_instances; ++inst) {
        std::vector<std::vector<float>> vpcs(indices.size());
        std::vector<std::array<float, 4>> pos(indices.size());
        for (size_t v = 0; v < indices.size(); ++v) {
            ExecuteVertexFetchAndShader(indices[v], inst, vpcs[v], pos[v].data());
        }

        auto emit_tri = [&](size_t i0, size_t i1, size_t i2) {
            if (i0 < indices.size() && i1 < indices.size() && i2 < indices.size()) {
                RasterizeTriangle(vpcs[i0], pos[i0].data(),
                                  vpcs[i1], pos[i1].data(),
                                  vpcs[i2], pos[i2].data());
            }
        };

        switch (prim_type) {
            case 4: // DI_PT_TRILIST
                for (size_t i = 0; i + 2 < indices.size(); i += 3) {
                    emit_tri(i, i + 1, i + 2);
                }
                break;
            case 5: // DI_PT_TRIFAN
                for (size_t i = 1; i + 1 < indices.size(); ++i) {
                    emit_tri(0, i, i + 1);
                }
                break;
            case 6: // DI_PT_TRISTRIP
                for (size_t i = 0; i + 2 < indices.size(); ++i) {
                    if (i & 1u) emit_tri(i + 1, i, i + 2);
                    else emit_tri(i, i + 1, i + 2);
                }
                break;
            case 8: // DI_PT_RECTLIST (v0=TL, v1=TR, v2=BL -> v3=BR)
                for (size_t i = 0; i + 2 < indices.size(); i += 3) {
                    emit_tri(i, i + 1, i + 2);
                }
                break;
            default:
                break;
        }
    }
}

std::vector<uint8_t> AdrenoGpuRenderer::FramebufferBgra() const {
    size_t px_count = static_cast<size_t>(target_w_) * target_h_;
    std::vector<uint8_t> out(px_count * 4);
    for (size_t i = 0; i < px_count; ++i) {
        out[i * 4 + 0] = fb_rgba_[i * 4 + 2]; // B
        out[i * 4 + 1] = fb_rgba_[i * 4 + 1]; // G
        out[i * 4 + 2] = fb_rgba_[i * 4 + 0]; // R
        out[i * 4 + 3] = fb_rgba_[i * 4 + 3]; // A
    }
    return out;
}

std::vector<uint8_t> AdrenoGpuRenderer::FramebufferAbgr() const {
    size_t px_count = static_cast<size_t>(target_w_) * target_h_;
    std::vector<uint8_t> out(px_count * 4);
    for (size_t i = 0; i < px_count; ++i) {
        out[i * 4 + 0] = fb_rgba_[i * 4 + 3]; // A
        out[i * 4 + 1] = fb_rgba_[i * 4 + 2]; // B
        out[i * 4 + 2] = fb_rgba_[i * 4 + 1]; // G
        out[i * 4 + 3] = fb_rgba_[i * 4 + 0]; // R
    }
    return out;
}

std::vector<uint8_t> AdrenoGpuRenderer::ExtractTileAbgr(uint32_t bx, uint32_t by, uint32_t bw, uint32_t bh) const {
    std::vector<uint8_t> tile(static_cast<size_t>(bw) * bh * 4, 0);
    for (uint32_t y = 0; y < bh; ++y) {
        uint32_t sy = by + y;
        if (sy >= target_h_) continue;
        for (uint32_t x = 0; x < bw; ++x) {
            uint32_t sx = bx + x;
            if (sx >= target_w_) continue;
            size_t src_off = (static_cast<size_t>(sy) * target_w_ + sx) * 4u;
            size_t dst_off = (static_cast<size_t>(y) * bw + x) * 4u;
            tile[dst_off + 0] = fb_rgba_[src_off + 3]; // A
            tile[dst_off + 1] = fb_rgba_[src_off + 2]; // B
            tile[dst_off + 2] = fb_rgba_[src_off + 1]; // G
            tile[dst_off + 3] = fb_rgba_[src_off + 0]; // R
        }
    }
    return tile;
}

} // namespace adreno::gpu
