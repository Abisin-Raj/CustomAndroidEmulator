#include "qemu_backend/shared_display_receiver.h"
#include "core/logger.h"

#include <QCoreApplication>
#include <QMutexLocker>
#include <cstddef>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace qemu_backend {

namespace {

struct alignas(8) RawSharedHeader {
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

static_assert(sizeof(RawSharedHeader) == 80, "Shared header layout must match QEMU");
static_assert(offsetof(RawSharedHeader, disable_2d_readback) == 36, "Readback offset mismatch");
static_assert(offsetof(RawSharedHeader, generation) == 48, "Generation offset mismatch");
static_assert(offsetof(RawSharedHeader, d3d_handles) == 56, "D3D handles offset mismatch");

std::atomic<uint64_t> g_mappingCounter{1};

} // namespace

SharedDisplayReceiver::SharedDisplayReceiver(QObject* parent)
    : QObject(parent) {}

SharedDisplayReceiver::~SharedDisplayReceiver() {
    stop();
}

QString SharedDisplayReceiver::makeEventName(const QString& mappingName) {
    return mappingName + QStringLiteral("_evt");
}

QString SharedDisplayReceiver::start(const QString& mappingName) {
#ifndef _WIN32
    Q_UNUSED(mappingName);
    return {};
#else
    stop();

    const QString name = mappingName.trimmed().isEmpty()
                             ? QStringLiteral("Local\\CAE_Dpy_%1_%2")
                                   .arg(QCoreApplication::applicationPid())
                                   .arg(g_mappingCounter.fetch_add(1, std::memory_order_relaxed))
                             : mappingName.trimmed();
    const QString evtName = makeEventName(name);
    const std::wstring mapW = name.toStdWString();
    const std::wstring evtW = evtName.toStdWString();

    HANDLE hMap = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                     0, kTotalBytes, mapW.c_str());
    if (!hMap) {
        LOG_QEMU_WARN("SharedDisplayReceiver: CreateFileMappingW('{}') failed ({})",
                      name.toStdString(), GetLastError());
        return {};
    }

    void* view = MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, kTotalBytes);
    if (!view) {
        LOG_QEMU_WARN("SharedDisplayReceiver: MapViewOfFile('{}') failed ({})",
                      name.toStdString(), GetLastError());
        CloseHandle(hMap);
        return {};
    }

    auto* hdr = static_cast<RawSharedHeader*>(view);
    std::memset(hdr, 0, sizeof(*hdr));
    hdr->magic = kShmMagic;
    hdr->version = kShmVersion;
    hdr->mode = kModeBgra;
    MemoryBarrier();

    HANDLE hEvt = CreateEventW(nullptr, FALSE, FALSE, evtW.c_str());
    if (!hEvt) {
        LOG_QEMU_WARN("SharedDisplayReceiver: CreateEventW('{}') failed ({})",
                      evtName.toStdString(), GetLastError());
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        return {};
    }

    m_mappingName = name;
    m_mappingHandle = hMap;
    m_view = view;
    m_eventHandle = hEvt;
    m_stopRequested.store(false, std::memory_order_release);
    m_zeroCopyConfirmed.store(false, std::memory_order_release);
    m_d3dNotifyPending.store(false, std::memory_order_release);
    m_bgraNotifyPending.store(false, std::memory_order_release);
    {
        QMutexLocker locker(&m_mailboxMutex);
        m_latestD3d = SharedD3DFrameInfo{};
        m_hasLatestD3d = false;
        m_latestBgraPixels.clear();
        m_latestBgraWidth = 0;
        m_latestBgraHeight = 0;
        m_latestBgraStride = 0;
    }
    m_active.store(true, std::memory_order_release);
    m_worker = std::thread(&SharedDisplayReceiver::workerLoop, this);
    LOG_QEMU_INFO("SharedDisplayReceiver: Ready on '{}' (event '{}')",
                  name.toStdString(), evtName.toStdString());
    return name;
#endif
}

void SharedDisplayReceiver::stop() {
    m_stopRequested.store(true, std::memory_order_release);
    m_active.store(false, std::memory_order_release);
    m_zeroCopyConfirmed.store(false, std::memory_order_release);

#ifdef _WIN32
    if (m_view) {
        auto* hdr = static_cast<RawSharedHeader*>(m_view);
        __atomic_store_n(&hdr->disable_2d_readback, 0U, __ATOMIC_RELEASE);
    }
    if (m_eventHandle) {
        SetEvent(static_cast<HANDLE>(m_eventHandle));
    }
#endif
    if (m_worker.joinable()) {
        m_worker.join();
    }
#ifdef _WIN32
    if (m_view) {
        UnmapViewOfFile(m_view);
        m_view = nullptr;
    }
    if (m_mappingHandle) {
        CloseHandle(static_cast<HANDLE>(m_mappingHandle));
        m_mappingHandle = nullptr;
    }
    if (m_eventHandle) {
        CloseHandle(static_cast<HANDLE>(m_eventHandle));
        m_eventHandle = nullptr;
    }
#endif
    m_mappingName.clear();
}

void SharedDisplayReceiver::setConsumerZeroCopyActive(bool active) {
    m_zeroCopyConfirmed.store(active, std::memory_order_release);
#ifdef _WIN32
    if (m_view) {
        auto* hdr = static_cast<RawSharedHeader*>(m_view);
        __atomic_store_n(&hdr->disable_2d_readback, active ? 1U : 0U, __ATOMIC_RELEASE);
    }
#endif
}

bool SharedDisplayReceiver::isConsumerZeroCopyActive() const {
    return m_zeroCopyConfirmed.load(std::memory_order_acquire);
}

bool SharedDisplayReceiver::takeLatestD3DFrame(SharedD3DFrameInfo& out) {
    QMutexLocker locker(&m_mailboxMutex);
    m_d3dNotifyPending.store(false, std::memory_order_release);
    if (!m_hasLatestD3d) {
        return false;
    }
    out = m_latestD3d;
    m_hasLatestD3d = false;
    return true;
}

bool SharedDisplayReceiver::takeLatestBgraFrame(int& width, int& height, int& stride,
                                                QByteArray& pixels) {
    QMutexLocker locker(&m_mailboxMutex);
    m_bgraNotifyPending.store(false, std::memory_order_release);
    if (m_latestBgraPixels.isEmpty() || m_latestBgraWidth <= 0 || m_latestBgraHeight <= 0) {
        return false;
    }
    width = m_latestBgraWidth;
    height = m_latestBgraHeight;
    stride = m_latestBgraStride;
    pixels = std::move(m_latestBgraPixels);
    m_latestBgraWidth = 0;
    m_latestBgraHeight = 0;
    m_latestBgraStride = 0;
    return true;
}

void SharedDisplayReceiver::workerLoop() {
#ifdef _WIN32
    if (!m_view || !m_eventHandle) {
        return;
    }
    auto* hdr = static_cast<RawSharedHeader*>(m_view);
    const auto* pixelBase = static_cast<const uint8_t*>(m_view) + kPixelOffset;
    HANDLE hEvt = static_cast<HANDLE>(m_eventHandle);
    uint32_t lastSeq = 0;

    while (!m_stopRequested.load(std::memory_order_acquire)) {
        const DWORD wr = WaitForSingleObject(hEvt, 50);
        if (m_stopRequested.load(std::memory_order_acquire)) {
            break;
        }
        (void)wr;

        if (__atomic_load_n(&hdr->magic, __ATOMIC_ACQUIRE) != kShmMagic ||
            __atomic_load_n(&hdr->version, __ATOMIC_ACQUIRE) != kShmVersion) {
            continue;
        }

        const uint32_t seq1 = __atomic_load_n(&hdr->seq, __ATOMIC_ACQUIRE);
        if (seq1 == 0 || seq1 == lastSeq) {
            continue;
        }

        RawSharedHeader snap{};
        std::memcpy(&snap, hdr, sizeof(snap));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        const uint32_t seq2 = __atomic_load_n(&hdr->seq, __ATOMIC_ACQUIRE);
        if (seq1 != seq2) {
            // Writer is actively updating; loop around without Wait to grab latest cleanly.
            continue;
        }

        if (snap.mode == kModeD3D11) {
            const uint32_t idx = snap.front_index & 1U;
            if (snap.width > 0 && snap.height > 0 && snap.d3d_handles[idx] != 0) {
                SharedD3DFrameInfo info;
                info.handle0 = snap.d3d_handles[0];
                info.handle1 = snap.d3d_handles[1];
                info.frontIndex = idx;
                info.width = snap.width;
                info.height = snap.height;
                info.generation = snap.generation;
                info.adapterLuidLow = snap.adapter_luid_low;
                info.adapterLuidHigh = snap.adapter_luid_high;
                info.seq = seq2;
                info.timestampUs = snap.timestamp_us;

                {
                    QMutexLocker locker(&m_mailboxMutex);
                    m_latestD3d = info;
                    m_hasLatestD3d = true;
                }
                lastSeq = seq2;
                if (!m_d3dNotifyPending.exchange(true, std::memory_order_acq_rel)) {
                    emit d3dFrameAvailable();
                }
            }
        } else if (snap.mode == kModeBgra) {
            if (snap.width > 0 && snap.height > 0 && snap.stride >= snap.width * 4U) {
                const uint64_t totalBytes64 =
                    static_cast<uint64_t>(snap.stride) * static_cast<uint64_t>(snap.height);
                if (totalBytes64 > 0 && totalBytes64 <= kMaxPixelBytes) {
                    QByteArray pixels(static_cast<qsizetype>(totalBytes64), Qt::Uninitialized);
                    std::memcpy(pixels.data(), pixelBase, static_cast<size_t>(totalBytes64));
                    __atomic_thread_fence(__ATOMIC_ACQUIRE);
                    if (__atomic_load_n(&hdr->seq, __ATOMIC_ACQUIRE) != seq2) {
                        continue;
                    }
                    // Convert BGRA (Pixman x8r8g8b8 in little-endian memory) to RGBA for CPU fallback
                    const int w = static_cast<int>(snap.width);
                    const int h = static_cast<int>(snap.height);
                    const int stride = static_cast<int>(snap.stride);
                    auto* dst = reinterpret_cast<uint8_t*>(pixels.data());
                    for (int y = 0; y < h; ++y) {
                        uint8_t* row = dst + static_cast<size_t>(y) * static_cast<size_t>(stride);
                        for (int x = 0; x < w; ++x) {
                            const uint8_t b = row[x * 4 + 0];
                            row[x * 4 + 0] = row[x * 4 + 2];
                            row[x * 4 + 2] = b;
                            row[x * 4 + 3] = 0xFF;
                        }
                    }
                    {
                        QMutexLocker locker(&m_mailboxMutex);
                        m_latestBgraPixels = std::move(pixels);
                        m_latestBgraWidth = w;
                        m_latestBgraHeight = h;
                        m_latestBgraStride = stride;
                    }
                    lastSeq = seq2;
                    if (!m_bgraNotifyPending.exchange(true, std::memory_order_acq_rel)) {
                        emit bgraFrameAvailable();
                    }
                }
            }
        }
    }
#endif
}

} // namespace qemu_backend
