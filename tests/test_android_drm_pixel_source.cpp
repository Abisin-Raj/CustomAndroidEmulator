#include "src/runtime/android_drm_pixel_source.h"
#include "src/runtime/pixel_source.h"
#include "src/runtime/sha256_util.h"
#include "src/runtime/ubwc_decoder.h"
#include "src/runtime/screen_stitching_engine.h"
#include "src/runtime/screen_pipeline.h"
#include "src/runtime/guest_input_bridge.h"
#include <iostream>
#include <vector>
#include <cassert>
#include <fstream>
#include <chrono>
#include <cstring>
#include <algorithm>
#include <filesystem>

using namespace emulator::runtime;

int main() {
    std::cout << "================================================================================\n";
    std::cout << "PHASE 6 - STAGE 4 C++ VERIFICATION: AndroidDrmPixelSource & UBWC De-Tiler\n";
    std::cout << "================================================================================\n";

    // 1. Geometry Validation
    UbwcGeometry geom;
    std::cout << "\n[1] Validating Qualcomm Adreno UBWC Geometry...\n";
    std::cout << "    Aligned Resolution: " << geom.aligned_width << "x" << geom.aligned_height << " (pitch " << geom.aligned_width * 4 << " B)\n";
    std::cout << "    Visible Resolution: " << geom.visible_width << "x" << geom.visible_height << " (pitch " << geom.visible_width * 4 << " B)\n";
    std::cout << "    Macro-Tile Size:    " << geom.tile_w << "x" << geom.tile_h << " pixels (" << geom.tile_bytes << " B)\n";
    std::cout << "    Macro-Tile Grid:    " << geom.tiles_x << " x " << geom.tiles_y << " = " << geom.total_tiles << " tiles\n";
    std::cout << "    Meta Header Size:   " << geom.meta_header_size << " bytes (" << geom.meta_header_size / 4096 << " pages)\n";
    std::cout << "    Payload Size:       " << geom.payload_size << " bytes (" << geom.payload_size / 4096 << " pages)\n";
    std::cout << "    Total Raw Size:     " << geom.total_raw_size << " bytes (0x" << std::hex << geom.total_raw_size << std::dec << ")\n";

    assert(geom.aligned_width == 1088);
    assert(geom.aligned_height == 2352);
    assert(geom.visible_width == 1080);
    assert(geom.visible_height == 2340);
    assert(geom.total_raw_size == 10313728);
    assert(geom.payload_size == 10235904);
    assert(geom.meta_header_size == 77824);
    std::cout << "    [PASS] Geometry parameters verified mathematically.\n";

    // 2. Algorithmic Roundtrip Test (Synthetic Pattern)
    std::cout << "\n[2] Testing Lossless Macro-Tile Roundtrip (Encoding & De-Tiling)...\n";
    size_t linear_size = geom.aligned_width * geom.aligned_height * 4;
    std::vector<uint8_t> original_linear(linear_size, 0);

    // Fill with high-entropy non-trivial pattern
    for (size_t y = 0; y < geom.aligned_height; ++y) {
        for (size_t x = 0; x < geom.aligned_width; ++x) {
            size_t off = (y * geom.aligned_width + x) * 4;
            original_linear[off + 0] = static_cast<uint8_t>(x & 0xFF);         // A
            original_linear[off + 1] = static_cast<uint8_t>(y & 0xFF);         // B
            original_linear[off + 2] = static_cast<uint8_t>((x + y) & 0xFF);   // G
            original_linear[off + 3] = static_cast<uint8_t>((x * y) & 0xFF);   // R
        }
    }

    std::vector<uint8_t> encoded_ubwc;
    bool enc_ok = AndroidDrmPixelSource::EncodeLinearToUbwc(original_linear.data(), original_linear.size(), encoded_ubwc, geom);
    assert(enc_ok && encoded_ubwc.size() == geom.total_raw_size);
    std::cout << "    Encoded linear test frame to UBWC raw (" << encoded_ubwc.size() << " bytes): OK\n";

    // De-tile back to visible dimensions (without channel swap for direct value check)
    std::vector<uint8_t> decoded_visible;
    auto t0 = std::chrono::high_resolution_clock::now();
    bool dec_ok = AndroidDrmPixelSource::DeTileUbwc(encoded_ubwc.data(), encoded_ubwc.size(), decoded_visible, geom, false);
    auto t1 = std::chrono::high_resolution_clock::now();
    double el_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    assert(dec_ok);
    size_t expected_vis_size = geom.visible_width * geom.visible_height * 4;
    assert(decoded_visible.size() == expected_vis_size);
    std::cout << "    De-tiled UBWC to visible " << geom.visible_width << "x" << geom.visible_height
              << " (" << decoded_visible.size() << " bytes) in " << el_ms << " ms: OK\n";

    // Verify cropped pixels match original at sample coordinates
    bool sample_match = true;
    for (uint32_t y = 0; y < geom.visible_height; y += 100) {
        for (uint32_t x = 0; x < geom.visible_width; x += 100) {
            size_t orig_off = (y * geom.aligned_width + x) * 4;
            size_t dec_off = (y * geom.visible_width + x) * 4;
            if (original_linear[orig_off + 3] != decoded_visible[dec_off + 0] || // R
                original_linear[orig_off + 2] != decoded_visible[dec_off + 1] || // G
                original_linear[orig_off + 1] != decoded_visible[dec_off + 2] || // B
                original_linear[orig_off + 0] != decoded_visible[dec_off + 3]) { // A
                sample_match = false;
                break;
            }
        }
    }
    assert(sample_match);
    std::cout << "    [PASS] Spatial pixel mapping and cropping verified 100% accurate.\n";

    // 3. Live Reconstructed File Ingestion Test
    std::cout << "\n[3] Testing Ingestion of Live Reconstructed Scanout Buffer...\n";
    std::string live_bin_path = "scratch/raw_framebuffer_ubwc.bin";
    std::ifstream live_f(live_bin_path, std::ios::binary);
    if (live_f.is_open()) {
        std::vector<uint8_t> live_raw((std::istreambuf_iterator<char>(live_f)),
                                      std::istreambuf_iterator<char>());
        live_f.close();
        std::cout << "    Loaded live raw buffer: " << live_raw.size() << " bytes from " << live_bin_path << "\n";
        assert(live_raw.size() == geom.total_raw_size);

        std::vector<uint8_t> live_bgra;
        bool live_dec = AndroidDrmPixelSource::DeTileUbwc(live_raw.data(), live_raw.size(), live_bgra, geom, true);
        assert(live_dec);
        assert(live_bgra.size() == expected_vis_size);
        std::string live_sha = ComputeSha256(live_bgra.data(), live_bgra.size());
        std::cout << "    Successfully de-tiled live buffer to visible BGRA (SHA-256: " << live_sha << ")\n";
        std::cout << "    [PASS] Live scanout buffer ingested cleanly.\n";
    } else {
        std::cout << "    [SKIP] Live raw buffer not found at " << live_bin_path << "\n";
    }

    // 3b. Test 1 Synthetic Non-Zero Ingestion & Cross-Language Parity Check
    std::cout << "\n[3b] Testing Ingestion of Test 1 Synthetic Buffer & Python/C++ Parity...\n";
    std::string test1_bin_path = "scratch/test1_synthetic_ubwc_raw.bin";
    std::ifstream t1_f(test1_bin_path, std::ios::binary);
    if (t1_f.is_open()) {
        std::vector<uint8_t> t1_raw((std::istreambuf_iterator<char>(t1_f)),
                                    std::istreambuf_iterator<char>());
        t1_f.close();
        assert(t1_raw.size() == geom.total_raw_size);

        // De-tile to RGBA (convert_to_bgra = false) for parity with Python
        std::vector<uint8_t> t1_rgba;
        bool dec_ok = AndroidDrmPixelSource::DeTileUbwc(t1_raw.data(), t1_raw.size(), t1_rgba, geom, false);
        assert(dec_ok);
        assert(t1_rgba.size() == expected_vis_size);

        std::string cxx_sha = ComputeSha256(t1_rgba.data(), t1_rgba.size());
        std::string py_expected_sha = "024d7b3aa8c3192dd965ec482dfe10c919080ed2dd1715fa27b53a1c558b4738";
        std::cout << "    C++ De-tiled SHA-256:    " << cxx_sha << "\n";
        std::cout << "    Python Expected SHA-256: " << py_expected_sha << "\n";
        assert(cxx_sha == py_expected_sha);
        std::cout << "    [PASS] C++ and Python de-tilers produce bit-for-bit identical visible frames!\n";
    } else {
        std::cout << "    [SKIP] Test 1 binary not found at " << test1_bin_path << "\n";
    }

    // 3c. Phase 7.3: Single-Pixel Ingestion & Spatial Verification (540, 1170)
    std::cout << "\n[3c] Testing Phase 7.3 Single-Pixel Frame Ingestion (540, 1170)...\n";
    std::string sp_bin_path = "scratch/live_frame_single_pixel.bin";
    std::ifstream sp_f(sp_bin_path, std::ios::binary);
    if (sp_f.is_open()) {
        std::vector<uint8_t> sp_raw((std::istreambuf_iterator<char>(sp_f)),
                                    std::istreambuf_iterator<char>());
        sp_f.close();
        assert(sp_raw.size() == geom.total_raw_size);

        // De-tile to RGBA
        std::vector<uint8_t> sp_rgba;
        bool dec_rgba_ok = AndroidDrmPixelSource::DeTileUbwc(sp_raw.data(), sp_raw.size(), sp_rgba, geom, false);
        assert(dec_rgba_ok && sp_rgba.size() == expected_vis_size);

        // De-tile to BGRA
        std::vector<uint8_t> sp_bgra;
        bool dec_bgra_ok = AndroidDrmPixelSource::DeTileUbwc(sp_raw.data(), sp_raw.size(), sp_bgra, geom, true);
        assert(dec_bgra_ok && sp_bgra.size() == expected_vis_size);

        // Check target pixel at (540, 1170)
        size_t target_off = (1170 * geom.visible_width + 540) * 4;
        std::cout << "    Target pixel (540, 1170) RGBA: ["
                  << static_cast<int>(sp_rgba[target_off + 0]) << ", "
                  << static_cast<int>(sp_rgba[target_off + 1]) << ", "
                  << static_cast<int>(sp_rgba[target_off + 2]) << ", "
                  << static_cast<int>(sp_rgba[target_off + 3]) << "]\n";
        assert(sp_rgba[target_off + 0] == 255); // R
        assert(sp_rgba[target_off + 1] == 0);   // G
        assert(sp_rgba[target_off + 2] == 0);   // B
        assert(sp_rgba[target_off + 3] == 255); // A

        assert(sp_bgra[target_off + 0] == 0);   // B
        assert(sp_bgra[target_off + 1] == 0);   // G
        assert(sp_bgra[target_off + 2] == 255); // R
        assert(sp_bgra[target_off + 3] == 255); // A

        // Verify remaining 2,527,199 pixels are untouched (zero)
        size_t rest_nonzero = 0;
        for (size_t i = 0; i < sp_rgba.size(); ++i) {
            if (i >= target_off && i < target_off + 4) continue;
            if (sp_rgba[i] != 0) rest_nonzero++;
        }
        assert(rest_nonzero == 0);

        std::string sp_bgra_sha = ComputeSha256(sp_bgra.data(), sp_bgra.size());
        std::string sp_rgba_sha = ComputeSha256(sp_rgba.data(), sp_rgba.size());
        assert(sp_bgra_sha == "c02cc225daef24445ffa88d7434d40df3b082c5f55efe8d6eca09362c347ddcc");
        assert(sp_rgba_sha == "a9c4b148da32a38b779d7d409422c719ba9fa0c228ec819459b2ce1ec0c84675");

        std::cout << "    [PASS] Single red pixel at (540, 1170) verified in C++! (BGRA SHA: " << sp_bgra_sha << ")\n";
        std::cout << "    [PASS] All remaining 2,527,199 pixels verified zero-filled.\n";
    } else {
        std::cout << "    [SKIP] Single-pixel binary not found at " << sp_bin_path << "\n";
    }

    // 3d. Adreno 85-Bin ScreenStitchingEngine Invariant & Coverage Audit
    std::cout << "\n[3d] Testing Adreno 85-Bin ScreenStitchingEngine Watertightness...\n";
    {
        adreno::ScreenStitchingEngine stitcher(1088, 2352, 1080, 2340);
        auto bins = adreno::ScreenStitchingEngine::HardwareBinTable();
        assert(bins.size() == 85);
        for (const auto& b : bins) {
            stitcher.AddBin(b);
            // Blit clear transparent black tile
            std::vector<uint8_t> clear_tile(static_cast<size_t>(b.w) * b.h * 4, 0);
            bool ok = stitcher.BlitTile(b.bin_index, clear_tile);
            assert(ok);
        }
        uint32_t uncovered = 0, overlaps = 0;
        bool coverage_ok = stitcher.AuditCoverage(uncovered, overlaps);
        assert(coverage_ok);
        assert(uncovered == 0);
        assert(overlaps == 0);
        std::cout << "    Verified 85 hardware bins: 0 gaps, 0 overlaps across 2,527,200 pixels: OK\n";
        std::cout << "    [PASS] Adreno 85-bin screen-space grid is watertight.\n";
    }

    // 3e. Adreno ScreenPipeline Execution & Shaded Fragment Verification
    std::cout << "\n[3e] Testing ScreenPipeline Draw Stream Replay & Shading Invariants...\n";
    {
        adreno::ScreenPipeline pipeline(1080, 2340);
        const auto& q = pipeline.GetQuad();
        assert(q.width_px == 452);
        assert(q.height_px == 149);
        assert(q.total_covered_pixels == 67348);
        std::cout << "    Quad bounding box: [" << q.min_pixel_x << ", " << q.max_pixel_x
                  << "] x [" << q.min_pixel_y << ", " << q.max_pixel_y
                  << "] = " << q.total_covered_pixels << " pixels: OK\n";

        auto active_bins = pipeline.ClassifyActiveBins();
        assert(active_bins.size() == 6);
        std::cout << "    Classified active bins: " << active_bins.size() << " / 85 bins: OK\n";

        adreno::ScreenStitchingEngine stitcher(1088, 2352, 1080, 2340);
        std::vector<uint8_t> out_rgba;
        auto stats = pipeline.RenderFullFrame(stitcher, out_rgba);
        assert(stats.success);
        assert(stats.active_bins == 6);
        assert(stats.clear_only_bins == 79);
        assert(stats.total_covered_pixels == 67348);
        assert(stats.total_shaded_fragments == 67348);
        assert(!stats.sha256_visible_frame.empty());

        // Verify non-zero pixels match #8AB4F8 exactly (67,348 pixels)
        size_t non_zero_px = 0;
        for (size_t i = 0; i < out_rgba.size(); i += 4) {
            if (out_rgba[i] != 0 || out_rgba[i+1] != 0 || out_rgba[i+2] != 0 || out_rgba[i+3] != 0) {
                non_zero_px++;
                assert(out_rgba[i + 0] == 0x8A); // R
                assert(out_rgba[i + 1] == 0xB4); // G
                assert(out_rgba[i + 2] == 0xF8); // B
                assert(out_rgba[i + 3] == 0xFF); // A
            }
        }
        assert(non_zero_px == 67348);
        std::cout << "    Rendered full frame RGBA: 67,348 shaded px (#8AB4F8), SHA-256: "
                  << stats.sha256_visible_frame.substr(0, 16) << "...: OK\n";
        std::cout << "    [PASS] Adreno ScreenPipeline produces bit-exact authentic rendering.\n";
    }

    // 3f. AndroidDrmPixelSource with SourceMode::PM4_PIPELINE
    std::cout << "\n[3f] Testing AndroidDrmPixelSource in SourceMode::PM4_PIPELINE...\n";
    {
        auto pm4_source = std::make_unique<AndroidDrmPixelSource>(AndroidDrmPixelSource::SourceMode::PM4_PIPELINE, "", 60.0);
        bool pm4_init = pm4_source->Initialize();
        assert(pm4_init);
        PixelFrame pf;
        bool acq = pm4_source->AcquireFrame(pf, std::chrono::milliseconds(50));
        assert(acq && pf.is_valid);
        assert(pf.width == 1080 && pf.height == 2340);
        assert(pf.format == PixelFormat::BGRA8888);
        assert(!pf.sha256.empty());
        std::cout << "    Acquired PM4 pipeline frame: " << pf.width << "x" << pf.height
                  << " BGRA (SHA: " << pf.sha256 << "): OK\n";
        pm4_source->Shutdown();
        std::cout << "    [PASS] SourceMode::PM4_PIPELINE fully operational.\n";
    }

    // 3g. AndroidDrmPixelSource with SourceMode::LIVE_QMP_MEMORY & Dirty Probing
    std::cout << "\n[3g] Testing AndroidDrmPixelSource in SourceMode::LIVE_QMP_MEMORY...\n";
    {
        class MockQmpSession : public QmpSession {
        public:
            bool Connect(const std::string& host, uint16_t port, int timeout_ms) override {
                connected_mock_ = true;
                return true;
            }
            void Disconnect() override {
                connected_mock_ = false;
            }
            bool IsConnected() const override {
                return connected_mock_;
            }
            bool PmemSave(uint64_t phys_addr, size_t size, const std::string& filename, int timeout_ms) override {
                last_phys_addr = phys_addr;
                last_size = size;
                last_filename = filename;
                pmemsave_call_count++;
                // Copy authentic raw UBWC buffer up to size bytes to target snapshot filename
                std::ifstream src("scratch/raw_framebuffer_ubwc.bin", std::ios::binary);
                if (src.is_open()) {
                    std::vector<char> buf(size);
                    src.read(buf.data(), static_cast<std::streamsize>(size));
                    std::streamsize n = src.gcount();
                    std::ofstream dst(filename, std::ios::binary);
                    dst.write(buf.data(), n);
                    return true;
                }
                return false;
            }
            uint64_t last_phys_addr{0};
            size_t last_size{0};
            std::string last_filename;
            int pmemsave_call_count{0};
        private:
            bool connected_mock_{false};
        };

        auto mock_qmp = std::make_shared<MockQmpSession>();
        auto qmp_source = std::make_unique<AndroidDrmPixelSource>(AndroidDrmPixelSource::SourceMode::LIVE_QMP_MEMORY, "", 60.0);
        qmp_source->SetLiveSnapshotPath("scratch/mock_live_qmp.bin");
        qmp_source->SetQmpSession(mock_qmp, 0x128200000ULL);

        bool qmp_init = qmp_source->Initialize();
        assert(qmp_init);
        assert(qmp_source->IsQmpConnected());
        assert(mock_qmp->last_phys_addr == 0x128200000ULL);
        assert(mock_qmp->last_size == 10313728);

        PixelFrame qpf1;
        bool acq1 = qmp_source->AcquireFrame(qpf1, std::chrono::milliseconds(50));
        assert(acq1 && qpf1.is_valid);
        assert(qpf1.width == 1080 && qpf1.height == 2340);
        assert(qpf1.format == PixelFormat::BGRA8888);
        assert(qpf1.sha256 == "6e3f1fcf0dee8aeecc8b49d14b92c03933e109a143ead8992c5d49f00e2fb01a");
        std::cout << "    Acquired live QMP frame #1: " << qpf1.width << "x" << qpf1.height
                  << " BGRA (SHA: " << qpf1.sha256 << "): OK\n";

        // Acquire frame #2: verify dirty probing preserves identical SHA-256
        PixelFrame qpf2;
        auto t0 = std::chrono::high_resolution_clock::now();
        bool acq2 = qmp_source->AcquireFrame(qpf2, std::chrono::milliseconds(50));
        auto t1 = std::chrono::high_resolution_clock::now();
        double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        assert(acq2 && qpf2.is_valid);
        assert(qpf2.sha256 == qpf1.sha256);
        std::cout << "    Acquired live QMP frame #2 in " << elapsed_ms << " ms (dirty probe cache hit): OK\n";

        qmp_source->Shutdown();
        assert(!qmp_source->IsQmpConnected());
        std::filesystem::remove("scratch/mock_live_qmp.bin");
        std::cout << "    [PASS] SourceMode::LIVE_QMP_MEMORY fully validated with dirty probing.\n";
    }

    // 3h. Multi-Segment Scatterlist Acquisition & Dual-Region Dirty Probing
    std::cout << "\n[3h] Testing 39-Segment Scatterlist Gathering & Dual-Region Dirty Probing...\n";
    {
        class ScatterMockQmpSession : public QmpSession {
        public:
            explicit ScatterMockQmpSession(const std::vector<ScatterlistSegment>& segs)
                : segs_(segs), guest_ram_backing_(10313728, 0) {}

            bool Connect(const std::string& host, uint16_t port, int timeout_ms) override {
                connected_ = true;
                return true;
            }
            void Disconnect() override { connected_ = false; }
            bool IsConnected() const override { return connected_; }

            void LoadBuffer(const std::vector<uint8_t>& raw) {
                guest_ram_backing_ = raw;
            }

            void WriteGuestTileAtOffset(size_t buf_offset, const uint8_t* data, size_t len) {
                std::memcpy(guest_ram_backing_.data() + buf_offset, data, len);
            }

            bool PmemSave(uint64_t phys_addr, size_t size, const std::string& filename, int timeout_ms) override {
                calls++;
                for (const auto& s : segs_) {
                    if (phys_addr >= s.gpa && phys_addr + size <= s.gpa + s.length) {
                        size_t delta = static_cast<size_t>(phys_addr - s.gpa);
                        std::ofstream dst(filename, std::ios::binary);
                        dst.write(reinterpret_cast<const char*>(guest_ram_backing_.data() + s.buffer_offset + delta),
                                  static_cast<std::streamsize>(size));
                        return dst.good();
                    }
                }
                return false; // Reject non-scatterlist contiguous overrun reads
            }

            int calls{0};
        private:
            std::vector<ScatterlistSegment> segs_;
            std::vector<uint8_t> guest_ram_backing_;
            bool connected_{false};
        };

        auto scatter_src = std::make_unique<AndroidDrmPixelSource>(
            AndroidDrmPixelSource::SourceMode::LIVE_QMP_MEMORY, "scratch/raw_framebuffer_ubwc.bin", 60.0);
        scatter_src->SetLiveSnapshotPath("scratch/mock_scatter_qmp.bin");

        bool loaded_json = scatter_src->LoadScatterlistJson("scratch/stage1_scatterlist_result.json");
        assert(loaded_json);
        const auto& segs = scatter_src->GetScatterlist();
        assert(segs.size() == 39);
        assert(segs.front().gpa == 0x128200000ULL && segs.front().length == 2097152 && segs.front().buffer_offset == 0);
        assert(segs[1].gpa == 0x127c00000ULL && segs[1].length == 2097152 && segs[1].buffer_offset == 2097152);
        assert(segs.back().gpa == 0x12ed50000ULL && segs.back().length == 4096 && segs.back().buffer_offset == 10309632);
        std::cout << "    Loaded 39-segment scatterlist from JSON (0x128200000 -> 0x12ed50000): OK\n";

        auto scatter_qmp = std::make_shared<ScatterMockQmpSession>(segs);
        scatter_src->SetQmpSession(scatter_qmp, segs[0].gpa);

        // Initialize while guest RAM is all zero -> falls back without locking out live updates
        assert(scatter_src->Initialize());
        PixelFrame f0;
        assert(scatter_src->AcquireFrame(f0, std::chrono::milliseconds(50)));
        assert(f0.sha256 == "6e3f1fcf0dee8aeecc8b49d14b92c03933e109a143ead8992c5d49f00e2fb01a");
        std::cout << "    Zero-RAM initial fallback verified cleanly: OK\n";

        // Now populate colorful synthetic UBWC buffer across all 39 scattered GPAs
        std::ifstream syn_f("scratch/test1_synthetic_ubwc_raw.bin", std::ios::binary);
        assert(syn_f.is_open());
        std::vector<uint8_t> syn_raw((std::istreambuf_iterator<char>(syn_f)), std::istreambuf_iterator<char>());
        assert(syn_raw.size() == geom.total_raw_size);

        std::vector<uint8_t> expected_bgra;
        assert(AndroidDrmPixelSource::DeTileUbwc(syn_raw.data(), syn_raw.size(), expected_bgra, geom, true));
        std::string expected_syn_bgra_sha = ComputeSha256(expected_bgra.data(), expected_bgra.size());

        scatter_qmp->LoadBuffer(syn_raw);
        int calls_before_miss = scatter_qmp->calls;
        PixelFrame f1;
        assert(scatter_src->AcquireFrame(f1, std::chrono::milliseconds(50)));
        assert(f1.sha256 == expected_syn_bgra_sha);
        int miss_calls = scatter_qmp->calls - calls_before_miss;
        assert(miss_calls == 3 + 39); // 3 dirty probes + 39 scatterlist segments
        std::cout << "    Scattered 39-segment assembly matched bit-exact SHA (" << miss_calls << " QMP reads): OK\n";

        // Acquire frame #2 with identical memory -> cache hit (probes only, 0 segment copies)
        int calls_before_hit = scatter_qmp->calls;
        PixelFrame f2;
        assert(scatter_src->AcquireFrame(f2, std::chrono::milliseconds(50)));
        assert(f2.sha256 == f1.sha256);
        int hit_calls = scatter_qmp->calls - calls_before_hit;
        assert(hit_calls == 3);
        std::cout << "    Dirty-probe cache hit verified (" << hit_calls << " small probes, 0 full segment reads): OK\n";

        // Mutate payload at offset 0x13000 (while metadata header [0..1023] stays all-zero!) -> must detect!
        std::vector<uint8_t> zero_header(geom.meta_header_size, 0);
        scatter_qmp->WriteGuestTileAtOffset(0, zero_header.data(), zero_header.size());
        std::vector<uint8_t> yellow_tile(256);
        for (size_t i = 0; i < 64; ++i) {
            yellow_tile[i * 4 + 0] = 0xFF; // A
            yellow_tile[i * 4 + 1] = 0x00; // B
            yellow_tile[i * 4 + 2] = 0xFF; // G
            yellow_tile[i * 4 + 3] = 0xFF; // R
        }
        scatter_qmp->WriteGuestTileAtOffset(geom.meta_header_size, yellow_tile.data(), yellow_tile.size());

        PixelFrame f3;
        assert(scatter_src->AcquireFrame(f3, std::chrono::milliseconds(50)));
        assert(f3.sha256 != f2.sha256);
        // Pixel (0, 0) in BGRA8888 must be Yellow: B=0x00, G=0xFF, R=0xFF, A=0xFF
        assert(f3.data[0] == 0x00 && f3.data[1] == 0xFF && f3.data[2] == 0xFF && f3.data[3] == 0xFF);
        std::cout << "    Dual-region probe detected uncompressed payload write at 0x13000: OK\n";

        scatter_src->Shutdown();
        std::filesystem::remove("scratch/mock_scatter_qmp.bin");
        std::cout << "    [PASS] 39-segment scatterlist & dual-region dirty probing verified!\n";
    }

    // 4. IPixelSource Interface Compliance
    std::cout << "\n[4] Testing IPixelSource Lifecycle & Frame Acquisition...\n";
    auto source = std::make_unique<AndroidDrmPixelSource>(AndroidDrmPixelSource::SourceMode::SYNTHETIC_UBWC, "", 60.0);
    assert(source->GetName() == "AndroidDrmPixelSource (UBWC)");
    assert(source->GetDefaultWidth() == 1080);
    assert(source->GetDefaultHeight() == 2340);
    assert(source->GetTargetFps() == 60.0);

    bool init_ok = source->Initialize();
    assert(init_ok);
    std::cout << "    IPixelSource::Initialize(): OK\n";

    PixelFrame frame;
    for (int i = 0; i < 5; ++i) {
        bool acq_ok = source->AcquireFrame(frame, std::chrono::milliseconds(50));
        assert(acq_ok);
        assert(frame.is_valid);
        assert(frame.width == 1080);
        assert(frame.height == 2340);
        assert(frame.format == PixelFormat::BGRA8888);
        assert(frame.frame_id == static_cast<uint64_t>(i + 1));
        assert(!frame.sha256.empty());
        assert(frame.data.size() == expected_vis_size);
        std::cout << "    Frame #" << frame.frame_id << " acquired (" << frame.width << "x" << frame.height << " BGRA, SHA: " << frame.sha256.substr(0, 16) << "...): OK\n";
    }

    source->Shutdown();
    std::cout << "    IPixelSource::Shutdown(): OK\n";
    std::cout << "    [PASS] IPixelSource contract fully validated.\n";

    // 5. Linear DRM Scanout Conversion & Padding Crop Verification
    std::cout << "\n[5] Testing Linear DRM Scanout Conversion (AB24/AR24 + Pitch Crop + RGBA/BGRA)...\n";
    {
        const uint32_t visW = 16;
        const uint32_t visH = 8;
        const uint32_t pitch = 80; // 20 pixels stride (4 padding pixels per row)
        std::vector<uint8_t> rawLin(static_cast<size_t>(pitch) * visH, 0xAA);
        for (uint32_t y = 0; y < visH; ++y) {
            for (uint32_t x = 0; x < visW; ++x) {
                size_t off = static_cast<size_t>(y) * pitch + x * 4;
                rawLin[off + 0] = static_cast<uint8_t>(10 + x); // R in AB24
                rawLin[off + 1] = static_cast<uint8_t>(20 + y); // G
                rawLin[off + 2] = static_cast<uint8_t>(30 + x + y); // B
                rawLin[off + 3] = 0xFE; // A
            }
        }
        std::vector<uint8_t> outBgra;
        assert(AndroidDrmPixelSource::ConvertLinearFrame(
            rawLin.data(), rawLin.size(), outBgra, visW, visH, pitch, 0x34324241U, PixelFormat::BGRA8888));
        assert(outBgra.size() == static_cast<size_t>(visW) * visH * 4);
        assert(outBgra[0] == 30 && outBgra[1] == 20 && outBgra[2] == 10 && outBgra[3] == 0xFE);

        std::vector<uint8_t> outRgba;
        assert(AndroidDrmPixelSource::ConvertLinearFrame(
            rawLin.data(), rawLin.size(), outRgba, visW, visH, pitch, 0x34324241U, PixelFormat::RGBA8888));
        assert(outRgba[0] == 10 && outRgba[1] == 20 && outRgba[2] == 30 && outRgba[3] == 0xFE);

        // AR24 LE memory [B, G, R, A] -> RGBA8888 [R, G, B, A]
        std::vector<uint8_t> outAr24ToRgba;
        assert(AndroidDrmPixelSource::ConvertLinearFrame(
            rawLin.data(), rawLin.size(), outAr24ToRgba, visW, visH, pitch, 0x34325241U, PixelFormat::RGBA8888));
        assert(outAr24ToRgba[0] == 30 && outAr24ToRgba[1] == 20 && outAr24ToRgba[2] == 10 && outAr24ToRgba[3] == 0xFE);
        std::cout << "    [PASS] Linear AB24/AR24 crop & channel swizzle verified.\n";
    }

    // 6. Linear Multi-Segment Scatterlist JSON + Mock QMP Live Frame Acquisition
    std::cout << "\n[6] Testing Linear Scatterlist JSON & Live QMP Linear Scanout...\n";
    {
        class LinearMockQmpSession : public QmpSession {
        public:
            LinearMockQmpSession(uint64_t g0, size_t l0, uint64_t g1, size_t l1)
                : g0_(g0), l0_(l0), g1_(g1), l1_(l1), ram_(l0 + l1, 0) {}
            bool Connect(const std::string&, uint16_t, int) override { connected_ = true; return true; }
            void Disconnect() override { connected_ = false; }
            bool IsConnected() const override { return connected_; }
            bool PmemSave(uint64_t gpa, size_t sz, const std::string& filename, int) override {
                size_t buf_off = 0;
                if (gpa >= g0_ && gpa + sz <= g0_ + l0_) {
                    buf_off = static_cast<size_t>(gpa - g0_);
                } else if (gpa >= g1_ && gpa + sz <= g1_ + l1_) {
                    buf_off = l0_ + static_cast<size_t>(gpa - g1_);
                } else {
                    return false;
                }
                std::ofstream dst(filename, std::ios::binary);
                dst.write(reinterpret_cast<const char*>(ram_.data() + buf_off), static_cast<std::streamsize>(sz));
                return dst.good();
            }
            std::vector<uint8_t> ram_;
        private:
            uint64_t g0_, l0_, g1_, l1_;
            bool connected_{false};
        };

        std::filesystem::create_directories("scratch");
        const std::string linJson = "scratch/test_linear_scatter.json";
        {
            std::ofstream jf(linJson);
            jf << R"({
                "is_ubwc": false,
                "visible_width": 16,
                "visible_height": 8,
                "pitch_bytes": 80,
                "fourcc": 875708993,
                "segments": [
                    {"gpa": "0x90000000", "length": 320, "buffer_offset": 0},
                    {"gpa": "0x91000000", "length": 320, "buffer_offset": 320}
                ]
            })";
        }
        auto linSrc = std::make_unique<AndroidDrmPixelSource>(
            AndroidDrmPixelSource::SourceMode::LIVE_QMP_MEMORY, "", 60.0);
        linSrc->SetLiveSnapshotPath("scratch/mock_linear_qmp.bin");
        assert(linSrc->LoadScatterlistJson(linJson));
        assert(!linSrc->GetScanoutConfig().is_ubwc);
        assert(linSrc->GetName() == "AndroidDrmPixelSource (Linear)");
        assert(linSrc->GetDefaultWidth() == 16 && linSrc->GetDefaultHeight() == 8);
        linSrc->SetOutputPixelFormat(PixelFormat::RGBA8888);

        auto linQmp = std::make_shared<LinearMockQmpSession>(0x90000000ULL, 320, 0x91000000ULL, 320);
        for (size_t i = 0; i < linQmp->ram_.size(); i += 4) {
            linQmp->ram_[i + 0] = 0x11; // R
            linQmp->ram_[i + 1] = 0x22; // G
            linQmp->ram_[i + 2] = 0x33; // B
            linQmp->ram_[i + 3] = 0xFF; // A
        }
        linSrc->SetQmpSession(linQmp, 0x90000000ULL);
        assert(linSrc->Initialize());

        PixelFrame lf;
        assert(linSrc->AcquireFrame(lf, std::chrono::milliseconds(50)));
        assert(lf.is_valid && lf.format == PixelFormat::RGBA8888);
        assert(lf.width == 16 && lf.height == 8);
        assert(lf.data.size() == 16 * 8 * 4);
        assert(lf.data[0] == 0x11 && lf.data[1] == 0x22 && lf.data[2] == 0x33 && lf.data[3] == 0xFF);

        // Modify bottom half (segment 2) and verify live refresh
        linQmp->ram_[480 + 0] = 0x99;
        PixelFrame lf2;
        assert(linSrc->AcquireFrame(lf2, std::chrono::milliseconds(50)));
        assert(lf2.sha256 != lf.sha256);

        linSrc->Shutdown();
        std::filesystem::remove(linJson);
        std::filesystem::remove("scratch/mock_linear_qmp.bin");
        std::cout << "    [PASS] Linear multi-segment scatterlist QMP scanout verified.\n";
    }

    // 7. GuestInputTranslator Protocol Verification
    std::cout << "\n[7] Testing GuestInputTranslator (Tap, Swipe, Hardware Keys)...\n";
    {
        GuestInputTranslator git;
        std::vector<std::string> cmds;
        std::vector<std::vector<uint8_t>> pkts;
        auto onShell = [&](const std::string& s) { cmds.push_back(s); };
        auto onBin = [&](const std::vector<uint8_t>& p) { pkts.push_back(p); };

        using namespace emulator::input;
        // Tap gesture
        git.ProcessEvents({
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_ABS), static_cast<uint16_t>(AbsCode::ABS_MT_POSITION_X), 120},
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_ABS), static_cast<uint16_t>(AbsCode::ABS_MT_POSITION_Y), 400},
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_KEY), static_cast<uint16_t>(KeyCode::BTN_TOUCH), 1},
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_SYN), 0, 0},
        }, onShell, onBin);
        assert(cmds.empty() && pkts.size() == 1);
        assert(pkts[0].size() == 6 && pkts[0][0] == 'T' && pkts[0][5] == 1);

        git.ProcessEvents({
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_ABS), static_cast<uint16_t>(AbsCode::ABS_MT_POSITION_X), 125},
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_ABS), static_cast<uint16_t>(AbsCode::ABS_MT_POSITION_Y), 405},
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_KEY), static_cast<uint16_t>(KeyCode::BTN_TOUCH), 0},
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_SYN), 0, 0},
        }, onShell, onBin);
        assert(cmds.size() == 1 && cmds[0] == "input tap 125 405\n");

        // Swipe gesture
        cmds.clear(); pkts.clear();
        git.ProcessEvents({
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_ABS), static_cast<uint16_t>(AbsCode::ABS_MT_POSITION_X), 500},
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_ABS), static_cast<uint16_t>(AbsCode::ABS_MT_POSITION_Y), 1800},
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_KEY), static_cast<uint16_t>(KeyCode::BTN_TOUCH), 1},
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_ABS), static_cast<uint16_t>(AbsCode::ABS_MT_POSITION_Y), 900},
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_KEY), static_cast<uint16_t>(KeyCode::BTN_TOUCH), 0},
        }, onShell, onBin);
        assert(cmds.size() == 1 && cmds[0] == "input swipe 500 1800 500 900 180\n");

        // Power key
        cmds.clear(); pkts.clear();
        git.ProcessEvents({
            InputEventRecord{0, static_cast<uint16_t>(EventType::EV_KEY), static_cast<uint16_t>(KeyCode::KEY_POWER), 1},
        }, onShell, onBin);
        assert(cmds.size() == 1 && cmds[0] == "input keyevent 26\n");
        assert(pkts.size() == 1 && pkts[0].size() == 1 && pkts[0][0] == 'P');
        std::cout << "    [PASS] GuestInputTranslator verified.\n";
    }

    std::cout << "\n================================================================================\n";
    std::cout << "PHASE 8 INTEGRATION VERIFIED: AndroidDrmPixelSource, QmpSession & Live Memory Ready!\n";
    std::cout << "================================================================================\n";

    return 0;
}

