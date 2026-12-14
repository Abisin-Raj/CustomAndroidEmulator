#include "display_viewport.h"
#include "core/logger.h"
#include <QPaintEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QThread>
#include <algorithm>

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
    setStyleSheet("background-color: #181818; border: 1px solid #3A3A3A; border-radius: 4px;");
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    m_scrollTimer = new QTimer(this);
    m_scrollTimer->setInterval(16);
    connect(m_scrollTimer, &QTimer::timeout, this, &DisplayViewport::onWheelScrollTick);
}

void DisplayViewport::updateFramebuffer(int width, int height, int stride, const uint8_t* pixels) {
    if (!pixels || width <= 0 || height <= 0) return;

    QMutexLocker locker(&m_frameMutex);
    m_lastUpdateOnWidgetThread = QThread::currentThread() == thread();
    const bool resolutionChanged = m_fbWidth != width || m_fbHeight != height;
    m_fbWidth = width;
    m_fbHeight = height;
    if (m_currentFrame.width() == width && m_currentFrame.height() == height &&
        m_currentFrame.format() == QImage::Format_RGBX8888) {
        const int copyBytes = std::min(stride, static_cast<int>(m_currentFrame.bytesPerLine()));
        for (int y = 0; y < height; ++y) {
            std::memcpy(m_currentFrame.scanLine(y), pixels + (y * stride), copyBytes);
        }
    } else {
        m_currentFrame = QImage(pixels, width, height, stride, QImage::Format_RGBX8888).copy();
    }
    m_frameCount++;

    if (resolutionChanged || m_frameCount % 60 == 0 || m_frameCount == 1) {
        LOG_LAUNCHER_INFO("DisplayViewport: Frame #{} rendered [{}x{} RGBX_8888]", m_frameCount, width, height);
    }

    update(); // Trigger repaint
}

void DisplayViewport::updateFramebufferBytes(int width, int height, int stride, const QByteArray& pixels) {
    if (pixels.isEmpty() || width <= 0 || height <= 0) return;
    updateFramebuffer(width, height, stride, reinterpret_cast<const uint8_t*>(pixels.constData()));
}

int DisplayViewport::displayedFrameCount() const {
    QMutexLocker locker(&m_frameMutex);
    return m_frameCount;
}

QSize DisplayViewport::framebufferSize() const {
    QMutexLocker locker(&m_frameMutex);
    return QSize(m_fbWidth, m_fbHeight);
}

QImage DisplayViewport::currentFrameSnapshot() const {
    QMutexLocker locker(&m_frameMutex);
    return m_currentFrame.copy();
}

bool DisplayViewport::lastUpdateRanOnWidgetThread() const {
    QMutexLocker locker(&m_frameMutex);
    return m_lastUpdateOnWidgetThread;
}

QPoint DisplayViewport::mapToFramebuffer(const QPoint& pos) const {
    if (m_fbWidth <= 0 || m_fbHeight <= 0) return QPoint(0, 0);

    QSize widgetSize = size();
    QSize scaledSize = QSize(m_fbWidth, m_fbHeight).scaled(widgetSize - QSize(20, 20), Qt::KeepAspectRatio);
    
    int offsetX = (widgetSize.width() - scaledSize.width()) / 2;
    int offsetY = (widgetSize.height() - scaledSize.height()) / 2;

    int relX = pos.x() - offsetX;
    int relY = pos.y() - offsetY;

    if (scaledSize.width() <= 0 || scaledSize.height() <= 0) return QPoint(0, 0);

    int fbX = (relX * m_fbWidth) / scaledSize.width();
    int fbY = (relY * m_fbHeight) / scaledSize.height();

    fbX = std::clamp(fbX, 0, m_fbWidth - 1);
    fbY = std::clamp(fbY, 0, m_fbHeight - 1);

    return QPoint(fbX, fbY);
}

void DisplayViewport::mousePressEvent(QMouseEvent* event) {
    setFocus();
    if (event->button() == Qt::LeftButton) {
        cancelWheelScroll();
        m_leftMouseDown = true;
        QPoint p = mapToFramebuffer(event->pos());
        emit pointerEvent(p.x(), p.y(), 1);
    }
}

void DisplayViewport::mouseMoveEvent(QMouseEvent* event) {
    if (event->buttons() & Qt::LeftButton) {
        QPoint p = mapToFramebuffer(event->pos());
        emit pointerEvent(p.x(), p.y(), 1);
    }
}

void DisplayViewport::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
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
        // High-precision touchpad scroll: scale gently into framebuffer pixels.
        fbDeltaY = pixelDelta.y() * 2;
    } else if (!angleDelta.isNull() && angleDelta.y() != 0) {
        // Standard mouse wheel: 120 units per notch -> ~16% of screen height.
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
        // Leave enough drag runway in the requested scroll direction.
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
        // Keep the finger briefly down so rapid wheel clicks merge into one drag.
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
        // Lift finger and continue remaining scroll on a fresh stroke from center.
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
    // Release active wheel drag and Shift if focus is lost so guest input never gets stuck
    cancelWheelScroll();
    m_leftMouseDown = false;
    emit keyEvent(0xffe1, false);
    QWidget::focusOutEvent(event);
}

void DisplayViewport::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);

    // Background
    painter.fillRect(rect(), QColor("#0d1117"));

    QMutexLocker locker(&m_frameMutex);
    QSize widgetSize = size();

    if (!m_currentFrame.isNull()) {
        QSize scaled = m_currentFrame.size().scaled(widgetSize - QSize(20, 20), Qt::KeepAspectRatio);
        int x = (widgetSize.width() - scaled.width()) / 2;
        int y = (widgetSize.height() - scaled.height()) / 2;

        // Draw phone bezel
        QRect phoneRect(x - 4, y - 4, scaled.width() + 8, scaled.height() + 8);
        painter.setPen(QPen(QColor("#30363d"), 2));
        painter.setBrush(QColor("#161b22"));
        painter.drawRoundedRect(phoneRect, 6, 6);

        // Draw active framebuffer
        painter.drawImage(QRect(x, y, scaled.width(), scaled.height()), m_currentFrame);
    } else {
        // Draw placeholder offline screen
        painter.setPen(QColor("#8b949e"));
        painter.setFont(QFont("Segoe UI", 12, QFont::Bold));
        painter.drawText(rect(), Qt::AlignCenter, "Custom Android Emulator\n[Waiting for QEMU Display Scanout...]");
    }
}
