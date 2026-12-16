#pragma once

#include <QCheckBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QList>
#include <QPushButton>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>

namespace StudioTheme {

// Core palette tokens matching Modern Studio · Graphite
inline constexpr const char* kBaseBg = "#101114";
inline constexpr const char* kChromeBg = "#141519";
inline constexpr const char* kSurfaceBg = "#1B1E24";
inline constexpr const char* kLiftBg = "#20232A";
inline constexpr const char* kControlBg = "#1D2026";
inline constexpr const char* kTerminalBg = "#121419";
inline constexpr const char* kStageBg = "#14161B";
inline constexpr const char* kBorderLine = "#30343E";
inline constexpr const char* kRowDivider = "#2C3038";
inline constexpr const char* kTextPrimary = "#F2F4F8";
inline constexpr const char* kTextMuted = "#ADB4C0";
inline constexpr const char* kAccentBlue = "#8AB7FF";
inline constexpr const char* kAccentPink = "#F5D0DF";
inline constexpr const char* kAccentGreen = "#a2d9c6";
inline constexpr const char* kAccentAmber = "#f0c38b";

enum class PillTone {
    Blue,
    Pink,
    Green,
    Amber,
    Gray
};

QString masterStyleSheet();

QIcon icon(const QString& name, const QColor& color = QColor(kTextPrimary), int pxSize = 18);
QIcon dotIcon(const QColor& color, int pxSize = 16);

QLabel* makePill(const QString& text, PillTone tone = PillTone::Gray, QWidget* parent = nullptr);
void setPillTone(QLabel* pill, PillTone tone);

QWidget* makeTileIcon(const QString& iconName, bool pinkTone = false, int size = 34, QWidget* parent = nullptr);

QWidget* makePageHeader(const QString& eyebrow,
                        const QString& title,
                        const QString& description,
                        const QList<QWidget*>& rightActions = {},
                        QWidget* parent = nullptr,
                        QLabel** titleOut = nullptr,
                        QLabel** descOut = nullptr);

QFrame* makeCard(const QString& title,
                 QWidget* rightWidget = nullptr,
                 QWidget* parent = nullptr,
                 QVBoxLayout** bodyLayoutOut = nullptr,
                 QLabel** titleLabelOut = nullptr);

QWidget* makeSettingRow(const QString& label,
                        const QString& description,
                        QWidget* controlWidget,
                        QWidget* parent = nullptr,
                        QLabel** labelOut = nullptr,
                        QLabel** descOut = nullptr);

QWidget* makeListRow(const QString& title,
                     const QString& subtitle,
                     QWidget* leftBadge,
                     QWidget* rightWidget,
                     bool showBottomDivider = true,
                     QWidget* parent = nullptr);

QWidget* makeKeyValueGrid(const QList<QPair<QString, QString>>& pairs,
                          QWidget* parent = nullptr,
                          QList<QLabel*>* valueLabelsOut = nullptr);

QPushButton* makeStudioButton(const QString& iconName,
                              const QString& text,
                              const QString& variant = QString(),
                              QWidget* parent = nullptr);

QPushButton* makeIconButton(const QString& iconName,
                            const QString& tooltip,
                            int size = 34,
                            QWidget* parent = nullptr);

QFrame* makeWarningNote(const QString& iconName,
                        const QString& text,
                        QWidget* parent = nullptr);

class StudioStatCard : public QPushButton {
    Q_OBJECT
public:
    explicit StudioStatCard(const QString& caption,
                            const QString& iconName,
                            const QString& value,
                            const QString& subtitle,
                            bool pinkAccent = false,
                            QWidget* parent = nullptr);

    void setStatData(const QString& value, const QString& subtitle);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

private:
    QLabel* m_valueLabel = nullptr;
    QLabel* m_subLabel = nullptr;
};

class StudioSparklineWidget : public QWidget {
    Q_OBJECT
public:
    explicit StudioSparklineWidget(const QColor& strokeColor = QColor(kAccentBlue),
                                   QWidget* parent = nullptr);

    void setSamples(const QList<double>& values, double maxVal = 100.0);
    void setStrokeColor(const QColor& color);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QList<double> m_values;
    double m_maxVal = 100.0;
    QColor m_color;
};

class StudioBarWidget : public QWidget {
    Q_OBJECT
public:
    explicit StudioBarWidget(int percent = 0, bool pinkTone = false, QWidget* parent = nullptr);

    void setPercent(int percent);
    void setPinkTone(bool pink);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    int m_percent = 0;
    bool m_pinkTone = false;
};

class StudioSwitch : public QCheckBox {
    Q_OBJECT
public:
    explicit StudioSwitch(const QString& text = QString(), QWidget* parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    bool hitButton(const QPoint& pos) const override;
};

// Style an existing QCheckBox or use StudioSwitch directly
void styleAsSwitch(QCheckBox* checkBox);

} // namespace StudioTheme
