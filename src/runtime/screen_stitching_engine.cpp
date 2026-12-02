#include "screen_stitching_engine.h"
#include <fstream>
#include <sstream>
#include <iomanip>
#include <iostream>
#include <cstring>
#include <algorithm>
#include <stdexcept>

namespace adreno {

namespace {

// SHA-256 implementation
struct Sha256Ctx {
    uint32_t state[8];
    uint64_t bitCount;
    uint8_t buf[64];
    size_t bufLen;
};

static const uint32_t kSha256K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static inline uint32_t Rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32 - n));
}

static inline void Sha256Transform(Sha256Ctx& ctx, const uint8_t* block) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (uint32_t(block[i*4]) << 24) | (uint32_t(block[i*4+1]) << 16) |
               (uint32_t(block[i*4+2]) << 8) | uint32_t(block[i*4+3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = Rotr32(w[i-15], 7) ^ Rotr32(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = Rotr32(w[i-2], 17) ^ Rotr32(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a = ctx.state[0], b = ctx.state[1], c = ctx.state[2], d = ctx.state[3];
    uint32_t e = ctx.state[4], f = ctx.state[5], g = ctx.state[6], h = ctx.state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = Rotr32(e, 6) ^ Rotr32(e, 11) ^ Rotr32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t temp1 = h + S1 + ch + kSha256K[i] + w[i];
        uint32_t S0 = Rotr32(a, 2) ^ Rotr32(a, 13) ^ Rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;
        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    ctx.state[0] += a; ctx.state[1] += b; ctx.state[2] += c; ctx.state[3] += d;
    ctx.state[4] += e; ctx.state[5] += f; ctx.state[6] += g; ctx.state[7] += h;
}

static void Sha256Init(Sha256Ctx& ctx) {
    ctx.state[0] = 0x6a09e667; ctx.state[1] = 0xbb67ae85;
    ctx.state[2] = 0x3c6ef372; ctx.state[3] = 0xa54ff53a;
    ctx.state[4] = 0x510e527f; ctx.state[5] = 0x9b05688c;
    ctx.state[6] = 0x1f83d9ab; ctx.state[7] = 0x5be0cd19;
    ctx.bitCount = 0;
    ctx.bufLen = 0;
}

static void Sha256Update(Sha256Ctx& ctx, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx.buf[ctx.bufLen++] = data[i];
        if (ctx.bufLen == 64) {
            Sha256Transform(ctx, ctx.buf);
            ctx.bitCount += 512;
            ctx.bufLen = 0;
        }
    }
}

static void Sha256Final(Sha256Ctx& ctx, uint8_t hash[32]) {
    ctx.bitCount += ctx.bufLen * 8;
    ctx.buf[ctx.bufLen++] = 0x80;
    if (ctx.bufLen > 56) {
        while (ctx.bufLen < 64) ctx.buf[ctx.bufLen++] = 0x00;
        Sha256Transform(ctx, ctx.buf);
        ctx.bufLen = 0;
    }
    while (ctx.bufLen < 56) ctx.buf[ctx.bufLen++] = 0x00;
    for (int i = 7; i >= 0; --i) {
        ctx.buf[ctx.bufLen++] = uint8_t((ctx.bitCount >> (i * 8)) & 0xff);
    }
    Sha256Transform(ctx, ctx.buf);
    for (int i = 0; i < 8; ++i) {
        hash[i*4]   = uint8_t((ctx.state[i] >> 24) & 0xff);
        hash[i*4+1] = uint8_t((ctx.state[i] >> 16) & 0xff);
        hash[i*4+2] = uint8_t((ctx.state[i] >> 8) & 0xff);
        hash[i*4+3] = uint8_t(ctx.state[i] & 0xff);
    }
}

static uint32_t CalculateCRC32(const uint8_t* buf, size_t len) {
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < len; ++i) {
        crc ^= buf[i];
        for (int j = 0; j < 8; ++j) {
            crc = (crc >> 1) ^ (0xEDB88320 & (-(crc & 1)));
        }
    }
    return ~crc;
}

static uint32_t CalculateAdler32(const uint8_t* data, size_t len) {
    uint32_t s1 = 1;
    uint32_t s2 = 0;
    for (size_t i = 0; i < len; ++i) {
        s1 = (s1 + data[i]) % 65521;
        s2 = (s2 + s1) % 65521;
    }
    return (s2 << 16) | s1;
}

static void WritePngChunk(std::vector<uint8_t>& out, const char* type, const uint8_t* data, size_t len) {
    uint8_t len_be[4] = {
        static_cast<uint8_t>((len >> 24) & 0xff),
        static_cast<uint8_t>((len >> 16) & 0xff),
        static_cast<uint8_t>((len >> 8) & 0xff),
        static_cast<uint8_t>(len & 0xff)
    };
    out.insert(out.end(), len_be, len_be + 4);

    size_t type_start = out.size();
    out.insert(out.end(), type, type + 4);
    if (len > 0 && data != nullptr) {
        out.insert(out.end(), data, data + len);
    }
    uint32_t crc = CalculateCRC32(out.data() + type_start, len + 4);
    uint8_t crc_be[4] = {
        static_cast<uint8_t>((crc >> 24) & 0xff),
        static_cast<uint8_t>((crc >> 16) & 0xff),
        static_cast<uint8_t>((crc >> 8) & 0xff),
        static_cast<uint8_t>(crc & 0xff)
    };
    out.insert(out.end(), crc_be, crc_be + 4);
}

} // anonymous namespace

ScreenStitchingEngine::ScreenStitchingEngine(uint32_t aligned_w,
                                             uint32_t aligned_h,
                                             uint32_t visible_w,
                                             uint32_t visible_h)
    : aligned_w_(aligned_w),
      aligned_h_(aligned_h),
      visible_w_(visible_w),
      visible_h_(visible_h),
      aligned_surface_(static_cast<size_t>(aligned_w) * aligned_h * 4, 0),
      write_count_(static_cast<size_t>(aligned_w) * aligned_h, 0)
{
}

void ScreenStitchingEngine::AddBin(const ScreenBin& bin) {
    bins_.push_back(bin);
}

bool ScreenStitchingEngine::BlitTile(uint32_t bin_index, const std::vector<uint8_t>& tile_data) {
    const ScreenBin* target_bin = nullptr;
    for (const auto& b : bins_) {
        if (b.bin_index == bin_index) {
            target_bin = &b;
            break;
        }
    }

    if (!target_bin) {
        std::cerr << "[-] BlitTile: bin_index " << bin_index << " not found!\n";
        return false;
    }

    size_t expected_size = static_cast<size_t>(target_bin->w) * target_bin->h * 4;
    if (tile_data.size() != expected_size) {
        std::cerr << "[-] BlitTile: bin " << bin_index << " size mismatch: got "
                  << tile_data.size() << ", expected " << expected_size << "\n";
        return false;
    }

    uint32_t bin_x = target_bin->x;
    uint32_t bin_y = target_bin->y;
    uint32_t bin_w = target_bin->w;
    uint32_t bin_h = target_bin->h;

    const uint8_t* src_ptr = tile_data.data();

    for (uint32_t r = 0; r < bin_h; ++r) {
        uint32_t screen_y = bin_y + r;
        if (screen_y >= aligned_h_) continue;

        size_t dst_row_offset = (static_cast<size_t>(screen_y) * aligned_w_ + bin_x) * 4;
        size_t src_row_offset = static_cast<size_t>(r) * bin_w * 4;

        uint32_t copy_w = bin_w;
        if (bin_x + copy_w > aligned_w_) {
            copy_w = aligned_w_ - bin_x;
        }

        std::memcpy(&aligned_surface_[dst_row_offset],
                    &src_ptr[src_row_offset],
                    static_cast<size_t>(copy_w) * 4);

        size_t cnt_row_offset = static_cast<size_t>(screen_y) * aligned_w_ + bin_x;
        for (uint32_t c = 0; c < copy_w; ++c) {
            uint8_t& cnt = write_count_[cnt_row_offset + c];
            if (cnt < 255) cnt++;
        }
    }

    return true;
}

std::vector<uint8_t> ScreenStitchingEngine::CropToVisible() const {
    std::vector<uint8_t> out(static_cast<size_t>(visible_w_) * visible_h_ * 4, 0);

    for (uint32_t y = 0; y < visible_h_; ++y) {
        const uint8_t* src_row = aligned_surface_.data() + static_cast<size_t>(y) * aligned_w_ * 4;
        uint8_t* dst_row = out.data() + static_cast<size_t>(y) * visible_w_ * 4;

        // ABGR byte order: [A,B,G,R] -> RGBA byte order: [R,G,B,A]
        for (uint32_t x = 0; x < visible_w_; ++x) {
            const uint8_t* in = src_row + x * 4;
            uint8_t* outpx = dst_row + x * 4;
            outpx[0] = in[3]; // R
            outpx[1] = in[2]; // G
            outpx[2] = in[1]; // B
            outpx[3] = in[0]; // A
        }
    }
    return out;
}

std::vector<uint8_t> ScreenStitchingEngine::CropToVisibleBgra() const {
    std::vector<uint8_t> out(static_cast<size_t>(visible_w_) * visible_h_ * 4, 0);

    for (uint32_t y = 0; y < visible_h_; ++y) {
        const uint8_t* src_row = aligned_surface_.data() + static_cast<size_t>(y) * aligned_w_ * 4;
        uint8_t* dst_row = out.data() + static_cast<size_t>(y) * visible_w_ * 4;

        // ABGR byte order: [A,B,G,R] -> Windows DIB BGRA: [B,G,R,A]
        for (uint32_t x = 0; x < visible_w_; ++x) {
            const uint8_t* in = src_row + x * 4;
            uint8_t* outpx = dst_row + x * 4;
            outpx[0] = in[1]; // B
            outpx[1] = in[2]; // G
            outpx[2] = in[3]; // R
            outpx[3] = in[0]; // A
        }
    }
    return out;
}

bool ScreenStitchingEngine::SavePNG(const std::string& path) const {
    auto rgba_data = CropToVisible();
    uint32_t width = visible_w_;
    uint32_t height = visible_h_;

    if (rgba_data.empty() || width == 0 || height == 0) return false;

    std::vector<uint8_t> png;
    const uint8_t png_header[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    png.insert(png.end(), png_header, png_header + 8);

    // IHDR chunk
    uint8_t ihdr[13];
    ihdr[0] = static_cast<uint8_t>((width >> 24) & 0xff);
    ihdr[1] = static_cast<uint8_t>((width >> 16) & 0xff);
    ihdr[2] = static_cast<uint8_t>((width >> 8) & 0xff);
    ihdr[3] = static_cast<uint8_t>(width & 0xff);
    ihdr[4] = static_cast<uint8_t>((height >> 24) & 0xff);
    ihdr[5] = static_cast<uint8_t>((height >> 16) & 0xff);
    ihdr[6] = static_cast<uint8_t>((height >> 8) & 0xff);
    ihdr[7] = static_cast<uint8_t>(height & 0xff);
    ihdr[8] = 8;  // bit depth: 8
    ihdr[9] = 6;  // color type: RGBA
    ihdr[10] = 0; // compression method
    ihdr[11] = 0; // filter method
    ihdr[12] = 0; // interlace method
    WritePngChunk(png, "IHDR", ihdr, 13);

    // Prepare raw scanlines with filter type 0 (None)
    const uint32_t row_stride = width * 4;
    std::vector<uint8_t> raw_lines;
    raw_lines.reserve(static_cast<size_t>(height) * (1 + row_stride));
    for (uint32_t y = 0; y < height; ++y) {
        raw_lines.push_back(0); // Filter type 0
        const uint8_t* row_src = rgba_data.data() + static_cast<size_t>(y) * row_stride;
        raw_lines.insert(raw_lines.end(), row_src, row_src + row_stride);
    }

    // Build Deflate uncompressed blocks inside zlib wrapper
    std::vector<uint8_t> zlib_data;
    zlib_data.push_back(0x78); // CMF
    zlib_data.push_back(0x01); // FLG

    size_t offset = 0;
    while (offset < raw_lines.size()) {
        size_t chunk_len = std::min(size_t(65535), raw_lines.size() - offset);
        bool is_final = (offset + chunk_len >= raw_lines.size());
        zlib_data.push_back(is_final ? 0x01 : 0x00);
        uint16_t len_le = static_cast<uint16_t>(chunk_len);
        uint16_t nlen_le = ~len_le;
        zlib_data.push_back(static_cast<uint8_t>(len_le & 0xff));
        zlib_data.push_back(static_cast<uint8_t>((len_le >> 8) & 0xff));
        zlib_data.push_back(static_cast<uint8_t>(nlen_le & 0xff));
        zlib_data.push_back(static_cast<uint8_t>((nlen_le >> 8) & 0xff));
        zlib_data.insert(zlib_data.end(), raw_lines.data() + offset, raw_lines.data() + offset + chunk_len);
        offset += chunk_len;
    }

    uint32_t adler = CalculateAdler32(raw_lines.data(), raw_lines.size());
    zlib_data.push_back(static_cast<uint8_t>((adler >> 24) & 0xff));
    zlib_data.push_back(static_cast<uint8_t>((adler >> 16) & 0xff));
    zlib_data.push_back(static_cast<uint8_t>((adler >> 8) & 0xff));
    zlib_data.push_back(static_cast<uint8_t>(adler & 0xff));

    WritePngChunk(png, "IDAT", zlib_data.data(), zlib_data.size());
    WritePngChunk(png, "IEND", nullptr, 0);

    std::ofstream out(path, std::ios::binary);
    if (!out.is_open()) return false;
    out.write(reinterpret_cast<const char*>(png.data()), png.size());
    return out.good();
}

bool ScreenStitchingEngine::AuditCoverage(uint32_t& uncovered_count, uint32_t& overlap_count) const {
    uncovered_count = 0;
    overlap_count = 0;

    for (uint32_t y = 0; y < visible_h_; ++y) {
        for (uint32_t x = 0; x < visible_w_; ++x) {
            uint8_t cnt = write_count_[static_cast<size_t>(y) * aligned_w_ + x];
            if (cnt == 0) {
                uncovered_count++;
            } else if (cnt > 1) {
                overlap_count++;
            }
        }
    }
    return (uncovered_count == 0 && overlap_count == 0);
}

std::string ScreenStitchingEngine::ComputeSHA256() const {
    Sha256Ctx ctx;
    Sha256Init(ctx);
    Sha256Update(ctx, aligned_surface_.data(), aligned_surface_.size());
    uint8_t hash[32];
    Sha256Final(ctx, hash);

    std::stringstream ss;
    for (int i = 0; i < 32; ++i) {
        ss << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(hash[i]);
    }
    return ss.str();
}

std::vector<ScreenBin> ScreenStitchingEngine::HardwareBinTable() {
    // 17 rows × 5 columns
    // Columns: x=0,224,448,672,896  widths: 224,224,224,224,184
    // Rows 0-15: y=row*144, h=144
    // Row 16: y=2304, h=36
    static const uint32_t col_x[5]     = {0, 224, 448, 672, 896};
    static const uint32_t col_w[5]     = {224, 224, 224, 224, 184};
    static const uint32_t row_y[17]    = {0,144,288,432,576,720,864,1008,1152,1296,1440,1584,1728,1872,2016,2160,2304};
    static const uint32_t row_h[17]    = {144,144,144,144,144,144,144,144,144,144,144,144,144,144,144,144,36};

    std::vector<ScreenBin> bins;
    bins.reserve(85);
    uint32_t bin_index = 0;
    for (uint32_t row = 0; row < 17; ++row) {
        for (uint32_t col = 0; col < 5; ++col) {
            ScreenBin b;
            b.bin_index = bin_index++;
            b.x = col_x[col];
            b.y = row_y[row];
            b.w = col_w[col];
            b.h = row_h[row];
            bins.push_back(b);
        }
    }
    return bins;
}

} // namespace adreno
