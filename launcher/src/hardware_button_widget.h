#pragma once
#include "hardware_keys.h"
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>

/**
 * @brief Floating device control dock (Power, Volume, Back, Home, Recents, Rotate, Screenshot, Shade).
 */
class HardwareButtonWidget : public QWidget {
    Q_OBJECT
public:
    explicit HardwareButtonWidget(QWidget* parent = nullptr);

    void updateHardwareState(const QString& lastKey, int linuxCode, int irqCount, const QString& driverStatus);

signals:
    void keyPressed(HardwareKey key);
    void keyReleased(HardwareKey key);
    void screenshotRequested();
    void rotateRequested();
    void hardwareStateChanged(const QString& lastKey, int linuxCode, int irqCount, const QString& driverStatus);

private:
    void setupUi();
    QPushButton* createDockButton(const QString& iconName, const QString& tooltip, bool pinkTone = false);

    QPushButton* m_powerBtn = nullptr;
    QPushButton* m_volUpBtn = nullptr;
    QPushButton* m_volDownBtn = nullptr;
    QPushButton* m_backBtn = nullptr;
    QPushButton* m_homeBtn = nullptr;
    QPushButton* m_recentsBtn = nullptr;
    QPushButton* m_rotateBtn = nullptr;
    QPushButton* m_screenshotBtn = nullptr;
    QPushButton* m_notifBtn = nullptr;
};
