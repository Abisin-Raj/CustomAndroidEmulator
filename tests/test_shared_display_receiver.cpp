#include "core/config_manager.h"
#include "qemu_backend/qemu_arguments.h"
#include "qemu_backend/shared_display_receiver.h"

#include <QCoreApplication>
#include <QSignalSpy>
#include <QTest>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

void require(bool cond, const char* msg) {
    if (!cond) {
        qFatal("Test failed: %s", msg);
    }
}

struct RawHeaderCheck {
    uint32_t magic;
    uint32_t version;
    volatile uint32_t seq;
    uint32_t mode;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t front_index;
    uint32_t flip_y;
    volatile uint32_t disable_2d_readback;
    uint32_t adapter_luid_low;
    int32_t adapter_luid_high;
    uint64_t generation;
    uint64_t d3d_handles[2];
    uint64_t timestamp_us;
};

void testTcgTbSizeArguments() {
    QemuConfigParameters p;
    p.smp = "4";
    p.enableMttcg = true;
    p.tcgTbSizeMb = 1024;
    QStringList args = QemuArguments::build(p);
    require(args.contains("tcg,thread=multi,tb-size=1024"),
            "Expected MTTCG args to include tb-size=1024");

    p.tcgTbSizeMb = 2048;
    args = QemuArguments::build(p);
    require(args.contains("tcg,thread=multi,tb-size=2048"),
            "Expected MTTCG args to include tb-size=2048");

    p.enableMttcg = false;
    p.smp = "1";
    p.tcgTbSizeMb = 1024;
    args = QemuArguments::build(p);
    require(args.contains("tcg,tb-size=1024"),
            "Expected single-core TCG args to include tb-size=1024");
}

void testConfigManagerTcgAndFrameGen() {
    const int origTb = core::ConfigManager::getTcgTbSizeMb();
    const int origFg = core::ConfigManager::getFrameGenMode();

    core::ConfigManager::setTcgTbSizeMb(2048);
    require(core::ConfigManager::getTcgTbSizeMb() == 2048, "tb_size=2048 roundtrip");
    core::ConfigManager::setTcgTbSizeMb(999); // invalid falls back to 1024
    require(core::ConfigManager::getTcgTbSizeMb() == 1024, "invalid tb_size normalized to 1024");

    core::ConfigManager::setFrameGenMode(2);
    require(core::ConfigManager::getFrameGenMode() == 2, "frameGenMode=2 roundtrip");
    core::ConfigManager::setFrameGenMode(99);
    require(core::ConfigManager::getFrameGenMode() == 0, "invalid frameGenMode normalized to 0");

    core::ConfigManager::setTcgTbSizeMb(origTb);
    core::ConfigManager::setFrameGenMode(origFg);
}

#ifdef _WIN32
void testSharedDisplayReceiverWin32() {
    qemu_backend::SharedDisplayReceiver rx;
    QSignalSpy d3dSpy(&rx, &qemu_backend::SharedDisplayReceiver::d3dFrameAvailable);
    QSignalSpy bgraSpy(&rx, &qemu_backend::SharedDisplayReceiver::bgraFrameAvailable);

    const QString mapName = rx.start();
    require(!mapName.isEmpty(), "SharedDisplayReceiver::start must return mapping name");
    require(rx.isActive(), "SharedDisplayReceiver must report active");

    const std::wstring mapW = mapName.toStdWString();
    const std::wstring evtW = qemu_backend::SharedDisplayReceiver::makeEventName(mapName).toStdWString();

    HANDLE hMap = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mapW.c_str());
    require(hMap != nullptr, "Writer must be able to open SHM mapping");
    void* view = MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0,
                               qemu_backend::SharedDisplayReceiver::kTotalBytes);
    require(view != nullptr, "Writer must be able to map view");
    HANDLE hEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, evtW.c_str());
    require(hEvt != nullptr, "Writer must be able to open SHM event");

    auto* hdr = static_cast<RawHeaderCheck*>(view);
    auto* px = static_cast<uint8_t*>(view) + qemu_backend::SharedDisplayReceiver::kPixelOffset;
    require(hdr->magic == qemu_backend::SharedDisplayReceiver::kShmMagic, "Magic initialized");
    require(hdr->version == qemu_backend::SharedDisplayReceiver::kShmVersion, "Version initialized");
    require(hdr->disable_2d_readback == 0, "disable_2d_readback initially 0");

    // 1. Verify BGRA -> RGBA conversion on early 2D fallback frame
    // BGRA input: B=0x11, G=0x22, R=0x33, A=0x00
    px[0] = 0x11; px[1] = 0x22; px[2] = 0x33; px[3] = 0x00;
    hdr->mode = qemu_backend::SharedDisplayReceiver::kModeBgra;
    hdr->width = 1;
    hdr->height = 1;
    hdr->stride = 4;
    MemoryBarrier();
    __atomic_store_n(&hdr->seq, 1U, __ATOMIC_RELEASE);
    SetEvent(hEvt);

    require(QTest::qWaitFor([&]() { return bgraSpy.count() >= 1; }, 2000),
            "Timed out waiting for BGRA frame signal");
    int w = 0, h = 0, stride = 0;
    QByteArray outPx;
    require(rx.takeLatestBgraFrame(w, h, stride, outPx), "takeLatestBgraFrame failed");
    require(w == 1 && h == 1 && stride == 4 && outPx.size() == 4, "Unexpected BGRA dims");
    const auto* u = reinterpret_cast<const uint8_t*>(outPx.constData());
    require(u[0] == 0x33 && u[1] == 0x22 && u[2] == 0x11 && u[3] == 0xFF,
            "BGRA to RGBA swizzle or opaque alpha failed");

    // 2. Verify D3D11 shared handle notification & disable_2d_readback handshake
    hdr->mode = qemu_backend::SharedDisplayReceiver::kModeD3D11;
    hdr->width = 720;
    hdr->height = 1560;
    hdr->stride = 720 * 4;
    hdr->front_index = 1;
    hdr->adapter_luid_low = 0x12345678U;
    hdr->adapter_luid_high = 9;
    hdr->generation = 7;
    hdr->d3d_handles[0] = 0x1001ULL;
    hdr->d3d_handles[1] = 0x2002ULL;
    hdr->timestamp_us = 424242ULL;
    MemoryBarrier();
    __atomic_store_n(&hdr->seq, 2U, __ATOMIC_RELEASE);
    SetEvent(hEvt);

    require(QTest::qWaitFor([&]() { return d3dSpy.count() >= 1; }, 2000),
            "Timed out waiting for D3D11 frame signal");
    qemu_backend::SharedD3DFrameInfo info;
    require(rx.takeLatestD3DFrame(info), "takeLatestD3DFrame failed");
    require(info.width == 720 && info.height == 1560, "D3D11 dimensions mismatch");
    require(info.frontIndex == 1 && info.handle0 == 0x1001ULL && info.handle1 == 0x2002ULL,
            "D3D11 shared handles mismatch");
    require(info.adapterLuidLow == 0x12345678U && info.adapterLuidHigh == 9 && info.generation == 7,
            "D3D11 adapter LUID or generation mismatch");

    rx.setConsumerZeroCopyActive(true);
    require(__atomic_load_n(&hdr->disable_2d_readback, __ATOMIC_ACQUIRE) == 1U,
            "disable_2d_readback should be 1 after zero-copy confirmation");

    UnmapViewOfFile(view);
    CloseHandle(hMap);
    CloseHandle(hEvt);
    rx.stop();
}
#endif

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    testTcgTbSizeArguments();
    testConfigManagerTcgAndFrameGen();
#ifdef _WIN32
    testSharedDisplayReceiverWin32();
#endif
    return 0;
}
