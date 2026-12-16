#pragma once

#include <QWidget>
#include <QPoint>
#include "hardware_keys.h"

class DisplayViewport;
class QEvent;
class QFrame;
class QHBoxLayout;
class QPushButton;
class QVBoxLayout;

/**
 * @brief Borderless phone-screen-only detached display window with a foldable sidebar.
 *
 * When folded (default), only the rounded phone bezel and a compact ">>" edge handle
 * are visible. Clicking ">>" unfolds the floating utility/hardware control bar without
 * shifting the phone viewport size; clicking "<<" folds it back down.
 */
class DetachedDisplayWindow : public QWidget {
    Q_OBJECT
public:
    explicit DetachedDisplayWindow(QWidget* parent = nullptr);

    void attachViewport(DisplayViewport* viewport);
    DisplayViewport* takeViewport();
    void updateTelemetry(double fps, const QSize& fbSize, bool hardwareAccel);

    void setSidebarExpanded(bool expanded);
    bool isSidebarExpanded() const { return m_sidebarExpanded; }

signals:
    void reDockRequested();
    void hardwareKeyTriggered(HardwareKey key, bool pressed);
    void screenshotRequested();

protected:
    void closeEvent(QCloseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private slots:
    void onAlwaysOnTopToggled(bool checked);
    void onMatchAspectClicked();

private:
    int currentSidebarStripWidth() const;
    void fitToPhoneSize();
    void beginDragMove(const QPoint& globalPos);

    QWidget* m_viewportHost = nullptr;
    QVBoxLayout* m_viewportHostLayout = nullptr;
    QWidget* m_sidebarHost = nullptr;
    QPushButton* m_foldTabBtn = nullptr;
    QFrame* m_expandedBar = nullptr;
    QPushButton* m_dragBtn = nullptr;
    QPushButton* m_pinBtn = nullptr;
    DisplayViewport* m_viewport = nullptr;

    bool m_sidebarExpanded = false;
    bool m_reDockEmitted = false;
    bool m_foldBtnDragging = false;
    bool m_manualDragging = false;
    QPoint m_pressGlobalPos;
    QPoint m_dragOffset;
};
