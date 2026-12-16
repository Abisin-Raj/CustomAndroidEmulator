#include "hardware_button_widget.h"
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QLabel>

HardwareButtonWidget::HardwareButtonWidget(QWidget* parent)
    : QWidget(parent) {
    setupUi();
}

QPushButton* HardwareButtonWidget::createButton(const QString& text,
                                                const QString& tooltip,
                                                const QString& colorClass,
                                                int width,
                                                int height) {
    QPushButton* btn = new QPushButton(text, this);
    btn->setToolTip(tooltip);
    btn->setFixedSize(width, height);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::NoFocus);

    btn->setStyleSheet(QString(
        "QPushButton {"
        "   background: #2A2A2A;"
        "   color: #F3F3F3;"
        "   font-size: 14px;"
        "   font-weight: bold;"
        "   border: 1px solid #3A3A3A;"
        "   border-radius: 4px;"
        "   padding: 2px;"
        "}"
        "QPushButton:hover {"
        "   background: #383838;"
        "   border: 1px solid %1;"
        "}"
        "QPushButton:pressed {"
        "   background: %1;"
        "   color: #ffffff;"
        "   border: 1px solid #ffffff;"
        "   padding-top: 4px;"
        "}"
    ).arg(colorClass));

    auto* shadow = new QGraphicsDropShadowEffect(btn);
    shadow->setBlurRadius(8);
    shadow->setColor(QColor(0, 0, 0, 160));
    shadow->setOffset(0, 2);
    btn->setGraphicsEffect(shadow);

    return btn;
}

void HardwareButtonWidget::setupUi() {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 6, 4, 6);
    layout->setSpacing(8);
    layout->setAlignment(Qt::AlignTop | Qt::AlignHCenter);

    auto* title = new QLabel(QStringLiteral("DEVICE"), this);
    title->setAlignment(Qt::AlignCenter);
    title->setStyleSheet(QStringLiteral("color: #C8C8C8; font-size: 10px; font-weight: 600;"));
    layout->addWidget(title);

    m_volUpBtn = createButton(QStringLiteral("+"), QStringLiteral("Volume Up (Ctrl+Up)"), QStringLiteral("#0078D4"));
    layout->addWidget(m_volUpBtn);
    connect(m_volUpBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::VolumeUp); });
    connect(m_volUpBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::VolumeUp); });

    m_volDownBtn = createButton(QStringLiteral("-"), QStringLiteral("Volume Down (Ctrl+Down)"), QStringLiteral("#0078D4"));
    layout->addWidget(m_volDownBtn);
    connect(m_volDownBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::VolumeDown); });
    connect(m_volDownBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::VolumeDown); });

    m_powerBtn = createButton(QStringLiteral("PWR"), QStringLiteral("Power (Ctrl+P)"), QStringLiteral("#C42B1C"));
    layout->addWidget(m_powerBtn);
    connect(m_powerBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::Power); });
    connect(m_powerBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::Power); });

    layout->addSpacing(6);

    auto* navTitle = new QLabel(QStringLiteral("NAV"), this);
    navTitle->setAlignment(Qt::AlignCenter);
    navTitle->setStyleSheet(QStringLiteral("color: #4CC2D0; font-size: 10px; font-weight: 600;"));
    layout->addWidget(navTitle);

    m_backBtn = createButton(QStringLiteral("◀"), QStringLiteral("Android Back"), QStringLiteral("#4CC2D0"));
    layout->addWidget(m_backBtn);
    connect(m_backBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::Back); });
    connect(m_backBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::Back); });

    m_homeBtn = createButton(QStringLiteral("●"), QStringLiteral("Android Home"), QStringLiteral("#4CC2D0"));
    layout->addWidget(m_homeBtn);
    connect(m_homeBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::Home); });
    connect(m_homeBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::Home); });

    m_recentsBtn = createButton(QStringLiteral("■"), QStringLiteral("Recent Apps"), QStringLiteral("#4CC2D0"));
    layout->addWidget(m_recentsBtn);
    connect(m_recentsBtn, &QPushButton::pressed, this, [this]() { emit keyPressed(HardwareKey::Recents); });
    connect(m_recentsBtn, &QPushButton::released, this, [this]() { emit keyReleased(HardwareKey::Recents); });

    layout->addSpacing(6);

    auto* toolsTitle = new QLabel(QStringLiteral("TOOLS"), this);
    toolsTitle->setAlignment(Qt::AlignCenter);
    toolsTitle->setStyleSheet(QStringLiteral("color: #C8C8C8; font-size: 10px; font-weight: 600;"));
    layout->addWidget(toolsTitle);

    m_rotateBtn = createButton(QStringLiteral("⟳"), QStringLiteral("Rotate Portrait / Landscape"), QStringLiteral("#6CCB5F"), 48, 34);
    layout->addWidget(m_rotateBtn);
    connect(m_rotateBtn, &QPushButton::clicked, this, [this]() {
        emit keyPressed(HardwareKey::RotateScreen);
        emit rotateRequested();
    });

    m_screenshotBtn = createButton(QStringLiteral("📷"), QStringLiteral("Save Screenshot"), QStringLiteral("#6CCB5F"), 48, 34);
    layout->addWidget(m_screenshotBtn);
    connect(m_screenshotBtn, &QPushButton::clicked, this, [this]() {
        emit screenshotRequested();
    });

    m_notifBtn = createButton(QStringLiteral("▾"), QStringLiteral("Expand Notification Shade"), QStringLiteral("#6CCB5F"), 48, 34);
    layout->addWidget(m_notifBtn);
    connect(m_notifBtn, &QPushButton::clicked, this, [this]() {
        emit keyPressed(HardwareKey::NotificationShade);
    });

    layout->addSpacing(8);

    auto* inspectorFrame = new QFrame(this);
    inspectorFrame->setStyleSheet(QStringLiteral("QFrame { background: #202020; border: 1px solid #3A3A3A; border-radius: 6px; padding: 6px; }"));
    auto* inspLayout = new QVBoxLayout(inspectorFrame);
    inspLayout->setContentsMargins(6, 6, 6, 6);
    inspLayout->setSpacing(4);

    auto* inspTitle = new QLabel(QStringLiteral("INSPECTOR"), inspectorFrame);
    inspTitle->setAlignment(Qt::AlignCenter);
    inspTitle->setStyleSheet(QStringLiteral("color: #4CC2D0; font-size: 9px; font-weight: 600; border: none;"));
    inspLayout->addWidget(inspTitle);

    m_lastKeyLabel = new QLabel(QStringLiteral("Key: None"), inspectorFrame);
    m_lastKeyLabel->setStyleSheet(QStringLiteral("color: #F3F3F3; font-size: 10px; border: none;"));
    inspLayout->addWidget(m_lastKeyLabel);

    m_codeLabel = new QLabel(QStringLiteral("Code: -"), inspectorFrame);
    m_codeLabel->setStyleSheet(QStringLiteral("color: #A0A0A0; font-size: 10px; border: none;"));
    inspLayout->addWidget(m_codeLabel);

    m_irqLabel = new QLabel(QStringLiteral("IRQs: 0"), inspectorFrame);
    m_irqLabel->setStyleSheet(QStringLiteral("color: #6CCB5F; font-size: 10px; font-weight: 600; border: none;"));
    inspLayout->addWidget(m_irqLabel);

    m_driverStatusLabel = new QLabel(QStringLiteral("Status: Active"), inspectorFrame);
    m_driverStatusLabel->setStyleSheet(QStringLiteral("color: #A0A0A0; font-size: 9px; border: none;"));
    inspLayout->addWidget(m_driverStatusLabel);

    layout->addWidget(inspectorFrame);
    layout->addStretch();
    setStyleSheet(QStringLiteral("background: transparent;"));
}

void HardwareButtonWidget::updateHardwareState(const QString& lastKey, int linuxCode, int irqCount, const QString& driverStatus) {
    if (m_lastKeyLabel) m_lastKeyLabel->setText(QString("Key: %1").arg(lastKey));
    if (m_codeLabel) m_codeLabel->setText(QString("Code: %1").arg(linuxCode));
    if (m_irqLabel) m_irqLabel->setText(QString("IRQs: %1").arg(irqCount));
    if (m_driverStatusLabel) m_driverStatusLabel->setText(QString("Status: %1").arg(driverStatus));
}
