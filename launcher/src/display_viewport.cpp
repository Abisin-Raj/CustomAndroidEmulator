#include "display_viewport.h"
#include "core/logger.h"
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QOpenGLWidget>
#include <QPainterPath>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QThread>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <cstring>

class DisplayGlCanvas : public QOpenGLWidget {
public:
    explicit DisplayGlCanvas(DisplayViewport* owner)
        : QOpenGLWidget(owner), m_owner(owner) {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setUpdateBehavior(QOpenGLWidget::PartialUpdate);
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        Q_UNUSED(event);
        QPainter painter(this);
        if (m_owner) {
            m_owner->paintSurface(painter, size());
        }
    }

private:
    DisplayViewport* m_owner = nullptr;
};

static uint32_t qtKeyToKeysym(int key) {
    switch (key) {
        case Qt::Key_Up:         return 0xff52; // XK_Up
        case Qt::Key_Down:       return 0xff54; // XK_Down
        case Qt::Key_Left:       return 0xff51; // XK_Left
        case Qt::Key_Right:      return 0xff53; // XK_Right
        case Qt::Key_Backspace:  return 0xff08; // XK_BackSpace
        case Qt::Key_Tab:        return 0xff09; // XK_Tab
        case Qt::Key_Return:
        case Qt::Key_Enter:      return 0xff0d; // XK_Return
        case Qt::Key_Escape:
        case Qt::Key_Back:       return 0xff1b; // XK_Escape -> KEY_BACK
        case Qt::Key_Delete:     return 0xffff; // XK_Delete
        case Qt::Key_Shift:      return 0xffe1; // XK_Shift_L
        case Qt::Key_CapsLock:   return 0xffe5; // XK_Caps_Lock
        case Qt::Key_VolumeUp:   return 0x1008ff13;
        case Qt::Key_VolumeDown: return 0x1008ff11;
        case Qt::Key_PowerOff:   return 0x1008ff2a;
        case Qt::Key_Home:       return 0xff50;
        case Qt::Key_Menu:       return 0xff67;
        default:
            if (key >= 0x20 && key <= 0x7e) {
                return static_cast<uint32_t>(key);
            }
            return 0;
    }
}

DisplayViewport::DisplayViewport(QWidget* parent)
    : QWidget(parent) {
    setMinimumSize(270, 480);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setStyleSheet("background: transparent; border: 0;");
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    m_fpsClock.start();

    const bool useGl =
        QGuiApplication::platformName() != QStringLiteral("offscreen") &&
        qEnvironmentVariable("CUSTOM_ANDROID_DISABLE_GL") != QStringLiteral("1");
    if (useGl) {
        m_glCanvas = new DisplayGlCanvas(this);
        m_glCanvas->setGeometry(rect());
        m_glCanvas->show();
    }

    m_scrollTimer = new QTimer(this);
    m_scrollTimer->setInterval(16);
    connect(m_scrollTimer, &QTimer::timeout, this, &DisplayViewport::onWheelScrollTick);
}

void DisplayViewport::updateFramebuffer(int width, int height, int stride, const uint8_t* pixels) {
    if (!pixels || width <= 0 || height <= 0) return;

    int totalFrames = 0;
    {
        QMutexLocker locker(&m_frameMutex);
        m_lastUpdateOnWidgetThread = QThread::currentThread() == thread();
        const bool resolutionChanged = m_fbWidth != width || m_fbHeight != height;
        m_fbWidth = width;
        m_fbHeight = height;
        if (m_currentFrame.width() != width || m_currentFrame.height() != height ||
            m_currentFrame.format() != QImage::Format_RGBA8888) {
            m_currentFrame = QImage(width, height, QImage::Format_RGBA8888);
        }
        const int copyBytes = std::min(stride, static_cast<int>(m_currentFrame.bytesPerLine()));
        for (int y = 0; y < height; ++y) {
            uint8_t* dst = m_currentFrame.scanLine(y);
            std::memcpy(dst, pixels + (y * stride), copyBytes);
            uint32_t* d32 = reinterpret_cast<uint32_t*>(dst);
            for (int x = 0; x < width; ++x) {
                d32[x] |= 0xFF000000U;
            }
        }
        m_frameCount++;
        totalFrames = m_frameCount;

        if (resolutionChanged || m_frameCount % 60 == 0 || m_frameCount == 1) {
            LOG_LAUNCHER_INFO("DisplayViewport: Frame #{} rendered [{}x{} RGBA_8888]", m_frameCount, width, height);
        }
    }

    recordFpsSample();
    emit fpsUpdated(m_currentFps, totalFrames);

    if (!m_renderPaused) {
        scheduleRepaint();
    }
}

void DisplayViewport::scheduleRepaint() {
    if (usingGlCanvas()) {
        m_glCanvas->update();
    } else {
        update();
    }
}

void DisplayViewport::updateFramebufferBytes(int width, int height, int stride, const QByteArray& pixels) {
    if (pixels.isEmpty() || width <= 0 || height <= 0) return;
    updateFramebuffer(width, height, stride, reinterpret_cast<const uint8_t*>(pixels.constData()));
}

void DisplayViewport::recordFpsSample() {
    m_fpsWindowFrames++;
    const qint64 elapsedMs = m_fpsClock.elapsed();
    if (elapsedMs >= 500) {
        m_currentFps = (static_cast<double>(m_fpsWindowFrames) * 1000.0) /
                       static_cast<double>(elapsedMs);
        m_fpsWindowFrames = 0;
        m_fpsClock.restart();
    }
}

int DisplayViewport::displayedFrameCount() const {
    QMutexLocker locker(&m_frameMutex);
    return m_frameCount;
}

double DisplayViewport::currentFps() const {
    return m_currentFps;
}

QSize DisplayViewport::framebufferSize() const {
    QMutexLocker locker(&m_frameMutex);
    return QSize(m_fbWidth, m_fbHeight);
}

void DisplayViewport::setTargetResolution(const QSize& size) {
    if (size.width() <= 0 || size.height() <= 0) {
        return;
    }
    {
        QMutexLocker locker(&m_frameMutex);
        if (m_targetSize == size) {
            return;
        }
        m_targetSize = size;
    }
    scheduleRepaint();
}

QSize DisplayViewport::targetResolution() const {
    QMutexLocker locker(&m_frameMutex);
    return m_targetSize;
}

QSize DisplayViewport::effectivePhoneSizeLocked() const {
    const QSize base = (m_targetSize.width() > 0 && m_targetSize.height() > 0)
                           ? m_targetSize
                           : QSize(720, 1560);
    if (m_currentFrame.isNull() || m_fbWidth <= 0 || m_fbHeight <= 0) {
        return base;
    }
    const double frameAspect = static_cast<double>(m_fbWidth) / static_cast<double>(m_fbHeight);
    const double baseAspect = static_cast<double>(base.width()) / static_cast<double>(base.height());
    const double rotAspect = static_cast<double>(base.height()) / static_cast<double>(base.width());
    if ((std::abs(frameAspect - baseAspect) / baseAspect) <= 0.12 ||
        (std::abs(frameAspect - rotAspect) / rotAspect) <= 0.12) {
        return QSize(m_fbWidth, m_fbHeight);
    }
    return base;
}

QSize DisplayViewport::effectivePhoneSize() const {
    QMutexLocker locker(&m_frameMutex);
    return effectivePhoneSizeLocked();
}

QImage DisplayViewport::currentFrameSnapshot() const {
    QMutexLocker locker(&m_frameMutex);
    return m_currentFrame.copy();
}

bool DisplayViewport::lastUpdateRanOnWidgetThread() const {
    QMutexLocker locker(&m_frameMutex);
    return m_lastUpdateOnWidgetThread;
}

QRectF DisplayViewport::phoneRectLocked(const QSize& widgetSize) const {
    const QSize phoneTarget = effectivePhoneSizeLocked();
    const QSize inset = m_borderlessMode ? QSize(24, 24) : QSize(10, 10);
    const QSize usable(std::max(1, widgetSize.width() - inset.width()),
                       std::max(1, widgetSize.height() - inset.height()));
    const QSize phoneSize = phoneTarget.scaled(usable, Qt::KeepAspectRatio);
    const qreal x = (widgetSize.width() - phoneSize.width()) / 2.0;
    const qreal y = (widgetSize.height() - phoneSize.height()) / 2.0;
    return QRectF(x, y, phoneSize.width(), phoneSize.height());
}

void DisplayViewport::setBorderlessMode(bool enabled) {
    if (m_borderlessMode == enabled) return;
    m_borderlessMode = enabled;
    m_draggingWindow = false;
    setCursor(Qt::ArrowCursor);
    setAttribute(Qt::WA_NoSystemBackground, enabled);
    if (enabled && m_glCanvas) {
        m_glCanvas->hide();
        m_glCanvas->deleteLater();
        m_glCanvas = nullptr;
    } else if (!enabled && !m_glCanvas) {
        const bool useGl =
            QGuiApplication::platformName() != QStringLiteral("offscreen") &&
            qEnvironmentVariable("CUSTOM_ANDROID_DISABLE_GL") != QStringLiteral("1");
        if (useGl) {
            m_glCanvas = new DisplayGlCanvas(this);
            m_glCanvas->setGeometry(rect());
            m_glCanvas->show();
        }
    }
    scheduleRepaint();
}

void DisplayViewport::setRenderPaused(bool paused) {
    m_renderPaused = paused;
    if (!paused) {
        scheduleRepaint();
    }
}

bool DisplayViewport::saveScreenshot(const QString& filePath) const {
    const QImage snap = currentFrameSnapshot();
    if (snap.isNull() || filePath.trimmed().isEmpty()) {
        return false;
    }
    return snap.save(filePath);
}

QPoint DisplayViewport::mapToFramebuffer(const QPoint& pos) const {
    QMutexLocker locker(&m_frameMutex);
    if (m_fbWidth <= 0 || m_fbHeight <= 0) return QPoint(0, 0);

    const QSize widgetSize = size();
    const QRectF phoneRect = phoneRectLocked(widgetSize);
    const QSize phoneScaled(qRound(phoneRect.width()), qRound(phoneRect.height()));
    const QSize scaledSize = QSize(m_fbWidth, m_fbHeight).scaled(phoneScaled, Qt::KeepAspectRatio);

    const int offsetX = (widgetSize.width() - scaledSize.width()) / 2;
    const int offsetY = (widgetSize.height() - scaledSize.height()) / 2;

    const int relX = pos.x() - offsetX;
    const int relY = pos.y() - offsetY;

    if (scaledSize.width() <= 0 || scaledSize.height() <= 0) return QPoint(0, 0);

    int fbX = (relX * m_fbWidth) / scaledSize.width();
    int fbY = (relY * m_fbHeight) / scaledSize.height();

    fbX = std::clamp(fbX, 0, m_fbWidth - 1);
    fbY = std::clamp(fbY, 0, m_fbHeight - 1);

    return QPoint(fbX, fbY);
}

void DisplayViewport::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (m_glCanvas) {
        m_glCanvas->setGeometry(rect());
    }
}

void DisplayViewport::mousePressEvent(QMouseEvent* event) {
    setFocus();
    if (event->button() == Qt::LeftButton) {
        if (m_borderlessMode && window()) {
            bool startWindowDrag = (event->modifiers() & Qt::AltModifier) != 0;
            if (!startWindowDrag) {
                QMutexLocker locker(&m_frameMutex);
                startWindowDrag = !phoneRectLocked(size()).contains(event->pos());
            }
            if (startWindowDrag) {
                cancelWheelScroll();
                m_draggingWindow = true;
                m_windowDragOffset = event->globalPosition().toPoint() - window()->frameGeometry().topLeft();
                setCursor(Qt::SizeAllCursor);
                event->accept();
                return;
            }
        }
        cancelWheelScroll();
        m_leftMouseDown = true;
        QPoint p = mapToFramebuffer(event->pos());
        emit pointerEvent(p.x(), p.y(), 1);
    }
}

void DisplayViewport::mouseMoveEvent(QMouseEvent* event) {
    if (m_draggingWindow && window() && (event->buttons() & Qt::LeftButton)) {
        window()->move(event->globalPosition().toPoint() - m_windowDragOffset);
        event->accept();
        return;
    }
    if (m_borderlessMode && !(event->buttons() & Qt::LeftButton)) {
        bool overBezel = false;
        {
            QMutexLocker locker(&m_frameMutex);
            overBezel = !phoneRectLocked(size()).contains(event->pos());
        }
        setCursor(overBezel ? Qt::SizeAllCursor : Qt::ArrowCursor);
    }
    if (event->buttons() & Qt::LeftButton) {
        QPoint p = mapToFramebuffer(event->pos());
        emit pointerEvent(p.x(), p.y(), 1);
    }
}

void DisplayViewport::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        if (m_draggingWindow) {
            m_draggingWindow = false;
            event->accept();
            return;
        }
        m_leftMouseDown = false;
        QPoint p = mapToFramebuffer(event->pos());
        emit pointerEvent(p.x(), p.y(), 0);
    }
}

void DisplayViewport::wheelEvent(QWheelEvent* event) {
    if (m_leftMouseDown || m_fbWidth <= 0 || m_fbHeight <= 0) {
        event->ignore();
        return;
    }
    int fbDeltaY = 0;
    const QPoint pixelDelta = event->pixelDelta();
    const QPoint angleDelta = event->angleDelta();
    if (!pixelDelta.isNull() && pixelDelta.y() != 0) {
        fbDeltaY = pixelDelta.y() * 2;
    } else if (!angleDelta.isNull() && angleDelta.y() != 0) {
        const int pixelsPerNotch = std::max(40, (m_fbHeight * 16) / 100);
        fbDeltaY = (angleDelta.y() * pixelsPerNotch) / 120;
    }
    if (fbDeltaY == 0) {
        event->ignore();
        return;
    }

    const int minX = std::max(0, (m_fbWidth * 10) / 100);
    const int maxX = std::max(minX, (m_fbWidth * 90) / 100);
    const int minY = std::max(0, (m_fbHeight * 12) / 100);
    const int maxY = std::max(minY, (m_fbHeight * 88) / 100);

    if (!m_scrollActive && m_scrollPendingY == 0) {
        const QPoint p = mapToFramebuffer(event->position().toPoint());
        m_scrollAnchorX = std::clamp(p.x(), minX, maxX);
        int startY = std::clamp(p.y(), minY, maxY);
        const int minRunway = std::max(24, m_fbHeight / 4);
        if ((fbDeltaY < 0 && startY - minY < minRunway) ||
            (fbDeltaY > 0 && maxY - startY < minRunway)) {
            startY = m_fbHeight / 2;
        }
        m_scrollCurY = startY;
    }

    const int maxPending = m_fbHeight * 2;
    m_scrollPendingY = std::clamp(m_scrollPendingY + fbDeltaY, -maxPending, maxPending);
    m_scrollIdleTicks = 0;
    if (m_scrollTimer && !m_scrollTimer->isActive()) {
        m_scrollTimer->start();
    }
    event->accept();
}

void DisplayViewport::onWheelScrollTick() {
    if (m_fbWidth <= 0 || m_fbHeight <= 0) {
        cancelWheelScroll();
        return;
    }
    const int minY = std::max(0, (m_fbHeight * 12) / 100);
    const int maxY = std::max(minY, (m_fbHeight * 88) / 100);
    const int maxStep = std::max(8, m_fbHeight / 28);

    if (m_scrollPendingY == 0) {
        if (!m_scrollActive) {
            if (m_scrollTimer) m_scrollTimer->stop();
            return;
        }
        if (++m_scrollIdleTicks >= 8) {
            m_scrollActive = false;
            m_scrollIdleTicks = 0;
            if (m_scrollTimer) m_scrollTimer->stop();
            emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 0);
        }
        return;
    }

    m_scrollIdleTicks = 0;
    if (!m_scrollActive) {
        m_scrollActive = true;
        emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 1);
        return;
    }

    const int step = std::clamp(m_scrollPendingY, -maxStep, maxStep);
    const int nextY = m_scrollCurY + step;
    if (nextY < minY || nextY > maxY) {
        const int clampedY = std::clamp(nextY, minY, maxY);
        const int consumed = clampedY - m_scrollCurY;
        if (consumed != 0) {
            m_scrollCurY = clampedY;
            m_scrollPendingY -= consumed;
            emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 1);
        }
        m_scrollActive = false;
        emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 0);
        m_scrollCurY = m_fbHeight / 2;
        return;
    }

    m_scrollCurY = nextY;
    m_scrollPendingY -= step;
    emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 1);
}

void DisplayViewport::cancelWheelScroll() {
    if (m_scrollTimer) {
        m_scrollTimer->stop();
    }
    m_scrollPendingY = 0;
    m_scrollIdleTicks = 0;
    if (m_scrollActive) {
        m_scrollActive = false;
        emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 0);
    }
}

void DisplayViewport::keyPressEvent(QKeyEvent* event) {
    int k = event->key();
    const bool ctrl = (event->modifiers() & Qt::ControlModifier) != 0;
    if (k == Qt::Key_VolumeUp || (ctrl && k == Qt::Key_Up)) {
        emit hardwareKeyEvent(HardwareKey::VolumeUp, true);
        event->accept();
        return;
    } else if (k == Qt::Key_VolumeDown || (ctrl && k == Qt::Key_Down)) {
        emit hardwareKeyEvent(HardwareKey::VolumeDown, true);
        event->accept();
        return;
    } else if (k == Qt::Key_PowerOff || (ctrl && k == Qt::Key_P)) {
        emit hardwareKeyEvent(HardwareKey::Power, true);
        event->accept();
        return;
    }

    uint32_t keysym = qtKeyToKeysym(k);
    if (keysym != 0) {
        LOG_LAUNCHER_INFO("DisplayViewport: Key press -> keysym 0x{:04x}", keysym);
        emit keyEvent(keysym, true);
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void DisplayViewport::keyReleaseEvent(QKeyEvent* event) {
    int k = event->key();
    const bool ctrl = (event->modifiers() & Qt::ControlModifier) != 0;
    if (k == Qt::Key_VolumeUp || (ctrl && k == Qt::Key_Up)) {
        emit hardwareKeyEvent(HardwareKey::VolumeUp, false);
        event->accept();
        return;
    } else if (k == Qt::Key_VolumeDown || (ctrl && k == Qt::Key_Down)) {
        emit hardwareKeyEvent(HardwareKey::VolumeDown, false);
        event->accept();
        return;
    } else if (k == Qt::Key_PowerOff || (ctrl && k == Qt::Key_P)) {
        emit hardwareKeyEvent(HardwareKey::Power, false);
        event->accept();
        return;
    }

    uint32_t keysym = qtKeyToKeysym(k);
    if (keysym != 0) {
        LOG_LAUNCHER_INFO("DisplayViewport: Key release -> keysym 0x{:04x}", keysym);
        emit keyEvent(keysym, false);
        event->accept();
        return;
    }
    QWidget::keyReleaseEvent(event);
}

void DisplayViewport::focusOutEvent(QFocusEvent* event) {
    cancelWheelScroll();
    m_leftMouseDown = false;
    emit keyEvent(0xffe1, false);
    QWidget::focusOutEvent(event);
}

void DisplayViewport::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    if (usingGlCanvas()) {
        return;
    }
    QPainter painter(this);
    paintSurface(painter, size());
}

void DisplayViewport::paintSurface(QPainter& painter, const QSize& widgetSize) {
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    if (m_borderlessMode) {
        painter.save();
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(QRect(QPoint(0, 0), widgetSize), Qt::transparent);
        painter.restore();
    } else {
        painter.fillRect(QRect(QPoint(0, 0), widgetSize), QColor("#1E1E1E"));
    }

    QMutexLocker locker(&m_frameMutex);
    const QRectF phoneRect = phoneRectLocked(widgetSize);
    const QSize phoneSize(qRound(phoneRect.width()), qRound(phoneRect.height()));
    const qreal x = phoneRect.x();
    const qreal y = phoneRect.y();

    const QColor screenBg(7, 9, 14, 255);
    painter.setOpacity(1.0);

    if (m_borderlessMode) {
        const QRectF chassisRect = phoneRect.adjusted(-10.0, -10.0, 10.0, 10.0);
        painter.setPen(QPen(QColor("#5C6B84"), 2.0));
        painter.setBrush(QColor(32, 36, 46, 255));
        painter.drawRoundedRect(chassisRect, 28.0, 28.0);
        painter.setPen(QPen(QColor(17, 19, 25, 255), 1.0));
        painter.setBrush(screenBg);
        painter.drawRoundedRect(phoneRect.adjusted(-1.0, -1.0, 1.0, 1.0), 20.0, 20.0);
    } else {
        painter.setPen(QPen(QColor("#6D7F9A"), 3.0));
        painter.setBrush(screenBg);
        painter.drawRoundedRect(phoneRect.adjusted(-4, -4, 4, 4), 24.0, 24.0);
    }

    QPainterPath clipPath;
    clipPath.addRoundedRect(phoneRect, 19.0, 19.0);
    painter.save();
    painter.setClipPath(clipPath);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.fillRect(phoneRect, screenBg);

    if (!m_currentFrame.isNull()) {
        const QSize imgSize = m_currentFrame.size().scaled(phoneSize, Qt::KeepAspectRatio);
        const int ix = (widgetSize.width() - imgSize.width()) / 2;
        const int iy = (widgetSize.height() - imgSize.height()) / 2;
        painter.drawImage(QRect(ix, iy, imgSize.width(), imgSize.height()), m_currentFrame);
    } else {
        // Subtle speaker notch detail
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#1B1E24"));
        painter.drawRoundedRect(QRectF(x + phoneSize.width() * 0.38, y + 12,
                                       phoneSize.width() * 0.24, 5), 2.5, 2.5);

        painter.setPen(QColor("#ADB4C0"));
        painter.setFont(QFont("Segoe UI", 11, QFont::DemiBold));
        painter.drawText(phoneRect.adjusted(12, 0, -12, -16), Qt::AlignCenter,
                         "Android Display");
        painter.setPen(QColor("#6D7F9A"));
        painter.setFont(QFont("Segoe UI", 9));
        painter.drawText(phoneRect.adjusted(12, 22, -12, 0), Qt::AlignCenter,
                         "Launch VM to stream framebuffer");
    }
    painter.restore();
}
