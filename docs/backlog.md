# Performance & Snapshot Backlog

> [!NOTE]
> **Already Completed & Merged:**
> - `CustomAndroidQEMU\build\qemu-system-aarch64.exe` rebuilt with `-Doptimization=2 -Db_lto=false -Dqom_cast_debug=false` (cut warm boot from **~7.5 min -> ~4m06s-4m20s**).
> - Clean-VirGL `savevm`/`loadvm` merged into `CustomAndroidQEMU` and `G_OFF`/`G_ON` merged into `scripts/input_bridge.c` (resumes QEMU/RAM in **~9.2s**, though `G_ON` restarts `zygote` in **~4m55s**).
> - `CMD18` 256 KB read-ahead cache + zero-offset fast path merged into `CustomAndroidQEMU/hw/sd/sd.c` and deployed (SHA-256 `E203AEC6...`): cut ~1 GB boot Windows read ops from **2,191,372 → 40,526** (**54× fewer**), avg read size **535 B → 27,185 B** (**62.9 KB** steady-state), guest `mmcblk0` wait **163.8 s → 41.9 s**, and `[mmcqd/0]` **1m43s → 22s**.
> - Tray Mode **~1-core Windows Job Object hard CPU cap** (`6.25%` on 16 LP, no `KILL_ON_JOB_CLOSE`) added in `vm_manager.cpp` (live-tested: `346.4% → 231.6%` at 2 LP / `112.5%` at 1 LP / `349.5%` restored) + mouse-wheel scrolling deployed to `stable`.

---

## 1. Host-Tuned QEMU Build (`-O3 -march=native -mavx2`)
- **Goal:** Squeeze extra host CPU speed out of `qemu-system-aarch64.exe` on top of `-O2 -Dqom_cast_debug=false`.
- **Expected Gain:** ~5%-15% (~10-35s saved on boot).
- **Tasks:**
  - Benchmark `-Doptimization=3` + `-march=native` / `-mavx2` (and test whether `-Db_lto=true` builds cleanly and helps).

## 2. Stop Guest CPU Waste (`systemui` / `guest_logcat.log`)
- **Status (`2026-12-15` live check):** Verified **zero** restarting `init` services and an **empty** `logcat -b crash` buffer on the current build (the earlier 20+ SIGSEGV HAL crash loops are gone).
- **New finding (`2026-12-15`):** `com.android.systemui` burned **28m 56s** CPU (more than `surfaceflinger`!) allocating **~36 MB / ~700K objects every 6–15s** in `NoRemeasureMotionLayout.onMeasure` (`NotificationShadeWindowView`) while the VM reported `battery level=0, status=1, present=false`. Setting `dumpsys battery set ac 1 / present 1 / level 100 / status 5` dropped `systemui` from **42% → ~1.3–3.0%** of a core (still worth verifying across fresh boots).

## 3. Profile-Guided TCG / SoftMMU / MMIO Tuning
- **Goal:** Identify where the remaining ~4m10s actually goes before guessing optimizations.
- **Expected Gain:** ~5%-20% (~10-50s saved, depending on hotspots).
- **Tasks:**
  - Profile `qemu-system-aarch64.exe` during boot using Windows Performance Analyzer / Visual Studio Profiler (split between TCG JIT code, SoftMMU/TLB helpers, VirGL/ANGLE, and MMIO traps).
  - Tune SoftMMU TLB behavior, `mttcg` atomic/barrier serialization, or high-frequency MMIO traps based on profiler results.

## 4. Windows GPU (`VirGL`) Snapshot Resume Without Restarting `zygote`
- **Goal:** Make Clean-VirGL `savevm`/`loadvm` resume in ~5-15s with open apps intact, instead of ~4m55s via `G_ON` (`ctl.restart zygote`).
- **Investigation Findings (`2026-12-15`):**
  - `virglrenderer 1.3.0` (`C:\msys64\mingw64\include\virgl\virglrenderer.h`) exposes **zero** context/GPU state save/restore APIs (and no `virglrenderer` source tree is in `z:\Projects`).
  - Live `/dev/dri/` scan: `zygote64` holds **0** `/dev/dri/` FDs; `system_server` and `vendor.qti.hardware.display.allocator` hold 1 `renderD128` FD each; `surfaceflinger`, `vendor.hwcomposer-2-4`, `systemui`, `nexuslauncher`, and `photos` hold `renderD128` (plus `card0` for composer). `# onrestart restart --only-if-running zygote` is already commented out in `/system/etc/init/surfaceflinger.rc`.
  - **Ruled out:** `G_OFF` → `G_ON` *without* `ctl.restart zygote`. Live test stopped `surfaceflinger` + `vendor.hwcomposer-2-4` and killed UI `/dev/dri/` holders while keeping `system_server` and `vendor.qti.hard` alive — within **5s** of `G_ON`, **both `zygote64` and `system_server` died** and `adbd` went `offline`.
  - Existing Clean-VirGL gap in `CustomAndroidQEMU/hw/display/virtio-gpu-virgl.c:458-480, 892-932`: `virgl_cmd_ctx_attach_resource` / `detach_resource` are not tracked or restored on `loadvm`.
  - Launcher gaps for **any** `-loadvm` snapshot: `vm_manager.cpp:456-461` clears `params.loadVmSnapshot` in persistent mode; post-resume needs **guest UTC clock re-sync** (HTTPS/Photos) + **`shared_folder_fuse` remount** (fresh port/token each launch); `-device virtio-balloon-pci` + `savevm`/`loadvm` compatibility still needs live verification.
- **Next Research Paths:**
  - **Option A — In-QEMU VirGL State Tracker & Replay (no `G_OFF`/`G_ON`, no `virglrenderer` fork):** Intercept `virgl_cmd_submit_3d()` (`VIRGL_CCMD_*`), track per-context objects/bindings (shaders, blend/rasterizer/DSA/sampler states, surfaces, vertex/constant/index buffers, framebuffers, `ctx <-> res` attachments), read back GPU resources via `virgl_renderer_transfer_read_iov()` on `savevm`, and replay onto fresh ANGLE D3D11 contexts via `virgl_renderer_submit_cmd()` on `loadvm`. First probe: log active `VIRGL_CCMD_*` opcodes + resource formats and verify `transfer_read_iov()` under ANGLE D3D11.
  - **Option B — SwiftShader Instant Snapshot Mode:** Existing assets already on disk (`kernel_kgsl_d8_8.img`, `boot_ramdisk_swiftshader.gz`, `boot_ramdisk_swiftshader_fast.gz`, `virt_hw442_4core.dtb`). Test on a disposable COW overlay backed by `persistantStorage.qcow2` first.
  - **Launcher wiring:** Add Save/Resume snapshot controls in `mainwindow.cpp` / `vm_manager.cpp`, preserving `loadVmSnapshot` when selected and triggering post-resume clock sync + FUSE remount.
  - **Tray Mode display note:** `stay_on_while_plugged_in=7` on this guest; `stay_on_while_plugged_in=0` + `KEYCODE_SLEEP` flipped `mLastHWCVsyncState=Disable` while `powerMode=On` / `mWakefulness=Awake`. Do **not** call `service call SurfaceFlinger 1035` on Android 13 (it is display mode override, not `setPowerMode`).

---

## Other Discussed Items (So Nothing Gets Forgotten)

- **Persistent Phone State (`persistent_overlay.qcow2` + `SYS_OFF`):** Reuse a per-ROM persistent QCOW2 overlay instead of deleting `session_overlay_*.qcow2` on exit, and send `SYS_OFF` on close so apps, logins, and settings persist ("pick up where you left off").
- **Native x86_64 Offloading (HLE):** Intercept hot guest library functions (`memcpy`, `memset`, `strlen`, `zlib`, AES/SHA) in QEMU to run native x86_64 AVX2 instead of translated ARM64 loops.
- **Two-Tier TCG JIT (Tier-1 TCG + Tier-2 Optimizing Trace JIT):** Background LLVM/Cranelift JIT for hot `EL0` multi-block traces with SoftMMU + precise exception rollback to Tier-1 TCG (~1.5x-3x on hot CPU loops).
- **Non-VirGL (`SwiftShader`) Instant Snapshot Toggle:** Launcher toggle for software `virtio-gpu` when ~3-10s RAM resume is preferred over RTX 4050 3D rendering.
