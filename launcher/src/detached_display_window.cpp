#include "detached_display_window.h"
#include "display_viewport.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

DetachedDisplayWindow::DetachedDisplayWindow(QWidget* parent)
    : QWidget(parent, Qt::Window) {
    setWindowTitle(QStringLiteral("Android Display Port (Detached)"));
    resize(440, 860);
    setStyleSheet(QStringLiteral(
        "QWidget { background-color: #181818; color: #F3F3F3; }"
        "QPushButton { background-color: #2A2A2A; color: #F3F3F3; border: 1px solid #3A3A3A; border-radius: 4px; padding: 4px 8px; }"
        "QPushButton:hover { background-color: #383838; }"
        "QPushButton:checked { background-color: #0078D4; border-color: #60CDFF; }"));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    auto* topBar = new QHBoxLayout();
    topBar->setSpacing(6);
    m_telemetryLabel = new QLabel(QStringLiteral("0.0 FPS | Waiting"), this);
    m_telemetryLabel->setStyleSheet(QStringLiteral("color: #4CC2D0; font-weight: 600; font-size: 11px;"));
    topBar->addWidget(m_telemetryLabel, 1);

    auto* aspectBtn = new QPushButton(QStringLiteral("Fit Aspect"), this);
    aspectBtn->setFocusPolicy(Qt::NoFocus);
    connect(aspectBtn, &QPushButton::clicked, this, &DetachedDisplayWindow::onMatchAspectClicked);
    topBar->addWidget(aspectBtn);

    m_pinBtn = new QPushButton(QStringLiteral("Pin Top"), this);
    m_pinBtn->setCheckable(true);
    m_pinBtn->setFocusPolicy(Qt::NoFocus);
    connect(m_pinBtn, &QPushButton::toggled, this, &DetachedDisplayWindow::onAlwaysOnTopToggled);
    topBar->addWidget(m_pinBtn);

    auto* reDockBtn = new QPushButton(QStringLiteral("Re-dock"), this);
    reDockBtn->setFocusPolicy(Qt::NoFocus);
    connect(reDockBtn, &QPushButton::clicked, this, [this]() {
        m_reDockEmitted = true;
        emit reDockRequested();
    });
    topBar->addWidget(reDockBtn);
    root->addLayout(topBar);

    m_viewportHostLayout = new QVBoxLayout();
    m_viewportHostLayout->setContentsMargins(0, 0, 0, 0);
    root->addLayout(m_viewportHostLayout, 1);

    auto* navBar = new QHBoxLayout();
    navBar->setSpacing(6);
    auto addNav = [this, navBar](const QString& label, const QString& tip, HardwareKey key) {
        auto* b = new QPushButton(label, this);
        b->setToolTip(tip);
        b->setFocusPolicy(Qt::NoFocus);
        connect(b, &QPushButton::pressed, this, [this, key]() { emit hardwareKeyTriggered(key, true); });
        connect(b, &QPushButton::released, this, [this, key]() { emit hardwareKeyTriggered(key, false); });
        navBar->addWidget(b);
    };

    addNav(QStringLiteral("◀ Back"), QStringLiteral("Android Back"), HardwareKey::Back);
    addNav(QStringLiteral("● Home"), QStringLiteral("Android Home"), HardwareKey::Home);
    addNav(QStringLiteral("■ Recents"), QStringLiteral("Recent Apps"), HardwareKey::Recents);
    addNav(QStringLiteral("Vol+"), QStringLiteral("Volume Up"), HardwareKey::VolumeUp);
    addNav(QStringLiteral("Vol-"), QStringLiteral("Volume Down"), HardwareKey::VolumeDown);
    addNav(QStringLiteral("Power"), QStringLiteral("Power"), HardwareKey::Power);

    auto* rotBtn = new QPushButton(QStringLiteral("⟳"), this);
    rotBtn->setToolTip(QStringLiteral("Rotate Screen"));
    rotBtn->setFocusPolicy(Qt::NoFocus);
    connect(rotBtn, &QPushButton::clicked, this, [this]() { emit hardwareKeyTriggered(HardwareKey::RotateScreen, true); });
    navBar->addWidget(rotBtn);

    auto* snapBtn = new QPushButton(QStringLiteral("📷"), this);
    snapBtn->setToolTip(QStringLiteral("Save Screenshot"));
    snapBtn->setFocusPolicy(Qt::NoFocus);
    connect(snapBtn, &QPushButton::clicked, this, &DetachedDisplayWindow::screenshotRequested);
    navBar->addWidget(snapBtn);

    root->addLayout(navBar);
}

void DetachedDisplayWindow::attachViewport(DisplayViewport* viewport) {
    if (!viewport) return;
    m_reDockEmitted = false;
    m_viewport = viewport;
    m_viewportHostLayout->addWidget(viewport, 1);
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
    m_telemetryLabel->setText(QStringLiteral("%1 FPS | %2x%3 | %4")
                                  .arg(fps, 0, 'f', 1)
                                  .arg(fbSize.width())
                                  .arg(fbSize.height())
                                  .arg(hardwareAccel ? QStringLiteral("GL") : QStringLiteral("SW")));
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

void DetachedDisplayWindow::onMatchAspectClicked() {
    if (!m_viewport) return;
    const QSize fb = m_viewport->framebufferSize();
    if (fb.width() <= 0 || fb.height() <= 0) return;
    const int targetW = width();
    const int chromeH = 74;
    const int targetH = qMax(360, (targetW * fb.height()) / fb.width() + chromeH);
    resize(targetW, targetH);
}

void DetachedDisplayWindow::closeEvent(QCloseEvent* event) {
    if (!m_reDockEmitted) {
        m_reDockEmitted = true;
        emit reDockRequested();
    }
    event->accept();
}
