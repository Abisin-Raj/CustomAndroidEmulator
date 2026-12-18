#pragma once

#include <QWidget>
#include <QImage>
#include <QPainter>
#include <QMutex>
#include <QTimer>
#include <QElapsedTimer>
#include <cstdint>

#include "hardware_keys.h"
#include "qemu_backend/shared_display_receiver.h"

class DisplayD3D11RhiCanvas;

class DisplayViewport : public QWidget {
    Q_OBJECT
public:
    enum class FrameGenMode {
        Off = 0,
        X2 = 1,
        X3 = 2
    };

    explicit DisplayViewport(QWidget* parent = nullptr);
    ~DisplayViewport() override = default;

    /**
     * @brief Updates the viewport with a new raw RGBA framebuffer commit.
     */
    void updateFramebuffer(int width, int height, int stride, const uint8_t* pixels);
    void updateFramebufferBytes(int width, int height, int stride, const QByteArray& pixels);
    void updateSharedD3DFrame(const qemu_backend::SharedD3DFrameInfo& info);
    void clearSharedD3DState();

    void setFrameGenMode(FrameGenMode mode);
    FrameGenMode frameGenMode() const { return m_frameGenMode; }

    int displayedFrameCount() const;
    double currentFps() const;
    double guestFps() const;
    double outputFps() const;
    QSize framebufferSize() const;
    void setTargetResolution(const QSize& size);
    QSize targetResolution() const;
    QSize effectivePhoneSize() const;
    QImage currentFrameSnapshot() const;
    bool lastUpdateRanOnWidgetThread() const;
    bool isHardwareAccelerated() const;
    bool isD3D11ZeroCopyActive() const;
    void setRenderPaused(bool paused);
    bool isRenderPaused() const { return m_renderPaused; }
    void setBorderlessMode(bool enabled);
    bool isBorderlessMode() const { return m_borderlessMode; }
    bool saveScreenshot(const QString& filePath) const;

signals:
    void pointerEvent(int x, int y, uint8_t buttonMask);
    void keyEvent(uint32_t keysym, bool down);
    void hardwareKeyEvent(HardwareKey key, bool pressed);
    void fpsUpdated(double fps, int totalFrames);
    void zeroCopyStatusChanged(bool active);
    void telemetryUpdated(double guestFps, double outputFps, int frameGenMode,
                          bool zeroCopy, int totalFrames);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

private:
    friend class DisplayD3D11RhiCanvas;
    bool usingRhiCanvas() const;
    void ensureRhiCanvasIfNeeded();
    void updateRhiCanvasVisibility();
    void scheduleRepaint();
    QSize effectivePhoneSizeLocked() const;
    QRectF phoneRectLocked(const QSize& widgetSize) const;
    void paintSurface(QPainter& painter, const QSize& widgetSize);
    QPoint mapToFramebuffer(const QPoint& pos) const;
    void onWheelScrollTick();
    void cancelWheelScroll();
    void onGuestFrameArrived(bool zeroCopy);
    void onOutputFramePresented();
    void onFrameGenTick();
    void updateFrameGenPacing();
    void emitTelemetryIfDue(int totalFrames, bool force = false);

    QImage m_currentFrame;
    mutable QMutex m_frameMutex;
    int m_frameCount = 0;
    int m_outputFrameCount = 0;
    bool m_lastUpdateOnWidgetThread = false;
    int m_fbWidth = 0;
    int m_fbHeight = 0;
    QSize m_targetSize = QSize(720, 1560);
    bool m_renderPaused = false;
    bool m_borderlessMode = false;
    bool m_zeroCopyActive = false;
    bool m_hasSharedD3dFrame = false;
    FrameGenMode m_frameGenMode = FrameGenMode::Off;

    DisplayD3D11RhiCanvas* m_rhiCanvas = nullptr;

    QElapsedTimer m_fpsClock;
    QElapsedTimer m_guestIntervalClock;
    QElapsedTimer m_lastTelemetryClock;
    int m_guestWindowFrames = 0;
    int m_outputWindowFrames = 0;
    double m_guestFps = 0.0;
    double m_outputFps = 0.0;
    double m_guestIntervalEwmaMs = 16.67;

    QTimer* m_frameGenTimer = nullptr;
    QElapsedTimer m_subframeClock;
    int m_subframeIndex = 0;
    int m_subframeCount = 1;
    double m_currentAlpha = 1.0;

    QTimer* m_scrollTimer = nullptr;
    bool m_scrollActive = false;
    int m_scrollAnchorX = 0;
    int m_scrollCurY = 0;
    int m_scrollPendingY = 0;
    int m_scrollIdleTicks = 0;
    QPoint m_scrollPos;
    bool m_draggingWindow = false;
    QPoint m_windowDragOffset;
    bool m_leftMouseDown = false;
};
