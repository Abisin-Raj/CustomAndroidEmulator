#include "android_drm_pixel_source.h"
#include "sha256_util.h"
#include <fstream>
#include <iostream>
#include <cstring>
#include <thread>
#include <algorithm>
#include <cmath>
#include <filesystem>

namespace emulator::runtime {

namespace {

static uint32_t UpdateCrc32(const uint8_t* data, size_t len, uint32_t crc) {
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int j = 0; j < 8; ++j) {
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320U : 0U);
        }
    }
    return crc;
}

static bool IsBufferAllZero(const std::vector<uint8_t>& buf) {
    return std::all_of(buf.begin(), buf.end(), [](uint8_t b) { return b == 0; });
}

static bool ExtractJsonUInt64(const std::string& obj, const std::string& key, uint64_t& out) {
    std::string pattern = "\"" + key + "\"";
    size_t kpos = obj.find(pattern);
    if (kpos == std::string::npos) return false;
    size_t colon = obj.find(':', kpos + pattern.size());
    if (colon == std::string::npos) return false;
    size_t p = colon + 1;
    while (p < obj.size() && (obj[p] == ' ' || obj[p] == '\t' || obj[p] == '\r' || obj[p] == '\n')) {
        ++p;
    }
    if (p >= obj.size() || obj[p] < '0' || obj[p] > '9') return false;
    try {
        size_t consumed = 0;
        out = std::stoull(obj.substr(p), &consumed, 0);
        return consumed > 0;
    } catch (...) {
        return false;
    }
}

} // anonymous namespace

AndroidDrmPixelSource::AndroidDrmPixelSource(SourceMode mode,
                                             const std::string& raw_buffer_path,
                                             double target_fps)
    : mode_(mode),
      raw_buffer_path_(raw_buffer_path),
      target_fps_(target_fps) {}

AndroidDrmPixelSource::~AndroidDrmPixelSource() {
    Shutdown();
}

bool AndroidDrmPixelSource::Initialize() {
    if (initialized_.load()) {
        return true;
    }

    start_time_ = std::chrono::steady_clock::now();
    last_frame_time_ = start_time_;
    frame_counter_ = 0;

    size_t visible_size = geometry_.visible_width * geometry_.visible_height * geometry_.bytes_per_pixel;
    decoded_frame_buffer_.resize(visible_size, 0);

    if (mode_ == SourceMode::STORED_RAW_UBWC) {
        std::ifstream file(raw_buffer_path_, std::ios::binary);
        if (file.is_open()) {
            cached_raw_buffer_.assign((std::istreambuf_iterator<char>(file)),
                                      std::istreambuf_iterator<char>());
            file.close();
            std::cout << "[+] AndroidDrmPixelSource: Loaded " << cached_raw_buffer_.size()
                      << " bytes from " << raw_buffer_path_ << "\n";

            if (cached_raw_buffer_.size() == geometry_.total_raw_size) {
                DeTileUbwc(cached_raw_buffer_.data(), cached_raw_buffer_.size(),
                           decoded_frame_buffer_, geometry_, true);
                last_sha256_ = ComputeSha256(decoded_frame_buffer_.data(), decoded_frame_buffer_.size());
                std::cout << "[+] AndroidDrmPixelSource: De-tiled scanout buffer to "
                          << geometry_.visible_width << "x" << geometry_.visible_height
                          << " (SHA-256: " << last_sha256_ << ")\n";
            } else if (cached_raw_buffer_.size() == visible_size) {
                decoded_frame_buffer_ = cached_raw_buffer_;
                last_sha256_ = ComputeSha256(decoded_frame_buffer_.data(), decoded_frame_buffer_.size());
                std::cout << "[+] AndroidDrmPixelSource: Ingested pre-rendered visible buffer "
                          << geometry_.visible_width << "x" << geometry_.visible_height
                          << " (SHA-256: " << last_sha256_ << ")\n";
            } else {
                std::cerr << "[-] AndroidDrmPixelSource: File size mismatch: "
                          << cached_raw_buffer_.size() << " != expected " << geometry_.total_raw_size
                          << " (falling back to synthetic mode)\n";
                mode_ = SourceMode::SYNTHETIC_UBWC;
            }
        } else {
            std::cout << "[!] AndroidDrmPixelSource: Cannot open " << raw_buffer_path_
                      << " (switching to SYNTHETIC_UBWC generator mode)\n";
            mode_ = SourceMode::SYNTHETIC_UBWC;
        }
    } else if (mode_ == SourceMode::PM4_PIPELINE) {
        adreno::ScreenPipeline pipeline(geometry_.visible_width, geometry_.visible_height);
        adreno::ScreenStitchingEngine stitching(geometry_.aligned_width, geometry_.aligned_height,
                                                geometry_.visible_width, geometry_.visible_height);

        // If a custom VBO path was provided and exists (and is a vbo file, not a full raw framebuffer), load it
        if (!raw_buffer_path_.empty() && raw_buffer_path_.find("vbo") != std::string::npos) {
            std::ifstream test_vbo(raw_buffer_path_, std::ios::binary);
            if (test_vbo.is_open()) {
                test_vbo.close();
                pipeline.LoadVbo(raw_buffer_path_);
            }
        }

        auto stats = pipeline.RenderFullFrameBgra(stitching, decoded_frame_buffer_);
        last_sha256_ = stats.sha256_visible_frame;
        std::cout << "[+] AndroidDrmPixelSource: Rendered PM4 85-bin frame ("
                  << stats.active_bins << " active bins, "
                  << stats.clear_only_bins << " clear bins, "
                  << stats.total_shaded_fragments << " shaded px, BGRA SHA: "
                  << last_sha256_ << ")\n";
    } else if (mode_ == SourceMode::LIVE_QMP_MEMORY) {
        if (!qmp_session_) {
            qmp_session_ = std::make_shared<QmpSession>();
        }
        if (!qmp_session_->IsConnected()) {
            for (int r = 0; r < 5; ++r) {
                if (qmp_session_->Connect(qmp_host_, qmp_port_, 500)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
        }

        if (qmp_session_->IsConnected()) {
            std::cout << "[+] AndroidDrmPixelSource: Connected to QEMU QMP at "
                      << qmp_host_ << ":" << qmp_port_ << ", target GPA: 0x"
                      << std::hex << target_gpa_ << std::dec;
            if (!scatterlist_.empty()) {
                std::cout << " (Scatterlist: " << scatterlist_.size() << " segments)";
            }
            std::cout << "\n";
            FetchAndDecodeLiveQmpFrame();
        } else {
            std::cout << "[!] AndroidDrmPixelSource: QMP not reachable at "
                      << qmp_host_ << ":" << qmp_port_ << " (falling back to stored/synthetic mode)\n";
            if (!raw_buffer_path_.empty()) {
                std::ifstream f(raw_buffer_path_, std::ios::binary);
                if (f.is_open()) {
                    cached_raw_buffer_.assign((std::istreambuf_iterator<char>(f)),
                                              std::istreambuf_iterator<char>());
                    if (cached_raw_buffer_.size() == geometry_.total_raw_size) {
                        DeTileUbwc(cached_raw_buffer_.data(), cached_raw_buffer_.size(),
                                   decoded_frame_buffer_, geometry_, true);
                        last_sha256_ = ComputeSha256(decoded_frame_buffer_.data(), decoded_frame_buffer_.size());
                    }
                }
            }
        }
    }

    initialized_.store(true);
    return true;
}

void AndroidDrmPixelSource::Shutdown() {
    initialized_.store(false);
    has_live_crc_ = false;
    fallback_loaded_ = false;
    if (qmp_session_ && qmp_session_->IsConnected()) {
        qmp_session_->Disconnect();
    }
    std::error_code ec;
    std::filesystem::remove(live_snapshot_path_ + ".probe_meta", ec);
    std::filesystem::remove(live_snapshot_path_ + ".probe_payload", ec);
    std::filesystem::remove(live_snapshot_path_ + ".probe_seg1", ec);
    std::filesystem::remove(live_snapshot_path_ + ".seg", ec);
}

void AndroidDrmPixelSource::SetRawBufferPath(const std::string& path) {
    raw_buffer_path_ = path;
    if (initialized_.load() && (mode_ == SourceMode::STORED_RAW_UBWC || mode_ == SourceMode::PM4_PIPELINE)) {
        initialized_.store(false);
        Initialize();
    }
}

void AndroidDrmPixelSource::SetQmpEndpoint(const std::string& host, uint16_t port, uint64_t target_gpa) {
    qmp_host_ = host;
    qmp_port_ = port;
    if (target_gpa_ != target_gpa) {
        target_gpa_ = target_gpa;
        has_live_crc_ = false;
    }
}

void AndroidDrmPixelSource::SetQmpSession(std::shared_ptr<QmpSession> session, uint64_t target_gpa) {
    qmp_session_ = session;
    target_gpa_ = target_gpa;
    has_live_crc_ = false;
    if (session) {
        qmp_host_ = session->GetHost();
        qmp_port_ = session->GetPort();
    }
}

void AndroidDrmPixelSource::SetScatterlist(const std::vector<ScatterlistSegment>& segments) {
    scatterlist_ = segments;
    std::sort(scatterlist_.begin(), scatterlist_.end(),
              [](const ScatterlistSegment& a, const ScatterlistSegment& b) {
                  return a.buffer_offset < b.buffer_offset;
              });
    if (!scatterlist_.empty()) {
        target_gpa_ = scatterlist_[0].gpa;
    }
    has_live_crc_ = false;
}

bool AndroidDrmPixelSource::LoadScatterlistJson(const std::string& json_path) {
    std::ifstream file(json_path);
    if (!file.is_open()) {
        std::cerr << "[-] AndroidDrmPixelSource: Cannot open scatterlist JSON: " << json_path << "\n";
        return false;
    }
    std::string content((std::istreambuf_iterator<char>(file)),
                        std::istreambuf_iterator<char>());
    file.close();

    size_t segs_key = content.find("\"segments\"");
    if (segs_key == std::string::npos) return false;
    size_t arr_start = content.find('[', segs_key);
    size_t arr_end = content.find(']', arr_start);
    if (arr_start == std::string::npos || arr_end == std::string::npos) return false;

    std::vector<ScatterlistSegment> parsed;
    size_t pos = arr_start + 1;
    size_t running_offset = 0;

    while (pos < arr_end) {
        size_t obj_start = content.find('{', pos);
        if (obj_start == std::string::npos || obj_start >= arr_end) break;
        size_t obj_end = content.find('}', obj_start);
        if (obj_end == std::string::npos || obj_end > arr_end) return false;

        std::string obj = content.substr(obj_start, obj_end - obj_start + 1);
        uint64_t gpa = 0, len = 0, offset_val = 0;
        if (!ExtractJsonUInt64(obj, "gpa", gpa) || !ExtractJsonUInt64(obj, "len", len) || len == 0) {
            return false;
        }
        if (!ExtractJsonUInt64(obj, "offset_in_buf", offset_val)) {
            offset_val = running_offset;
        }

        ScatterlistSegment seg;
        seg.gpa = gpa;
        seg.length = static_cast<size_t>(len);
        seg.buffer_offset = static_cast<size_t>(offset_val);
        parsed.push_back(seg);
        running_offset = seg.buffer_offset + seg.length;
        pos = obj_end + 1;
    }

    if (parsed.empty()) return false;

    std::sort(parsed.begin(), parsed.end(),
              [](const ScatterlistSegment& a, const ScatterlistSegment& b) {
                  return a.buffer_offset < b.buffer_offset;
              });

    size_t expected_off = 0;
    for (const auto& s : parsed) {
        if (s.buffer_offset != expected_off) {
            std::cerr << "[-] AndroidDrmPixelSource: Non-contiguous scatterlist offset "
                      << s.buffer_offset << " != expected " << expected_off << "\n";
            return false;
        }
        expected_off += s.length;
    }
    if (expected_off != geometry_.total_raw_size) {
        std::cerr << "[-] AndroidDrmPixelSource: Scatterlist total bytes " << expected_off
                  << " != expected " << geometry_.total_raw_size << "\n";
        return false;
    }

    SetScatterlist(parsed);
    std::cout << "[+] AndroidDrmPixelSource: Loaded " << scatterlist_.size()
              << "-segment scatterlist (" << expected_off << " bytes) from " << json_path << "\n";
    return true;
}

bool AndroidDrmPixelSource::IsQmpConnected() const {
    return qmp_session_ && qmp_session_->IsConnected();
}

bool AndroidDrmPixelSource::ReadGuestBytes(uint64_t gpa, size_t size, const std::string& scratch_path,
                                           std::vector<uint8_t>& out_bytes, int timeout_ms) const {
    if (!qmp_session_ || !qmp_session_->IsConnected() || size == 0) {
        return false;
    }
    if (!qmp_session_->PmemSave(gpa, size, scratch_path, timeout_ms)) {
        return false;
    }
    std::ifstream f(scratch_path, std::ios::binary);
    if (!f.is_open()) {
        return false;
    }
    out_bytes.resize(size);
    f.read(reinterpret_cast<char*>(out_bytes.data()), static_cast<std::streamsize>(size));
    std::streamsize got = f.gcount();
    f.close();
    if (got != static_cast<std::streamsize>(size)) {
        out_bytes.clear();
        return false;
    }
    return true;
}

uint64_t AndroidDrmPixelSource::ResolveOffsetToGpa(size_t buffer_offset) const {
    if (scatterlist_.empty()) {
        return target_gpa_ + buffer_offset;
    }
    for (const auto& seg : scatterlist_) {
        if (buffer_offset >= seg.buffer_offset && buffer_offset < seg.buffer_offset + seg.length) {
            return seg.gpa + (buffer_offset - seg.buffer_offset);
        }
    }
    return target_gpa_ + buffer_offset;
}

bool AndroidDrmPixelSource::FetchAndDecodeLiveQmpFrame() {
    if (!qmp_session_ || !qmp_session_->IsConnected()) {
        return false;
    }

    // Step 1: Multi-region dirty probing:
    //  a) Metadata header start (offset 0, 1024 B)
    //  b) Pixel macroblock payload start (offset 0x13000, 1024 B) -- catches uncompressed UBWC writes
    //  c) Second scatterlist segment start (if multi-segment)
    std::vector<uint8_t> probe_meta;
    std::vector<uint8_t> probe_payload;
    if (!ReadGuestBytes(ResolveOffsetToGpa(0), 1024, live_snapshot_path_ + ".probe_meta", probe_meta, 500)) {
        return false;
    }
    if (!ReadGuestBytes(ResolveOffsetToGpa(geometry_.meta_header_size), 1024,
                        live_snapshot_path_ + ".probe_payload", probe_payload, 500)) {
        return false;
    }

    uint32_t running_crc = UpdateCrc32(probe_meta.data(), probe_meta.size(), 0xFFFFFFFFU);
    running_crc = UpdateCrc32(probe_payload.data(), probe_payload.size(), running_crc);
    bool all_zero = IsBufferAllZero(probe_meta) && IsBufferAllZero(probe_payload);

    if (scatterlist_.size() > 1) {
        std::vector<uint8_t> probe_seg1;
        size_t seg1_probe_len = std::min<size_t>(256, scatterlist_[1].length);
        if (ReadGuestBytes(scatterlist_[1].gpa, seg1_probe_len,
                           live_snapshot_path_ + ".probe_seg1", probe_seg1, 500)) {
            running_crc = UpdateCrc32(probe_seg1.data(), probe_seg1.size(), running_crc);
            all_zero = all_zero && IsBufferAllZero(probe_seg1);
        }
    }

    uint32_t current_crc = ~running_crc;

    if (all_zero && !raw_buffer_path_.empty()) {
        if (!fallback_loaded_ || last_sha256_.empty()) {
            std::ifstream fallback_f(raw_buffer_path_, std::ios::binary);
            if (fallback_f.is_open()) {
                std::vector<uint8_t> fb_raw((std::istreambuf_iterator<char>(fallback_f)),
                                            std::istreambuf_iterator<char>());
                if (fb_raw.size() == geometry_.total_raw_size) {
                    DeTileUbwc(fb_raw.data(), fb_raw.size(), decoded_frame_buffer_, geometry_, true);
                    last_sha256_ = ComputeSha256(decoded_frame_buffer_.data(), decoded_frame_buffer_.size());
                    fallback_loaded_ = true;
                    has_live_crc_ = false;
                    std::cout << "[+] AndroidDrmPixelSource: Guest RAM at GPA 0x" << std::hex << target_gpa_ << std::dec
                              << " is all-zero (prior to GPU flush); loaded fallback frame from "
                              << raw_buffer_path_ << " (SHA-256: " << last_sha256_ << ")\n";
                }
            }
        }
        return true;
    }

    // Cache hit check: screen memory unchanged -> skip full transfer & UBWC decode
    if (has_live_crc_ && current_crc == last_header_crc_ && !last_sha256_.empty()) {
        return true;
    }

    // Step 2: Acquire full 10,313,728-byte buffer (contiguous or multi-segment scatterlist)
    if (scatterlist_.empty()) {
        if (!ReadGuestBytes(target_gpa_, geometry_.total_raw_size, live_snapshot_path_, cached_raw_buffer_, 1500)) {
            return false;
        }
    } else {
        cached_raw_buffer_.assign(geometry_.total_raw_size, 0);
        std::vector<uint8_t> seg_buf;
        const std::string seg_path = live_snapshot_path_ + ".seg";
        for (const auto& seg : scatterlist_) {
            if (seg.buffer_offset + seg.length > cached_raw_buffer_.size()) {
                return false;
            }
            if (!ReadGuestBytes(seg.gpa, seg.length, seg_path, seg_buf, 1000)) {
                return false;
            }
            std::memcpy(cached_raw_buffer_.data() + seg.buffer_offset, seg_buf.data(), seg.length);
        }
    }

    last_header_crc_ = current_crc;
    has_live_crc_ = true;
    fallback_loaded_ = false;

    DeTileUbwc(cached_raw_buffer_.data(), cached_raw_buffer_.size(),
               decoded_frame_buffer_, geometry_, true);
    last_sha256_ = ComputeSha256(decoded_frame_buffer_.data(), decoded_frame_buffer_.size());

    return true;
}

bool AndroidDrmPixelSource::AcquireFrame(PixelFrame& out_frame, std::chrono::milliseconds timeout) {
    if (!initialized_.load()) {
        return false;
    }

    auto now = std::chrono::steady_clock::now();
    double frame_interval_ms = 1000.0 / target_fps_;
    auto elapsed = std::chrono::duration_cast<std::chrono::duration<double, std::milli>>(now - last_frame_time_).count();

    if (elapsed < frame_interval_ms) {
        double wait_ms = frame_interval_ms - elapsed;
        if (wait_ms > timeout.count() && timeout.count() > 0) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(wait_ms));
        now = std::chrono::steady_clock::now();
    }
    last_frame_time_ = now;

    uint64_t fid = ++frame_counter_;

    if (mode_ == SourceMode::SYNTHETIC_UBWC) {
        std::vector<uint8_t> synthetic_raw;
        GenerateSyntheticUbwcFrame(synthetic_raw, fid);
        DeTileUbwc(synthetic_raw.data(), synthetic_raw.size(),
                   decoded_frame_buffer_, geometry_, true);
        last_sha256_ = ComputeSha256(decoded_frame_buffer_.data(), decoded_frame_buffer_.size());
    } else if (mode_ == SourceMode::LIVE_QMP_MEMORY) {
        if (qmp_session_ && qmp_session_->IsConnected()) {
            FetchAndDecodeLiveQmpFrame();
        } else if (fid % 60 == 0) {
            // Periodic reconnect attempt once per second if disconnected
            if (qmp_session_) {
                qmp_session_->Connect(qmp_host_, qmp_port_, 200);
            }
        }
    }

    out_frame.width = geometry_.visible_width;
    out_frame.height = geometry_.visible_height;
    out_frame.format = PixelFormat::BGRA8888;
    out_frame.frame_id = fid;
    out_frame.timestamp_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - start_time_).count();
    out_frame.sha256 = last_sha256_;
    out_frame.data = decoded_frame_buffer_;
    out_frame.is_valid = true;

    return true;
}

bool AndroidDrmPixelSource::DeTileUbwc(const uint8_t* raw_ubwc, size_t raw_len,
                                      std::vector<uint8_t>& out_linear_bgra,
                                      const UbwcGeometry& geom,
                                      bool convert_to_bgra) {
    if (!raw_ubwc || raw_len != geom.total_raw_size) {
        return false;
    }

    adreno::UbwcSurfaceConfig cfg;
    cfg.aligned_width = geom.aligned_width;
    cfg.aligned_height = geom.aligned_height;
    cfg.visible_width = geom.visible_width;
    cfg.visible_height = geom.visible_height;
    cfg.bytes_per_pixel = geom.bytes_per_pixel;
    cfg.tile_width = geom.tile_w;
    cfg.tile_height = geom.tile_h;
    cfg.meta_header_size = geom.meta_header_size;
    cfg.strict_mode = false;

    adreno::UbwcDecoder decoder(cfg);
    std::vector<uint8_t> linear_aligned;
    auto res = decoder.DecodeToLinear(raw_ubwc, raw_len, linear_aligned);
    if (!res.success && res.invalid_blocks > 0) {
        return false;
    }

    if (convert_to_bgra) {
        return decoder.CropAndConvertToBgra(linear_aligned, out_linear_bgra);
    } else {
        return decoder.CropAndConvert(linear_aligned, out_linear_bgra, true);
    }
}

bool AndroidDrmPixelSource::EncodeLinearToUbwc(const uint8_t* linear_rgba, size_t linear_len,
                                               std::vector<uint8_t>& out_raw_ubwc,
                                               const UbwcGeometry& geom) {
    size_t expected_linear = geom.aligned_width * geom.aligned_height * geom.bytes_per_pixel;
    if (!linear_rgba || linear_len != expected_linear) {
        return false;
    }

    adreno::UbwcSurfaceConfig cfg;
    cfg.aligned_width = geom.aligned_width;
    cfg.aligned_height = geom.aligned_height;
    cfg.visible_width = geom.visible_width;
    cfg.visible_height = geom.visible_height;
    cfg.bytes_per_pixel = geom.bytes_per_pixel;
    cfg.tile_width = geom.tile_w;
    cfg.tile_height = geom.tile_h;
    cfg.meta_header_size = geom.meta_header_size;

    adreno::UbwcDecoder decoder(cfg);
    std::vector<uint8_t> linear_vec(linear_rgba, linear_rgba + linear_len);
    out_raw_ubwc = decoder.EncodeLinearToUbwc(linear_vec);
    return (out_raw_ubwc.size() == geom.total_raw_size);
}

void AndroidDrmPixelSource::GenerateSyntheticUbwcFrame(std::vector<uint8_t>& out_raw, uint64_t frame_id) {
    size_t aligned_size = geometry_.aligned_width * geometry_.aligned_height * 4;
    std::vector<uint8_t> linear(aligned_size, 0);

    const uint32_t stride = geometry_.aligned_width * 4;
    const uint32_t W = geometry_.aligned_width;
    const uint32_t H = geometry_.aligned_height;

    // Background dark charcoal (#121212) in DRM ABGR format: A=0xff, B=0x12, G=0x12, R=0x12
    uint8_t bg_a = 0xff, bg_b = 0x12, bg_g = 0x12, bg_r = 0x12;
    for (size_t i = 0; i < aligned_size; i += 4) {
        linear[i + 0] = bg_a;
        linear[i + 1] = bg_b;
        linear[i + 2] = bg_g;
        linear[i + 3] = bg_r;
    }

    auto draw_rect = [&](uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                         uint8_t a, uint8_t b, uint8_t g, uint8_t r) {
        x1 = std::min(x1, W);
        y1 = std::min(y1, H);
        for (uint32_t y = y0; y < y1; ++y) {
            uint8_t* row = linear.data() + y * stride;
            for (uint32_t x = x0; x < x1; ++x) {
                size_t off = x * 4;
                row[off + 0] = a;
                row[off + 1] = b;
                row[off + 2] = g;
                row[off + 3] = r;
            }
        }
    };

    // 1. Android Status Bar (top 60 px) - translucent black (#20000000)
    draw_rect(0, 0, W, 60, 0xd0, 0x00, 0x00, 0x00);

    // 2. Clock widget in status bar (pill shape at top center)
    draw_rect(W / 2 - 80, 15, W / 2 + 80, 45, 0xff, 0x40, 0x40, 0x40);

    // 3. Android 13 Large Clock Widget in center
    double pulse = (std::sin(static_cast<double>(frame_id) * 0.05) + 1.0) * 0.5;
    uint8_t clock_r = static_cast<uint8_t>(200 + pulse * 55);
    uint8_t clock_g = static_cast<uint8_t>(180 + pulse * 40);
    uint8_t clock_b = static_cast<uint8_t>(100 + pulse * 100);
    draw_rect(150, 400, W - 150, 750, 0xff, clock_b, clock_g, clock_r);

    // 4. Moving App Icon / Wave animation across display
    uint32_t anim_x = static_cast<uint32_t>((frame_id * 8) % (W - 120));
    draw_rect(anim_x, 900, anim_x + 120, 1020, 0xff, 0xfa, 0x7b, 0x17); // Google Blue accent

    // 5. Navigation Bar (bottom 48 px) - black
    draw_rect(0, H - 48, W, H, 0xff, 0x00, 0x00, 0x00);
    // Home Pill
    draw_rect(W / 2 - 70, H - 28, W / 2 + 70, H - 20, 0xff, 0xff, 0xff, 0xff);

    EncodeLinearToUbwc(linear.data(), linear.size(), out_raw, geometry_);
}

} // namespace emulator::runtime
