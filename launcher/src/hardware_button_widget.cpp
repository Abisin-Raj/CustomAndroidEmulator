#include "hardware_button_widget.h"
#include "studio_theme.h"

#include <QFrame>

HardwareButtonWidget::HardwareButtonWidget(QWidget* parent)
    : QWidget(parent) {
    setupUi();
}

QPushButton* HardwareButtonWidget::createDockButton(const QString& iconName,
                                                    const QString& tooltip,
                                                    bool pinkTone) {
    auto* btn = new QPushButton(this);
    btn->setObjectName(QStringLiteral("studioDockBtn"));
    btn->setToolTip(tooltip);
    btn->setFixedSize(34, 34);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::NoFocus);
    const QColor icColor = pinkTone ? QColor(StudioTheme::kAccentPink)
                                    : QColor(QStringLiteral("#C5D8F4"));
    btn->setIcon(StudioTheme::icon(iconName, icColor, 17));
    btn->setIconSize(QSize(17, 17));
    return btn;
}

void HardwareButtonWidget::setupUi() {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setAlignment(Qt::AlignCenter);

    auto* dock = new QFrame(this);
    dock->setObjectName(QStringLiteral("studioFloatingDock"));
    auto* layout = new QVBoxLayout(dock);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);
    layout->setAlignment(Qt::AlignHCenter);

    m_powerBtn = createDockButton(QStringLiteral("power"), QStringLiteral("Power (Ctrl+P)"), true);
    layout->addWidget(m_powerBtn);
    connect(m_powerBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::Power); });
    connect(m_powerBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::Power); });

    m_volUpBtn = createDockButton(QStringLiteral("plus"), QStringLiteral("Volume Up (Ctrl+Up)"));
    layout->addWidget(m_volUpBtn);
    connect(m_volUpBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::VolumeUp); });
    connect(m_volUpBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::VolumeUp); });

    m_volDownBtn = createDockButton(QStringLiteral("minus"), QStringLiteral("Volume Down (Ctrl+Down)"));
    layout->addWidget(m_volDownBtn);
    connect(m_volDownBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::VolumeDown); });
    connect(m_volDownBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::VolumeDown); });

    m_backBtn = createDockButton(QStringLiteral("back"), QStringLiteral("Android Back"));
    layout->addWidget(m_backBtn);
    connect(m_backBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::Back); });
    connect(m_backBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::Back); });

    m_homeBtn = createDockButton(QStringLiteral("home"), QStringLiteral("Android Home"));
    layout->addWidget(m_homeBtn);
    connect(m_homeBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::Home); });
    connect(m_homeBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::Home); });

    m_recentsBtn = createDockButton(QStringLiteral("layers"), QStringLiteral("Recent Apps"));
    layout->addWidget(m_recentsBtn);
    connect(m_recentsBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::Recents); });
    connect(m_recentsBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::Recents); });

    m_rotateBtn = createDockButton(QStringLiteral("refresh"), QStringLiteral("Rotate Display"));
    layout->addWidget(m_rotateBtn);
    connect(m_rotateBtn, &QPushButton::clicked, this, [this]() {
        emit keyPressed(HardwareKey::RotateScreen);
        emit rotateRequested();
    });

    m_screenshotBtn = createDockButton(QStringLiteral("camera"), QStringLiteral("Screenshot"));
    layout->addWidget(m_screenshotBtn);
    connect(m_screenshotBtn, &QPushButton::clicked, this, [this]() {
        emit screenshotRequested();
    });

    m_notifBtn = createDockButton(QStringLiteral("shade"), QStringLiteral("Expand Notification Shade"));
    layout->addWidget(m_notifBtn);
    connect(m_notifBtn, &QPushButton::clicked, this, [this]() {
        emit keyPressed(HardwareKey::NotificationShade);
    });

    outer->addWidget(dock);
    setStyleSheet(QStringLiteral("background: transparent;"));
}

void HardwareButtonWidget::updateHardwareState(const QString& lastKey,
                                               int linuxCode,
                                               int irqCount,
                                               const QString& driverStatus) {
    emit hardwareStateChanged(lastKey, linuxCode, irqCount, driverStatus);
}
