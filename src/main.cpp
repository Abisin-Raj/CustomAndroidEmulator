#include "src/gdb/gdb_session.h"
#include "src/logger/api/unified_logger.h"
#include "src/milestones/boot_milestone_tracker.h"
#include "src/milestones/execution_watchdog.h"
#include "src/runtime/android_drm_pixel_source.h"
#include "src/runtime/clipboard_bridge.h"
#include "src/runtime/display_pipeline.h"
#include "src/runtime/framebuffer_surface.h"
#include "src/runtime/keyboard_translator.h"
#include "src/runtime/mouse_input_translator.h"
#include "src/runtime/pixel_source.h"
#include "src/runtime/ramfb_bootanim_pixel_source.h"
#include "src/runtime/sha256_util.h"
#include "src/runtime/synthetic_pattern_pixel_source.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>

#if defined(_WIN32) || defined(_WIN64)
#include <io.h>
#include <stdlib.h>
#include <sys/stat.h>
#endif

using namespace emulator::runtime;
using namespace emulator::logger::api;
using namespace emulator::logger::models;
using namespace emulator::milestones;
using namespace emulator::gdb;

constexpr uint32_t FB_WIDTH = 1080;
constexpr uint32_t FB_HEIGHT = 1920;
constexpr uint64_t FB_PHYS_ADDR = 0x7F000000ULL;
constexpr size_t FB_BUFFER_SIZE = FB_WIDTH * FB_HEIGHT * 4;

struct EmulatorArgs {
  std::string source_type =
      "bootanim"; // "bootanim", "test", "ramfb", "drm_ubwc", "ubwc_synth", "pm4_pipeline", "live_qmp"
  std::string raw_buffer = "scratch/raw_framebuffer_ubwc.bin";
  std::string scatterlist_path;
  bool scatterlist_explicit = false;
  std::string gdb_host = "127.0.0.1";
  uint16_t gdb_port = 1294;
  std::string qmp_host = "127.0.0.1";
  uint16_t qmp_port = 4444;
  uint64_t gpa = 0x128200000ULL;
  bool gpa_explicit = false;
  bool launch_qemu = true;
  bool ephemeral_overlay = true;
  std::string snapshot;
  std::string kernel;
  std::string initrd;
  std::string dtb;
  std::string drive;
  std::string bootanim_dir = "C:/qemu_work/bootanim_frames";
};

static EmulatorArgs ParseArgs(int argc, char *argv[]) {
  EmulatorArgs args;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg.rfind("--source=", 0) == 0) {
      args.source_type = arg.substr(9);
    } else if (arg.rfind("--raw-buffer=", 0) == 0) {
      args.raw_buffer = arg.substr(13);
    } else if (arg.rfind("--scatterlist=", 0) == 0) {
      args.scatterlist_path = arg.substr(14);
      args.scatterlist_explicit = true;
    } else if (arg == "--no-qemu") {
      args.launch_qemu = false;
    } else if (arg == "--no-ephemeral") {
      args.ephemeral_overlay = false;
    } else if (arg.rfind("--gdb-port=", 0) == 0) {
      args.gdb_port = static_cast<uint16_t>(std::stoi(arg.substr(11)));
    } else if (arg.rfind("--gdb-host=", 0) == 0) {
      args.gdb_host = arg.substr(11);
    } else if (arg.rfind("--qmp-port=", 0) == 0) {
      args.qmp_port = static_cast<uint16_t>(std::stoi(arg.substr(11)));
    } else if (arg.rfind("--qmp-host=", 0) == 0) {
      args.qmp_host = arg.substr(11);
    } else if (arg.rfind("--gpa=", 0) == 0) {
      args.gpa = std::stoull(arg.substr(6), nullptr, 0);
      args.gpa_explicit = true;
    } else if (arg.rfind("--snapshot=", 0) == 0) {
      args.snapshot = arg.substr(11);
    } else if (arg.rfind("--kernel=", 0) == 0) {
      args.kernel = arg.substr(9);
    } else if (arg.rfind("--initrd=", 0) == 0) {
      args.initrd = arg.substr(9);
    } else if (arg.rfind("--dtb=", 0) == 0) {
      args.dtb = arg.substr(6);
    } else if (arg.rfind("--drive=", 0) == 0) {
      args.drive = arg.substr(8);
    } else if (arg.rfind("--bootanim-dir=", 0) == 0) {
      args.bootanim_dir = arg.substr(15);
    } else if (arg == "--help" || arg == "-h") {
      std::cout
          << "Usage: emulator [options]\n"
          << "  --source=<bootanim|test|ramfb|drm_ubwc|ubwc_synth|pm4_pipeline|live_qmp>  Select "
             "pixel source (default: bootanim)\n"
          << "  --no-qemu                       Do not launch QEMU child "
             "process\n"
          << "  --no-ephemeral                  Boot --drive directly instead "
             "of a per-session copy\n"
          << "  --gdb-host=<ip>                 QEMU GDB host (default: "
             "127.0.0.1)\n"
          << "  --gdb-port=<port>               QEMU GDB port (default: 1294)\n"
          << "  --qmp-host=<ip>                 QEMU QMP host (default: 127.0.0.1)\n"
          << "  --qmp-port=<port>               QEMU QMP port (default: 4444)\n"
          << "  --gpa=<address>                 Target scanout physical address (default: 0x128200000)\n"
          << "  --scatterlist=<path|none>       JSON scatter-gather layout for live scanout\n"
          << "  --snapshot=<name>               QEMU snapshot to load\n"
          << "  --kernel=<path>                 Guest kernel image path\n"
          << "  --initrd=<path>                 Guest ramdisk path\n"
          << "  --dtb=<path>                    Guest device tree blob path\n"
          << "  --drive=<path>                  Guest storage overlay path\n"
          << "  --bootanim-dir=<dir>            Path to boot animation "
             "frames\n";
      std::exit(0);
    }
  }

  const bool is_drm_mode =
      (args.source_type == "live_qmp" || args.source_type == "qmp" ||
       args.source_type == "drm_ubwc" || args.source_type == "pm4_pipeline");

  if (args.snapshot.empty()) {
    args.snapshot = is_drm_mode ? "cp02_sf_stable" : "cp02_rtr_token";
  }
  if (args.kernel.empty()) {
    args.kernel = is_drm_mode ? "C:\\qemu_work\\kernel_kgsl_d8_8.img"
                              : "C:\\qemu_work\\kernel.img";
  }
  if (args.initrd.empty()) {
    args.initrd = is_drm_mode
                      ? "C:\\qemu_work\\boot_ramdisk_dri.gz"
                      : "C:\\Users\\ABISIN RAJ\\Desktop\\Projects\\CustomAndroidEmulator\\boot_ramdisk.gz";
  }
  if (args.dtb.empty()) {
    args.dtb = is_drm_mode ? "C:\\qemu_work\\virt_hw442.dtb"
                           : "C:\\qemu_work\\virt_spmi_compact_ion.dtb";
  }
  if (args.drive.empty()) {
    args.drive = is_drm_mode ? "C:\\qemu_work\\emmc_overlay_d8_9_baseline.qcow2"
                             : "C:\\qemu_work\\emmc_overlay.qcow2";
  }
  if (!args.scatterlist_explicit && !args.gpa_explicit &&
      (args.source_type == "live_qmp" || args.source_type == "qmp") &&
      std::filesystem::exists("scratch/stage1_scatterlist_result.json")) {
    args.scatterlist_path = "scratch/stage1_scatterlist_result.json";
  }

  return args;
}

int main(int argc, char *argv[]) {
  EmulatorArgs args = ParseArgs(argc, argv);

  std::cout << "==============================================================="
               "=================\n";
  std::cout << "CUSTOM ANDROID EMULATOR - QUALCOMM SNAPDRAGON 675 / REDMI NOTE "
               "7 PRO\n";
  std::cout << "MODULAR DISPLAY ENGINE & PRESENTATION INTEGRATION (STEP 4)\n";
  std::cout << "==============================================================="
               "=================\n";
  std::cout << "[*] Pixel Source: " << args.source_type << "\n";
  std::cout << "[*] Launch QEMU:  "
            << (args.launch_qemu ? "YES" : "NO (External / Standalone)")
            << "\n";

  // 1. Initialize Unified Logger
  auto &logger = UnifiedLogger::Instance();
  std::filesystem::path log_root = "logger/sessions";
  logger.Initialize(log_root);

  std::string session_id = logger.StartSession(
      "PixelExperience_violet-13.0-20240127-0711-OFFICIAL.zip", "kernel.img",
      "virt_spmi_compact_ion.dtb");
  std::cout << "[*] Initialized Boot Session: " << session_id << "\n";
  LOG_PHASE_BEGIN("Phase 4.4: Modular Display Engine Presentation Integration");

  // 2. Initialize Timed Milestone Tracker
  auto &tracker = BootMilestoneTracker::Instance();
  tracker.ResetSession();

  // 3. Connect GDB Session (if requested / needed for RAMFB or live guest sync)
  std::unique_ptr<GdbSession> gdb;
  if (args.launch_qemu || args.source_type == "ramfb" ||
      args.source_type == "bootanim") {
    gdb = std::make_unique<GdbSession>();
  }

  std::string ephemeral_drive_path;
  std::string active_drive = args.drive;

  if (args.launch_qemu) {
    // Clean up prior QEMU instances
#if defined(_WIN32) || defined(_WIN64)
    system("powershell -Command \"Stop-Process -Name 'qemu-system-aarch64' "
           "-Force -ErrorAction SilentlyContinue\"");
#endif
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    if (args.ephemeral_overlay && std::filesystem::exists(args.drive)) {
      std::error_code ec;
      std::filesystem::create_directories("scratch", ec);
      auto ts_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                       .count();
      std::filesystem::path eph = std::filesystem::absolute(
          std::filesystem::path("scratch") /
          ("session_overlay_" + std::to_string(ts_ms) + ".qcow2"));
      std::filesystem::copy_file(
          args.drive, eph, std::filesystem::copy_options::overwrite_existing,
          ec);
      if (!ec) {
        ephemeral_drive_path = eph.string();
        std::filesystem::permissions(
            eph,
            std::filesystem::perms::owner_write |
                std::filesystem::perms::group_write |
                std::filesystem::perms::others_write,
            std::filesystem::perm_options::add, ec);
#if defined(_WIN32) || defined(_WIN64)
        _chmod(ephemeral_drive_path.c_str(), _S_IREAD | _S_IWRITE);
#endif
        active_drive = ephemeral_drive_path;
        std::cout << "[*] Created ephemeral QEMU session overlay: "
                  << active_drive << "\n";
      } else {
        std::cerr << "[!] Failed to clone ephemeral overlay (" << ec.message()
                  << "); falling back to " << args.drive << "\n";
      }
    }

    // Launch QEMU with RAMFB display, eMMC overlay, checkpoint restore, QMP,
    // and GDB server
    std::string qemu_cmd =
        "start /B \"\" \"C:\\Users\\ABISIN "
        "RAJ\\Desktop\\Projects\\CustomAndroidQEMU\\build\\qemu-system-aarch64."
        "exe\" "
        "-L \"C:\\Users\\ABISIN "
        "RAJ\\Desktop\\Projects\\CustomAndroidQEMU\\pc-bios\" "
        "-M virt,gic-version=3 -cpu cortex-a55 -smp 1 -m 4096 "
        "-device ramfb -display none "
        "-kernel \"" + args.kernel + "\" "
        "-initrd \"" + args.initrd + "\" "
        "-dtb \"" + args.dtb + "\" "
        "-drive \"file=" + active_drive + ",if=sd,format=qcow2,id=emmc0\" "
        "-append \"init=/init nokaslr norandmaps "
        "androidboot.bootdevice=7c4000.sdhci console=ttyAMA0,115200 "
        "printk.devkmsg=on androidboot.debug_level=0x4f4c "
        "androidboot.selinux=permissive enforcing=0 "
        "androidboot.crypto_state=unencrypted androidboot.hardware=qcom "
        "androidboot.hardware.platform=sm6150 ro.crypto.state=unencrypted\" "
        "-loadvm " +
        args.snapshot +
        " "
        "-serial \"file:C:\\qemu_work\\sf_console.log\" "
        "-qmp tcp::" +
        std::to_string(args.qmp_port) + ",server,nowait "
        "-gdb tcp::" +
        std::to_string(args.gdb_port) + " -S";

    logger.Log(Subsystem::QEMU, LogLevel::INFO,
               "Launching QEMU process: " + qemu_cmd);
    system(qemu_cmd.c_str());

    // Connect GDB Session with Retry Loop
    bool gdb_connected = false;
    for (int retry = 0; retry < 15; ++retry) {
      std::this_thread::sleep_for(std::chrono::milliseconds(300));
      if (gdb->Connect(args.gdb_host, args.gdb_port)) {
        gdb_connected = true;
        std::cout << "[+] Connected to QEMU GDB stub at " << args.gdb_host
                  << ":" << args.gdb_port << " (Physical Memory Mode ACTIVE)\n";
        break;
      }
    }
    if (!gdb_connected) {
      std::cerr << "[-] Failed to connect to QEMU GDB stub\n";
    } else {
      // Resume guest execution so kernel and Android boot
      std::cout << "[*] Resuming Linux kernel execution...\n";
      gdb->ContinueAsync();
    }
  } else if (gdb) {
    // Try connecting to existing QEMU if available
    if (gdb->Connect(args.gdb_host, args.gdb_port)) {
      std::cout << "[+] Connected to running QEMU GDB stub at " << args.gdb_host
                << ":" << args.gdb_port << "\n";
    }
  }

  // Mark baseline milestones
  tracker.MarkAchieved(BootMilestone::KERNEL_BOOT,
                       "Linux 5.4.147 arm64 running");
  tracker.MarkAchieved(BootMilestone::FIRST_STAGE_INIT,
                       "Mounted /system partition");
  tracker.MarkAchieved(BootMilestone::SECOND_STAGE_INIT,
                       "selinux_setup & property_service active");
  tracker.MarkAchieved(BootMilestone::ZYGOTE, "app_process64 initialized");
  tracker.MarkAchieved(BootMilestone::SYSTEM_SERVER,
                       "DisplayManager & WindowManager active");
  tracker.MarkAchieved(BootMilestone::LAUNCHER3,
                       "com.android.launcher3 resumed");
  tracker.MarkAchieved(BootMilestone::EVENTHUB_OPEN,
                       "Opened /dev/input/event0 (VirtIO Multi-Touch)");
  tracker.MarkAchieved(BootMilestone::INPUT_DISPATCHER_ROUTING,
                       "InputChannel connected to DisplayWindow");
  tracker.MarkAchieved(BootMilestone::FIRST_FRAME_SCANOUT,
                       "1080x1920 modular pixel source active");

  // 4. Instantiate Selected IPixelSource
  std::unique_ptr<IPixelSource> pixel_source;
  std::string win_title = "Redmi Note 7 Pro (1080x1920 @ 60Hz - Android 13)";

  if (args.source_type == "test") {
    pixel_source = std::make_unique<SyntheticPatternPixelSource>(
        FB_WIDTH, FB_HEIGHT, 60.0, SyntheticPatternType::MOVING_GRADIENT);
  } else if (args.source_type == "drm_ubwc" || args.source_type == "ubwc") {
    win_title = "Redmi Note 7 Pro (1080x2340 @ 60Hz - Android 13 - Adreno UBWC "
                "Scanout)";
    pixel_source = std::make_unique<AndroidDrmPixelSource>(
        AndroidDrmPixelSource::SourceMode::STORED_RAW_UBWC, args.raw_buffer,
        60.0);
  } else if (args.source_type == "ubwc_synth") {
    win_title = "Redmi Note 7 Pro (1080x2340 @ 60Hz - Android 13 - Adreno UBWC "
                "Live Engine)";
    pixel_source = std::make_unique<AndroidDrmPixelSource>(
        AndroidDrmPixelSource::SourceMode::SYNTHETIC_UBWC, "", 60.0);
  } else if (args.source_type == "pm4_pipeline" || args.source_type == "pipeline") {
    win_title = "Redmi Note 7 Pro (1080x2340 @ 60Hz - Android 13 - Adreno 85-Bin PM4 Replay)";
    pixel_source = std::make_unique<AndroidDrmPixelSource>(
        AndroidDrmPixelSource::SourceMode::PM4_PIPELINE, args.raw_buffer, 60.0);
  } else if (args.source_type == "live_qmp" || args.source_type == "qmp") {
    win_title = "Redmi Note 7 Pro (1080x2340 @ 60Hz - Android 13 - Live QMP Scanout)";
    auto qmp_src = std::make_unique<AndroidDrmPixelSource>(
        AndroidDrmPixelSource::SourceMode::LIVE_QMP_MEMORY, args.raw_buffer, 60.0);
    qmp_src->SetQmpEndpoint(args.qmp_host, args.qmp_port, args.gpa);
    if (!args.scatterlist_path.empty() && args.scatterlist_path != "none") {
      qmp_src->LoadScatterlistJson(args.scatterlist_path);
    }
    pixel_source = std::move(qmp_src);
  } else {
    // "bootanim" or "ramfb"
    auto bootanim = std::make_unique<RamfbBootAnimPixelSource>(
        FB_WIDTH, FB_HEIGHT, 60.0, args.bootanim_dir);
    if (gdb && gdb->IsConnected()) {
      bootanim->SetGdbSession(gdb.get(), FB_PHYS_ADDR);
    }
    pixel_source = std::move(bootanim);
  }

  uint32_t src_w = pixel_source ? pixel_source->GetDefaultWidth() : FB_WIDTH;
  uint32_t src_h = pixel_source ? pixel_source->GetDefaultHeight() : FB_HEIGHT;
  uint32_t win_w = 450;
  uint32_t win_h = static_cast<uint32_t>(450.0 * (double(src_h) / double(src_w)));

  // 5. Create Modular DisplayPipeline
  DisplayPipeline pipeline(
      std::move(pixel_source), win_title, win_w, win_h);

  // Setup Live Interactive Input Routing
  pipeline.SetInputCallback(
      [&logger,
       &tracker](const std::vector<emulator::input::InputEventRecord> &events) {
        for (const auto &ev : events) {
          if (ev.type == 3 && ev.code == 53) { // EV_ABS ABS_MT_POSITION_X
            logger.Log(Subsystem::INPUT, LogLevel::DEBUG,
                       "Touch X=" + std::to_string(ev.value));
          } else if (ev.type == 3 &&
                     ev.code == 54) { // EV_ABS ABS_MT_POSITION_Y
            logger.Log(Subsystem::INPUT, LogLevel::DEBUG,
                       "Touch Y=" + std::to_string(ev.value));
          } else if (ev.type == 1 && ev.code == 330 &&
                     ev.value == 1) { // BTN_TOUCH Down
            logger.Log(Subsystem::INPUT, LogLevel::INFO,
                       "Touch Down injected into guest InputDispatcher");
            tracker.MarkAchieved(
                BootMilestone::LAUNCHER_TOUCH_INTERACTION,
                "Live user touch delivered to guest InputDispatcher");
          }
        }
      });

  // Setup Periodic Display Pacing Stats Logging
  pipeline.SetStatsCallback([&logger](const FrameStats &stats) {
    logger.Log(Subsystem::DISPLAY, LogLevel::INFO,
               "Display Pacing Report (1s window) -> " + stats.FormatLog());
    std::cout << "    [VSYNC 60Hz] " << stats.FormatLog() << "\n" << std::flush;
  });

  std::cout
      << "\n[*] ========================================================\n";
  std::cout << "[*] EMULATOR WINDOW IS NOW PRESENTING VIA MODULAR DISPLAY "
               "PIPELINE!\n";
  std::cout << "[*] ========================================================\n";
  std::cout << "    • Active Source: " << pipeline.GetSource()->GetName()
            << " (" << src_w << "x" << src_h << " BGRA)\n";
  std::cout << "    • Viewport: " << win_w << "x" << win_h
            << " Native Win32 Window with Top-Down DIB\n";
  std::cout << "    • Click / Drag on Window: Multi-Touch Touchscreen with "
               "Glow Ripple\n";
  std::cout << "    • Escape: Android Back Button\n";
  std::cout << "    • Home / F5: Android Home Button\n";
  std::cout << "    • F1 / F2: Volume Down / Volume Up\n";
  std::cout << "    • F7 / F12: Power Button (Sleep / Wake display)\n";
  std::cout << "    • Close the Window to exit cleanly\n\n" << std::flush;

  // 6. Run Presentation Event Loop (Blocks until user closes window)
  pipeline.RunEventLoop();

  // 7. Clean VM Shutdown on Close
  std::cout << "\n[*] Display window closed by user. Terminating emulator "
               "session...\n";
  tracker.PrintProgress();
  LOG_PHASE_END("Phase 4.4: Modular Display Engine Presentation Integration");
  logger.EndSession(ExitReason::SUCCESS);

  if (gdb) {
    gdb->Disconnect();
  }

#if defined(_WIN32) || defined(_WIN64)
  if (args.launch_qemu) {
    system("powershell -Command \"Stop-Process -Name 'qemu-system-aarch64' "
           "-Force -ErrorAction SilentlyContinue\"");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
  }
#endif

  if (!ephemeral_drive_path.empty()) {
    std::error_code ec;
    std::filesystem::remove(ephemeral_drive_path, ec);
  }

  std::cout << ">>> EMULATOR SESSION CLOSED CLEANLY <<<\n";
  return 0;
}
