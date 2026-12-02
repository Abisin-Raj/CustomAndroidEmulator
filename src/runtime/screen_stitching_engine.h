#pragma once
#include <cstdint>
#include <vector>
#include <string>
#include "ubwc_decoder.h"

namespace adreno {

struct ScreenBin {
    uint32_t bin_index;
    uint32_t x, y, w, h;  // screen-space pixel coordinates (scissor)
};

class ScreenStitchingEngine {
public:
    explicit ScreenStitchingEngine(uint32_t aligned_w = 1088,
                                   uint32_t aligned_h = 2352,
                                   uint32_t visible_w = 1080,
                                   uint32_t visible_h = 2340);

    // Register a screen bin
    void AddBin(const ScreenBin& bin);

    // Returns all registered bins
    const std::vector<ScreenBin>& Bins() const { return bins_; }

    // Blit a tile buffer (ABGR8888, w*h*4 bytes) for the given bin into the aligned surface
    // tile_data must be exactly bin.w * bin.h * 4 bytes
    bool BlitTile(uint32_t bin_index, const std::vector<uint8_t>& tile_data);

    // Returns the assembled aligned linear surface (1088*2352*4 bytes, ABGR8888)
    const std::vector<uint8_t>& AlignedSurface() const { return aligned_surface_; }

    // Crop to visible (1080*2340*4) and swizzle ABGR->RGBA
    std::vector<uint8_t> CropToVisible() const;

    // Crop to visible (1080*2340*4) and swizzle ABGR->Windows BGRA
    std::vector<uint8_t> CropToVisibleBgra() const;

    // Write PNG (1080x2340 RGBA)
    bool SavePNG(const std::string& path) const;

    // Coverage audit: returns true if every pixel in visible area has been written at least once
    // Sets uncovered_count to number of pixels never written, overlap_count to overwrites
    bool AuditCoverage(uint32_t& uncovered_count, uint32_t& overlap_count) const;

    // SHA-256 of the aligned surface buffer
    std::string ComputeSHA256() const;

    // Populate all 85 hardware-verified bins from the forensic audit
    static std::vector<ScreenBin> HardwareBinTable();

private:
    uint32_t aligned_w_, aligned_h_, visible_w_, visible_h_;
    std::vector<ScreenBin> bins_;
    std::vector<uint8_t> aligned_surface_;   // aligned_w*aligned_h*4, ABGR8888
    std::vector<uint8_t> write_count_;       // aligned_w*aligned_h, hit counter per pixel (caps at 255)
};

} // namespace adreno
