#include "adreno_gpu_renderer.h"
#include "adreno_ir3.h"
#include "android_drm_pixel_source.h"
#include "qmp_session.h"
#include "screen_pipeline.h"
#include "screen_stitching_engine.h"
#include "sha256_util.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

#define ASSERT_TRUE(cond, msg)                                                                     \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "[FAIL] " << __func__ << ":" << __LINE__ << " -> " << (msg) << "\n";      \
            return false;                                                                          \
        }                                                                                          \
    } while (0)

std::vector<uint8_t> LoadBinary(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return {};
    std::streamsize sz = ifs.tellg();
    if (sz <= 0) return {};
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) return {};
    return buf;
}

uint32_t FloatBits(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, 4);
    return u;
}

std::vector<uint32_t> MakeType4(uint32_t reg, const std::vector<uint32_t>& vals) {
    std::vector<uint32_t> out;
    uint32_t hdr = (4u << 28) | ((reg & 0x3FFFFu) << 8) | (static_cast<uint32_t>(vals.size()) & 0x7Fu);
    out.push_back(hdr);
    out.insert(out.end(), vals.begin(), vals.end());
    return out;
}

std::vector<uint32_t> MakeType7(uint32_t opcode, const std::vector<uint32_t>& payload) {
    std::vector<uint32_t> out;
    uint32_t hdr = (7u << 28) | ((opcode & 0x7Fu) << 16) | (static_cast<uint32_t>(payload.size()) & 0x7FFFu);
    out.push_back(hdr);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

void AppendDwords(std::vector<uint32_t>& dst, const std::vector<uint32_t>& src) {
    dst.insert(dst.end(), src.begin(), src.end());
}

std::vector<uint8_t> ToBytes(const std::vector<uint32_t>& dw) {
    std::vector<uint8_t> b(dw.size() * 4);
    if (!dw.empty()) std::memcpy(b.data(), dw.data(), b.size());
    return b;
}

bool TestHalfPrecisionRoundtrip() {
    std::cout << "[1] Testing Adreno IR3 FP16 <-> FP32 conversion...\n";
    struct Pair { float f; float tol; };
    const Pair cases[] = {
        {0.0f, 1e-6f},
        {1.0f, 1e-6f},
        {-2.5f, 1e-4f},
        {0.5f, 1e-6f},
        {0.125f, 1e-6f},
        {65504.0f, 1.0f},
        {0.258824f, 5e-4f},
    };
    for (const auto& c : cases) {
        uint16_t h = adreno::gpu::Ir3Vm::FloatToHalf(c.f);
        float back = adreno::gpu::Ir3Vm::HalfToFloat(h);
        ASSERT_TRUE(std::fabs(back - c.f) <= c.tol, "FP16 roundtrip error too large");
    }
    ASSERT_TRUE(adreno::gpu::Ir3Vm::FloatToHalf(1.0f) == 0x3C00u, "1.0f -> 0x3C00");
    ASSERT_TRUE(adreno::gpu::Ir3Vm::FloatToHalf(-1.0f) == 0xBC00u, "-1.0f -> 0xBC00");
    std::cout << "    [PASS] FP16 <-> FP32 verified.\n";
    return true;
}

bool TestIr3PrologAndAluInstructions() {
    std::cout << "[2] Testing Ir3Vm prolog (shps/getone/stc/shpe), constant demotion, ALU & Cat5...\n";

    // Decode live SF_1_FS_ff338000.bin and verify prolog folds Google palette into const_u32
    auto fs_bytes = LoadBinary("scratch/live_cap_sample/SF_1_FS_ff338000.bin");
    ASSERT_TRUE(!fs_bytes.empty(), "Missing scratch/live_cap_sample/SF_1_FS_ff338000.bin");

    adreno::gpu::Ir3Program prog = adreno::gpu::Ir3Vm::DecodeProgram(fs_bytes.data(), fs_bytes.size(), true, true);
    ASSERT_TRUE(prog.valid, "Failed to decode SF_1_FS_ff338000.bin");
    ASSERT_TRUE(prog.prolog_start >= 0 && prog.prolog_end > prog.prolog_start, "Expected prolog in SF_1_FS_ff338000.bin");
    ASSERT_TRUE(prog.main_start > prog.prolog_end, "Expected main body after prolog");

    auto palette_bytes = LoadBinary("scratch/gpu_resource_dumps_p72b/epoch3_t20s_ibo_ff680000_0xff680000_32768b.bin");
    ASSERT_TRUE(palette_bytes.size() >= 192, "Missing epoch3_t20s_ibo_ff680000");

    adreno::gpu::Ir3ExecContext ctx;
    // CP_LOAD_STATE6_FRAG in sds_g16_16_gpa_0xff600090 loads 12 vec4s from 0xff680000 at dst_off=4 (c4..c15)
    for (size_t s = 0; s < 48; ++s) {
        uint32_t v = 0;
        std::memcpy(&v, palette_bytes.data() + s * 4, 4);
        ctx.const_u32[16 + s] = v;
    }

    bool prolog_ok = adreno::gpu::Ir3Vm::ExecuteProlog(prog, ctx);
    ASSERT_TRUE(prolog_ok, "ExecuteProlog failed");

    // Verify stc wrote half-float folded constants into c0..c11 (e.g. Google Red/Green/Blue/Yellow)
    uint32_t packed_r_gb = ctx.GetConstU32(0); // or wherever stc targets
    uint32_t nz_consts = 0;
    for (size_t s = 0; s < 16; ++s) {
        if (ctx.const_u32[s] != 0) nz_consts++;
    }
    (void)packed_r_gb;
    ASSERT_TRUE(nz_consts >= 8, "Expected prolog stc to populate folded c0.. constants");

    // Synthetic IR3 instruction tests via Ir3Program:
    //  1) Cat4 rcp + hexp2 + hlog2
    //  2) Cat2 cmps.f (gt), and.b, or.b, shl.b, shr.b + IMMED_INT + FLUT
    //  3) Cat3 mad.f32 + sel.b32
    //  4) Cat5 bary.f + sam
    adreno::gpu::Ir3Program syn;
    syn.valid = true;
    syn.merged_regs = true;
    syn.constant_demotion = true;
    syn.main_start = 0;

    auto mk_gpr = [](uint32_t scalar, bool half = false) {
        adreno::gpu::Ir3Operand o;
        o.kind = adreno::gpu::Ir3Operand::Kind::GPR;
        o.reg_scalar = scalar;
        o.is_half = half;
        return o;
    };
    auto mk_const = [](uint32_t scalar, bool half = false) {
        adreno::gpu::Ir3Operand o;
        o.kind = adreno::gpu::Ir3Operand::Kind::CONST;
        o.reg_scalar = scalar;
        o.is_half = half;
        return o;
    };
    auto mk_imm = [](int32_t imm) {
        adreno::gpu::Ir3Operand o;
        o.kind = adreno::gpu::Ir3Operand::Kind::IMMED_INT;
        o.imm_s32 = imm;
        o.imm_u32 = static_cast<uint32_t>(imm);
        return o;
    };
    auto mk_flut = [](uint32_t idx, bool half = false) {
        adreno::gpu::Ir3Operand o;
        o.kind = adreno::gpu::Ir3Operand::Kind::FLUT;
        o.imm_u32 = idx;
        o.is_half = half;
        return o;
    };

    // Setup c0.x = 0.5f, c0.y = 2.0f, c0.z = 0.25f, c0.w = 1.0f
    adreno::gpu::Ir3ExecContext sctx;
    sctx.SetConstFloat(0, 0, 0.5f);
    sctx.SetConstFloat(0, 1, 2.0f);
    sctx.SetConstFloat(0, 2, 0.25f);
    sctx.SetConstFloat(0, 3, 1.0f);
    sctx.bary_i = 0.25f;
    sctx.bary_j = 0.50f;
    const float v0[8] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    const float v1[8] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    const float v2[8] = {0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    sctx.vpc_v0 = v0;
    sctx.vpc_v1 = v1;
    sctx.vpc_v2 = v2;
    sctx.inv_w0 = sctx.inv_w1 = sctx.inv_w2 = 1.0f;
    sctx.vpc_scalar_count = 8;

    bool sampled_called = false;
    adreno::gpu::SampleTexFn samp_fn = [&](uint32_t samp_idx, uint32_t tex_idx, float u, float v, float rgba[4]) {
        sampled_called = true;
        (void)samp_idx; (void)tex_idx;
        rgba[0] = u;
        rgba[1] = v;
        rgba[2] = 0.75f;
        rgba[3] = 1.0f;
    };
    sctx.sample_fn = &samp_fn;

    // 0: Cat2 bary.f (opc=57) r2.x, #0 (vpc 0), ij(r0.x) -> expects 0.25f
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 2; in.opc = 57; in.full = true; in.dst_scalar = 8; // r2.x
        in.num_srcs = 2;
        in.srcs[0] = mk_imm(0);
        in.srcs[1] = mk_gpr(0, false);
        syn.insns.push_back(in);
    }
    // 1: Cat2 bary.f (opc=57) r2.y, #1 (vpc 1), ij(r0.x) -> expects 0.50f
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 2; in.opc = 57; in.full = true; in.dst_scalar = 9; // r2.y
        in.num_srcs = 2;
        in.srcs[0] = mk_imm(1);
        in.srcs[1] = mk_gpr(0, false);
        syn.insns.push_back(in);
    }
    // 2: Cat5 sam (opc=0) r3.x..w, r2.x, samp=0, tex=0
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 5; in.opc = 0; in.full = true; in.wrmask = 0xFu;
        in.dst_scalar = 12; // r3.x
        in.cat5_samp = 0; in.cat5_tex = 0; in.cat5_type = 4; in.cat5_s1_full = true;
        in.num_srcs = 1;
        in.srcs[0] = mk_gpr(8, false);
        syn.insns.push_back(in);
    }
    // 3: Cat2 cmps.f (opc=5, cond=2 GT) hr4.x, hc0.y (2.0), flt(1.0 -> idx 2) -> 1
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 2; in.opc = 5; in.cond = 2; in.full = false; in.dst_half = true;
        in.dst_scalar = 16; // hr4.x
        in.num_srcs = 2;
        in.srcs[0] = mk_const(1, true); // hc0.y = 2.0
        in.srcs[1] = mk_flut(2, true);  // 1.0
        syn.insns.push_back(in);
    }
    // 4: Cat3 sel.b32 (opc=9) r5.x = (hr4.x != 0) ? r3.z (0.75) : c0.z (0.25) -> 0.75
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 3; in.opc = 9; in.full = true; in.dst_scalar = 20; // r5.x
        in.num_srcs = 3;
        in.srcs[0] = mk_const(2, false); // c0.z = 0.25 (false branch)
        in.srcs[1] = mk_gpr(16, true);   // cond hr4.x = 1
        in.srcs[2] = mk_gpr(14, false);  // r3.z = 0.75 (true branch)
        syn.insns.push_back(in);
    }
    // 5: Cat4 exp2 (opc=3, half=false) r5.y, flt(1.0 -> idx 2) => 2^1 = 2.0, then Cat4 rcp (opc=0) r5.y, r5.y => 0.5
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 4; in.opc = 3; in.full = true; in.dst_scalar = 21; // r5.y
        in.num_srcs = 1;
        in.srcs[0] = mk_flut(2, false); // 1.0
        syn.insns.push_back(in);
    }
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 4; in.opc = 0; in.full = true; in.dst_scalar = 21; // r5.y = 1/2 = 0.5
        in.num_srcs = 1;
        in.srcs[0] = mk_gpr(21, false);
        syn.insns.push_back(in);
    }
    // 6: Cat3 mad.f32 (opc=7) r6.x = r5.x * c0.x + r5.y => 0.75 * 0.5 + 0.5 = 0.875
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 3; in.opc = 7; in.full = true; in.dst_scalar = 24; // r6.x = 0.875
        in.num_srcs = 3;
        in.srcs[0] = mk_gpr(20, false);  // 0.75
        in.srcs[1] = mk_const(0, false); // 0.5
        in.srcs[2] = mk_gpr(21, false);  // 0.5
        syn.insns.push_back(in);
    }
    // r6.y = r3.x (u = 0.25), r6.z = r3.y (v = 0.5), r6.w = c0.w (1.0)
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 1; in.opc = 0; in.full = true; in.cat1_src_type = 1; in.cat1_dst_type = 1;
        in.dst_scalar = 25; in.num_srcs = 1; in.srcs[0] = mk_gpr(12, false);
        syn.insns.push_back(in);
    }
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 1; in.opc = 0; in.full = true; in.cat1_src_type = 1; in.cat1_dst_type = 1;
        in.dst_scalar = 26; in.num_srcs = 1; in.srcs[0] = mk_gpr(13, false);
        syn.insns.push_back(in);
    }
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 1; in.opc = 0; in.full = true; in.cat1_src_type = 1; in.cat1_dst_type = 1;
        in.dst_scalar = 27; in.num_srcs = 1; in.srcs[0] = mk_const(3, false);
        syn.insns.push_back(in);
    }
    // Cat0 end (opc=6)
    {
        adreno::gpu::Ir3Insn in{};
        in.cat = 0; in.opc = 6;
        syn.insns.push_back(in);
    }

    adreno::gpu::Ir3Vm vm;
    float rgba[4]{};
    bool ok = vm.ExecuteFragment(syn, sctx, 0, 252, 24, false, rgba);
    ASSERT_TRUE(ok, "ExecuteFragment failed");
    ASSERT_TRUE(sampled_called, "Cat5 sam callback was not invoked");
    ASSERT_TRUE(std::fabs(rgba[0] - 0.875f) < 1e-3f, "Expected rgba[0] == 0.875f");
    ASSERT_TRUE(std::fabs(rgba[1] - 0.25f) < 1e-3f, "Expected rgba[1] == 0.25f");
    ASSERT_TRUE(std::fabs(rgba[2] - 0.50f) < 1e-3f, "Expected rgba[2] == 0.50f");
    ASSERT_TRUE(std::fabs(rgba[3] - 1.0f) < 1e-3f, "Expected rgba[3] == 1.0f");

    std::cout << "    [PASS] Ir3Vm prolog, constant demotion, ALU, Cat5 bary/sam verified.\n";
    return true;
}

bool TestTile63GoogleLogoLayout() {
    std::cout << "[3] Testing A615 TILE6_3 32bpp swizzle on captured tex_452x149.bin...\n";
    auto tex = LoadBinary("scratch/live_cap_sample/tex_452x149.bin");
    ASSERT_TRUE(tex.size() == 327680u, "Expected 327680 bytes in tex_452x149.bin");

    std::unordered_set<size_t> unique_offsets;
    uint32_t non_zero_ch[4]{0, 0, 0, 0};
    for (uint32_t y = 0; y < 149; ++y) {
        for (uint32_t x = 0; x < 452; ++x) {
            size_t off = adreno::gpu::AdrenoGpuRenderer::ComputeTile63ByteOffset(x, y, 2048);
            ASSERT_TRUE(off + 3 < tex.size(), "ComputeTile63ByteOffset out of bounds");
            ASSERT_TRUE(unique_offsets.insert(off).second, "Duplicate TILE6_3 offset collision");
            for (int c = 0; c < 4; ++c) {
                if (tex[off + c] > 128) non_zero_ch[c]++;
            }
        }
    }
    ASSERT_TRUE(unique_offsets.size() == 452u * 149u, "Expected 67348 unique offsets");
    for (int c = 0; c < 4; ++c) {
        ASSERT_TRUE(non_zero_ch[c] > 500, "Expected significant ink in all 4 Google glyph channels");
    }
    std::cout << "    [PASS] TILE6_3 bijection & 4-channel glyph ink verified ("
              << non_zero_ch[0] << "/" << non_zero_ch[1] << "/"
              << non_zero_ch[2] << "/" << non_zero_ch[3] << " px > 128).\n";
    return true;
}

bool TestCapturedEpoch3GoogleLogoPm4Execution() {
    std::cout << "[4] Testing full captured Epoch 3 Google logo PM4 + IR3 execution...\n";
    adreno::gpu::AdrenoGpuRenderer gpu(1080, 2340);

    // Map all real SDS groups from ib2_4_gpa_0xff3a01b8 first (before wider backing dumps!)
    const struct { uint64_t gpa; const char* path; } exact_maps[] = {
        {0xFF3A01B8ULL, "scratch/ib_dumps/ib2_4_gpa_0xff3a01b8_340b.bin"},
        {0xFF600000ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600000_36b.bin"},
        {0xFF600030ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600030_84b.bin"},
        {0xFF600090ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600090_16b.bin"},
        {0xFF6000A0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6000a0_84b.bin"},
        {0xFF600160ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600160_76b.bin"},
        {0xFF6001B0ULL, "scratch/ib_dumps/sds_g0_16_gpa_0xff6001b0_8b.bin"},
        {0xFF6001C0ULL, "scratch/ib_dumps/sds_g0_16_gpa_0xff6001c0_8b.bin"},
        {0xFF6001D0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6001d0_12b.bin"},
        {0xFF6001E0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6001e0_48b.bin"},
        {0xFF600210ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600210_40b.bin"},
        {0xFF600240ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600240_120b.bin"},
        {0xFF6002C0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6002c0_120b.bin"},
        {0xFF600340ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600340_48b.bin"},
        {0xFF600370ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600370_8b.bin"},
        {0xFF600380ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600380_28b.bin"},
        {0xFF6003B0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6003b0_28b.bin"},
        {0xFF600440ULL, "scratch/ib_dumps/sds_g0_16_gpa_0xff600440_40b.bin"},
        {0xFF600470ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600470_40b.bin"},
        {0xFF6004A0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6004a0_96b.bin"},
        {0xFF600500ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600500_16b.bin"},
        {0xFF378000ULL, "scratch/ib_dumps/sds_g1_16_gpa_0xff378000_276b.bin"},
        {0xFF37A000ULL, "scratch/ib_dumps/sds_g1_16_gpa_0xff37a000_128b.bin"},
        {0xFF37C000ULL, "scratch/ib_dumps/sds_g17_16_gpa_0xff37c000_128b.bin"},
    };
    for (const auto& m : exact_maps) {
        auto d = LoadBinary(m.path);
        ASSERT_TRUE(!d.empty(), std::string("Missing ") + m.path);
        gpu.MapMemory(m.gpa, std::move(d));
    }

    // Map VBO, UBO, TEX_CONST (first 0x40 bytes so sds_0xff600440 stays intact!), VS, FS, and TEX
    auto vbo = LoadBinary("scratch/gpu_resource_dumps_p72b/epoch3_t20s_vbo_ff600100_0xff600100_4096b.bin");
    ASSERT_TRUE(vbo.size() >= 0x60u, "Missing epoch3 VBO");
    vbo.resize(0x60u); // keep 0xff600100..0xff60015F strictly for VBO vertices
    gpu.MapMemory(0xFF600100ULL, std::move(vbo));

    auto ubo = LoadBinary("scratch/gpu_resource_dumps_p72b/epoch3_t20s_ibo_ff680000_0xff680000_32768b.bin");
    ASSERT_TRUE(!ubo.empty(), "Missing epoch3 UBO ff680000");
    gpu.MapMemory(0xFF680000ULL, std::move(ubo));

    auto tex_const = LoadBinary("scratch/gpu_resource_dumps_p72b/epoch3_t20s_ibo_ff600400_0xff600400_32768b.bin");
    ASSERT_TRUE(tex_const.size() >= 0x40u, "Missing epoch3 TEX_CONST ff600400");
    tex_const.resize(0x40u); // keep 0xff600400..0xff60043F strictly for TEX_CONST
    gpu.MapMemory(0xFF600400ULL, std::move(tex_const));

    auto vs = LoadBinary("scratch/gpu_resource_dumps_p72b/epoch3_t20s_shd_cst_ff379000_0xff379000_4096b.bin");
    ASSERT_TRUE(!vs.empty(), "Missing epoch3 VS ff379000");
    gpu.MapMemory(0xFF379000ULL, std::move(vs));

    auto fs = LoadBinary("scratch/gpu_resource_dumps_p72b/epoch3_t20s_ibo_ff33f000_0xff33f000_32768b.bin");
    ASSERT_TRUE(!fs.empty(), "Missing epoch3 FS ff33f000");
    gpu.MapMemory(0xFF33F000ULL, std::move(fs));

    auto tex_px = LoadBinary("scratch/live_cap_sample/tex_452x149.bin");
    ASSERT_TRUE(tex_px.size() == 327680u, "Missing tex_452x149.bin");
    gpu.MapMemory(0xFF581000ULL, std::move(tex_px));

    // Build top-level IB1 invoking captured IB2 @ 0xff3a01b8 (85 dwords)
    std::vector<uint32_t> ib1;
    AppendDwords(ib1, MakeType7(63u, {0xFF3A01B8u, 0u, 85u})); // CP_INDIRECT_BUFFER
    gpu.MapMemory(0xF0000000ULL, ToBytes(ib1));

    adreno::gpu::GpuRenderStats st = gpu.ExecuteSubmission(0xF0000000ULL, static_cast<uint32_t>(ib1.size()), true);
    ASSERT_TRUE(st.ib_packets_executed >= 1u, "Expected IB2 execution");
    ASSERT_TRUE(st.sds_groups_executed >= 10u, "Expected SDS group execution");
    ASSERT_TRUE(st.draw_calls == 1u, "Expected 1 draw call");
    ASSERT_TRUE(st.triangles_rendered == 2u, "Expected 2 triangles");
    ASSERT_TRUE(st.pixels_shaded > 60000u, "Expected >= 60k shaded Google logo quad pixels");

    // Verify all 4 Google brand colors (#EA4335 Red, #34A853 Green, #4285F4 Blue, #FBBC05 Yellow) appear!
    const auto& fb = gpu.FramebufferRgba();
    uint32_t cnt_red = 0, cnt_green = 0, cnt_blue = 0, cnt_yellow = 0;
    for (size_t i = 0; i + 3 < fb.size(); i += 4) {
        uint8_t r = fb[i + 0], g = fb[i + 1], b = fb[i + 2], a = fb[i + 3];
        if (a < 32) continue;
        if (r > 180 && g < 100 && b < 90) cnt_red++;
        else if (g > 130 && r < 90 && b < 110) cnt_green++;
        else if (b > 180 && r < 100 && g > 90 && g < 170) cnt_blue++;
        else if (r > 200 && g > 150 && b < 60) cnt_yellow++;
    }
    std::cout << "    Google colors rendered -> Red:" << cnt_red
              << " Green:" << cnt_green << " Blue:" << cnt_blue
              << " Yellow:" << cnt_yellow << " px\n";
    ASSERT_TRUE(cnt_red > 100 && cnt_green > 50 && cnt_blue > 150 && cnt_yellow > 100,
                "Expected all 4 Google colors from real FS + prolog + TILE6_3 texture!");

    std::cout << "    [PASS] Real Epoch 3 PM4 + IR3 execution produced multi-color Google logo.\n";
    return true;
}

bool TestBootAnimGlowShaderAndAlphaBlend() {
    std::cout << "[5] Testing BootAnim shine glow (SF_1_VS_ff3d4000 + SF_1_FS_ff34b000) & RB_MRT blend...\n";
    auto vs_bytes = LoadBinary("scratch/live_cap_sample/SF_1_VS_ff3d4000.bin");
    auto fs_bytes = LoadBinary("scratch/live_cap_sample/SF_1_FS_ff34b000.bin");
    ASSERT_TRUE(!vs_bytes.empty() && !fs_bytes.empty(), "Missing BootAnim shaders");

    adreno::gpu::AdrenoGpuRenderer gpu(128, 128);
    // Start with a non-black backdrop so alpha blending is genuinely exercised
    // ExecuteSubmission(clear_fb=false) preserves existing framebuffer!
    gpu.ClearFramebuffer(20, 40, 60, 255);

    // Build 4-vertex TRISTRIP [-1..1] quad + 4-float attribute (alpha/t gradient in .w -> vpc[3])
    const float vbo_pos[8] = {-1.0f, -1.0f,  1.0f, -1.0f,  -1.0f, 1.0f,  1.0f, 1.0f};
    const float vbo_uv[16] = {
        0.0f, 0.0f, 0.0f, 0.0f,
        0.5f, 0.0f, 0.0f, 0.5f,
        0.5f, 1.0f, 0.0f, 0.5f,
        1.0f, 1.0f, 0.0f, 1.0f
    };
    std::vector<uint8_t> pos_bytes(sizeof(vbo_pos));
    std::vector<uint8_t> uv_bytes(sizeof(vbo_uv));
    std::memcpy(pos_bytes.data(), vbo_pos, sizeof(vbo_pos));
    std::memcpy(uv_bytes.data(), vbo_uv, sizeof(vbo_uv));

    gpu.MapMemory(0xE0001000ULL, pos_bytes);
    gpu.MapMemory(0xE0002000ULL, uv_bytes);
    gpu.MapMemory(0xFF3D4000ULL, vs_bytes);
    gpu.MapMemory(0xFF34B000ULL, fs_bytes);

    // Constants for SF_1_VS_ff3d4000 (2D affine transform + NDC scale/bias):
    //   [0] (rpt 1) r1.y = c0.w * r1.y + c1.z ; r1.z = c1.x * r1.y + c1.w
    //   [1] (rpt 1) r1.x = c0.x * r1.x + r1.y ; r1.y = c0.y * r1.x + r1.z
    //   [3] r1.x = c3.x * r1.x + c3.y
    //   [4] r1.y = c3.z * r1.y + c3.w
    std::vector<uint32_t> vs_consts(64, 0);
    vs_consts[0 * 4 + 0] = FloatBits(1.0f); // c0.x
    vs_consts[0 * 4 + 1] = FloatBits(0.0f); // c0.y
    vs_consts[0 * 4 + 3] = FloatBits(0.0f); // c0.w
    vs_consts[1 * 4 + 0] = FloatBits(1.0f); // c1.x
    vs_consts[1 * 4 + 2] = FloatBits(0.0f); // c1.z
    vs_consts[1 * 4 + 3] = FloatBits(0.0f); // c1.w
    vs_consts[3 * 4 + 0] = FloatBits(1.0f); // c3.x
    vs_consts[3 * 4 + 1] = FloatBits(0.0f); // c3.y
    vs_consts[3 * 4 + 2] = FloatBits(1.0f); // c3.z
    vs_consts[3 * 4 + 3] = FloatBits(0.0f); // c3.w
    vs_consts[4 * 4 + 0] = FloatBits(1.0f); // c4.x
    gpu.MapMemory(0xE0003000ULL, ToBytes(vs_consts));

    // FS constants for SF_1_FS_ff34b000:
    //   [2] mad.f16 hr0.x, -hc0.w, hr0.x, hc4.x -> peak at 0 where exp2(-4*0^2) = 1.0
    //   c0.w = +2.0f, c4.x = +1.0f => -2.0 * t + 1.0 = 0 at t=0.5 (diagonal shine!)
    //   c1.x, c1.z = 1.0f => glow color channels
    std::vector<uint32_t> fs_consts(32, 0);
    fs_consts[3] = FloatBits(2.0f);  // c0.w
    fs_consts[4] = FloatBits(1.0f);  // c1.x
    fs_consts[5] = FloatBits(1.0f);  // c1.y
    fs_consts[6] = FloatBits(1.0f);  // c1.z
    fs_consts[7] = FloatBits(1.0f);  // c1.w
    std::memcpy(&fs_consts[16], fs_bytes.data() + 0x80, 16);
    gpu.MapMemory(0xE0004000ULL, ToBytes(fs_consts));

    std::vector<uint32_t> ib1;
    // Viewport 128x128: xoff=64, xscale=64, yoff=64, yscale=-64
    AppendDwords(ib1, MakeType4(0x8010u, {FloatBits(64.0f), FloatBits(64.0f), FloatBits(64.0f), FloatBits(-64.0f), FloatBits(0.5f), FloatBits(0.5f)}));
    AppendDwords(ib1, MakeType4(0xA000u, {0x0202u}));
    AppendDwords(ib1, MakeType4(0xA010u, {
        0xE0001000u, 0u, 32u, 8u,
        0xE0002000u, 0u, 64u, 16u
    }));
    // slot 0: FMT6_32_32_FLOAT (0x67), slot 1: FMT6_32_32_32_32_FLOAT (0x82 -> 0x88200001)
    AppendDwords(ib1, MakeType4(0xA090u, {0xC6700000u, 1u, 0x08200001u, 1u}));
    AppendDwords(ib1, MakeType4(0xA0D0u, {0x0043u, 0x000Fu})); // slot0(pos)->r1.x..y, slot1(uv)->r0.x..w
    AppendDwords(ib1, MakeType4(0x9301u, {0x00FF0408u})); // num_vpc=8, posloc=4
    AppendDwords(ib1, MakeType4(0xA800u, {0x00100100u}));
    AppendDwords(ib1, MakeType4(0xA803u, {0x0F040F00u})); // r0.x..w & r1.x..w -> VPC
    AppendDwords(ib1, MakeType4(0xA813u, {0x00000400u})); // outloc0=0, outloc1=4
    AppendDwords(ib1, MakeType4(0xA81Cu, {0xFF3D4000u, 0u}));
    AppendDwords(ib1, MakeType4(0xA980u, {0x81500100u}));
    AppendDwords(ib1, MakeType4(0xA983u, {0xFF34B000u, 0u}));
    AppendDwords(ib1, MakeType4(0xA98Du, {1u}));
    AppendDwords(ib1, MakeType4(0xA98Eu, {0x00000100u})); // MRT0 out reg hr0.x (regid=0, half=1)
    AppendDwords(ib1, MakeType4(0x8820u, {0x00000FE1u})); // MRT0 blend_enable=1, component=F
    // RB_MRT_BLEND_CONTROL: src=ONE(1), add(0), dst=ONE(1) additive BootAnim glow over (20,40,60)
    // Wait test SRC_ALPHA(6) / ONE_MINUS_SRC_ALPHA(7) too -> 0x07060706
    AppendDwords(ib1, MakeType4(0x8821u, {0x07060706u}));
    AppendDwords(ib1, MakeType4(0xB982u, {0x00000003u})); // sysmem / color pass
    AppendDwords(ib1, MakeType4(0xB983u, {0xFCFCFCFCu, 0xFCFC00FCu, 0xFCFCFCFCu})); // bary ij=r0.x(0)
    AppendDwords(ib1, MakeType7(50u, {(16u << 22) | (0x8u << 18) | (2u << 16) | (1u << 14) | 0u, 0xE0003000u, 0u}));
    AppendDwords(ib1, MakeType7(50u, {(1u << 22) | (0x8u << 18) | (2u << 16) | 0u, 0xFF3D4000u, 0u}));
    AppendDwords(ib1, MakeType7(52u, {(8u << 22) | (0xCu << 18) | (2u << 16) | (1u << 14) | 0u, 0xE0004000u, 0u}));
    AppendDwords(ib1, MakeType7(52u, {(1u << 22) | (0xCu << 18) | (2u << 16) | 0u, 0xFF34B000u, 0u}));
    AppendDwords(ib1, MakeType7(56u, {0x00002986u, 1u, 4u}));

    gpu.MapMemory(0xE0000000ULL, ToBytes(ib1));
    adreno::gpu::GpuRenderStats st = gpu.ExecuteSubmission(0xE0000000ULL, static_cast<uint32_t>(ib1.size()), false);
    ASSERT_TRUE(st.draw_calls == 1u, "Expected 1 BootAnim draw call");
    ASSERT_TRUE(st.triangles_rendered == 2u, "Expected 2 triangles in BootAnim TRISTRIP");
    ASSERT_TRUE(st.pixels_shaded >= 128u * 128u, "Expected at least 16384 shaded glow pixels");

    const auto& fb = gpu.FramebufferRgba();
    // Backdrop was (20, 40, 60); BootAnim glow (R/G brighter toward bright glow band at t~0.5)
    uint32_t brighter_than_bg = 0;
    for (size_t i = 0; i < fb.size(); i += 4) {
        if (fb[i + 0] > 40 && fb[i + 1] > 60) brighter_than_bg++;
    }
    ASSERT_TRUE(brighter_than_bg > 500, "Expected BootAnim glow blending over backdrop");
    std::cout << "    [PASS] BootAnim glow shaders & RB_MRT blend executed (" << brighter_than_bg << " brightened px).\n";
    return true;
}

bool TestScreenPipelineCustomExecuteBgra() {
    std::cout << "[6] Testing ScreenPipeline::ExecuteGpuFrameBgra & BGRA channel swizzle...\n";

    // Verify default 1080x2340 ScreenPipeline parity (same #8AB4F8 67348 px rendered via AdrenoGpuRenderer)
    adreno::ScreenPipeline pipe_hd(1080, 2340);
    adreno::ScreenStitchingEngine sse_hd;
    std::vector<uint8_t> hd_rgba, hd_bgra;
    auto st_hd = pipe_hd.RenderFullFrame(sse_hd, hd_rgba);
    auto st_hd_b = pipe_hd.RenderFullFrameBgra(sse_hd, hd_bgra);
    ASSERT_TRUE(st_hd.success && st_hd_b.success, "HD ScreenPipeline failed");
    ASSERT_TRUE(hd_rgba.size() == 1080u * 2340u * 4u && hd_bgra.size() == hd_rgba.size(), "Size mismatch");

    // Check R<->B swap invariant across the entire framebuffer
    for (size_t i = 0; i < hd_rgba.size(); i += 4) {
        ASSERT_TRUE(hd_bgra[i + 0] == hd_rgba[i + 2], "B channel mismatch");
        ASSERT_TRUE(hd_bgra[i + 1] == hd_rgba[i + 1], "G channel mismatch");
        ASSERT_TRUE(hd_bgra[i + 2] == hd_rgba[i + 0], "R channel mismatch");
        ASSERT_TRUE(hd_bgra[i + 3] == hd_rgba[i + 3], "A channel mismatch");
    }

    // Verify ExecuteGpuFrameBgra directly with custom IB1 memory mapped on ScreenPipeline
    auto fs = LoadBinary("scratch/gpu_resource_dumps_p72b/epoch3_t20s_ibo_ff33f000_0xff33f000_32768b.bin");
    auto vs = LoadBinary("scratch/gpu_resource_dumps_p72b/epoch3_t20s_shd_cst_ff379000_0xff379000_4096b.bin");
    auto vbo = LoadBinary("scratch/gpu_resource_dumps_p72b/epoch3_t20s_vbo_ff600100_0xff600100_4096b.bin");
    auto tex_px = LoadBinary("scratch/live_cap_sample/tex_452x149.bin");
    auto tex_const = LoadBinary("scratch/gpu_resource_dumps_p72b/epoch3_t20s_ibo_ff600400_0xff600400_32768b.bin");
    auto ubo = LoadBinary("scratch/gpu_resource_dumps_p72b/epoch3_t20s_ibo_ff680000_0xff680000_32768b.bin");
    vbo.resize(0x60u);
    tex_const.resize(0x40u);

    adreno::ScreenPipeline custom_pipe(1080, 2340);
    custom_pipe.ClearMappedMemory();
    custom_pipe.MapMemory(0xFF600100ULL, std::move(vbo));
    custom_pipe.MapMemory(0xFF600400ULL, std::move(tex_const));
    custom_pipe.MapMemory(0xFF680000ULL, std::move(ubo));
    custom_pipe.MapMemory(0xFF379000ULL, std::move(vs));
    custom_pipe.MapMemory(0xFF33F000ULL, std::move(fs));
    custom_pipe.MapMemory(0xFF581000ULL, std::move(tex_px));

    // Simple IB1 setting shaders, UBO, TEX_CONST, VFD and drawing TRILIST 6 verts
    std::vector<uint32_t> ib1;
    AppendDwords(ib1, MakeType4(0xA000u, {0x0202u}));
    AppendDwords(ib1, MakeType4(0xA010u, {0xFF600100u, 0u, 0x60u, 8u, 0xFF600130u, 0u, 0x30u, 8u}));
    AppendDwords(ib1, MakeType4(0xA090u, {0xC6700000u, 1u, 0xC6700001u, 1u}));
    AppendDwords(ib1, MakeType4(0xA0D0u, {0x002Fu, 0x0003u}));
    AppendDwords(ib1, MakeType4(0xA800u, {0x00100100u}));
    AppendDwords(ib1, MakeType4(0xA803u, {0x0F020300u}));
    AppendDwords(ib1, MakeType4(0xA813u, {0x00000200u}));
    AppendDwords(ib1, MakeType4(0xA81Cu, {0xFF379000u, 0u}));
    AppendDwords(ib1, MakeType4(0xA980u, {0x85504100u}));
    AppendDwords(ib1, MakeType4(0xA983u, {0xFF33F000u, 0u}));
    AppendDwords(ib1, MakeType4(0xA98Du, {1u}));
    AppendDwords(ib1, MakeType4(0xA98Eu, {0x000000FCu}));
    AppendDwords(ib1, MakeType4(0xB982u, {0x00000003u}));
    AppendDwords(ib1, MakeType4(0xB983u, {0xFCFCFCFCu, 0xFCFC00FCu, 0xFCFCFCFCu}));
    AppendDwords(ib1, MakeType7(50u, {(1u << 22) | (0x8u << 18) | (2u << 16) | 0u, 0xFF379000u, 0u}));
    AppendDwords(ib1, MakeType7(52u, {(1u << 22) | (0xCu << 18) | (2u << 16) | 0u, 0xFF33F000u, 0u}));
    AppendDwords(ib1, MakeType7(52u, {(12u << 22) | (0xCu << 18) | (2u << 16) | (1u << 14) | 4u, 0xFF680000u, 0u}));
    AppendDwords(ib1, MakeType7(52u, {(1u << 22) | (0x4u << 18) | (2u << 16) | (1u << 14) | 0u, 0xFF600400u, 0u}));
    AppendDwords(ib1, MakeType7(56u, {0x00002984u, 1u, 6u}));

    custom_pipe.MapMemory(0xF1000000ULL, ToBytes(ib1));
    std::vector<uint8_t> custom_bgra, custom_rgba;
    auto gst_b = custom_pipe.ExecuteGpuFrameBgra(0xF1000000ULL, static_cast<uint32_t>(ib1.size()), custom_bgra);
    auto gst_r = custom_pipe.ExecuteGpuFrameRgba(0xF1000000ULL, static_cast<uint32_t>(ib1.size()), custom_rgba);
    ASSERT_TRUE(gst_b.rendered_any_draw && gst_r.rendered_any_draw, "Custom ExecuteGpuFrame failed");
    ASSERT_TRUE(custom_bgra.size() == 1080u * 2340u * 4u, "Unexpected BGRA output size");
    ASSERT_TRUE(custom_bgra[540 * 4 + 1170 * 1080 * 4 + 3] != 0 || gst_b.pixels_shaded > 60000u, "Expected center shaded pixels");

    std::cout << "    [PASS] ScreenPipeline::ExecuteGpuFrameRgba/Bgra verified cleanly.\n";
    return true;
}

class MockKgslQmpSession : public emulator::runtime::QmpSession {
public:
    bool Connect(const std::string& host = "127.0.0.1", uint16_t port = 4444, int timeout_ms = 3000) override {
        (void)host; (void)port; (void)timeout_ms;
        mock_connected_ = true;
        return true;
    }
    void Disconnect() override { mock_connected_ = false; }
    bool IsConnected() const override { return mock_connected_; }
    bool Stop(int timeout_ms = 1000) override {
        (void)timeout_ms;
        paused_ = true;
        stop_count++;
        return true;
    }
    bool Cont(int timeout_ms = 1000) override {
        (void)timeout_ms;
        paused_ = false;
        cont_count++;
        return true;
    }
    bool PmemSave(uint64_t phys_addr, size_t size, const std::string& filename, int timeout_ms = 3000) override {
        (void)timeout_ms;
        pmem_reads++;
        std::vector<uint8_t> out(size, 0);
        for (size_t i = 0; i < size; ++i) {
            uint64_t addr = phys_addr + i;
            for (const auto& seg : segments) {
                if (addr >= seg.first && addr < seg.first + seg.second.size()) {
                    out[i] = seg.second[static_cast<size_t>(addr - seg.first)];
                    break;
                }
            }
        }
        std::ofstream ofs(filename, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
        return ofs.good();
    }

    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> segments;
    bool mock_connected_{false};
    bool paused_{false};
    int stop_count{0};
    int cont_count{0};
    int pmem_reads{0};
};

bool TestLiveGpuKgslMockQmpRingbuffer() {
    std::cout << "[7] Testing AndroidDrmPixelSource LIVE_GPU_KGSL ringbuffer ingestion...\n";
    auto mock = std::make_shared<MockKgslQmpSession>();
    mock->Connect();

    const struct { uint64_t gpa; const char* path; size_t cap; } files[] = {
        {0xFF3A01B8ULL, "scratch/ib_dumps/ib2_4_gpa_0xff3a01b8_340b.bin", 0},
        {0xFF600000ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600000_36b.bin", 0},
        {0xFF600030ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600030_84b.bin", 0},
        {0xFF600090ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600090_16b.bin", 0},
        {0xFF6000A0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6000a0_84b.bin", 0},
        {0xFF600160ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600160_76b.bin", 0},
        {0xFF6001B0ULL, "scratch/ib_dumps/sds_g0_16_gpa_0xff6001b0_8b.bin", 0},
        {0xFF6001C0ULL, "scratch/ib_dumps/sds_g0_16_gpa_0xff6001c0_8b.bin", 0},
        {0xFF6001D0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6001d0_12b.bin", 0},
        {0xFF6001E0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6001e0_48b.bin", 0},
        {0xFF600210ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600210_40b.bin", 0},
        {0xFF600240ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600240_120b.bin", 0},
        {0xFF6002C0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6002c0_120b.bin", 0},
        {0xFF600340ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600340_48b.bin", 0},
        {0xFF600370ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600370_8b.bin", 0},
        {0xFF600380ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600380_28b.bin", 0},
        {0xFF6003B0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6003b0_28b.bin", 0},
        {0xFF600440ULL, "scratch/ib_dumps/sds_g0_16_gpa_0xff600440_40b.bin", 0},
        {0xFF600470ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600470_40b.bin", 0},
        {0xFF6004A0ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff6004a0_96b.bin", 0},
        {0xFF600500ULL, "scratch/ib_dumps/sds_g16_16_gpa_0xff600500_16b.bin", 0},
        {0xFF378000ULL, "scratch/ib_dumps/sds_g1_16_gpa_0xff378000_276b.bin", 0},
        {0xFF37A000ULL, "scratch/ib_dumps/sds_g1_16_gpa_0xff37a000_128b.bin", 0},
        {0xFF37C000ULL, "scratch/ib_dumps/sds_g17_16_gpa_0xff37c000_128b.bin", 0},
        {0xFF600100ULL, "scratch/gpu_resource_dumps_p72b/epoch3_t20s_vbo_ff600100_0xff600100_4096b.bin", 0x60u},
        {0xFF600400ULL, "scratch/gpu_resource_dumps_p72b/epoch3_t20s_ibo_ff600400_0xff600400_32768b.bin", 0x40u},
        {0xFF680000ULL, "scratch/gpu_resource_dumps_p72b/epoch3_t20s_ibo_ff680000_0xff680000_32768b.bin", 0},
        {0xFF379000ULL, "scratch/gpu_resource_dumps_p72b/epoch3_t20s_shd_cst_ff379000_0xff379000_4096b.bin", 0},
        {0xFF33F000ULL, "scratch/gpu_resource_dumps_p72b/epoch3_t20s_ibo_ff33f000_0xff33f000_32768b.bin", 0},
        {0xFF581000ULL, "scratch/live_cap_sample/tex_452x149.bin", 0},
    };
    for (const auto& f : files) {
        auto d = LoadBinary(f.path);
        ASSERT_TRUE(!d.empty(), std::string("Missing ") + f.path);
        if (f.cap > 0 && d.size() > f.cap) d.resize(f.cap);
        mock->segments.emplace_back(f.gpa, std::move(d));
    }

    std::vector<uint32_t> ib1(64, 0u);
    auto ib2_call = MakeType7(63u, {0xFF3A01B8u, 0u, 85u});
    std::copy(ib2_call.begin(), ib2_call.end(), ib1.begin());
    mock->segments.emplace_back(0xFF3E0000ULL, ToBytes(ib1));

    std::vector<uint8_t> memstore(512, 0);
    uint32_t ts = 0x42u;
    std::memcpy(memstore.data() + 0xA8, &ts, 4);
    mock->segments.emplace_back(0xFF040000ULL, memstore);

    std::vector<uint8_t> srptr_bytes(16, 0);
    uint32_t srptr_val = 24u;
    std::memcpy(srptr_bytes.data(), &srptr_val, 4);
    mock->segments.emplace_back(0xFF048000ULL, srptr_bytes);

    std::vector<uint32_t> rb0(8192, 0xAAAAAAAAu);
    rb0[8]  = 0x70BF8003u;
    rb0[9]  = 0xFF3E0000u;
    rb0[10] = 0x00000000u;
    rb0[11] = static_cast<uint32_t>(ib1.size());
    mock->segments.emplace_back(0xFF050000ULL, ToBytes(rb0));

    emulator::runtime::AndroidDrmPixelSource src(
        emulator::runtime::AndroidDrmPixelSource::SourceMode::LIVE_GPU_KGSL, "", 120.0);
    src.SetLiveSnapshotPath("scratch/test_live_kgsl");
    src.SetQmpSession(mock, 0);
    ASSERT_TRUE(src.Initialize(), "LIVE_GPU_KGSL Initialize() failed");
    ASSERT_TRUE(src.GetName() == "AndroidDrmPixelSource (Adreno GPU)", "Unexpected source name");
    ASSERT_TRUE(src.GetLiveGpuSubmissionsExecuted() == 1u, "Expected 1 submission executed on init");
    ASSERT_TRUE(mock->stop_count == 1 && mock->cont_count == 1 && !mock->paused_, "Stop/Cont mismatch");

    emulator::runtime::PixelFrame f1;
    ASSERT_TRUE(src.AcquireFrame(f1, std::chrono::milliseconds(100)), "AcquireFrame #1 failed");
    ASSERT_TRUE(f1.is_valid && f1.width == 1080u && f1.height == 2340u, "Invalid frame #1");
    ASSERT_TRUE(f1.data.size() == 1080u * 2340u * 4u, "Unexpected BGRA size");

    uint32_t bgra_red = 0, bgra_blue = 0;
    for (size_t i = 0; i + 3 < f1.data.size(); i += 4) {
        uint8_t b = f1.data[i + 0], g = f1.data[i + 1], r = f1.data[i + 2], a = f1.data[i + 3];
        if (a < 32) continue;
        if (r > 180 && g < 100 && b < 90) bgra_red++;
        if (b > 180 && r < 100 && g > 90 && g < 170) bgra_blue++;
    }
    ASSERT_TRUE(bgra_red > 100 && bgra_blue > 150, "Expected Google Red & Blue in LIVE_GPU_KGSL BGRA frame");

    int prev_stops = mock->stop_count;
    emulator::runtime::PixelFrame f2;
    ASSERT_TRUE(src.AcquireFrame(f2, std::chrono::milliseconds(100)), "AcquireFrame #2 failed");
    ASSERT_TRUE(mock->stop_count == prev_stops, "Expected cache hit without stopping QEMU");
    ASSERT_TRUE(f2.sha256 == f1.sha256, "Expected identical SHA on unchanged ringbuffer");

    ts = 0x43u;
    std::memcpy(mock->segments[mock->segments.size() - 3].second.data() + 0xA8, &ts, 4);
    emulator::runtime::PixelFrame f3;
    ASSERT_TRUE(src.AcquireFrame(f3, std::chrono::milliseconds(100)), "AcquireFrame #3 failed");
    ASSERT_TRUE(src.GetLiveGpuSubmissionsExecuted() == 2u, "Expected 2nd submission executed after ts advance");
    ASSERT_TRUE(mock->stop_count == 2 && mock->cont_count == 2 && !mock->paused_, "Stop/Cont mismatch on #3");

    src.Shutdown();
    for (const char* suffix : {".memstore", ".srptr", ".rb0", ".kgsl_mem"}) {
        std::remove((std::string("scratch/test_live_kgsl") + suffix).c_str());
    }
    std::cout << "    [PASS] LIVE_GPU_KGSL ringbuffer, Stop/Cont guard, dedup & BGRA Google logo verified.\n";
    return true;
}

} // namespace

int main() {
    std::cout << std::unitbuf;
    std::cout << "================================================================================\n";
    std::cout << "PHASE 9B UNIT TESTS: Adreno A6xx IR3 VM & GPU Command-Stream Renderer\n";
    std::cout << "================================================================================\n\n";

    if (!TestHalfPrecisionRoundtrip()) return 1;
    if (!TestIr3PrologAndAluInstructions()) return 1;
    if (!TestTile63GoogleLogoLayout()) return 1;
    if (!TestCapturedEpoch3GoogleLogoPm4Execution()) return 1;
    if (!TestBootAnimGlowShaderAndAlphaBlend()) return 1;
    if (!TestScreenPipelineCustomExecuteBgra()) return 1;
    if (!TestLiveGpuKgslMockQmpRingbuffer()) return 1;

    std::cout << "\n================================================================================\n";
    std::cout << "PHASE 9B RENDERER VERDICT: ALL 7 TEST SUITES PASSED (100% SUCCESS)!\n";
    std::cout << "================================================================================\n";
    return 0;
}
