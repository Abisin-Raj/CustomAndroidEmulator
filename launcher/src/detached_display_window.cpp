#include "detached_display_window.h"
#include "display_viewport.h"
#include "studio_theme.h"

#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QVBoxLayout>

DetachedDisplayWindow::DetachedDisplayWindow(QWidget* parent)
    : QWidget(parent, Qt::Window) {
    setWindowTitle(QStringLiteral("Custom Android Emulator · Display Window"));
    resize(480, 900);
    setStyleSheet(StudioTheme::masterStyleSheet());

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Top Studio chrome bar matching .detached view
    auto* topChrome = new QFrame(this);
    topChrome->setObjectName(QStringLiteral("studioChrome"));
    topChrome->setFixedHeight(52);
    auto* topBar = new QHBoxLayout(topChrome);
    topBar->setContentsMargins(16, 0, 16, 0);
    topBar->setSpacing(10);

    auto* titleLbl = new QLabel(QStringLiteral("Display window"), topChrome);
    titleLbl->setStyleSheet(QStringLiteral("QLabel { font-weight: 650; font-size: 14px; color: #F2F4F8; }"));
    topBar->addWidget(titleLbl);

    m_telemetryLabel = StudioTheme::makePill(QStringLiteral("0.0 FPS · Waiting"), StudioTheme::PillTone::Gray, topChrome);
    topBar->addWidget(m_telemetryLabel);
    topBar->addStretch();

    auto* aspectBtn = StudioTheme::makeStudioButton(QString(), QStringLiteral("Fit Aspect"), QString(), topChrome);
    aspectBtn->setFocusPolicy(Qt::NoFocus);
    connect(aspectBtn, &QPushButton::clicked, this, &DetachedDisplayWindow::onMatchAspectClicked);
    topBar->addWidget(aspectBtn);

    m_pinBtn = StudioTheme::makeStudioButton(QString(), QStringLiteral("Pin Top"), QString(), topChrome);
    m_pinBtn->setCheckable(true);
    m_pinBtn->setFocusPolicy(Qt::NoFocus);
    connect(m_pinBtn, &QPushButton::toggled, this, &DetachedDisplayWindow::onAlwaysOnTopToggled);
    topBar->addWidget(m_pinBtn);

    auto* reDockBtn = StudioTheme::makeIconButton(QStringLiteral("dock"), QStringLiteral("Re-dock to Display tab"), 34, topChrome);
    reDockBtn->setObjectName(QStringLiteral("primaryActionButton"));
    reDockBtn->setStyleSheet(QStringLiteral("QPushButton { padding: 0; border-radius: 9px; }"));
    reDockBtn->setIcon(StudioTheme::icon(QStringLiteral("dock"), QColor(QStringLiteral("#14243B")), 17));
    reDockBtn->setFocusPolicy(Qt::NoFocus);
    connect(reDockBtn, &QPushButton::clicked, this, [this]() {
        m_reDockEmitted = true;
        emit reDockRequested();
    });
    topBar->addWidget(reDockBtn);
    root->addWidget(topChrome);

    // Stage area
    auto* body = new QWidget(this);
    body->setStyleSheet(QStringLiteral("background-color: #1E1E1E;"));
    auto* bodyLay = new QVBoxLayout(body);
    bodyLay->setContentsMargins(12, 12, 12, 12);
    bodyLay->setSpacing(10);

    auto* stageCard = new QWidget(body);
    stageCard->setStyleSheet(QStringLiteral("background: transparent; border: 0;"));
    auto* stageLay = new QHBoxLayout(stageCard);
    stageLay->setContentsMargins(0, 0, 0, 0);
    stageLay->setSpacing(10);

    m_viewportHostLayout = new QVBoxLayout();
    m_viewportHostLayout->setContentsMargins(0, 0, 0, 0);
    stageLay->addLayout(m_viewportHostLayout, 1);

    // Right floating dock inside detached stage
    auto* dock = new QFrame(stageCard);
    dock->setObjectName(QStringLiteral("studioFloatingDock"));
    auto* dockLay = new QVBoxLayout(dock);
    dockLay->setContentsMargins(6, 6, 6, 6);
    dockLay->setSpacing(4);

    auto addDock = [this, dock, dockLay](const QString& ico, const QString& tip, HardwareKey key, bool pink = false) {
        auto* b = new QPushButton(dock);
        b->setObjectName(QStringLiteral("studioDockBtn"));
        b->setFixedSize(34, 34);
        b->setToolTip(tip);
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::NoFocus);
        b->setIcon(StudioTheme::icon(ico, pink ? QColor(StudioTheme::kAccentPink) : QColor(QStringLiteral("#C5D8F4")), 17));
        b->setIconSize(QSize(17, 17));
        connect(b, &QPushButton::pressed, this, [this, key]() { emit hardwareKeyTriggered(key, true); });
        connect(b, &QPushButton::released, this, [this, key]() { emit hardwareKeyTriggered(key, false); });
        dockLay->addWidget(b);
        return b;
    };

    addDock(QStringLiteral("power"), QStringLiteral("Power"), HardwareKey::Power, true);
    addDock(QStringLiteral("plus"), QStringLiteral("Volume Up"), HardwareKey::VolumeUp);
    addDock(QStringLiteral("minus"), QStringLiteral("Volume Down"), HardwareKey::VolumeDown);
    addDock(QStringLiteral("back"), QStringLiteral("Android Back"), HardwareKey::Back);
    addDock(QStringLiteral("home"), QStringLiteral("Android Home"), HardwareKey::Home);
    addDock(QStringLiteral("layers"), QStringLiteral("Recent Apps"), HardwareKey::Recents);

    auto* rotBtn = StudioTheme::makeIconButton(QStringLiteral("refresh"), QStringLiteral("Rotate Display"), 34, dock);
    rotBtn->setObjectName(QStringLiteral("studioDockBtn"));
    rotBtn->setFocusPolicy(Qt::NoFocus);
    connect(rotBtn, &QPushButton::clicked, this, [this]() { emit hardwareKeyTriggered(HardwareKey::RotateScreen, true); });
    dockLay->addWidget(rotBtn);

    auto* snapBtn = StudioTheme::makeIconButton(QStringLiteral("camera"), QStringLiteral("Screenshot"), 34, dock);
    snapBtn->setObjectName(QStringLiteral("studioDockBtn"));
    snapBtn->setFocusPolicy(Qt::NoFocus);
    connect(snapBtn, &QPushButton::clicked, this, &DetachedDisplayWindow::screenshotRequested);
    dockLay->addWidget(snapBtn);

    auto* shadeBtn = StudioTheme::makeIconButton(QStringLiteral("shade"), QStringLiteral("Expand Notification Shade"), 34, dock);
    shadeBtn->setObjectName(QStringLiteral("studioDockBtn"));
    shadeBtn->setFocusPolicy(Qt::NoFocus);
    connect(shadeBtn, &QPushButton::clicked, this, [this]() { emit hardwareKeyTriggered(HardwareKey::NotificationShade, true); });
    dockLay->addWidget(shadeBtn);

    stageLay->addWidget(dock, 0, Qt::AlignVCenter);
    bodyLay->addWidget(stageCard, 1);
    root->addWidget(body, 1);
}

void DetachedDisplayWindow::attachViewport(DisplayViewport* viewport) {
    if (!viewport) return;
    m_reDockEmitted = false;
    m_viewport = viewport;
    m_viewportHostLayout->addWidget(viewport, 1);
    fitToPhoneSize();
    viewport->show();
    viewport->setFocus();
}

DisplayViewport* DetachedDisplayWindow::takeViewport() {
    DisplayViewport* vp = m_viewport;
    if (vp) {
        m_viewportHostLayout->removeWidget(vp);
        m_viewport = nullptr;
    }
    return vp;
}

void DetachedDisplayWindow::updateTelemetry(double fps, const QSize& fbSize, bool hardwareAccel) {
    if (!m_telemetryLabel) return;
    const QSize shown = (fbSize.width() > 0 && fbSize.height() > 0)
                            ? fbSize
                            : (m_viewport ? m_viewport->targetResolution() : QSize(720, 1560));
    m_telemetryLabel->setText(QStringLiteral("%1 FPS · %2×%3 · %4")
                                  .arg(fps, 0, 'f', 1)
                                  .arg(shown.width())
                                  .arg(shown.height())
                                  .arg(hardwareAccel ? QStringLiteral("GL") : QStringLiteral("SW")));
    StudioTheme::setPillTone(m_telemetryLabel, fps > 1.0 ? StudioTheme::PillTone::Green : StudioTheme::PillTone::Gray);
}

void DetachedDisplayWindow::onAlwaysOnTopToggled(bool checked) {
    const Qt::WindowFlags flags = windowFlags();
    if (checked) {
        setWindowFlags(flags | Qt::WindowStaysOnTopHint);
    } else {
        setWindowFlags(flags & ~Qt::WindowStaysOnTopHint);
    }
    show();
}

void DetachedDisplayWindow::fitToPhoneSize() {
    const QSize phone = m_viewport ? m_viewport->effectivePhoneSize() : QSize(720, 1560);
    if (phone.width() <= 0 || phone.height() <= 0) return;

    QRect avail(0, 0, 1280, 900);
    if (QScreen* scr = QGuiApplication::primaryScreen()) {
        avail = scr->availableGeometry();
    }

    constexpr int chromeAndMarginsH = 52 + 32 + 24 + 24;
    constexpr int dockAndMarginsW = 32 + 24 + 10 + 48 + 24;
    const int maxPhoneH = qMax(460, static_cast<int>(avail.height() * 0.78) - chromeAndMarginsH);
    const int maxPhoneW = qMax(260, static_cast<int>(avail.width() * 0.75) - dockAndMarginsW);
    const QSize fittedPhone = phone.scaled(QSize(maxPhoneW, maxPhoneH), Qt::KeepAspectRatio);

    resize(fittedPhone.width() + dockAndMarginsW, fittedPhone.height() + chromeAndMarginsH);
}

void DetachedDisplayWindow::onMatchAspectClicked() {
    fitToPhoneSize();
}

void DetachedDisplayWindow::closeEvent(QCloseEvent* event) {
    if (!m_reDockEmitted) {
        m_reDockEmitted = true;
        emit reDockRequested();
    }
    event->accept();
}
