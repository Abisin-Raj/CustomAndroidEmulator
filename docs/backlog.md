# Performance & Snapshot Backlog

> [!NOTE]
> **Already Completed & Merged:**
> - `CustomAndroidQEMU\build\qemu-system-aarch64.exe` rebuilt with `-Doptimization=2 -Db_lto=false -Dqom_cast_debug=false` (cut warm boot from **~7.5 min -> ~4m06s-4m20s**).
> - Clean-VirGL `savevm`/`loadvm` merged into `CustomAndroidQEMU` and `G_OFF`/`G_ON` merged into `scripts/input_bridge.c` (resumes QEMU/RAM in **~9.2s**, though `G_ON` restarts `zygote` in **~4m55s**).

---

## 1. Host-Tuned QEMU Build (`-O3 -march=native -mavx2`)
- **Goal:** Squeeze extra host CPU speed out of `qemu-system-aarch64.exe` on top of `-O2 -Dqom_cast_debug=false`.
- **Expected Gain:** ~5%-15% (~10-35s saved on boot).
- **Tasks:**
  - Benchmark `-Doptimization=3` + `-march=native` / `-mavx2` (and test whether `-Db_lto=true` builds cleanly and helps).

## 2. Stop Guest CPU Waste (`guest_logcat.log` Crash Loops)
- **Goal:** Eliminate translated ARM64 CPU cycles burned on crashing/respawning processes during boot.
- **Expected Gain:** ~15%-30% (~35-75s saved on boot + smoother UI).
- **Tasks:**
  - Investigate and fix/disable the 20+ `Fatal signal 11 (SIGSEGV), fault addr 0x160` crashes (starting at 32-bit `zygote` `pid 353` verifying `android.bluetooth.*`).
  - Disable or stub crashing/respawning vendor HALs (`lights-service`, `sensors-hal`, `imsrcsd`, etc.) and unnecessary 32-bit `zygote` work.

## 3. Profile-Guided TCG / SoftMMU / MMIO Tuning
- **Goal:** Identify where the remaining ~4m10s actually goes before guessing optimizations.
- **Expected Gain:** ~5%-20% (~10-50s saved, depending on hotspots).
- **Tasks:**
  - Profile `qemu-system-aarch64.exe` during boot using Windows Performance Analyzer / Visual Studio Profiler (split between TCG JIT code, SoftMMU/TLB helpers, VirGL/ANGLE, and MMIO traps).
  - Tune SoftMMU TLB behavior, `mttcg` atomic/barrier serialization, or high-frequency MMIO traps based on profiler results.

## 4. Windows GPU (`VirGL`) Snapshot Resume Without Restarting `zygote`
- **Goal:** Make Clean-VirGL `savevm`/`loadvm` resume in ~5-15s with open apps intact, instead of ~4m55s via `G_ON` (`ctl.restart zygote`).
- **Tasks:**
  - Serialize and restore host `virglrenderer` + ANGLE/D3D11 contexts, 3D resources, textures, shaders, FBOs, and fences across `savevm`/`loadvm` (or recover `SurfaceFlinger` + app EGL contexts cleanly without restarting `zygote`).
  - Wire save/resume snapshot controls into the launcher (`mainwindow.cpp` / `vm_manager.cpp`).

---

## Other Discussed Items (So Nothing Gets Forgotten)

- **Persistent Phone State (`persistent_overlay.qcow2` + `SYS_OFF`):** Reuse a per-ROM persistent QCOW2 overlay instead of deleting `session_overlay_*.qcow2` on exit, and send `SYS_OFF` on close so apps, logins, and settings persist ("pick up where you left off").
- **Native x86_64 Offloading (HLE):** Intercept hot guest library functions (`memcpy`, `memset`, `strlen`, `zlib`, AES/SHA) in QEMU to run native x86_64 AVX2 instead of translated ARM64 loops.
- **Two-Tier TCG JIT (Tier-1 TCG + Tier-2 Optimizing Trace JIT):** Background LLVM/Cranelift JIT for hot `EL0` multi-block traces with SoftMMU + precise exception rollback to Tier-1 TCG (~1.5x-3x on hot CPU loops).
- **Non-VirGL (`SwiftShader`) Instant Snapshot Toggle:** Launcher toggle for software `virtio-gpu` when ~3-10s RAM resume is preferred over RTX 4050 3D rendering.
