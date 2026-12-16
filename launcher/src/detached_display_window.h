#pragma once

#include "hardware_keys.h"
#include <QCloseEvent>
#include <QWidget>

class DisplayViewport;
class QLabel;
class QPushButton;
class QVBoxLayout;

class DetachedDisplayWindow : public QWidget {
    Q_OBJECT
public:
    explicit DetachedDisplayWindow(QWidget* parent = nullptr);

    void attachViewport(DisplayViewport* viewport);
    DisplayViewport* takeViewport();
    void updateTelemetry(double fps, const QSize& fbSize, bool hardwareAccel);

signals:
    void reDockRequested();
    void hardwareKeyTriggered(HardwareKey key, bool pressed);
    void screenshotRequested();

protected:
    void closeEvent(QCloseEvent* event) override;

private slots:
    void onAlwaysOnTopToggled(bool checked);
    void onMatchAspectClicked();

private:
    void fitToPhoneSize();

    QVBoxLayout* m_viewportHostLayout = nullptr;
    DisplayViewport* m_viewport = nullptr;
    QLabel* m_telemetryLabel = nullptr;
    QPushButton* m_pinBtn = nullptr;
    bool m_reDockEmitted = false;
};
