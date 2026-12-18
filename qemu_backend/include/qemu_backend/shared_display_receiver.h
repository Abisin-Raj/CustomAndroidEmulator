#pragma once

#include <QByteArray>
#include <QMutex>
#include <QObject>
#include <QString>
#include <atomic>
#include <cstdint>
#include <thread>

namespace qemu_backend {

struct SharedD3DFrameInfo {
    uint64_t handle0 = 0;
    uint64_t handle1 = 0;
    uint32_t frontIndex = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t generation = 0;
    uint32_t adapterLuidLow = 0;
    int32_t adapterLuidHigh = 0;
    uint32_t seq = 0;
    uint64_t timestampUs = 0;
};

class SharedDisplayReceiver : public QObject {
    Q_OBJECT
public:
    static constexpr uint32_t kShmMagic = 0x5153484DU; // 'QSHM'
    static constexpr uint32_t kShmVersion = 2U;
    static constexpr uint32_t kModeBgra = 0U;
    static constexpr uint32_t kModeD3D11 = 1U;
    static constexpr uint32_t kPixelOffset = 4096U;
    static constexpr uint32_t kMaxPixelBytes = 32U * 1024U * 1024U;
    static constexpr uint32_t kTotalBytes = kPixelOffset + kMaxPixelBytes;

    explicit SharedDisplayReceiver(QObject* parent = nullptr);
    ~SharedDisplayReceiver() override;

    QString start(const QString& mappingName = QString());
    void stop();

    QString mappingName() const { return m_mappingName; }
    bool isActive() const { return m_active.load(std::memory_order_acquire); }

    void setConsumerZeroCopyActive(bool active);
    bool isConsumerZeroCopyActive() const;

    bool takeLatestD3DFrame(SharedD3DFrameInfo& out);
    bool takeLatestBgraFrame(int& width, int& height, int& stride, QByteArray& pixels);

    static QString makeEventName(const QString& mappingName);

signals:
    void d3dFrameAvailable();
    void bgraFrameAvailable();

private:
    void workerLoop();

    QString m_mappingName;
    void* m_mappingHandle = nullptr;
    void* m_eventHandle = nullptr;
    void* m_view = nullptr;

    std::atomic<bool> m_active{false};
    std::atomic<bool> m_stopRequested{false};
    std::atomic<bool> m_zeroCopyConfirmed{false};
    std::atomic<bool> m_d3dNotifyPending{false};
    std::atomic<bool> m_bgraNotifyPending{false};

    mutable QMutex m_mailboxMutex;
    SharedD3DFrameInfo m_latestD3d;
    bool m_hasLatestD3d = false;
    QByteArray m_latestBgraPixels;
    int m_latestBgraWidth = 0;
    int m_latestBgraHeight = 0;
    int m_latestBgraStride = 0;

    std::thread m_worker;
};

} // namespace qemu_backend
