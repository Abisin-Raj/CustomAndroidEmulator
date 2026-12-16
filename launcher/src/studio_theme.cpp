#include "studio_theme.h"

#include <QGridLayout>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPixmap>
#include <QtMath>
#include <algorithm>

namespace StudioTheme {

QString masterStyleSheet() {
    return QStringLiteral(R"QSS(
    QMainWindow, QDialog {
        background-color: #101114;
        color: #F2F4F8;
        font-family: "Segoe UI", system-ui, sans-serif;
        font-size: 13px;
    }
    QWidget {
        color: #F2F4F8;
        font-family: "Segoe UI", system-ui, sans-serif;
        font-size: 13px;
    }
    QWidget#studioViewport {
        background-color: #101114;
    }
    QFrame#studioChrome {
        background-color: #141519;
        border-bottom: 1px solid #30343E;
    }
    QFrame#studioRail {
        background-color: #141519;
        border-right: 1px solid #30343E;
    }
    QFrame#studioFooter {
        background-color: #141519;
        border-top: 1px solid #30343E;
    }
    QScrollArea, QStackedWidget {
        background-color: transparent;
        border: 0;
    }
    QFrame#studioCard, QGroupBox {
        background-color: #1B1E24;
        border: 1px solid #30343E;
        border-radius: 13px;
    }
    QGroupBox {
        margin-top: 14px;
        padding: 20px 16px 14px 16px;
        font-weight: 600;
    }
    QGroupBox::title {
        subcontrol-origin: margin;
        left: 14px;
        padding: 0 6px;
        color: #8AB7FF;
        font-size: 12px;
    }
    QFrame#studioCardBar {
        background-color: transparent;
        border: 0;
        border-bottom: 1px solid #30343E;
    }
    QFrame#studioStage {
        background-color: #14161B;
        border: 1px solid #30343E;
        border-radius: 13px;
    }
    QFrame#studioPhoneFrame {
        background-color: #07090E;
        border: 3px solid #6D7F9A;
        border-radius: 26px;
    }
    QFrame#studioFloatingDock {
        background-color: rgba(29, 32, 38, 224);
        border: 1px solid #40506A;
        border-radius: 11px;
    }
    QFrame#studioNote {
        background-color: #211C2A;
        border: 1px solid #3C3549;
        border-radius: 8px;
    }
    QLabel#studioNoteText {
        color: #E7CBE8;
        font-size: 12px;
    }
    QLabel#studioEyebrow {
        color: #8AB7FF;
        font-size: 11px;
        font-weight: 700;
        letter-spacing: 2px;
    }
    QLabel#studioCap {
        color: #ADB4C0;
        font-size: 11px;
        font-weight: 700;
        letter-spacing: 1.5px;
    }
    QLabel#studioH1 {
        color: #F2F4F8;
        font-size: 28px;
        font-weight: 700;
    }
    QLabel#studioH2 {
        color: #F2F4F8;
        font-size: 16px;
        font-weight: 650;
    }
    QLabel#studioMuted {
        color: #ADB4C0;
        font-size: 12px;
    }
    QLabel#studioInspectCode {
        color: #8AB7FF;
        font-family: "Consolas", "Courier New", monospace;
        font-size: 13px;
        font-weight: 600;
    }
    QPushButton {
        background-color: #1D2026;
        color: #F2F4F8;
        border: 1px solid #30343E;
        border-radius: 8px;
        padding: 7px 12px;
        min-height: 21px;
        font-weight: 500;
    }
    QPushButton:hover {
        background-color: #293342;
        border-color: #465369;
    }
    QPushButton:pressed {
        background-color: #222B39;
    }
    QPushButton:disabled {
        color: #7D8593;
        background-color: #181A20;
        border-color: #262A33;
    }
    QPushButton#primaryActionButton {
        background-color: #8AB7FF;
        color: #14243B;
        border: 1px solid #8AB7FF;
        font-weight: 650;
    }
    QPushButton#primaryActionButton:hover {
        background-color: #B3D0FF;
        border-color: #B3D0FF;
    }
    QPushButton#primaryActionButton:pressed {
        background-color: #7AA7F2;
    }
    QPushButton#primaryActionButton:disabled {
        background-color: #2A3548;
        color: #7C8FA8;
        border-color: #36455E;
    }
    QPushButton#dangerActionButton, QPushButton#warnActionButton {
        background-color: #1D2026;
        color: #F5D0DF;
        border: 1px solid #4A3540;
        font-weight: 600;
    }
    QPushButton#dangerActionButton:hover, QPushButton#warnActionButton:hover {
        background-color: #382C34;
        border-color: #6B4A58;
    }
    QPushButton#railNavButton {
        background-color: transparent;
        border: 0;
        border-radius: 9px;
        padding: 0;
        color: #ADB4C0;
    }
    QPushButton#railNavButton:hover {
        background-color: #293342;
    }
    QPushButton#railNavButton:checked {
        background-color: #27364D;
        color: #A9CDFF;
    }
    QPushButton#studioIconBtn {
        background-color: transparent;
        border: 0;
        border-radius: 9px;
        padding: 0;
        color: #C5D8F4;
    }
    QPushButton#studioIconBtn:hover {
        background-color: #293342;
    }
    QPushButton#studioIconBtn:checked {
        background-color: #27364D;
        color: #8AB7FF;
    }
    QPushButton#studioDockBtn {
        background-color: transparent;
        border: 0;
        border-radius: 8px;
        padding: 0;
    }
    QPushButton#studioDockBtn:hover {
        background-color: #293342;
    }
    QPushButton#studioDockBtn:pressed {
        background-color: #27364D;
    }
    QPushButton#settingsCatButton {
        background-color: transparent;
        border: 0;
        border-radius: 8px;
        padding: 9px 12px;
        text-align: left;
        color: #ADB4C0;
        font-weight: 500;
    }
    QPushButton#settingsCatButton:hover {
        background-color: #293342;
        color: #F2F4F8;
    }
    QPushButton#settingsCatButton:checked {
        background-color: #293952;
        color: #CCE0FF;
        font-weight: 600;
    }
    QPushButton#studioTabButton {
        background-color: transparent;
        border: 0;
        border-bottom: 2px solid transparent;
        border-radius: 0;
        padding: 9px 8px;
        color: #ADB4C0;
        font-weight: 500;
    }
    QPushButton#studioTabButton:hover {
        background-color: transparent;
        color: #F2F4F8;
    }
    QPushButton#studioTabButton:checked {
        color: #F2F4F8;
        border-bottom: 2px solid #8AB7FF;
        font-weight: 600;
    }
    QPushButton#studioStatBlue {
        background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #222B39, stop:0.75 #1B1E24, stop:1 #1B1E24);
        border: 1px solid #30343E;
        border-radius: 13px;
        text-align: left;
        padding: 0;
    }
    QPushButton#studioStatBlue:hover {
        border-color: #5C749A;
    }
    QPushButton#studioStatPink {
        background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #31282F, stop:0.75 #1B1E24, stop:1 #1B1E24);
        border: 1px solid #30343E;
        border-radius: 13px;
        text-align: left;
        padding: 0;
    }
    QPushButton#studioStatPink:hover {
        border-color: #846072;
    }
    QMenu {
        background-color: #181818;
        color: #F2F4F8;
        border: 1px solid #2D313B;
        border-radius: 10px;
        padding: 6px;
    }
    QMenu::item {
        background-color: transparent;
        color: #F2F4F8;
        padding: 7px 18px 7px 12px;
        border-radius: 7px;
        margin: 1px 0;
        font-size: 13px;
        font-weight: 500;
    }
    QMenu::item:selected {
        background-color: #253042;
        color: #F2F4F8;
    }
    QMenu::item:disabled {
        background-color: transparent;
        color: #7D8593;
    }
    QMenu::separator {
        height: 1px;
        background: #282C36;
        margin: 5px 8px;
    }
    QMenu::icon {
        padding-left: 0px;
    }
    QComboBox, QLineEdit, QSpinBox, QDoubleSpinBox {
        background-color: #1D2026;
        color: #F2F4F8;
        border: 1px solid #30343E;
        border-radius: 8px;
        padding: 7px 10px;
        min-height: 21px;
        selection-background-color: #27364D;
    }
    QComboBox:hover, QLineEdit:hover, QSpinBox:hover, QDoubleSpinBox:hover {
        border-color: #4D576B;
    }
    QComboBox:focus, QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus {
        border: 1px solid #8AB7FF;
    }
    QComboBox::drop-down {
        border: 0;
        width: 24px;
    }
    QComboBox QAbstractItemView {
        background-color: #1B1E24;
        color: #F2F4F8;
        border: 1px solid #30343E;
        selection-background-color: #27354A;
        selection-color: #F2F4F8;
        outline: 0;
    }
    QTableWidget, QTreeWidget, QListWidget {
        background-color: #1B1E24;
        alternate-background-color: #1E2229;
        color: #F2F4F8;
        border: 0;
        gridline-color: #2C3038;
        selection-background-color: #27354A;
        selection-color: #F2F4F8;
        outline: 0;
    }
    QTableWidget::item, QListWidget::item {
        padding: 8px 10px;
        border-bottom: 1px solid #2C3038;
    }
    QTableWidget::item:selected, QListWidget::item:selected {
        background-color: #27354A;
        color: #F2F4F8;
    }
    QTableWidget::item:hover, QListWidget::item:hover {
        background-color: #242E3F;
    }
    QHeaderView::section {
        background-color: #20232A;
        color: #B8C4D7;
        border: 0;
        border-bottom: 1px solid #30343E;
        padding: 9px 12px;
        font-weight: 600;
        font-size: 12px;
    }
    QPlainTextEdit, QTextEdit {
        background-color: #121419;
        color: #B5D4FB;
        border: 1px solid #30343E;
        border-radius: 8px;
        padding: 8px;
        font-family: "Consolas", "Courier New", monospace;
        font-size: 12px;
        selection-background-color: #27364D;
    }
    QTabWidget::pane {
        border: 0;
        background-color: transparent;
        margin-top: 8px;
    }
    QTabBar {
        border-bottom: 1px solid #30343E;
    }
    QTabBar::tab {
        background-color: transparent;
        color: #ADB4C0;
        padding: 9px 14px;
        margin-right: 6px;
        border: 0;
        border-bottom: 2px solid transparent;
        font-weight: 500;
    }
    QTabBar::tab:hover {
        color: #F2F4F8;
    }
    QTabBar::tab:selected {
        color: #F2F4F8;
        border-bottom: 2px solid #8AB7FF;
        font-weight: 600;
    }
    QProgressBar {
        background-color: #2D333D;
        color: #F2F4F8;
        border: 0;
        border-radius: 4px;
        height: 8px;
        text-align: center;
        font-size: 11px;
    }
    QProgressBar::chunk {
        background-color: #8AB7FF;
        border-radius: 4px;
    }
    QCheckBox {
        spacing: 8px;
        color: #F2F4F8;
    }
    QCheckBox::indicator {
        width: 16px;
        height: 16px;
        border: 1px solid #4E5666;
        border-radius: 4px;
        background-color: #1D2026;
    }
    QCheckBox::indicator:checked {
        background-color: #8AB7FF;
        border-color: #8AB7FF;
    }
    QCheckBox#studioSwitch {
        spacing: 6px;
    }
    QCheckBox#studioSwitch::indicator {
        width: 38px;
        height: 21px;
        border-radius: 10px;
        border: 1px solid #48505E;
        background-color: #3A404B;
    }
    QCheckBox#studioSwitch::indicator:checked {
        background-color: #8AB7FF;
        border-color: #8AB7FF;
    }
    QLabel#romCountBadge, QLabel#pathSummary {
        background-color: #1D2026;
        color: #ADB4C0;
        border: 1px solid #30343E;
        border-radius: 8px;
        padding: 8px 12px;
        font-family: "Consolas", "Courier New", monospace;
        font-size: 12px;
    }
    QSplitter::handle {
        background-color: #30343E;
        width: 1px;
        height: 1px;
    }
    QScrollBar:vertical {
        background: #141519;
        width: 9px;
        margin: 0;
    }
    QScrollBar::handle:vertical {
        background: #363C48;
        min-height: 28px;
        border-radius: 4px;
    }
    QScrollBar::handle:vertical:hover {
        background: #525C6E;
    }
    QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {
        height: 0;
    }
    QScrollBar:horizontal {
        background: #141519;
        height: 9px;
        margin: 0;
    }
    QScrollBar::handle:horizontal {
        background: #363C48;
        min-width: 28px;
        border-radius: 4px;
    }
    QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal {
        width: 0;
    }
    QToolTip {
        background-color: #20232A;
        color: #F2F4F8;
        border: 1px solid #3C4352;
        border-radius: 6px;
        padding: 5px 8px;
    }
    QMessageBox {
        background-color: #192231;
    }
    )QSS");
}

QIcon dotIcon(const QColor& color, int pxSize) {
    QPixmap pm(pxSize * 2, pxSize * 2);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.scale(pxSize / 24.0, pxSize / 24.0);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.drawEllipse(QPointF(12.0, 12.0), 5.6, 5.6);
    return QIcon(pm);
}

QIcon icon(const QString& name, const QColor& color, int pxSize) {
    QPixmap pm(pxSize * 2, pxSize * 2);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.scale(pxSize / 24.0, pxSize / 24.0);

    QPen pen(color, 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    if (name == QLatin1String("dashboard")) {
        p.drawRoundedRect(3, 3, 7, 7, 1.5, 1.5);
        p.drawRoundedRect(14, 3, 7, 7, 1.5, 1.5);
        p.drawRoundedRect(3, 14, 7, 7, 1.5, 1.5);
        p.drawRoundedRect(14, 14, 7, 7, 1.5, 1.5);
    } else if (name == QLatin1String("display")) {
        p.drawRoundedRect(6, 2, 12, 20, 2.2, 2.2);
        p.drawLine(10, 18, 14, 18);
    } else if (name == QLatin1String("rom")) {
        QPainterPath path;
        path.moveTo(3, 7);
        path.lineTo(12, 3);
        path.lineTo(21, 7);
        path.lineTo(21, 17);
        path.lineTo(12, 21);
        path.lineTo(3, 17);
        path.closeSubpath();
        p.drawPath(path);
        p.drawLine(3, 7, 12, 11);
        p.drawLine(12, 11, 21, 7);
        p.drawLine(12, 11, 12, 21);
    } else if (name == QLatin1String("snap")) {
        p.drawArc(3, 3, 18, 18, 140 * 16, -290 * 16);
        p.drawLine(3, 5, 3, 12);
        p.drawLine(3, 12, 10, 12);
        p.drawLine(12, 7, 12, 12);
        p.drawLine(12, 12, 16, 14);
    } else if (name == QLatin1String("layers")) {
        QPainterPath top;
        top.moveTo(12, 3);
        top.lineTo(21, 7.5);
        top.lineTo(12, 12);
        top.lineTo(3, 7.5);
        top.closeSubpath();
        p.drawPath(top);
        p.drawLine(3, 12, 12, 16.5);
        p.drawLine(12, 16.5, 21, 12);
        p.drawLine(3, 16.5, 12, 21);
        p.drawLine(12, 21, 21, 16.5);
    } else if (name == QLatin1String("settings")) {
        p.drawLine(4, 6, 20, 6);
        p.drawLine(4, 12, 20, 12);
        p.drawLine(4, 18, 20, 18);
        p.setBrush(QColor(kControlBg));
        p.drawEllipse(QPointF(8, 6), 2.1, 2.1);
        p.drawEllipse(QPointF(16, 12), 2.1, 2.1);
        p.drawEllipse(QPointF(10, 18), 2.1, 2.1);
    } else if (name == QLatin1String("logs")) {
        QPainterPath doc;
        doc.moveTo(6, 3);
        doc.lineTo(15, 3);
        doc.lineTo(19, 7);
        doc.lineTo(19, 21);
        doc.lineTo(5, 21);
        doc.lineTo(5, 3);
        doc.closeSubpath();
        p.drawPath(doc);
        p.drawLine(14, 3, 14, 8);
        p.drawLine(14, 8, 19, 8);
        p.drawLine(8, 11, 16, 11);
        p.drawLine(8, 15, 16, 15);
        p.drawLine(8, 18, 13, 18);
    } else if (name == QLatin1String("shell")) {
        p.drawRoundedRect(3, 4, 18, 16, 2.2, 2.2);
        p.drawLine(7, 9, 10, 12);
        p.drawLine(10, 12, 7, 15);
        p.drawLine(13, 15, 17, 15);
    } else if (name == QLatin1String("task")) {
        p.drawRoundedRect(3, 4, 18, 16, 2.2, 2.2);
        QPainterPath wave;
        wave.moveTo(5, 14);
        wave.lineTo(9, 14);
        wave.lineTo(11, 9);
        wave.lineTo(14, 17);
        wave.lineTo(16, 12);
        wave.lineTo(19, 12);
        p.drawPath(wave);
    } else if (name == QLatin1String("disk")) {
        p.drawRoundedRect(3, 6, 18, 12, 2.2, 2.2);
        p.drawLine(3, 13, 21, 13);
        p.drawLine(7, 15.5, 8, 15.5);
        p.drawLine(11, 15.5, 12, 15.5);
    } else if (name == QLatin1String("chip")) {
        p.drawRoundedRect(6, 6, 12, 12, 2.0, 2.0);
        for (int x : {9, 15}) {
            p.drawLine(x, 3, x, 6);
            p.drawLine(x, 18, x, 21);
        }
        for (int y : {9, 15}) {
            p.drawLine(3, y, 6, y);
            p.drawLine(18, y, 21, y);
        }
    } else if (name == QLatin1String("health")) {
        QPainterPath sh;
        sh.moveTo(12, 2);
        sh.lineTo(20, 6);
        sh.lineTo(20, 12);
        sh.quadTo(20, 18, 12, 22);
        sh.quadTo(4, 18, 4, 12);
        sh.lineTo(4, 6);
        sh.closeSubpath();
        p.drawPath(sh);
        p.drawLine(8, 12, 11, 15);
        p.drawLine(11, 15, 16, 9);
    } else if (name == QLatin1String("network")) {
        p.drawArc(3, 7, 18, 14, 35 * 16, 110 * 16);
        p.drawArc(6, 10, 12, 10, 35 * 16, 110 * 16);
        p.drawArc(9, 13, 6, 6, 35 * 16, 110 * 16);
        p.drawPoint(12, 19);
    } else if (name == QLatin1String("refresh")) {
        p.drawArc(4, 4, 16, 16, 35 * 16, 285 * 16);
        p.drawLine(19, 4, 19, 9);
        p.drawLine(19, 9, 14, 9);
    } else if (name == QLatin1String("plus")) {
        p.drawLine(12, 5, 12, 19);
        p.drawLine(5, 12, 19, 12);
    } else if (name == QLatin1String("minus")) {
        p.drawLine(5, 12, 19, 12);
    } else if (name == QLatin1String("arrow")) {
        p.drawLine(4, 12, 19, 12);
        p.drawLine(13, 6, 19, 12);
        p.drawLine(19, 12, 13, 18);
    } else if (name == QLatin1String("check")) {
        p.drawLine(5, 12, 9, 16);
        p.drawLine(9, 16, 19, 6);
    } else if (name == QLatin1String("stop")) {
        p.drawRoundedRect(6, 6, 12, 12, 1.5, 1.5);
    } else if (name == QLatin1String("play")) {
        QPainterPath tri;
        tri.moveTo(8, 5);
        tri.lineTo(19, 12);
        tri.lineTo(8, 19);
        tri.closeSubpath();
        p.drawPath(tri);
    } else if (name == QLatin1String("power")) {
        p.drawLine(12, 3, 12, 12);
        p.drawArc(4, 5, 16, 16, 130 * 16, 280 * 16);
    } else if (name == QLatin1String("camera")) {
        p.drawRoundedRect(3, 6, 18, 14, 2.2, 2.2);
        p.drawEllipse(QPointF(12, 13), 4, 4);
    } else if (name == QLatin1String("home")) {
        p.drawLine(3, 11, 12, 3);
        p.drawLine(12, 3, 21, 11);
        p.drawLine(5, 10, 5, 20);
        p.drawLine(5, 20, 19, 20);
        p.drawLine(19, 20, 19, 10);
    } else if (name == QLatin1String("back")) {
        p.drawLine(20, 12, 4, 12);
        p.drawLine(10, 6, 4, 12);
        p.drawLine(4, 12, 10, 18);
    } else if (name == QLatin1String("open")) {
        p.drawLine(12, 4, 20, 4);
        p.drawLine(20, 4, 20, 12);
        p.drawLine(20, 4, 10, 14);
        p.drawLine(18, 14, 18, 20);
        p.drawLine(18, 20, 4, 20);
        p.drawLine(4, 20, 4, 6);
        p.drawLine(4, 6, 10, 6);
    } else if (name == QLatin1String("chevrons_right")) {
        p.drawLine(6, 7, 11, 12);
        p.drawLine(11, 12, 6, 17);
        p.drawLine(13, 7, 18, 12);
        p.drawLine(18, 12, 13, 17);
    } else if (name == QLatin1String("chevrons_left")) {
        p.drawLine(18, 7, 13, 12);
        p.drawLine(13, 12, 18, 17);
        p.drawLine(11, 7, 6, 12);
        p.drawLine(6, 12, 11, 17);
    } else if (name == QLatin1String("pin")) {
        p.drawLine(9, 4, 15, 4);
        p.drawLine(10, 4, 9, 10);
        p.drawLine(14, 4, 15, 10);
        p.drawLine(6, 13, 18, 13);
        p.drawLine(9, 10, 6, 13);
        p.drawLine(15, 10, 18, 13);
        p.drawLine(12, 13, 12, 21);
    } else if (name == QLatin1String("aspect")) {
        p.drawRoundedRect(3, 5, 18, 14, 2.2, 2.2);
        p.drawLine(7, 12, 7, 9);
        p.drawLine(7, 9, 10, 9);
        p.drawLine(17, 12, 17, 15);
        p.drawLine(17, 15, 14, 15);
    } else if (name == QLatin1String("move")) {
        p.drawLine(12, 3, 12, 21);
        p.drawLine(3, 12, 21, 12);
        p.drawLine(9, 6, 12, 3);
        p.drawLine(12, 3, 15, 6);
        p.drawLine(9, 18, 12, 21);
        p.drawLine(12, 21, 15, 18);
        p.drawLine(6, 9, 3, 12);
        p.drawLine(3, 12, 6, 15);
        p.drawLine(18, 9, 21, 12);
        p.drawLine(21, 12, 18, 15);
    } else if (name == QLatin1String("dock")) {
        p.drawRoundedRect(4, 4, 16, 16, 2.2, 2.2);
        p.drawLine(15, 9, 9, 15);
        p.drawLine(9, 15, 14, 15);
        p.drawLine(9, 15, 9, 10);
    } else if (name == QLatin1String("monitor")) {
        p.drawRoundedRect(3, 4, 18, 13, 2.2, 2.2);
        p.drawLine(9, 20, 15, 20);
        p.drawLine(12, 17, 12, 20);
    } else if (name == QLatin1String("logout")) {
        p.drawLine(10, 4, 5, 4);
        p.drawLine(5, 4, 5, 20);
        p.drawLine(5, 20, 10, 20);
        p.drawLine(10, 12, 20, 12);
        p.drawLine(16, 8, 20, 12);
        p.drawLine(20, 12, 16, 16);
    } else if (name == QLatin1String("download")) {
        p.drawLine(12, 3, 12, 15);
        p.drawLine(7, 10, 12, 15);
        p.drawLine(12, 15, 17, 10);
        p.drawLine(4, 18, 4, 21);
        p.drawLine(4, 21, 20, 21);
        p.drawLine(20, 21, 20, 18);
    } else if (name == QLatin1String("folder")) {
        QPainterPath fld;
        fld.moveTo(3, 6);
        fld.lineTo(10, 6);
        fld.lineTo(12, 8);
        fld.lineTo(21, 8);
        fld.lineTo(21, 20);
        fld.lineTo(3, 20);
        fld.closeSubpath();
        p.drawPath(fld);
    } else if (name == QLatin1String("bell")) {
        p.drawArc(6, 4, 12, 12, 0, 180 * 16);
        p.drawLine(6, 10, 6, 14);
        p.drawLine(6, 14, 4, 17);
        p.drawLine(4, 17, 20, 17);
        p.drawLine(20, 17, 18, 14);
        p.drawLine(18, 14, 18, 10);
        p.drawLine(10, 20, 14, 20);
    } else if (name == QLatin1String("spark")) {
        QPainterPath star;
        star.moveTo(12, 3);
        star.lineTo(14, 9);
        star.lineTo(20, 12);
        star.lineTo(14, 14);
        star.lineTo(12, 21);
        star.lineTo(10, 14);
        star.lineTo(4, 12);
        star.lineTo(10, 9);
        star.closeSubpath();
        p.drawPath(star);
    } else if (name == QLatin1String("search")) {
        p.drawEllipse(QPointF(10, 10), 5, 5);
        p.drawLine(14, 14, 20, 20);
    } else if (name == QLatin1String("shade")) {
        p.drawLine(5, 9, 12, 16);
        p.drawLine(12, 16, 19, 9);
    } else {
        p.drawEllipse(QPointF(12, 12), 6, 6);
    }

    p.end();
    QIcon result;
    result.addPixmap(pm);
    return result;
}

void setPillTone(QLabel* pill, PillTone tone) {
    if (!pill) return;
    QString bg = QStringLiteral("#2A303A");
    QString fg = QStringLiteral("#BBC5D6");
    switch (tone) {
        case PillTone::Blue:
            bg = QStringLiteral("#27364D");
            fg = QStringLiteral("#B5D3FF");
            break;
        case PillTone::Pink:
            bg = QStringLiteral("#382C34");
            fg = QStringLiteral("#F5D0DF");
            break;
        case PillTone::Green:
            bg = QStringLiteral("#20352F");
            fg = QStringLiteral("#ABDCC9");
            break;
        case PillTone::Amber:
            bg = QStringLiteral("#362E27");
            fg = QStringLiteral("#F0C38B");
            break;
        case PillTone::Gray:
        default:
            break;
    }
    pill->setStyleSheet(QStringLiteral(
        "QLabel { background-color: %1; color: %2; border-radius: 6px; "
        "padding: 4px 9px; font-size: 11px; font-weight: 650; }")
        .arg(bg, fg));
}

QLabel* makePill(const QString& text, PillTone tone, QWidget* parent) {
    auto* pill = new QLabel(text, parent);
    pill->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    setPillTone(pill, tone);
    return pill;
}

QWidget* makeTileIcon(const QString& iconName, bool pinkTone, int size, QWidget* parent) {
    auto* box = new QLabel(parent);
    box->setFixedSize(size, size);
    box->setAlignment(Qt::AlignCenter);
    const QColor fg = pinkTone ? QColor(kAccentPink) : QColor(kAccentBlue);
    const QString bg = pinkTone ? QStringLiteral("#392C35") : QStringLiteral("#27354A");
    box->setStyleSheet(QStringLiteral(
        "QLabel { background-color: %1; border-radius: 8px; }").arg(bg));
    box->setPixmap(icon(iconName, fg, size / 2 + 2).pixmap(size / 2 + 2, size / 2 + 2));
    return box;
}

QWidget* makePageHeader(const QString& eyebrow,
                        const QString& title,
                        const QString& description,
                        const QList<QWidget*>& rightActions,
                        QWidget* parent,
                        QLabel** titleOut,
                        QLabel** descOut) {
    Q_UNUSED(eyebrow);
    Q_UNUSED(description);
    auto* wrap = new QWidget(parent);
    auto* row = new QHBoxLayout(wrap);
    row->setContentsMargins(0, 0, 0, 4);
    row->setSpacing(14);

    auto* h1 = new QLabel(title, wrap);
    h1->setObjectName(QStringLiteral("studioH1"));
    if (titleOut) *titleOut = h1;
    if (descOut) *descOut = nullptr;

    row->addWidget(h1, 1);

    if (!rightActions.isEmpty()) {
        auto* actionsRow = new QHBoxLayout();
        actionsRow->setContentsMargins(0, 0, 0, 0);
        actionsRow->setSpacing(8);
        actionsRow->setAlignment(Qt::AlignBottom | Qt::AlignRight);
        for (QWidget* w : rightActions) {
            if (w) {
                w->setParent(wrap);
                actionsRow->addWidget(w);
            }
        }
        row->addLayout(actionsRow);
    }

    return wrap;
}

QFrame* makeCard(const QString& title,
                 QWidget* rightWidget,
                 QWidget* parent,
                 QVBoxLayout** bodyLayoutOut,
                 QLabel** titleLabelOut) {
    auto* card = new QFrame(parent);
    card->setObjectName(QStringLiteral("studioCard"));
    auto* cardLay = new QVBoxLayout(card);
    cardLay->setContentsMargins(0, 0, 0, 0);
    cardLay->setSpacing(0);

    if (!title.isEmpty() || rightWidget) {
        auto* bar = new QFrame(card);
        bar->setObjectName(QStringLiteral("studioCardBar"));
        auto* barLay = new QHBoxLayout(bar);
        barLay->setContentsMargins(18, 13, 18, 13);
        barLay->setSpacing(10);

        auto* h2 = new QLabel(title, bar);
        h2->setObjectName(QStringLiteral("studioH2"));
        barLay->addWidget(h2);
        if (titleLabelOut) *titleLabelOut = h2;

        barLay->addStretch();
        if (rightWidget) {
            rightWidget->setParent(bar);
            barLay->addWidget(rightWidget);
        }
        cardLay->addWidget(bar);
    }

    auto* body = new QWidget(card);
    auto* bodyLay = new QVBoxLayout(body);
    bodyLay->setContentsMargins(18, 14, 18, 18);
    bodyLay->setSpacing(10);
    cardLay->addWidget(body, 1);

    if (bodyLayoutOut) *bodyLayoutOut = bodyLay;
    return card;
}

QWidget* makeSettingRow(const QString& label,
                        const QString& description,
                        QWidget* controlWidget,
                        QWidget* parent,
                        QLabel** labelOut,
                        QLabel** descOut) {
    auto* row = new QFrame(parent);
    row->setObjectName(QStringLiteral("studioRowDivider"));
    row->setStyleSheet(QStringLiteral(
        "QFrame#studioRowDivider { border: 0; border-bottom: 1px solid #2C3038; background: transparent; }"));
    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(0, 10, 0, 10);
    lay->setSpacing(14);

    auto* left = new QVBoxLayout();
    left->setContentsMargins(0, 0, 0, 0);
    left->setSpacing(2);

    auto* lbl = new QLabel(label, row);
    lbl->setStyleSheet(QStringLiteral("QLabel { font-weight: 600; color: #F2F4F8; border: 0; }"));
    left->addWidget(lbl);
    if (labelOut) *labelOut = lbl;

    if (!description.isEmpty()) {
        auto* desc = new QLabel(description, row);
        desc->setStyleSheet(QStringLiteral("QLabel { color: #ADB4C0; font-size: 12px; border: 0; }"));
        desc->setWordWrap(true);
        left->addWidget(desc);
        if (descOut) *descOut = desc;
    }

    lay->addLayout(left, 1);
    if (controlWidget) {
        controlWidget->setParent(row);
        lay->addWidget(controlWidget, 0, Qt::AlignRight | Qt::AlignVCenter);
    }
    return row;
}

QWidget* makeListRow(const QString& title,
                     const QString& subtitle,
                     QWidget* leftBadge,
                     QWidget* rightWidget,
                     bool showBottomDivider,
                     QWidget* parent) {
    auto* row = new QFrame(parent);
    row->setObjectName(QStringLiteral("studioRowDivider"));
    row->setStyleSheet(showBottomDivider
        ? QStringLiteral("QFrame#studioRowDivider { border: 0; border-bottom: 1px solid #2C3038; background: transparent; }")
        : QStringLiteral("QFrame#studioRowDivider { border: 0; background: transparent; }"));
    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(0, 10, 0, 10);
    lay->setSpacing(12);

    if (leftBadge) {
        leftBadge->setParent(row);
        lay->addWidget(leftBadge, 0, Qt::AlignVCenter);
    }

    auto* textCol = new QVBoxLayout();
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(2);

    auto* t = new QLabel(title, row);
    t->setStyleSheet(QStringLiteral("QLabel { font-weight: 600; color: #F2F4F8; border: 0; }"));
    t->setWordWrap(true);
    textCol->addWidget(t);

    if (!subtitle.isEmpty()) {
        auto* s = new QLabel(subtitle, row);
        s->setStyleSheet(QStringLiteral("QLabel { color: #ADB4C0; font-size: 12px; border: 0; }"));
        s->setWordWrap(true);
        textCol->addWidget(s);
    }
    lay->addLayout(textCol, 1);

    if (rightWidget) {
        rightWidget->setParent(row);
        lay->addWidget(rightWidget, 0, Qt::AlignRight | Qt::AlignVCenter);
    }
    return row;
}

QWidget* makeKeyValueGrid(const QList<QPair<QString, QString>>& pairs,
                          QWidget* parent,
                          QList<QLabel*>* valueLabelsOut) {
    auto* box = new QWidget(parent);
    auto* grid = new QGridLayout(box);
    grid->setContentsMargins(0, 8, 0, 4);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(12);
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(1, 1);

    for (int i = 0; i < pairs.size(); ++i) {
        auto* cell = new QWidget(box);
        auto* cellLay = new QVBoxLayout(cell);
        cellLay->setContentsMargins(0, 0, 0, 0);
        cellLay->setSpacing(3);

        auto* k = new QLabel(pairs[i].first, cell);
        k->setStyleSheet(QStringLiteral("QLabel { color: #ADB4C0; font-size: 12px; }"));
        cellLay->addWidget(k);

        auto* v = new QLabel(pairs[i].second, cell);
        v->setStyleSheet(QStringLiteral("QLabel { color: #F2F4F8; font-weight: 650; font-size: 13px; }"));
        v->setWordWrap(true);
        cellLay->addWidget(v);

        if (valueLabelsOut) valueLabelsOut->append(v);
        grid->addWidget(cell, i / 2, i % 2);
    }
    return box;
}

QPushButton* makeStudioButton(const QString& iconName,
                              const QString& text,
                              const QString& variant,
                              QWidget* parent) {
    auto* btn = new QPushButton(text, parent);
    const bool isPrimary = (variant == QLatin1String("primary"));
    if (variant == QLatin1String("primary")) {
        btn->setObjectName(QStringLiteral("primaryActionButton"));
    } else if (variant == QLatin1String("warn") || variant == QLatin1String("danger")) {
        btn->setObjectName(QStringLiteral("warnActionButton"));
    }
    if (!iconName.isEmpty()) {
        QColor ic = isPrimary
            ? QColor(QStringLiteral("#14243B"))
            : (variant == QLatin1String("warn") ? QColor(kAccentPink) : QColor(kTextPrimary));
        btn->setIcon(icon(iconName, ic, 15));
        btn->setIconSize(QSize(15, 15));
    }
    btn->setCursor(Qt::PointingHandCursor);
    return btn;
}

QPushButton* makeIconButton(const QString& iconName,
                            const QString& tooltip,
                            int size,
                            QWidget* parent) {
    auto* btn = new QPushButton(parent);
    btn->setObjectName(QStringLiteral("studioIconBtn"));
    btn->setFixedSize(size, size);
    btn->setToolTip(tooltip);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setIcon(icon(iconName, QColor(QStringLiteral("#C5D8F4")), 17));
    btn->setIconSize(QSize(17, 17));
    return btn;
}

QFrame* makeWarningNote(const QString& iconName,
                        const QString& text,
                        QWidget* parent) {
    auto* frame = new QFrame(parent);
    frame->setObjectName(QStringLiteral("studioNote"));
    auto* lay = new QHBoxLayout(frame);
    lay->setContentsMargins(12, 10, 12, 10);
    lay->setSpacing(10);

    auto* ic = new QLabel(frame);
    ic->setFixedSize(18, 18);
    ic->setPixmap(icon(iconName, QColor(kAccentPink), 17).pixmap(17, 17));
    lay->addWidget(ic, 0, Qt::AlignVCenter);

    auto* lbl = new QLabel(text, frame);
    lbl->setObjectName(QStringLiteral("studioNoteText"));
    lbl->setWordWrap(true);
    lay->addWidget(lbl, 1);

    return frame;
}

StudioStatCard::StudioStatCard(const QString& caption,
                               const QString& iconName,
                               const QString& value,
                               const QString& subtitle,
                               bool pinkAccent,
                               QWidget* parent)
    : QPushButton(parent) {
    setObjectName(pinkAccent ? QStringLiteral("studioStatPink")
                             : QStringLiteral("studioStatBlue"));
    setCursor(Qt::PointingHandCursor);
    setMinimumHeight(112);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(16, 14, 16, 14);
    lay->setSpacing(4);

    auto* topRow = new QHBoxLayout();
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(6);

    auto* cap = new QLabel(caption.toUpper(), this);
    cap->setObjectName(QStringLiteral("studioCap"));
    topRow->addWidget(cap);
    topRow->addStretch();

    auto* ic = new QLabel(this);
    ic->setFixedSize(18, 18);
    ic->setPixmap(StudioTheme::icon(iconName, QColor(pinkAccent ? kAccentPink : kAccentBlue), 17)
                      .pixmap(17, 17));
    topRow->addWidget(ic);
    lay->addLayout(topRow);

    m_valueLabel = new QLabel(value, this);
    m_valueLabel->setStyleSheet(QStringLiteral(
        "QLabel { font-size: 24px; font-weight: 700; color: #F2F4F8; }"));
    lay->addWidget(m_valueLabel);

    m_subLabel = new QLabel(subtitle, this);
    m_subLabel->setStyleSheet(QStringLiteral(
        "QLabel { font-size: 12px; color: #ADB4C0; }"));
    m_subLabel->setWordWrap(true);
    lay->addWidget(m_subLabel);
}

QSize StudioStatCard::sizeHint() const {
    const QSize lsh = layout() ? layout()->sizeHint() : QSize(200, 112);
    return lsh.expandedTo(QSize(180, 112));
}

QSize StudioStatCard::minimumSizeHint() const {
    const QSize lms = layout() ? layout()->minimumSize() : QSize(140, 112);
    return lms.expandedTo(QSize(140, 112));
}

void StudioStatCard::setStatData(const QString& value, const QString& subtitle) {
    if (m_valueLabel) m_valueLabel->setText(value);
    if (m_subLabel) m_subLabel->setText(subtitle);
}

StudioSparklineWidget::StudioSparklineWidget(const QColor& strokeColor, QWidget* parent)
    : QWidget(parent), m_color(strokeColor) {
    setMinimumHeight(68);
    setMaximumHeight(88);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void StudioSparklineWidget::setSamples(const QList<double>& values, double maxVal) {
    m_values = values;
    m_maxVal = std::max(1.0, maxVal);
    update();
}

void StudioSparklineWidget::setStrokeColor(const QColor& color) {
    m_color = color;
    update();
}

void StudioSparklineWidget::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const QRectF r = rect().adjusted(0, 2, 0, -2);
    // Horizontal subtle grid lines matching repeating-linear-gradient in design
    QPen gridPen(QColor(QStringLiteral("#303743")), 1.0);
    p.setPen(gridPen);
    const int lines = 4;
    for (int i = 1; i <= lines; ++i) {
        const qreal y = r.top() + (r.height() * i) / (lines + 1);
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
    }

    if (m_values.isEmpty()) {
        const qreal y = r.bottom() - 2.0;
        p.setPen(QPen(m_color, 1.4));
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
        return;
    }

    QPainterPath linePath;
    QPainterPath fillPath;
    const int n = m_values.size();
    const qreal denom = std::max(1, n - 1);

    for (int i = 0; i < n; ++i) {
        const qreal x = (n == 1) ? r.right() : (r.left() + (r.width() * i) / denom);
        const qreal ratio = std::clamp(m_values[i] / m_maxVal, 0.0, 1.0);
        const qreal y = r.bottom() - ratio * (r.height() - 4.0);
        if (i == 0) {
            linePath.moveTo(x, y);
            fillPath.moveTo(x, r.bottom());
            fillPath.lineTo(x, y);
        } else {
            linePath.lineTo(x, y);
            fillPath.lineTo(x, y);
        }
    }
    const qreal endX = (n == 1) ? r.right() : r.right();
    fillPath.lineTo(endX, r.bottom());
    fillPath.closeSubpath();

    QColor fill = m_color;
    fill.setAlpha(34);
    p.fillPath(fillPath, fill);

    p.setPen(QPen(m_color, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(linePath);
}

StudioBarWidget::StudioBarWidget(int percent, bool pinkTone, QWidget* parent)
    : QWidget(parent), m_percent(std::clamp(percent, 0, 100)), m_pinkTone(pinkTone) {
    setFixedHeight(7);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void StudioBarWidget::setPercent(int percent) {
    m_percent = std::clamp(percent, 0, 100);
    update();
}

void StudioBarWidget::setPinkTone(bool pink) {
    m_pinkTone = pink;
    update();
}

void StudioBarWidget::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);

    const QRectF bg = rect();
    p.setBrush(QColor(QStringLiteral("#2D333D")));
    p.drawRoundedRect(bg, 3.5, 3.5);

    if (m_percent > 0) {
        const qreal w = std::max<qreal>(6.0, bg.width() * (m_percent / 100.0));
        QRectF fg(bg.left(), bg.top(), std::min(bg.width(), w), bg.height());
        p.setBrush(QColor(m_pinkTone ? kAccentPink : kAccentBlue));
        p.drawRoundedRect(fg, 3.5, 3.5);
    }
}

StudioSwitch::StudioSwitch(const QString& text, QWidget* parent)
    : QCheckBox(text, parent) {
    setCursor(Qt::PointingHandCursor);
    setMinimumHeight(24);
    setSizePolicy(text.isEmpty() ? QSizePolicy::Fixed : QSizePolicy::Preferred,
                  QSizePolicy::Fixed);
}

QSize StudioSwitch::sizeHint() const {
    const int textW = text().isEmpty() ? 0 : (10 + fontMetrics().horizontalAdvance(text()) + 4);
    const int h = std::max(24, fontMetrics().height() + 4);
    return QSize(40 + textW, h);
}

QSize StudioSwitch::minimumSizeHint() const {
    return sizeHint();
}

bool StudioSwitch::hitButton(const QPoint& pos) const {
    return rect().contains(pos);
}

void StudioSwitch::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const bool on = isChecked();
    const bool enabled = isEnabled();

    const qreal trackW = 36.0;
    const qreal trackH = 20.0;
    const qreal trackX = 1.0;
    const qreal y = (height() - trackH) * 0.5;
    const QRectF track(trackX, y, trackW, trackH);

    QColor trackColor = on ? QColor(QStringLiteral("#8AB7FF"))
                           : QColor(QStringLiteral("#3A404B"));
    QColor thumbColor = on ? QColor(QStringLiteral("#162842"))
                           : QColor(QStringLiteral("#AAB7C9"));
    if (!enabled) {
        trackColor.setAlpha(130);
        thumbColor.setAlpha(140);
    }

    p.setPen(Qt::NoPen);
    p.setBrush(trackColor);
    p.drawRoundedRect(track, trackH * 0.5, trackH * 0.5);

    const qreal thumbSize = 14.0;
    const qreal thumbX = on ? (trackX + trackW - thumbSize - 3.0) : (trackX + 3.0);
    const qreal thumbY = y + (trackH - thumbSize) * 0.5;
    p.setBrush(thumbColor);
    p.drawEllipse(QRectF(thumbX, thumbY, thumbSize, thumbSize));

    if (!text().isEmpty()) {
        QColor textColor(enabled ? kTextPrimary : kTextMuted);
        p.setPen(textColor);
        const int textStart = static_cast<int>(trackX + trackW + 10.0);
        const QRect textRect(textStart, 0, width() - textStart, height());
        p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, text());
    }
}

void styleAsSwitch(QCheckBox* checkBox) {
    if (!checkBox) return;
    checkBox->setObjectName(QStringLiteral("studioSwitch"));
    checkBox->setCursor(Qt::PointingHandCursor);
}

} // namespace StudioTheme
