#include "detached_display_window.h"
#include "display_viewport.h"
#include "studio_theme.h"

#include <QCloseEvent>
#include <QEvent>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QSizeGrip>
#include <QVBoxLayout>
#include <QWindow>
#include <algorithm>
#include <cmath>

namespace {
constexpr int kFoldedSidebarWidth = 24;
constexpr int kExpandedSidebarWidth = 44;
constexpr int kSidebarGap = 6;
constexpr int kViewportBezelInset = 8;
} // namespace

DetachedDisplayWindow::DetachedDisplayWindow(QWidget* parent)
    : QWidget(parent) {
    setWindowTitle(QStringLiteral("Android Display"));
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setStyleSheet(QStringLiteral("background: transparent;"));
    setMinimumSize(300, 500);

    auto* rootLay = new QHBoxLayout(this);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(kSidebarGap);

    m_viewportHost = new QWidget(this);
    m_viewportHost->setAttribute(Qt::WA_TranslucentBackground, true);
    m_viewportHost->setStyleSheet(QStringLiteral("background: transparent;"));
    m_viewportHostLayout = new QVBoxLayout(m_viewportHost);
    m_viewportHostLayout->setContentsMargins(0, 0, 0, 0);
    m_viewportHostLayout->setSpacing(0);
    rootLay->addWidget(m_viewportHost, 1);

    m_sidebarHost = new QWidget(this);
    m_sidebarHost->setAttribute(Qt::WA_TranslucentBackground, true);
    m_sidebarHost->setStyleSheet(QStringLiteral("background: transparent;"));
    m_sidebarHost->setFixedWidth(kFoldedSidebarWidth);

    auto* sidebarHostLay = new QVBoxLayout(m_sidebarHost);
    sidebarHostLay->setContentsMargins(0, 0, 0, 0);
    sidebarHostLay->setSpacing(0);

    // Folded handle: only a sleek ">>" edge tab is shown beside the borderless phone screen.
    m_foldTabBtn = new QPushButton(m_sidebarHost);
    m_foldTabBtn->setFixedSize(kFoldedSidebarWidth, 54);
    m_foldTabBtn->setCursor(Qt::PointingHandCursor);
    m_foldTabBtn->setIcon(StudioTheme::icon(QStringLiteral("chevrons_right"),
                                           QColor(QStringLiteral("#D6DCE6")), 15));
    m_foldTabBtn->setIconSize(QSize(15, 15));
    m_foldTabBtn->setToolTip(QStringLiteral("Open controls (drag handle or bezel to move)"));
    m_foldTabBtn->setAccessibleName(QStringLiteral("Expand sidebar >>"));
    m_foldTabBtn->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: #181A20; border: 1px solid #30343E; "
        "border-radius: 10px; padding: 0; } "
        "QPushButton:hover { background-color: #222731; border-color: #8AB7FF; } "
        "QPushButton:pressed { background-color: #27354A; }"));
    m_foldTabBtn->installEventFilter(this);

    sidebarHostLay->addStretch(1);
    sidebarHostLay->addWidget(m_foldTabBtn, 0, Qt::AlignCenter);
    sidebarHostLay->addStretch(1);

    // Unfolded floating control dock.
    m_expandedBar = new QFrame(m_sidebarHost);
    m_expandedBar->setFixedWidth(kExpandedSidebarWidth);
    m_expandedBar->setStyleSheet(QStringLiteral(
        "QFrame { background-color: #181A20; border: 1px solid #30343E; border-radius: 12px; } "
        "QPushButton { background-color: transparent; border: 1px solid transparent; border-radius: 8px; padding: 0; } "
        "QPushButton:hover { background-color: #232833; border-color: #3A4252; } "
        "QPushButton:pressed { background-color: #2A3548; } "
        "QPushButton:checked { background-color: #26354B; border-color: #8AB7FF; }"));

    auto* sideLay = new QVBoxLayout(m_expandedBar);
    sideLay->setContentsMargins(6, 8, 6, 6);
    sideLay->setSpacing(4);

    auto makeSideIconBtn = [this](const QString& iconName, const QString& tip,
                                  const QColor& color, bool checkable = false) {
        auto* btn = new QPushButton(m_expandedBar);
        btn->setFixedSize(30, 30);
        btn->setIcon(StudioTheme::icon(iconName, color, 16));
        btn->setIconSize(QSize(16, 16));
        btn->setToolTip(tip);
        btn->setCheckable(checkable);
        btn->setCursor(Qt::PointingHandCursor);
        return btn;
    };

    auto* collapseBtn = makeSideIconBtn(QStringLiteral("chevrons_left"),
                                        QStringLiteral("Fold sidebar"),
                                        QColor(QStringLiteral("#D6DCE6")));
    connect(collapseBtn, &QPushButton::clicked, this, [this]() {
        setSidebarExpanded(false);
    });
    sideLay->addWidget(collapseBtn, 0, Qt::AlignHCenter);

    m_dragBtn = makeSideIconBtn(QStringLiteral("move"),
                                QStringLiteral("Drag to move display"),
                                QColor(QStringLiteral("#ADB4C0")));
    m_dragBtn->setCursor(Qt::SizeAllCursor);
    m_dragBtn->installEventFilter(this);
    sideLay->addWidget(m_dragBtn, 0, Qt::AlignHCenter);

    auto* dockBtn = makeSideIconBtn(QStringLiteral("dock"),
                                    QStringLiteral("Re-dock display"),
                                    QColor(StudioTheme::kAccentBlue));
    connect(dockBtn, &QPushButton::clicked, this, [this]() {
        if (!m_reDockEmitted) {
            m_reDockEmitted = true;
            emit reDockRequested();
        }
    });
    sideLay->addWidget(dockBtn, 0, Qt::AlignHCenter);

    m_pinBtn = makeSideIconBtn(QStringLiteral("pin"),
                               QStringLiteral("Keep always on top"),
                               QColor(QStringLiteral("#D6DCE6")),
                               true);
    connect(m_pinBtn, &QPushButton::toggled, this, &DetachedDisplayWindow::onAlwaysOnTopToggled);
    sideLay->addWidget(m_pinBtn, 0, Qt::AlignHCenter);

    auto* aspectBtn = makeSideIconBtn(QStringLiteral("aspect"),
                                      QStringLiteral("Fit phone aspect ratio"),
                                      QColor(QStringLiteral("#ADB4C0")));
    connect(aspectBtn, &QPushButton::clicked, this, &DetachedDisplayWindow::onMatchAspectClicked);
    sideLay->addWidget(aspectBtn, 0, Qt::AlignHCenter);

    auto* divider = new QFrame(m_expandedBar);
    divider->setFixedHeight(1);
    divider->setFixedWidth(26);
    divider->setStyleSheet(QStringLiteral("background-color: #2C303A; border: 0;"));
    sideLay->addWidget(divider, 0, Qt::AlignHCenter);

    struct KeySpec {
        const char* icon;
        const char* tip;
        HardwareKey key;
        QColor color;
    };
    const KeySpec keySpecs[] = {
        {"power",   "Power",              HardwareKey::Power,             QColor(StudioTheme::kAccentPink)},
        {"plus",    "Volume Up",          HardwareKey::VolumeUp,          QColor(QStringLiteral("#D6DCE6"))},
        {"minus",   "Volume Down",        HardwareKey::VolumeDown,        QColor(QStringLiteral("#D6DCE6"))},
        {"back",    "Back",               HardwareKey::Back,              QColor(QStringLiteral("#D6DCE6"))},
        {"home",    "Home",               HardwareKey::Home,              QColor(QStringLiteral("#D6DCE6"))},
        {"layers",  "Recents",            HardwareKey::Recents,           QColor(QStringLiteral("#D6DCE6"))},
        {"refresh", "Rotate Screen",      HardwareKey::RotateScreen,      QColor(QStringLiteral("#ADB4C0"))},
        {"camera",  "Screenshot",         HardwareKey::Screenshot,        QColor(QStringLiteral("#ADB4C0"))},
        {"shade",   "Notification Shade", HardwareKey::NotificationShade, QColor(QStringLiteral("#ADB4C0"))},
    };
    for (const auto& spec : keySpecs) {
        auto* btn = makeSideIconBtn(QString::fromLatin1(spec.icon),
                                    QString::fromLatin1(spec.tip),
                                    spec.color);
        if (spec.key == HardwareKey::Screenshot) {
            connect(btn, &QPushButton::clicked, this, &DetachedDisplayWindow::screenshotRequested);
        } else {
            const HardwareKey key = spec.key;
            connect(btn, &QPushButton::pressed, this, [this, key]() {
                emit hardwareKeyTriggered(key, true);
            });
            connect(btn, &QPushButton::released, this, [this, key]() {
                emit hardwareKeyTriggered(key, false);
            });
        }
        sideLay->addWidget(btn, 0, Qt::AlignHCenter);
    }

    sideLay->addStretch(1);

    auto* grip = new QSizeGrip(m_expandedBar);
    grip->setFixedSize(16, 16);
    grip->setToolTip(QStringLiteral("Resize window"));
    grip->setStyleSheet(QStringLiteral("QSizeGrip { background: transparent; }"));
    sideLay->addWidget(grip, 0, Qt::AlignRight | Qt::AlignBottom);

    m_expandedBar->hide();
    sidebarHostLay->addWidget(m_expandedBar, 1);

    rootLay->addWidget(m_sidebarHost, 0);
}

int DetachedDisplayWindow::currentSidebarStripWidth() const {
    return m_sidebarExpanded ? kExpandedSidebarWidth : kFoldedSidebarWidth;
}

void DetachedDisplayWindow::setSidebarExpanded(bool expanded) {
    if (m_sidebarExpanded == expanded) {
        return;
    }
    const int oldStrip = currentSidebarStripWidth();
    const int phoneHostW = m_viewportHost && m_viewportHost->width() > 0
                               ? m_viewportHost->width()
                               : std::max(270, width() - kSidebarGap - oldStrip);

    m_sidebarExpanded = expanded;
    m_foldTabBtn->setVisible(!expanded);
    m_expandedBar->setVisible(expanded);
    m_sidebarHost->setFixedWidth(currentSidebarStripWidth());

    resize(phoneHostW + kSidebarGap + currentSidebarStripWidth(), height());
}

void DetachedDisplayWindow::attachViewport(DisplayViewport* viewport) {
    if (!viewport) return;
    m_reDockEmitted = false;
    m_viewport = viewport;
    m_viewport->setBorderlessMode(true);
    m_viewport->setParent(m_viewportHost);
    m_viewportHostLayout->addWidget(m_viewport, 1);
    m_viewport->show();
    m_viewport->setFocus();
    fitToPhoneSize();
}

DisplayViewport* DetachedDisplayWindow::takeViewport() {
    DisplayViewport* vp = m_viewport;
    m_viewport = nullptr;
    if (vp) {
        m_viewportHostLayout->removeWidget(vp);
        vp->setBorderlessMode(false);
    }
    return vp;
}

void DetachedDisplayWindow::updateTelemetry(double fps, const QSize& fbSize, bool hardwareAccel) {
    Q_UNUSED(fps);
    Q_UNUSED(fbSize);
    Q_UNUSED(hardwareAccel);
}

void DetachedDisplayWindow::onAlwaysOnTopToggled(bool checked) {
    const Qt::WindowFlags base = Qt::Window | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint;
    setWindowFlags(checked ? (base | Qt::WindowStaysOnTopHint) : base);
    if (isVisible()) {
        show();
    }
}

void DetachedDisplayWindow::fitToPhoneSize() {
    QSize target = m_viewport ? m_viewport->effectivePhoneSize() : QSize(720, 1560);
    if (target.width() <= 0 || target.height() <= 0) {
        target = QSize(720, 1560);
    }
    QRect avail(0, 0, 1600, 900);
    if (auto* screen = QGuiApplication::primaryScreen()) {
        avail = screen->availableGeometry();
    }
    const int maxWinH = std::max(520, static_cast<int>(avail.height() * 0.84));
    const int maxPhoneH = std::max(440, maxWinH - kViewportBezelInset);
    const int phoneW = std::clamp(
        static_cast<int>(std::lround(static_cast<double>(maxPhoneH) * target.width() / target.height())),
        270, std::max(360, avail.width() - kSidebarGap - currentSidebarStripWidth() - 48));
    const int phoneH = std::clamp(
        static_cast<int>(std::lround(static_cast<double>(phoneW) * target.height() / target.width())),
        440, maxPhoneH);

    resize(phoneW + kViewportBezelInset + kSidebarGap + currentSidebarStripWidth(),
           phoneH + kViewportBezelInset);
}

void DetachedDisplayWindow::onMatchAspectClicked() {
    QSize target = m_viewport ? m_viewport->effectivePhoneSize() : QSize(720, 1560);
    if (target.width() <= 0 || target.height() <= 0) {
        return;
    }
    const int phoneH = std::max(440, height() - kViewportBezelInset);
    const int phoneW = std::max(
        270, static_cast<int>(std::lround(static_cast<double>(phoneH) * target.width() / target.height())));
    resize(phoneW + kViewportBezelInset + kSidebarGap + currentSidebarStripWidth(),
           phoneH + kViewportBezelInset);
}

void DetachedDisplayWindow::beginDragMove(const QPoint& globalPos) {
    if (windowHandle() && windowHandle()->startSystemMove()) {
        return;
    }
    m_manualDragging = true;
    m_dragOffset = globalPos - frameGeometry().topLeft();
}

bool DetachedDisplayWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_foldTabBtn) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                m_foldBtnDragging = false;
                m_pressGlobalPos = me->globalPosition().toPoint();
                return false;
            }
        } else if (event->type() == QEvent::MouseMove) {
            auto* me = static_cast<QMouseEvent*>(event);
            if ((me->buttons() & Qt::LeftButton) && !m_foldBtnDragging) {
                const QPoint delta = me->globalPosition().toPoint() - m_pressGlobalPos;
                if (delta.manhattanLength() >= 6) {
                    m_foldBtnDragging = true;
                    m_foldTabBtn->setDown(false);
                    beginDragMove(me->globalPosition().toPoint());
                    return true;
                }
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            m_manualDragging = false;
            if (m_foldBtnDragging) {
                m_foldBtnDragging = false;
                return true;
            }
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton && m_foldTabBtn->rect().contains(me->pos())) {
                setSidebarExpanded(true);
                return true;
            }
        }
    } else if (watched == m_dragBtn) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                beginDragMove(me->globalPosition().toPoint());
                return true;
            }
        } else if (event->type() == QEvent::MouseMove && m_manualDragging) {
            auto* me = static_cast<QMouseEvent*>(event);
            move(me->globalPosition().toPoint() - m_dragOffset);
            return true;
        } else if (event->type() == QEvent::MouseButtonRelease) {
            m_manualDragging = false;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void DetachedDisplayWindow::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        beginDragMove(event->globalPosition().toPoint());
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void DetachedDisplayWindow::mouseMoveEvent(QMouseEvent* event) {
    if (m_manualDragging && (event->buttons() & Qt::LeftButton)) {
        move(event->globalPosition().toPoint() - m_dragOffset);
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void DetachedDisplayWindow::mouseReleaseEvent(QMouseEvent* event) {
    m_manualDragging = false;
    QWidget::mouseReleaseEvent(event);
}

void DetachedDisplayWindow::closeEvent(QCloseEvent* event) {
    if (!m_reDockEmitted) {
        m_reDockEmitted = true;
        emit reDockRequested();
    }
    QWidget::closeEvent(event);
}
