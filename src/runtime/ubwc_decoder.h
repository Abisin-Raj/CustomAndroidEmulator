#pragma once

#include <cstdint>
#include <vector>
#include <string>

namespace adreno {

// Decoded UBWC surface geometry configuration
struct UbwcSurfaceConfig {
    uint32_t aligned_width = 1088;
    uint32_t aligned_height = 2352;
    uint32_t visible_width = 1080;
    uint32_t visible_height = 2340;
    uint32_t bytes_per_pixel = 4;
    uint32_t tile_width = 16;
    uint32_t tile_height = 4;
    uint32_t meta_pitch_bytes = 128;
    uint32_t meta_header_size = 77824;      // 76 KiB page-aligned (19 * 4096 bytes)
    uint32_t clear_color_rgba = 0x00000000; // Transparent black default
    bool strict_mode = true;                // Rejects unmapped/unsupported compression states
};

// Summary metrics from a UBWC decode operation
struct UbwcDecodeResult {
    uint32_t total_blocks = 0;
    uint32_t uncompressed_blocks = 0;
    uint32_t clear_blocks = 0;
    uint32_t compressed_blocks = 0;
    uint32_t invalid_blocks = 0;
    bool success = false;
    std::string error_message;
    std::string sha256_hash;
};

// Standalone Adreno A6xx UBWC Metadata Forensic Decoder
class UbwcDecoder {
public:
    explicit UbwcDecoder(const UbwcSurfaceConfig& config = UbwcSurfaceConfig());

    // Decode an isolated 16x4 macroblock (256 bytes payload) into a linear tile buffer
    bool DecodeMacroblock(const uint8_t* payload_src,
                          uint8_t flag_byte,
                          uint8_t* linear_dst,
                          uint32_t dst_pitch_bytes);

    // Full surface decoding: takes raw UBWC buffer (header + payload) -> linear aligned buffer (1088x2352x4)
    UbwcDecodeResult DecodeToLinear(const uint8_t* raw_buffer,
                                    size_t raw_buffer_size,
                                    std::vector<uint8_t>& linear_out);

    // Crop aligned (1088x2352) -> visible (1080x2340) and swizzle ABGR -> RGBA
    bool CropAndConvert(const std::vector<uint8_t>& linear_aligned,
                        std::vector<uint8_t>& cropped_visible,
                        bool swap_abgr_to_rgba = true);

    // Crop aligned (1088x2352) -> visible (1080x2340) and swizzle ABGR -> Windows BGRA
    bool CropAndConvertToBgra(const std::vector<uint8_t>& linear_aligned,
                              std::vector<uint8_t>& cropped_visible);

    // Helper: encode a linear aligned buffer into a raw UBWC buffer (used for golden roundtrip verification)
    std::vector<uint8_t> EncodeLinearToUbwc(const std::vector<uint8_t>& linear_aligned);

    // Static helper to compute SHA-256 of any byte buffer
    static std::string ComputeSHA256(const uint8_t* data, size_t size);

    // Save RGBA buffer as a valid PNG
    static bool SavePNG(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgba_data);

    const UbwcSurfaceConfig& GetConfig() const { return config_; }
    void SetConfig(const UbwcSurfaceConfig& config) { config_ = config; }

private:
    UbwcSurfaceConfig config_;
};

} // namespace adreno
