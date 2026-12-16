#include "boot_assets/pre_init_config.h"
#include "boot_assets/ramdisk_editor.h"
#include "core/adb_command_db.h"
#include "image_converter/super_unpacker.h"
#include "launcher/src/android_task_manager.h"
#include "launcher/src/detached_display_window.h"
#include "launcher/src/display_viewport.h"
#include "launcher/src/windows_notification_bridge.h"
#include "qemu_backend/qemu_arguments.h"
#include "virtual_machine/gpt_disk_builder.h"
#include "virtual_machine/navigation_path_runner.h"
#include "virtual_machine/storage_health_checker.h"
#include "virtual_machine/vm_configuration_builder.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

void require(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

void testStorageHealthAndGpt() {
    QTemporaryDir tmp;
    require(tmp.isValid(), "temp dir failed");
    const std::filesystem::path dir(tmp.path().toStdString());

    // Create dummy system.img with ext4 magic 0xEF53 at 1024 + 0x38
    const std::filesystem::path sysImg = dir / "system.img";
    {
        std::vector<uint8_t> raw(2 * 1024 * 1024, 0);
        raw[1024 + 0x38] = 0x53;
        raw[1024 + 0x39] = 0xEF;
        std::ofstream out(sysImg, std::ios::binary);
        out.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
    }

    QList<StorageHealthChecker::StorageIssue> issues;
    require(StorageHealthChecker::inspectRawDiskImage(QString::fromStdString(sysImg.string()), &issues),
            "ext4 raw inspection should pass");

    const std::filesystem::path gptPath = dir / "base_emmc.img";
    std::string gptErr;
    require(GptDiskBuilder::buildRawGptDisk(gptPath, {{"system", sysImg, 4}, {"userdata", {}, 4}}, &gptErr),
            "GptDiskBuilder should create valid GPT raw disk");

    QList<StorageHealthChecker::StorageIssue> gptIssues;
    require(StorageHealthChecker::inspectRawDiskImage(QString::fromStdString(gptPath.string()), &gptIssues),
            "GPT raw inspection should detect EFI PART header");

    const auto bakRes = StorageHealthChecker::backupImage(QString::fromStdString(gptPath.string()));
    require(bakRes.success && QFileInfo::exists(bakRes.backupPath),
            "StorageHealthChecker::backupImage failed");

    // Orphan session cleanup
    const QString orphan = tmp.filePath("session_overlay_test.qcow2");
    {
        QFile f(orphan);
        require(f.open(QIODevice::WriteOnly), "create orphan file");
        f.write("dummy", 5);
    }
    qint64 freed = 0;
    require(StorageHealthChecker::cleanOrphanSessions({orphan}, &freed) == 1 && freed == 5,
            "cleanOrphanSessions did not remove orphan");
}

void testRamdiskEditorAndPreInit() {
    QTemporaryDir tmp;
    require(tmp.isValid(), "temp dir failed");
    const std::filesystem::path dir(tmp.path().toStdString());

    // Build minimal CPIO archive in memory, save as .gz, reload, edit, restore .bak
    boot_assets::RamdiskEditor editor;
    editor.upsertTextFile("init.rc", "on early-init\n    start ueventd\n", 0100750);
    editor.upsertTextFile("fstab.qcom", "/dev/block/vda /system ext4 ro wait\n", 0100644);

    const std::filesystem::path ramdiskGz = dir / "boot_ramdisk.gz";
    std::string err;
    require(editor.saveToGzipFile(ramdiskGz, false, &err), "saveToGzipFile initial failed");

    boot_assets::RamdiskEditor reloaded;
    require(reloaded.loadFromGzipFile(ramdiskGz, &err), "loadFromGzipFile failed");
    require(reloaded.findEntry("init.rc") != nullptr && reloaded.findEntry("fstab.qcom") != nullptr,
            "missing entries after CPIO gzip round-trip");

    boot_assets::PreInitConfig preCfg;
    preCfg.executionMode = "virtio_universal";
    preCfg.graphicsProfile = "virgl";
    preCfg.disabledRcPaths = {"/vendor/etc/init/qcrild.rc"};
    preCfg.hiddenApkDirs = {"/system/app/Camera"};
    const auto parsedPre = boot_assets::PreInitConfig::fromPreInitConfText(preCfg.toPreInitConfText());
    require(parsedPre.executionMode == "virtio_universal" &&
                parsedPre.disabledRcPaths.size() == 1 &&
                parsedPre.hiddenApkDirs.size() == 1,
            "PreInitConfig round-trip mismatch");

    const std::string mergedProps = boot_assets::PreInitConfig::applyPropertyOverridesToBuildProp(
        "ro.product.model=Phone\ndebug.sf.latch_unsignaled=0\n",
        {{"debug.sf.latch_unsignaled", "1"}, {"ro.custom.prop", "ok"}});
    require(mergedProps.find("debug.sf.latch_unsignaled=1") != std::string::npos &&
                mergedProps.find("ro.custom.prop=ok") != std::string::npos &&
                mergedProps.find("ro.product.model=Phone") != std::string::npos,
            "applyPropertyOverridesToBuildProp failed");

    reloaded.upsertTextFile("pre_init.conf", preCfg.toPreInitConfText(), 0100644);
    require(reloaded.saveToGzipFile(ramdiskGz, true, &err), "saveToGzipFile with backup failed");
    require(std::filesystem::exists(dir / "boot_ramdisk.gz.bak"), "backup .bak missing");

    boot_assets::RamdiskEditor afterInject;
    require(afterInject.loadFromGzipFile(ramdiskGz, &err), "reload after inject failed");
    require(afterInject.findEntry("pre_init.conf") != nullptr, "pre_init.conf missing in ramdisk");

    require(boot_assets::RamdiskEditor::restoreBackup(ramdiskGz, &err), "restoreBackup failed");
    boot_assets::RamdiskEditor restored;
    require(restored.loadFromGzipFile(ramdiskGz, &err), "reload after restore failed");
    require(restored.findEntry("pre_init.conf") == nullptr, "restored backup should not have pre_init.conf");

    require(boot_assets::RamdiskEditor::validateFstabSyntax("/dev/block/vda /system ext4 ro wait\n"),
            "valid fstab rejected");
    require(!boot_assets::RamdiskEditor::validateFstabSyntax("broken line\n"),
            "invalid fstab accepted");

    // Vendor HAL scanner
    const std::filesystem::path vendorInit = dir / "vendor" / "etc" / "init";
    std::filesystem::create_directories(vendorInit);
    { std::ofstream(vendorInit / "qcrild.rc") << "service qcrild\n"; }
    { std::ofstream(vendorInit / "unrelated.rc") << "service foo\n"; }
    const auto scanned = boot_assets::PreInitConfig::scanVendorInitForHardwareHals(dir / "vendor");
    require(scanned.size() == 1 && scanned[0].find("qcrild.rc") != std::string::npos,
            "vendor HAL scanner failed");
}

void testSparseUnpacker() {
    QTemporaryDir tmp;
    require(tmp.isValid(), "temp dir failed");
    const std::filesystem::path sparsePath(tmp.filePath("sparse.img").toStdString());
    const std::filesystem::path rawPath(tmp.filePath("raw.img").toStdString());

    // Build 1-block sparse image (4096 bytes filled with 0xAB)
    struct {
        uint32_t magic = 0xED26FF3Au;
        uint16_t maj = 1, min = 0, fhs = 28, chs = 12;
        uint32_t blkSz = 4096, totalBlks = 1, totalChunks = 1, csum = 0;
    } sh;
    struct {
        uint16_t type = 0xCAC2u, res = 0;
        uint32_t chunkSz = 1, totalSz = 16;
    } ch;
    uint32_t fill = 0xABABABABu;
    {
        std::ofstream out(sparsePath, std::ios::binary);
        out.write(reinterpret_cast<const char*>(&sh), sizeof(sh));
        out.write(reinterpret_cast<const char*>(&ch), sizeof(ch));
        out.write(reinterpret_cast<const char*>(&fill), sizeof(fill));
    }
    require(SuperUnpacker::isSparseImage(sparsePath), "isSparseImage failed");
    std::string err;
    require(SuperUnpacker::unsparseToRaw(sparsePath, rawPath, &err), "unsparseToRaw failed");
    require(std::filesystem::file_size(rawPath) == 4096, "unsparsed size mismatch");
}

void testAdbCommandDb() {
    QTemporaryDir tmp;
    require(tmp.isValid(), "temp dir failed");
    core::AdbCommandDb db(tmp.filePath("test_adb.db"));
    QString err;
    require(db.initialize(&err), "AdbCommandDb::initialize failed");
    require(!db.allCommands().isEmpty(), "built-in ADB commands were not seeded");

    core::AdbCommandEntry custom;
    custom.name = QStringLiteral("Custom Inspect");
    custom.category = QStringLiteral("Custom");
    custom.commandTemplate = QStringLiteral("dumpsys package {package}");
    require(db.upsertCommand(custom, &err) && custom.id > 0, "upsertCommand failed");
    require(db.search(QStringLiteral("Custom Inspect")).size() == 1, "search custom failed");
    require(db.removeCommand(custom.id, &err), "removeCommand failed");

    const QStringList ph = core::AdbCommandDb::extractPlaceholders(QStringLiteral("wm size {w}x{h} && {w}"));
    require(ph.size() == 2 && ph[0] == "w" && ph[1] == "h", "extractPlaceholders failed");
    const QString sub = core::AdbCommandDb::substitutePlaceholders(
        QStringLiteral("am force-stop {package}"), {{QStringLiteral("package"), QStringLiteral("com.example")}});
    require(sub == QStringLiteral("am force-stop com.example"), "substitutePlaceholders failed");
}

void testTaskManagerAndNotifications() {
    qint64 totalKb = 0, availKb = 0;
    QString load;
    QList<AndroidTaskManager::ProcessEntry> procs;
    const QString sample = QStringLiteral(
        "MEM 4096000 2048000\n"
        "LOAD 0.42 0.35 0.20 1/120 444\n"
        "PROC 100 S 1234 51200 system_server\n"
        "PROC 200 R 56 12800 com.android.systemui\n"
        "PROC_STAT_END\n");
    require(AndroidTaskManager::parseProcStatSnapshot(sample, totalKb, availKb, load, procs),
            "parseProcStatSnapshot failed");
    require(totalKb == 4096000 && availKb == 2048000 && procs.size() == 2 &&
                procs[0].name == QStringLiteral("system_server"),
            "parsed PROC_STAT values mismatch");

    WindowsNotificationBridge bridge;
    bridge.setCooldownMs(1500);
    WindowsNotificationBridge::GuestNotification notif;
    require(WindowsNotificationBridge::parseNotificationJsonLine(
                R"({"type":"posted","pkg":"com.chat.app","key":"k1","ongoing":false,"title":"Hello","text":"World","ts":1000})",
                notif),
            "parseNotificationJsonLine failed");
    require(bridge.shouldEmitNotification(notif, 1000), "first notification should emit");
    require(!bridge.shouldEmitNotification(notif, 1500), "cooldown should suppress burst");
    require(bridge.shouldEmitNotification(notif, 3000), "notification after cooldown should emit");

    notif.packageName = QStringLiteral("com.android.systemui");
    require(!bridge.shouldEmitNotification(notif, 5000), "muted package should be suppressed");
}

void testNavigationPathsAndDetachableDisplay() {
    const QPoint pt = NavigationPathRunner::scaleNormalizedPoint(0.5, 0.5, 720, 1560);
    require(pt.x() >= 359 && pt.x() <= 360 && pt.y() >= 779 && pt.y() <= 780,
            "scaleNormalizedPoint mismatch");

    const QString xml = QStringLiteral(
        "<hierarchy><node text=\"Allow\" resource-id=\"com.android:id/allow_btn\" "
        "bounds=\"[100,200][300,400]\"/></hierarchy>");
    QPoint center;
    require(NavigationPathRunner::findUiNodeCenterInXml(xml, QStringLiteral("allow_btn"), center),
            "findUiNodeCenterInXml failed");
    require(center == QPoint(200, 300), "UI node center mismatch");

    NavigationPathRunner::NavigationPath p;
    p.id = QStringLiteral("test_path");
    p.name = QStringLiteral("Test");
    p.trigger = QStringLiteral("after_boot");
    p.steps = {{NavigationPathRunner::StepType::NormalizedTap, QString(), 0.25, 0.75, 0.5, 0.5, 100, 3000}};
    NavigationPathRunner::NavigationPath p2;
    require(NavigationPathRunner::parsePathJson(NavigationPathRunner::serializePathJson(p), p2),
            "NavigationPath JSON round-trip failed");
    require(p2.steps.size() == 1 && p2.trigger == QStringLiteral("after_boot"),
            "NavigationPath fields mismatch");

    DisplayViewport vp;
    QByteArray pixels(16 * 32 * 4, 0);
    for (int i = 0; i < 16 * 32; ++i) {
        pixels[i * 4 + 0] = 40;
        pixels[i * 4 + 1] = 160;
        pixels[i * 4 + 2] = 90;
        pixels[i * 4 + 3] = 0; // Simulate X=0 from QEMU/DRM
    }
    vp.updateFramebufferBytes(16, 32, 16 * 4, pixels);
    require(vp.displayedFrameCount() == 1 && vp.framebufferSize() == QSize(16, 32),
            "DisplayViewport frame count/size mismatch");

    DetachedDisplayWindow detached;
    require((detached.windowFlags() & Qt::FramelessWindowHint) != 0,
            "DetachedDisplayWindow should be frameless borderless");
    require(!detached.isSidebarExpanded(),
            "DetachedDisplayWindow sidebar should default to folded (>> visible)");
    detached.attachViewport(&vp);
    require(vp.isBorderlessMode(), "DisplayViewport should enable borderless mode when detached");
    detached.show();
    QCoreApplication::processEvents();
    const QImage grabbed = detached.grab().toImage();
    require(grabbed.pixelColor(0, 0).alpha() == 0,
            "DetachedDisplayWindow outer corner should remain transparent");
    require(grabbed.pixelColor(5, grabbed.height() / 2).alpha() == 255,
            "DetachedDisplayWindow thicker bezel must be solid opaque");
    require(grabbed.pixelColor(grabbed.width() / 3, grabbed.height() / 2).alpha() == 255,
            "DetachedDisplayWindow screen must remain opaque even when incoming X byte is 0");
    detached.setSidebarExpanded(true);
    require(detached.isSidebarExpanded(), "DetachedDisplayWindow sidebar failed to unfold");
    detached.setSidebarExpanded(false);
    require(!detached.isSidebarExpanded(), "DetachedDisplayWindow sidebar failed to fold");
    require(detached.takeViewport() == &vp, "DetachedDisplayWindow attach/take failed");
    require(!vp.isBorderlessMode(), "DisplayViewport should restore docked mode on takeViewport");
    vp.setParent(nullptr);
}

void testDualModeVmConfig() {
    QTemporaryDir tmp;
    require(tmp.isValid(), "temp dir failed");
    const std::filesystem::path romDir(tmp.path().toStdString());
    {
        std::ofstream(romDir / "base_emmc.img") << "dummy";
        std::ofstream(romDir / "persistent.qcow2") << "dummy";
        std::ofstream(romDir / "boot_config.json")
            << R"({"version":2,"execution_mode":"virtio_universal"})";
    }
    VmLaunchOptions opts;
    opts.graphicsMode = "angle_d3d11";
    opts.coldBoot = false;
    opts.snapshotOverlayPath = (romDir / "persistent.qcow2").string();
    VmProfile profile;
    profile.name = "generic_arm64";
    const auto params = VmConfigurationBuilder::build(romDir, profile, "k", "r", opts);
    require(params.executionMode == "virtio_universal" && params.useVirtioBlk &&
                !params.diskImagePath.empty(),
            "Option B virtio_universal did not enable virtio-blk");
    const QString args = QemuArguments::build(params).join(" ");
    require(args.contains("virtio-blk-pci,drive=emmc0") && args.contains("hostfwd=tcp::7779-:7779"),
            "QemuArguments missing virtio-blk-pci or notification port forward");
}

} // namespace

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    try {
        testStorageHealthAndGpt();
        testRamdiskEditorAndPreInit();
        testSparseUnpacker();
        testAdbCommandDb();
        testTaskManagerAndNotifications();
        testNavigationPathsAndDetachableDisplay();
        testDualModeVmConfig();
        std::cout << "PASS: test_nextgen_features (all 7 suites passed)\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
