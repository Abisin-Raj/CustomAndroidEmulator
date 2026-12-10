# Main Milestone Merge and Default Android Storage

Date: 2026-12-10

## Result

Both repositories merged `develop` into `main` with no fast-forward. The launcher now defaults to Normal Android storage at `C:/qemu_work/persistantStorage.qcow2`; Development mode remains available and uses a disposable child of the per-ROM development overlay. The real main overlay was inspected read-only and was not booted.

The writable SD controller implementation and launcher image preparation are included. Android's public SD volume is still blocked by the existing `ExternalStorageService` callback exception, so Android file-operation and restart-persistence acceptance remains incomplete. Windows synchronization, deletion propagation, migration, and capacity expansion remain disabled/unverified.

## Pre-merge branch audit

Both working trees were clean before merging. No staged or unstaged source changes were discarded. The repositories contained ignored build products, ROM archives/data, logs, caches, QCOW2/raw images, and disposable diagnostics; these were left in place and excluded from Git.

| Repository | Original `develop` | Original `main` | Backup refs |
|---|---|---|---|
| CustomAndroidEmulator | `2998e640d142f4a0ae7f1025207674aab41b451e` | `def7a8e36c56f2a7ee7fdb9687488b094e69b10e` | `backup/pre-main-storage-default-20261210-develop-2998e64`, `backup/pre-main-storage-default-20261210-main-def7a8e` |
| CustomAndroidQEMU | `3994ed77342b095982a78edd7aabd4968506464a` | `be481d15569b7ac4ddb4eaacbc8eeaad2a6b8dfa` | `backup/pre-main-storage-default-20261210-develop-3994ed7`, `backup/pre-main-storage-default-20261210-main-be481d1` |

The QEMU branch received commit `240daaf8b65c303f9ec5c99652729c57cf7103d7` to include the reviewed, ignored CMD18 ADMA regression harness. The emulator branch received the storage-default implementation at `da4a0d273c83bc7bcd5e088d0f4c459330fbf6bd`.

## Merge commits

| Repository | Merge commit | Result |
|---|---|---|
| CustomAndroidEmulator | `e0cb990f609b36cdb9ddb9883733728aa3e22cc9` | `main` contains the launcher, native SD, and Normal/Development storage changes |
| CustomAndroidQEMU | `4ba83d0907a7932be2b77749b5599bd3269071cf` | `main` contains the Qualcomm SDHCI slot, CMD12/CMD18 behavior, writable SD path, and regression harness |

Both local `main` branches are ahead of their configured `origin/main`; nothing was pushed. The report is committed separately after these merge commits.

## Included source and excluded artifacts

The emulator merge includes the Qt launcher and ROM management work, native SD FAT32 image preparation, corrected slot-2 DTB, writable-QEMU selection, storage-mode UI, and the storage manager described below. The QEMU merge includes the second Qualcomm SDHCI controller, SD card write support, CMD12/CMD18 handling, and the CMD18 ADMA test script.

The launcher executable, QEMU executables, ROMs, generated FAT32 cards, `.cache` contents, build intermediates, logs, raw eMMC, QCOW2 overlays, and diagnostic dumps were not staged. The only ignored test artifact added to Git was `tests/qtest/cmd18-adma-test.py`, which creates uniquely named temporary media and removes its own test directory.

## Android storage configuration

The launcher persists `androidStorageMode` and `androidMainStoragePath` in its existing per-user settings. The current settings now contain:

- `androidStorageMode=normal`
- `androidMainStoragePath=C:/qemu_work/persistantStorage.qcow2`

The pre-existing Windows shared-folder setting was preserved. No SD storage directory override existed before the test; the launcher's existing default remains in effect.

Normal mode is the first/default selection and uses the configured main QCOW2 directly. Before QEMU starts, `AndroidStorageManager` checks that the file exists, is readable and writable, and that `qemu-img info --backing-chain` can resolve a non-corrupt QCOW2 chain. A missing or invalid image is a launch error; the launcher does not create a replacement or fall back to Development. An interprocess lock prevents two launcher instances from selecting the same writable main overlay simultaneously. The old global `Stop-Process qemu-system-aarch64` startup command was removed.

Development mode remains selectable. It uses `persistent_overlay_<graphics mode>.qcow2` as its source and boots through a disposable QCOW2 child. Snapshot selection is limited to Development mode so it cannot redirect Normal storage. No data was copied between the main and development overlays.

PixelExperience violet `13.0-20240127-0711-OFFICIAL` is selected as the default ROM when installed; it is not automatically booted by the launcher.

## Storage image checks

All checks below were read-only. No main-overlay boot test was run.

| Image | Format and virtual size | SHA-256 | Result |
|---|---:|---|---|
| `C:/qemu_work/persistantStorage.qcow2` | QCOW2, 8 GiB virtual, 2,457,600,000-byte file | `F042236EEC11D7F8FE3BE56FB77177FA0F570854F39A23879044474027B546D3` | `qemu-img info --backing-chain` resolves to raw `C:/qemu_work/emmc.img`; `qemu-img check` reports no errors |
| Per-ROM `persistent_overlay_angle_d3d11.qcow2` | QCOW2, 8 GiB virtual, 2,458,517,504-byte file | `DB21943A3FE0B18FB97B98E8FD0032BB97922DB5928B89EBA57ADAE78109829A` | Independent chain to the same raw base; `qemu-img check` reports no errors |
| `C:/qemu_work/emmc.img` | Raw, 8 GiB | `D76C56957056991EB057D2B40D17EC5CCBF7626D054112BA3E5B28F5469E919F` | Matches the previously recorded hash |

The two QCOW2 files are separate; neither backs the other. `C:/qemu_work/persistantStorage.qcow2` was not resized, converted, copied, recreated, formatted, reset, or booted. The raw base was not modified. The development overlay was not modified during validation.

## Native SD configuration and image validation

The launcher now selects `qemu-system-aarch64-phase712x-writable-final.exe` for native SD. Its SHA-256 is `78C80B2A6732D623A1A93D760622C34372935F5500EB3F512846DBFD1FCAA623`. The older Phase 7.12Q read-only binary is not the native-SD fallback. No QEMU executable was overwritten or rebuilt.

QEMU keeps eMMC at SD index 0 and the removable SD at SD index 1. The 32 GiB FAT32 launcher image remains a separate sparse raw image. In the disposable launcher-generated test card, the virtual size was 34,359,738,368 bytes, the NTFS sparse flag was set, and actual host allocation was 9,568,256 bytes (9.12 MiB). `mdir` read the FAT32 directory, and a host readback of `launcher-test.txt` matched its source SHA-256: `63D98CB512FD7C777E9103B622246412B436E981610B963EB4638AA7279C91FD`.

The QEMU candidate's Phase 7.12X.2 validation recorded removable-card `write-protect=false` and a writable SD backend. CMD24/CMD25 and DMA write behavior are covered by the disposable controller regression harness and prior Phase 73 Android trace. Android file-operation acceptance is still incomplete as described below.

## Build and test results

| Check | Result |
|---|---|
| `cmake --build build --target launcher -j4` | Pass; `build/launcher/launcher.exe` SHA-256 `01043A32E0FCD34AFED95596C9B5B5D47B0A17449F384F66FB8C8B269D72E214` |
| QEMU `emmc/normal` CMD18 ADMA | Pass; completion steps `[1,1,1]` |
| QEMU `emmc/fault` CMD18 ADMA | Pass; completion steps `[1,1,1]` |
| QEMU `emmc/medium` CMD18 ADMA | Pass; completion steps `[1,1,1]` |
| QEMU `emmc/snapshot` CMD18 ADMA | Pass; completion steps `[1,1,1]` |
| QEMU `sd/normal` CMD18 ADMA | Pass; completion steps `[1,1,1]` |
| QEMU `sd/medium` CMD18 ADMA | Pass; completion steps `[1,1,1]` |
| Main and development QCOW2 checks | Pass; no structural errors |
| FAT32 image, sparse allocation, source readback | Pass on disposable 32 GiB card |
| Main-overlay Android boot | Not run; explicitly excluded from automated validation |

No launcher or QEMU process was running during the merge checks. No active Android session was stopped for this work.

## Android SD mount blocker and incomplete work

The manual disposable development-storage boot did not mount the public SD volume. `StorageManagerService` reported `public:179,33 unmounted due to system locked`. Its volume-state callback failed with `StorageSessionController$ExternalStorageServiceException`, caused by `java.lang.IllegalArgumentException`. The prior `No primary storage defined yet; hacking together a stub` warning also appeared. The card was detected and QEMU handled SD reads/writes, but no guest create/modify/rename/delete or clean-restart verification was obtained.

The following remain disabled or unverified: bidirectional Windows synchronization, deletion propagation, SD-image migration, safe conflict resolution, Android-side file-operation persistence, Files UI access, and 64 GiB expansion. Do not describe these as supported.

## Rollback

- Original emulator tips remain at `backup/pre-main-storage-default-20261210-develop-2998e64` and `backup/pre-main-storage-default-20261210-main-def7a8e`.
- Original QEMU tips remain at `backup/pre-main-storage-default-20261210-develop-3994ed7` and `backup/pre-main-storage-default-20261210-main-be481d1`.
- To revert a repository merge without rewriting history, use `git revert -m 1 <merge-commit>` in that repository. Reverting the emulator merge restores the previous launcher storage behavior; it does not change user settings or disk images.
- To select Development mode, choose it in the launcher. Normal mode can be restored by selecting Normal Android storage. Do not copy or reset either overlay during rollback.
- The previous launcher executable is preserved locally at `.cache/pre-main-storage-default-launcher.exe` and is excluded from Git.
