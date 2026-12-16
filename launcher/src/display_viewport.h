#pragma once

#include <QWidget>
#include <QImage>
#include <QPainter>
#include <QMutex>
#include <QTimer>
#include <QElapsedTimer>
#include <cstdint>

#include "hardware_keys.h"

class QOpenGLWidget;

class DisplayViewport : public QWidget {
    Q_OBJECT
public:
    explicit DisplayViewport(QWidget* parent = nullptr);
    ~DisplayViewport() override = default;

    /**
     * @brief Updates the viewport with a new raw RGBA framebuffer commit.
     */
    void updateFramebuffer(int width, int height, int stride, const uint8_t* pixels);
    void updateFramebufferBytes(int width, int height, int stride, const QByteArray& pixels);
    int displayedFrameCount() const;
    double currentFps() const;
    QSize framebufferSize() const;
    void setTargetResolution(const QSize& size);
    QSize targetResolution() const;
    QSize effectivePhoneSize() const;
    QImage currentFrameSnapshot() const;
    bool lastUpdateRanOnWidgetThread() const;
    bool isHardwareAccelerated() const { return m_glCanvas != nullptr; }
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
    friend class DisplayGlCanvas;
    bool usingGlCanvas() const { return m_glCanvas != nullptr && !m_borderlessMode; }
    void ensureGlCanvasIfNeeded();
    void scheduleRepaint();
    QSize effectivePhoneSizeLocked() const;
    QRectF phoneRectLocked(const QSize& widgetSize) const;
    void paintSurface(QPainter& painter, const QSize& widgetSize);
    QPoint mapToFramebuffer(const QPoint& pos) const;
    void onWheelScrollTick();
    void cancelWheelScroll();
    void recordFpsSample();

    QImage m_currentFrame;
    mutable QMutex m_frameMutex;
    int m_frameCount = 0;
    bool m_lastUpdateOnWidgetThread = false;
    int m_fbWidth = 0;
    int m_fbHeight = 0;
    QSize m_targetSize = QSize(720, 1560);
    bool m_renderPaused = false;
    bool m_borderlessMode = false;
    QOpenGLWidget* m_glCanvas = nullptr;
    QElapsedTimer m_fpsClock;
    int m_fpsWindowFrames = 0;
    double m_currentFps = 0.0;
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
