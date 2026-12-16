#pragma once

#include <QList>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QString>
#include <QStringList>

class QProcess;
class QTimer;
class VmManager;

class NavigationPathRunner : public QObject {
    Q_OBJECT
public:
    enum class StepType {
        LaunchActivity,
        WaitMs,
        WaitFocus,
        KeyEvent,
        NormalizedTap,
        NormalizedSwipe,
        UiNodeTap,
        ShellCommand
    };

    struct NavigationStep {
        StepType type = StepType::WaitMs;
        QString target;
        double x1 = 0.5;
        double y1 = 0.5;
        double x2 = 0.5;
        double y2 = 0.5;
        int durationMs = 200;
        int timeoutMs = 5000;
    };

    struct NavigationPath {
        QString id;
        QString name;
        QString trigger = QStringLiteral("manual"); // "manual", "after_boot", "on_tray_enter"
        QList<NavigationStep> steps;
    };

    explicit NavigationPathRunner(VmManager* vmManager = nullptr, QObject* parent = nullptr);
    ~NavigationPathRunner() override;

    void setVmManager(VmManager* vmManager) { m_vmManager = vmManager; }
    bool isRunning() const { return m_running; }

    void startPath(const NavigationPath& path);
    void stop();

    static QString defaultPathsDirectory();
    static QList<NavigationPath> builtinPresets();
    static QList<NavigationPath> loadAllPaths(const QString& directory = QString());
    static bool savePath(const NavigationPath& path, const QString& directory = QString());
    static bool deletePath(const QString& id, const QString& directory = QString());

    static QByteArray serializePathJson(const NavigationPath& path);
    static bool parsePathJson(const QByteArray& json, NavigationPath& outPath);
    static QString stepTypeToString(StepType t);
    static StepType stringToStepType(const QString& s);

    static QPoint scaleNormalizedPoint(double xNorm, double yNorm, int fbWidth, int fbHeight);
    static bool findUiNodeCenterInXml(const QString& xmlText, const QString& query, QPoint& outCenter);

signals:
    void pathStarted(const QString& name, int stepCount);
    void stepProgress(int stepIndex, int totalSteps, const QString& description);
    void pathFinished(bool success, const QString& summary);

private:
    void executeCurrentStep();
    void advanceStep();
    void finish(bool success, const QString& summary);
    void runAdbShellAsync(const QString& shellCmd,
                          int timeoutMs,
                          std::function<void(int, const QString&)> callback);
    static QString findAdbExecutable();

    VmManager* m_vmManager = nullptr;
    NavigationPath m_activePath;
    int m_stepIndex = 0;
    bool m_running = false;
    QPointer<QProcess> m_activeProcess;
    QTimer* m_stepTimer = nullptr;
};
