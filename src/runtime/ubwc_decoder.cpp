#include "ubwc_decoder.h"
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

// -----------------------------------------------------------------------------
// UbwcDecoder Implementation
// -----------------------------------------------------------------------------

UbwcDecoder::UbwcDecoder(const UbwcSurfaceConfig& config)
    : config_(config) {}

bool UbwcDecoder::DecodeMacroblock(const uint8_t* payload_src,
                                  uint8_t flag_byte,
                                  uint8_t* linear_dst,
                                  uint32_t dst_pitch_bytes) {
    if (linear_dst == nullptr) {
        return false;
    }

    const uint32_t row_bytes = config_.tile_width * config_.bytes_per_pixel; // 16 * 4 = 64 bytes

    if (flag_byte == 0x00) {
        // UNCOMPRESSED: copy 4 rows of 16 pixels directly from macro-tile payload
        if (payload_src == nullptr) {
            return false;
        }
        for (uint32_t r = 0; r < config_.tile_height; ++r) {
            std::memcpy(linear_dst + r * dst_pitch_bytes,
                        payload_src + r * row_bytes,
                        row_bytes);
        }
        return true;
    } else if (flag_byte == 0x01) {
        // FAST_CLEAR: populate entire 16x4 macroblock with clear color without reading payload
        uint32_t clear_val = config_.clear_color_rgba;
        for (uint32_t r = 0; r < config_.tile_height; ++r) {
            uint32_t* row_pixels = reinterpret_cast<uint32_t*>(linear_dst + r * dst_pitch_bytes);
            for (uint32_t c = 0; c < config_.tile_width; ++c) {
                row_pixels[c] = clear_val;
            }
        }
        return true;
    } else {
        // Unmapped / unsupported compressed state
        if (config_.strict_mode) {
            return false;
        }
        return false;
    }
}

UbwcDecodeResult UbwcDecoder::DecodeToLinear(const uint8_t* raw_buffer,
                                            size_t raw_buffer_size,
                                            std::vector<uint8_t>& linear_out) {
    UbwcDecodeResult result;

    if (raw_buffer == nullptr) {
        result.success = false;
        result.error_message = "Null raw buffer pointer supplied";
        return result;
    }

    const uint32_t tiles_x = config_.aligned_width / config_.tile_width;   // 1088 / 16 = 68
    const uint32_t tiles_y = config_.aligned_height / config_.tile_height; // 2352 / 4 = 588
    const uint32_t total_tiles = tiles_x * tiles_y;                       // 39,984
    const uint32_t tile_bytes = config_.tile_width * config_.tile_height * config_.bytes_per_pixel; // 256 bytes
    const size_t payload_size = static_cast<size_t>(total_tiles) * tile_bytes; // 10,235,904 bytes
    const size_t expected_raw_size = config_.meta_header_size + payload_size;   // 77,824 + 10,235,904 = 10,313,728 bytes

    result.total_blocks = total_tiles;

    if (raw_buffer_size < expected_raw_size) {
        result.success = false;
        std::ostringstream ss;
        ss << "Buffer underrun: input raw buffer size (" << raw_buffer_size
           << ") is smaller than expected (" << expected_raw_size << ")";
        result.error_message = ss.str();
        return result;
    }

    const uint32_t linear_stride = config_.aligned_width * config_.bytes_per_pixel; // 4352 bytes
    linear_out.assign(payload_size, 0);

    const uint8_t* meta_header = raw_buffer;
    const uint8_t* payload = raw_buffer + config_.meta_header_size;

    for (uint32_t ty = 0; ty < tiles_y; ++ty) {
        const size_t meta_row_offset = static_cast<size_t>(ty) * config_.meta_pitch_bytes;
        const uint32_t tile_y_base = ty * config_.tile_height;

        for (uint32_t tx = 0; tx < tiles_x; ++tx) {
            const size_t flag_offset = meta_row_offset + tx;
            const uint8_t flag = meta_header[flag_offset];

            const uint32_t tile_idx = ty * tiles_x + tx;
            const size_t src_tile_offset = static_cast<size_t>(tile_idx) * tile_bytes;

            const uint32_t dst_x_bytes = tx * (config_.tile_width * config_.bytes_per_pixel);
            const size_t dst_macroblock_offset = static_cast<size_t>(tile_y_base) * linear_stride + dst_x_bytes;

            bool ok = DecodeMacroblock(payload + src_tile_offset,
                                       flag,
                                       linear_out.data() + dst_macroblock_offset,
                                       linear_stride);

            if (!ok) {
                result.invalid_blocks++;
                if (config_.strict_mode) {
                    result.success = false;
                    std::ostringstream ss;
                    ss << "Unknown or unsupported UBWC flag 0x" << std::hex << static_cast<int>(flag)
                       << " at macroblock (" << tx << ", " << ty << ")";
                    result.error_message = ss.str();
                    return result;
                }
            } else {
                if (flag == 0x00) {
                    result.uncompressed_blocks++;
                } else if (flag == 0x01) {
                    result.clear_blocks++;
                } else {
                    result.compressed_blocks++;
                }
            }
        }
    }

    result.success = (result.invalid_blocks == 0);
    result.sha256_hash = ComputeSHA256(linear_out.data(), linear_out.size());
    return result;
}

bool UbwcDecoder::CropAndConvert(const std::vector<uint8_t>& linear_aligned,
                                std::vector<uint8_t>& cropped_visible,
                                bool swap_abgr_to_rgba) {
    const uint32_t linear_stride = config_.aligned_width * config_.bytes_per_pixel;  // 4352 bytes
    const uint32_t crop_stride = config_.visible_width * config_.bytes_per_pixel;    // 4320 bytes
    const size_t expected_linear_size = static_cast<size_t>(linear_stride) * config_.aligned_height;
    const size_t target_crop_size = static_cast<size_t>(crop_stride) * config_.visible_height;

    if (linear_aligned.size() < expected_linear_size) {
        return false;
    }

    cropped_visible.resize(target_crop_size);

    for (uint32_t y = 0; y < config_.visible_height; ++y) {
        const uint8_t* src_row = linear_aligned.data() + static_cast<size_t>(y) * linear_stride;
        uint8_t* dst_row = cropped_visible.data() + static_cast<size_t>(y) * crop_stride;

        if (swap_abgr_to_rgba) {
            // DRM ABGR: b0=A, b1=B, b2=G, b3=R
            // Output RGBA: b0=R, b1=G, b2=B, b3=A
            for (uint32_t x4 = 0; x4 < crop_stride; x4 += 4) {
                uint8_t a = src_row[x4 + 0];
                uint8_t b = src_row[x4 + 1];
                uint8_t g = src_row[x4 + 2];
                uint8_t r = src_row[x4 + 3];
                dst_row[x4 + 0] = r;
                dst_row[x4 + 1] = g;
                dst_row[x4 + 2] = b;
                dst_row[x4 + 3] = a;
            }
        } else {
            std::memcpy(dst_row, src_row, crop_stride);
        }
    }

    return true;
}

bool UbwcDecoder::CropAndConvertToBgra(const std::vector<uint8_t>& linear_aligned,
                                      std::vector<uint8_t>& cropped_visible) {
    const uint32_t linear_stride = config_.aligned_width * config_.bytes_per_pixel;  // 4352 bytes
    const uint32_t crop_stride = config_.visible_width * config_.bytes_per_pixel;    // 4320 bytes
    const size_t expected_linear_size = static_cast<size_t>(linear_stride) * config_.aligned_height;
    const size_t target_crop_size = static_cast<size_t>(crop_stride) * config_.visible_height;

    if (linear_aligned.size() < expected_linear_size) {
        return false;
    }

    cropped_visible.resize(target_crop_size);

    for (uint32_t y = 0; y < config_.visible_height; ++y) {
        const uint8_t* src_row = linear_aligned.data() + static_cast<size_t>(y) * linear_stride;
        uint8_t* dst_row = cropped_visible.data() + static_cast<size_t>(y) * crop_stride;

        // DRM ABGR: b0=A, b1=B, b2=G, b3=R
        // Windows DIB BGRA: b0=B, b1=G, b2=R, b3=A
        for (uint32_t x4 = 0; x4 < crop_stride; x4 += 4) {
            uint8_t a = src_row[x4 + 0];
            uint8_t b = src_row[x4 + 1];
            uint8_t g = src_row[x4 + 2];
            uint8_t r = src_row[x4 + 3];
            dst_row[x4 + 0] = b;
            dst_row[x4 + 1] = g;
            dst_row[x4 + 2] = r;
            dst_row[x4 + 3] = a;
        }
    }

    return true;
}

std::vector<uint8_t> UbwcDecoder::EncodeLinearToUbwc(const std::vector<uint8_t>& linear_aligned) {
    const uint32_t tiles_x = config_.aligned_width / config_.tile_width;   // 68
    const uint32_t tiles_y = config_.aligned_height / config_.tile_height; // 588
    const uint32_t total_tiles = tiles_x * tiles_y;                       // 39,984
    const uint32_t tile_bytes = config_.tile_width * config_.tile_height * config_.bytes_per_pixel; // 256 bytes
    const size_t payload_size = static_cast<size_t>(total_tiles) * tile_bytes;                      // 10,235,904 bytes
    const size_t total_raw_size = config_.meta_header_size + payload_size;                          // 10,313,728 bytes

    std::vector<uint8_t> raw(total_raw_size, 0); // Header initialized to 0 (all UNCOMPRESSED)
    const uint32_t tile_row_bytes = config_.tile_width * config_.bytes_per_pixel; // 64 bytes
    const uint32_t linear_stride = config_.aligned_width * config_.bytes_per_pixel; // 4352 bytes

    for (uint32_t ty = 0; ty < tiles_y; ++ty) {
        const uint32_t tile_y_base = ty * config_.tile_height;
        for (uint32_t tx = 0; tx < tiles_x; ++tx) {
            const uint32_t tile_idx = ty * tiles_x + tx;
            const size_t dst_tile_base = config_.meta_header_size + static_cast<size_t>(tile_idx) * tile_bytes;
            const uint32_t src_x_bytes = tx * tile_row_bytes;

            for (uint32_t r = 0; r < config_.tile_height; ++r) {
                const size_t dst_off = dst_tile_base + r * tile_row_bytes;
                const size_t src_off = static_cast<size_t>(tile_y_base + r) * linear_stride + src_x_bytes;
                std::memcpy(&raw[dst_off], &linear_aligned[src_off], tile_row_bytes);
            }
        }
    }

    return raw;
}

std::string UbwcDecoder::ComputeSHA256(const uint8_t* data, size_t size) {
    Sha256Ctx ctx;
    Sha256Init(ctx);
    Sha256Update(ctx, data, size);
    uint8_t hash[32];
    Sha256Final(ctx, hash);

    std::stringstream ss;
    for (int i = 0; i < 32; ++i) {
        ss << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(hash[i]);
    }
    return ss.str();
}

bool UbwcDecoder::SavePNG(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgba_data) {
    if (rgba_data == nullptr || width == 0 || height == 0) {
        return false;
    }

    std::vector<uint8_t> png;
    const uint8_t png_header[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    png.insert(png.end(), png_header, png_header + 8);

    // IHDR chunk: 13 bytes
    uint8_t ihdr[13];
    ihdr[0] = static_cast<uint8_t>((width >> 24) & 0xff);
    ihdr[1] = static_cast<uint8_t>((width >> 16) & 0xff);
    ihdr[2] = static_cast<uint8_t>((width >> 8) & 0xff);
    ihdr[3] = static_cast<uint8_t>(width & 0xff);
    ihdr[4] = static_cast<uint8_t>((height >> 24) & 0xff);
    ihdr[5] = static_cast<uint8_t>((height >> 16) & 0xff);
    ihdr[6] = static_cast<uint8_t>((height >> 8) & 0xff);
    ihdr[7] = static_cast<uint8_t>(height & 0xff);
    ihdr[8] = 8; // bit depth: 8
    ihdr[9] = 6; // color type: RGBA (6)
    ihdr[10] = 0; // compression method: deflate
    ihdr[11] = 0; // filter method: 0
    ihdr[12] = 0; // interlace method: 0
    WritePngChunk(png, "IHDR", ihdr, 13);

    // Prepare raw scanlines with filter type 0 (None)
    const uint32_t row_stride = width * 4;
    std::vector<uint8_t> raw_lines;
    raw_lines.reserve(height * (1 + row_stride));
    for (uint32_t y = 0; y < height; ++y) {
        raw_lines.push_back(0); // Filter type 0
        const uint8_t* row_src = rgba_data + static_cast<size_t>(y) * row_stride;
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

} // namespace adreno
