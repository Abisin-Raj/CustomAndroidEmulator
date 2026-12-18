#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/random.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void kmsg(const char *msg) {
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd < 0 && errno == ENOENT) {
        (void)mknod("/dev/kmsg", S_IFCHR | 0666, makedev(1, 11));
        fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    }
    if (fd >= 0) {
        (void)write(fd, msg, strlen(msg));
        close(fd);
    }
}

static void log_preinit(FILE *flog, const char *msg) {
    kmsg(msg);
    if (flog) {
        fprintf(flog, "%s", msg);
    }
}

static int wait_for_block_device(const char *dev, int max_retries) {
    for (int i = 0; i < max_retries; i++) {
        int fd = open(dev, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            close(fd);
            return i;
        }
        if (errno != ENXIO && errno != ENODEV && errno != ENOENT) {
            return -1;
        }
        usleep(100000);
    }
    return -1;
}

static int read_ext4_super_state(const char *dev, uint16_t *state_out) {
    int fd = open(dev, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    uint8_t buf[2] = {0, 0};
    ssize_t n = pread(fd, buf, sizeof(buf), 1024 + 0x3a);
    close(fd);
    if (n != (ssize_t)sizeof(buf)) {
        return -1;
    }
    *state_out = (uint16_t)buf[0] | ((uint16_t)buf[1] << 8);
    return 0;
}

static int mount_with_retry(const char *src, const char *dst, const char *fstype,
                            unsigned long flags, const char *opts, int max_retries) {
    for (int i = 0; i < max_retries; i++) {
        if (mount(src, dst, fstype, flags, opts) == 0) {
            return i;
        }
        if (errno != ENXIO && errno != ENODEV && errno != ENOENT) {
            return -1;
        }
        usleep(100000);
    }
    return -1;
}

static int run_e2fsck(const char *dev, const char *flag) {
    int use_ramdisk_static = (access("/e2fsck", X_OK) == 0);
    if (!use_ramdisk_static &&
        (access("/system/bin/e2fsck", R_OK) != 0 ||
         access("/system/bin/bootstrap/linker64", X_OK) != 0)) {
        kmsg("<4>[PRE_INIT] e2fsck unavailable\n");
        return -1;
    }
    pid_t pid = fork();
    if (pid == 0) {
        int kfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        if (kfd >= 0) {
            dup2(kfd, STDOUT_FILENO);
            dup2(kfd, STDERR_FILENO);
            close(kfd);
        }
        if (use_ramdisk_static) {
            char *const argv[] = {
                "/e2fsck",
                (char *)flag,
                (char *)dev,
                NULL
            };
            char *const envp[] = {"PATH=/sbin:/system/bin:/vendor/bin", NULL};
            execve("/e2fsck", argv, envp);
        } else {
            char *const argv[] = {
                "/system/bin/bootstrap/linker64",
                "/system/bin/e2fsck",
                (char *)flag,
                (char *)dev,
                NULL
            };
            char *const envp[] = {
                "PATH=/system/bin:/vendor/bin",
                "LD_LIBRARY_PATH=/system/lib64/bootstrap:/system/lib64:/vendor/lib64",
                NULL
            };
            execve("/system/bin/bootstrap/linker64", argv, envp);
        }
        _exit(127);
    }
    if (pid < 0) {
        return -1;
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void repair_ext4_before_mount(const char *dev, FILE *flog) {
    uint16_t s_state = 0;
    int has_state = (read_ext4_super_state(dev, &s_state) == 0);
    int fsck_rc = run_e2fsck(dev, "-p");
    char msg[192];
    snprintf(msg, sizeof(msg),
             "<6>[PRE_INIT] pre-mount e2fsck -p %s rc=%d state=0x%x\n",
             dev, fsck_rc, has_state ? s_state : 0xffffU);
    log_preinit(flog, msg);

    /* Escalate to full auto-yes repair if -p failed, hit unfixed errors, or left ERROR_FS set */
    uint16_t post_state = 0;
    int has_post_state = (read_ext4_super_state(dev, &post_state) == 0);
    if (fsck_rc < 0 || (fsck_rc & 4) != 0 || fsck_rc >= 8 ||
        (has_post_state && (post_state & 0x0002U) != 0)) {
        int fy_rc = run_e2fsck(dev, "-fy");
        snprintf(msg, sizeof(msg),
                 "<4>[PRE_INIT] pre-mount e2fsck -fy %s rc=%d\n",
                 dev, fy_rc);
        log_preinit(flog, msg);
    }
}

static int mount_ext4_with_recovery(const char *dev, const char *dst,
                                    const char *opts, int max_retries, FILE *flog) {
    if (wait_for_block_device(dev, max_retries) >= 0) {
        repair_ext4_before_mount(dev, flog);
    }
    int rc = mount_with_retry(dev, dst, "ext4", MS_NOATIME | MS_NOSUID | MS_NODEV, opts, max_retries);
    if (rc >= 0) {
        return rc;
    }
    int first_err = errno;
    if (first_err == EIO || first_err == EINVAL) {
        int fy_rc = run_e2fsck(dev, "-fy");
        char msg[192];
        snprintf(msg, sizeof(msg), "<4>[PRE_INIT] fallback e2fsck -fy %s rc=%d\n", dev, fy_rc);
        log_preinit(flog, msg);
        rc = mount_with_retry(dev, dst, "ext4", MS_NOATIME | MS_NOSUID | MS_NODEV, opts, 10);
        if (rc >= 0) {
            return rc;
        }
    } else {
        errno = first_err;
    }
    return -1;
}

static uint64_t read_cntvct(void) {
    uint64_t val = 0;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(val));
    return val;
}

static void seed_crng(void) {
    int fd = open("/dev/urandom", O_RDWR | O_CLOEXEC);
    if (fd < 0 && errno == ENOENT) {
        (void)mknod("/dev/urandom", S_IFCHR | 0666, makedev(1, 9));
        fd = open("/dev/urandom", O_RDWR | O_CLOEXEC);
    }
    if (fd < 0) {
        kmsg("<3>[PRE_INIT] Failed to open /dev/urandom for CRNG seed\n");
        return;
    }

    struct {
        int entropy_count;
        int buf_size;
        uint32_t buf[64];
    } pool;

    struct timespec ts = {0, 0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t s = read_cntvct() ^ ((uint64_t)ts.tv_nsec << 17) ^ ((uint64_t)getpid() * 0x9e3779b97f4a7c15ULL) ^
                 (uintptr_t)&pool;
    for (size_t i = 0; i < 64; i++) {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        pool.buf[i] = (uint32_t)((s * 0x2545F4914F6CDD1DULL) >> 32) ^ (uint32_t)read_cntvct();
    }
    pool.entropy_count = (int)(sizeof(pool.buf) * 8);
    pool.buf_size = (int)sizeof(pool.buf);

    int rc = ioctl(fd, RNDADDENTROPY, &pool);
    close(fd);

    uint8_t check[16];
    long gr = syscall(SYS_getrandom, check, sizeof(check), 1 /* GRND_NONBLOCK */);
    char logbuf[160];
    snprintf(logbuf, sizeof(logbuf), "<6>[PRE_INIT] RNDADDENTROPY rc=%d errno=%d getrandom_nonblock=%ld\n",
             rc, rc < 0 ? errno : 0, gr);
    kmsg(logbuf);
}

static void bind_override(const char *src, const char *dst) {
    if (mount(src, dst, NULL, MS_BIND, NULL) != 0) {
        char msg[256];
        snprintf(msg, sizeof(msg), "<4>[PRE_INIT] bind mount failed %s -> %s (errno=%d)\n", src, dst, errno);
        kmsg(msg);
    }
}

static int decompress_apk(const char *src, const char *dst) {
    int out_fd = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (out_fd < 0) {
        return -1;
    }

    pid_t pid = fork();
    if (pid == 0) {
        if (dup2(out_fd, STDOUT_FILENO) < 0) {
            _exit(126);
        }
        close(out_fd);
        char *const gzip_argv[] = {"gzip", "-dc", (char *)src, NULL};
        extern char **environ;
        execve("/system/bin/gzip", gzip_argv, environ);
        _exit(127);
    }
    close(out_fd);
    if (pid < 0) {
        unlink(dst);
        return -1;
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno == EINTR) {
            continue;
        }
        unlink(dst);
        return -1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        unlink(dst);
        return -1;
    }
    return 0;
}

/*
 * The ROM stores the Chrome, Trichrome Library and WebView APK payloads as
 * .apk.gz. PackageManager does not scan gzip files as APKs. Add decompressed
 * copies to a tmpfs-backed overlay on /system/product/app; the ext4 ROM stays
 * read-only and the existing .apk.gz files remain visible in the lower layer.
 */
static void expose_compressed_google_apks(void) {
    static const struct {
        const char *src;
        const char *dst;
    } kCompressedApks[] = {
        {"/system/product/app/Chrome/Chrome.apk.gz",
         "/system/product/app/Chrome/Chrome.apk"},
        {"/system/product/app/TrichromeLibrary/TrichromeLibrary.apk.gz",
         "/system/product/app/TrichromeLibrary/TrichromeLibrary.apk"},
        {"/system/product/app/WebViewGoogle/WebViewGoogle.apk.gz",
         "/system/product/app/WebViewGoogle/WebViewGoogle.apk"},
    };

    size_t needed = 0;
    for (size_t i = 0; i < sizeof(kCompressedApks) / sizeof(kCompressedApks[0]); ++i) {
        if (access(kCompressedApks[i].src, R_OK) == 0 &&
            access(kCompressedApks[i].dst, F_OK) != 0) {
            needed++;
        }
    }
    if (needed == 0) {
        return;
    }

    mkdir("/sys_product_app_orig", 0755);
    if (mount("/system/product/app", "/sys_product_app_orig", NULL, MS_BIND, NULL) != 0) {
        kmsg("<3>[PRE_INIT] failed to preserve /system/product/app before APK overlay\n");
        return;
    }
    mkdir("/sys_product_app_rw", 0755);
    if (mount("tmpfs", "/sys_product_app_rw", "tmpfs", 0,
              "mode=0755,size=384m") != 0) {
        kmsg("<3>[PRE_INIT] failed to mount tmpfs for compressed APK extraction\n");
        return;
    }
    mkdir("/sys_product_app_rw/up", 0755);
    mkdir("/sys_product_app_rw/work", 0755);
    if (mount("overlay", "/system/product/app", "overlay", 0,
              "lowerdir=/sys_product_app_orig,upperdir=/sys_product_app_rw/up,workdir=/sys_product_app_rw/work") != 0) {
        kmsg("<3>[PRE_INIT] failed to mount /system/product/app APK overlay\n");
        return;
    }

    for (size_t i = 0; i < sizeof(kCompressedApks) / sizeof(kCompressedApks[0]); ++i) {
        if (access(kCompressedApks[i].src, R_OK) != 0 ||
            access(kCompressedApks[i].dst, F_OK) == 0) {
            continue;
        }
        if (decompress_apk(kCompressedApks[i].src, kCompressedApks[i].dst) == 0) {
            char msg[256];
            snprintf(msg, sizeof(msg), "<6>[PRE_INIT] exposed decompressed APK %s\n",
                     kCompressedApks[i].dst);
            kmsg(msg);
        } else {
            char msg[256];
            snprintf(msg, sizeof(msg), "<3>[PRE_INIT] failed to decompress APK %s (errno=%d)\n",
                     kCompressedApks[i].src, errno);
            kmsg(msg);
        }
    }
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;

    seed_crng();

    FILE *flog = fopen("/pre_init_log.txt", "w");
    mkdir("/dev/block", 0755);
    int mk9 = mknod("/dev/block/mmcblk0p9", S_IFBLK | 0600, makedev(179, 9));
    int mk9_e = errno;
    int mk6 = mknod("/dev/block/mmcblk0p6", S_IFBLK | 0600, makedev(179, 6));
    int mk6_e = errno;
    if (flog) fprintf(flog, "mknod p9=%d(e=%d) p6=%d(e=%d)\n", mk9, mk9_e, mk6, mk6_e);

    umount("/data");
    const char *udata_dev = (access("/dev/block/mmcblk0p9", F_OK) == 0) ? "/dev/block/mmcblk0p9" : "/dev/mmcblk0p9";
    const char *ext4_opts = NULL;
    int retries_data = mount_ext4_with_recovery(udata_dev, "/data", ext4_opts, 150, flog);
    if (retries_data < 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "<3>[PRE_INIT] mount %s -> /data failed (errno=%d)\n", udata_dev, errno);
        kmsg(msg);
        if (flog) fprintf(flog, "%s", msg);
    } else {
        char msg[160];
        snprintf(msg, sizeof(msg), "<6>[PRE_INIT] mounted real ext4 userdata on /data (retries=%d)\n", retries_data);
        kmsg(msg);
        if (flog) fprintf(flog, "mounted %s -> /data OK (retries=%d)\n", udata_dev, retries_data);
    }

    umount("/metadata");
    const char *meta_dev = (access("/dev/block/mmcblk0p6", F_OK) == 0) ? "/dev/block/mmcblk0p6" : "/dev/mmcblk0p6";
    int retries_meta = mount_ext4_with_recovery(meta_dev, "/metadata", ext4_opts, 50, flog);
    if (retries_meta < 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "<4>[PRE_INIT] mount %s -> /metadata failed (errno=%d)\n", meta_dev, errno);
        kmsg(msg);
        if (flog) fprintf(flog, "%s", msg);
    } else {
        char msg[160];
        snprintf(msg, sizeof(msg), "<6>[PRE_INIT] mounted real ext4 metadata on /metadata (retries=%d)\n", retries_meta);
        kmsg(msg);
        if (flog) fprintf(flog, "mounted %s -> /metadata OK (retries=%d)\n", meta_dev, retries_meta);
    }
    if (flog) fclose(flog);

#ifdef VIRTIO_GPU
    /* Hide duplicate /system/lib/libart.so so 32-bit zygote_secondary routes ART to com_android_art */
    mkdir("/sys_lib_orig", 0755);
    if (mount("/system/lib", "/sys_lib_orig", NULL, MS_BIND, NULL) == 0) {
        mkdir("/sys_lib_rw", 0755);
        if (mount("tmpfs", "/sys_lib_rw", "tmpfs", 0, "mode=0755") == 0) {
            mkdir("/sys_lib_rw/up", 0755);
            mkdir("/sys_lib_rw/work", 0755);
            if (mount("overlay", "/system/lib", "overlay", 0,
                      "lowerdir=/sys_lib_orig,upperdir=/sys_lib_rw/up,workdir=/sys_lib_rw/work") == 0) {
                int u = unlink("/system/lib/libart.so");
                char msg[128];
                snprintf(msg, sizeof(msg), "<6>[PRE_INIT] overlay /system/lib unlink libart.so rc=%d errno=%d\n", u, errno);
                kmsg(msg);
            } else {
                char msg[128];
                snprintf(msg, sizeof(msg), "<4>[PRE_INIT] overlay /system/lib failed (errno=%d), using tmpfs symlinks\n", errno);
                kmsg(msg);
                if (mount("tmpfs", "/system/lib", "tmpfs", 0, "mode=0755") == 0) {
                    DIR *d = opendir("/sys_lib_orig");
                    if (d) {
                        struct dirent *ent;
                        while ((ent = readdir(d)) != NULL) {
                            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0 ||
                                strcmp(ent->d_name, "libart.so") == 0) {
                                continue;
                            }
                            char src[512], dst[512];
                            snprintf(src, sizeof(src), "/sys_lib_orig/%s", ent->d_name);
                            snprintf(dst, sizeof(dst), "/system/lib/%s", ent->d_name);
                            struct stat st;
                            if (lstat(src, &st) != 0) continue;
                            if (S_ISLNK(st.st_mode)) {
                                char target[512];
                                ssize_t n = readlink(src, target, sizeof(target) - 1);
                                if (n > 0) {
                                    target[n] = '\0';
                                    (void)symlink(target, dst);
                                }
                            } else if (S_ISDIR(st.st_mode)) {
                                mkdir(dst, 0755);
                                (void)mount(src, dst, NULL, MS_BIND, NULL);
                            } else {
                                int fd = open(dst, O_CREAT | O_WRONLY | O_CLOEXEC, 0644);
                                if (fd >= 0) close(fd);
                                (void)mount(src, dst, NULL, MS_BIND, NULL);
                            }
                        }
                        closedir(d);
                    }
                }
            }
        }
    }
#endif

    /* Bind-mount patched zygote rc & system properties */
    bind_override("/zygote64_only.rc", "/system/etc/init/hw/init.zygote64_32.rc");
    if (access("/system/etc/init/hw/init.zygote64.rc", F_OK) == 0) {
        bind_override("/zygote64_only.rc", "/system/etc/init/hw/init.zygote64.rc");
    }
    bind_override("/system_build.prop", "/system/build.prop");
    if (access("/odm_build.prop", F_OK) == 0) {
        if (access("/vendor/odm/etc/build.prop", F_OK) == 0) {
            bind_override("/odm_build.prop", "/vendor/odm/etc/build.prop");
        }
        if (access("/odm/etc/build.prop", F_OK) == 0) {
            bind_override("/odm_build.prop", "/odm/etc/build.prop");
        }
    }
    if (access("/system_hw_init.rc", F_OK) == 0) {
        bind_override("/system_hw_init.rc", "/system/etc/init/hw/init.rc");
    }
    if (access("/surfaceflinger.rc", F_OK) == 0) {
        bind_override("/surfaceflinger.rc", "/system/etc/init/surfaceflinger.rc");
    }
    /* Ensure HALs restart if hwservicemanager ever restarts (prevents startMemtrackProxyService Watchdog) */
    bind_override("/hwservicemanager.rc", "/system/etc/init/hwservicemanager.rc");

    /* Silence nonexistent-HW QCOM daemons that crash-loop or spin CPUs at 100% */
    bind_override("/vendor_init_qcom.rc", "/vendor/etc/init/hw/init.qcom.rc");
    bind_override("/vendor_manifest.xml", "/vendor/etc/vintf/manifest.xml");
    bind_override("/empty_vintf_manifest.xml", "/vendor/etc/vintf/manifest/android.hardware.lights.xiaomi_sm6150.xml");
    bind_override("/empty_vintf_manifest.xml", "/vendor/etc/vintf/manifest/bluetooth_audio.xml");
    bind_override("/empty_powerhint.json", "/vendor/etc/powerhint.json");
#ifdef VIRTIO_GPU
    bind_override("/minigbm_allocator", "/vendor/bin/hw/vendor.qti.hardware.display.allocator-service");
    bind_override("/drm_composer_service", "/vendor/bin/hw/android.hardware.graphics.composer@2.4-service");
    bind_override("/keymaster4_stub", "/vendor/bin/hw/android.hardware.keymaster@4.0-service-qti");
    bind_override("/camera_provider_stub", "/vendor/bin/hw/android.hardware.camera.provider@2.4-service_64");
    bind_override("/services.jar", "/system/framework/services.jar");
#endif
    bind_override("/rc_disabled.rc", "/vendor/etc/init/vendor.qti.adsprpc-sscrpc-service.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/vendor.qti.cdsprpc-service.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/qseecomd.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/init.time_daemon.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/ipacm.rc");
    bind_override("/audio_policy_configuration.xml", "/vendor/etc/audio_policy_configuration.xml");
    bind_override("/vendor/lib/hw/audio.primary.default.so", "/vendor/lib/hw/audio.primary.sm6150.so");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/init_thermal-engine.rc");

#ifdef FAST_BOOT
    /* Tier 1+2: Disable bootanimation, trace/perf daemons, Bluetooth, and modem HALs */
    /* Keep tombstoned.rc, bootstat.rc, incidentd.rc so system_server/Watchdog never blocks on missing sockets */
    bind_override("/rc_disabled.rc", "/system/etc/init/bootanim.rc");
    bind_override("/rc_disabled.rc", "/system/etc/init/perfetto.rc");
    bind_override("/rc_disabled.rc", "/system/etc/init/traced_perf.rc");
    bind_override("/rc_disabled.rc", "/system/etc/init/heapprofd.rc");
    bind_override("/rc_disabled.rc", "/system/etc/init/atrace.rc");
    bind_override("/rc_disabled.rc", "/system/etc/init/atrace_userdebug.rc");
    bind_override("/rc_disabled.rc", "/system/etc/init/dumpstate.rc");
    bind_override("/rc_disabled.rc", "/system/etc/init/profcollectd.rc");
    bind_override("/rc_disabled.rc", "/system/etc/init/simpleperf.rc");
    /* Disable crash-looping/non-existent hardware HALs (lights, sensors) */
    bind_override("/rc_disabled.rc", "/vendor/etc/init/android.hardware.lights.xiaomi_sm6150.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/android.hardware.sensors@2.0-service.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/init.vendor.sensors.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/vendor.sensors.qti.rc");
    /* Disable Bluetooth HAL & feature XMLs so SystemServer skips BluetoothService cleanly */
    bind_override("/rc_disabled.rc", "/vendor/etc/init/android.hardware.bluetooth@1.0-service-qti.rc");
    bind_override("/empty_permissions.xml", "/vendor/etc/permissions/android.hardware.bluetooth.xml");
    bind_override("/empty_permissions.xml", "/vendor/etc/permissions/android.hardware.bluetooth_le.xml");
    bind_override("/empty_permissions.xml", "/vendor/etc/permissions/android.hardware.camera.front.xml");
    bind_override("/empty_permissions.xml", "/vendor/etc/permissions/android.hardware.camera.flash-autofocus.xml");
    bind_override("/handheld_core_hardware.xml", "/vendor/etc/permissions/handheld_core_hardware.xml");
#ifdef DISABLE_MODEM_BT_HALS
    bind_override("/rc_disabled.rc", "/vendor/etc/init/android.hardware.bluetooth@1.0-service-qti.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/qcrild.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/cnd.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/dataadpl.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/dataqti.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/dpmQmiMgr.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/ims_rtp_daemon.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/imsdatadaemon.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/imsqmidaemon.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/imsrcsd.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/init-qcril-data.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/netmgrd.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/port-bridge.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/vendor.qti.tftp.rc");
    bind_override("/rc_disabled.rc", "/vendor/etc/init/vendor.qti.rmt_storage.rc");
#endif

#ifdef DEBLOAT_APKS
#include "pre_init_app_config.h"
    /* APK masks are build-profile-specific; they do not control init services. */
    for (size_t i = 0; i < sizeof(kDebloatDirs) / sizeof(kDebloatDirs[0]); ++i) {
        if (kDebloatDirs[i] != NULL) {
            bind_override("/empty_dir", kDebloatDirs[i]);
        }
    }
#endif
#endif

#ifdef ENABLE_TMPFS_COMPRESSED_APK_OVERLAY
    /* Expose ROM gzip-wrapped Chrome/Trichrome/WebView APKs before package scan. */
    expose_compressed_google_apks();
#endif

    /* Runtime overrides injected via Editable Pre-Init (/pre_init.conf & /pre_init_hook.sh) */
    {
        FILE *pcf = fopen("/pre_init.conf", "r");
        if (pcf) {
            char line[512];
            while (fgets(line, sizeof(line), pcf)) {
                size_t len = strlen(line);
                while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
                    line[--len] = '\0';
                }
                if (len == 0 || line[0] == '#') continue;
                if (strncmp(line, "disable_rc=", 11) == 0 && line[11] != '\0') {
                    bind_override("/rc_disabled.rc", line + 11);
                } else if (strncmp(line, "hide_apk=", 9) == 0 && line[9] != '\0') {
                    bind_override("/empty_dir", line + 9);
                }
            }
            fclose(pcf);
            kmsg("<6>[PRE_INIT] Applied runtime overrides from /pre_init.conf\n");
        }
        if (access("/pre_init_hook.sh", X_OK) == 0) {
            pid_t hpid = fork();
            if (hpid == 0) {
                char *h_argv[] = { "/system/bin/sh", "/pre_init_hook.sh", NULL };
                execve("/system/bin/sh", h_argv, envp);
                _exit(127);
            } else if (hpid > 0) {
                int hwst = 0;
                while (waitpid(hpid, &hwst, 0) < 0 && errno == EINTR) {}
            }
        }
    }

    /* Spawn /input_bridge in background cleanly after synchronous mounts */
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        char *ib_argv[] = { "/input_bridge", NULL };
        execve("/input_bridge", ib_argv, envp);
        _exit(127);
    }

    kmsg("<6>[PRE_INIT] CRNG seeded, rc overrides active, input_bridge spawned\n");
    return 0;
}
