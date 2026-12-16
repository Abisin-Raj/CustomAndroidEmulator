#pragma once
#include "hardware_keys.h"
#include <QWidget>
#include <QPushButton>
#include <QVBoxLayout>
#include <QLabel>

/**
 * @brief Reusable widget displaying physical hardware buttons, Android navigation controls,
 * and a real-time Hardware Input Inspector panel.
 */
class HardwareButtonWidget : public QWidget {
    Q_OBJECT
public:
    explicit HardwareButtonWidget(QWidget* parent = nullptr);

    /**
     * @brief Updates the real-time Hardware Input Inspector status.
     */
    void updateHardwareState(const QString& lastKey, int linuxCode, int irqCount, const QString& driverStatus);

signals:
    void keyPressed(HardwareKey key);
    void keyReleased(HardwareKey key);
    void screenshotRequested();
    void rotateRequested();

private:
    void setupUi();
    QPushButton* createButton(const QString& text, const QString& tooltip, const QString& colorClass, int width = 48, int height = 42);

    QPushButton* m_volUpBtn = nullptr;
    QPushButton* m_volDownBtn = nullptr;
    QPushButton* m_powerBtn = nullptr;
    QPushButton* m_backBtn = nullptr;
    QPushButton* m_homeBtn = nullptr;
    QPushButton* m_recentsBtn = nullptr;
    QPushButton* m_rotateBtn = nullptr;
    QPushButton* m_screenshotBtn = nullptr;
    QPushButton* m_notifBtn = nullptr;

    QLabel* m_lastKeyLabel = nullptr;
    QLabel* m_codeLabel = nullptr;
    QLabel* m_irqLabel = nullptr;
    QLabel* m_driverStatusLabel = nullptr;
};
