#include <QApplication>
#include <QFileInfo>
#include <QTimer>
#include "core/logger.h"
#include "core/runtime_asset_manifest.h"
#include "mainwindow.h"

#ifdef _WIN32
#include <windows.h>
extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

int main(int argc, char* argv[]) {
    // Initialize shared logging system
    core::initLogger();
    LOG_LAUNCHER_INFO("Initializing launcher UI...");

    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    if (qEnvironmentVariableIsEmpty("CUSTOM_ANDROID_EMULATOR_QSETTINGS_ORG") &&
        QFileInfo(core::RuntimeAssetManifest::manifestPath()).isFile()) {
        qputenv("CUSTOM_ANDROID_EMULATOR_QSETTINGS_ORG",
                "CustomAndroidEmulatorPermanent");
    }
    LOG_LAUNCHER_INFO("Qt application initialized; platform='{}', args={}",
                      QApplication::platformName().toStdString(), argc);

    MainWindow mainWindow;
    LOG_LAUNCHER_INFO("MainWindow constructed; size={}x{}, minimum={}x{}",
                      mainWindow.width(), mainWindow.height(),
                      mainWindow.minimumWidth(), mainWindow.minimumHeight());
    mainWindow.show();
    LOG_LAUNCHER_INFO("MainWindow show() returned; visible={}, minimized={}",
                      mainWindow.isVisible(), mainWindow.isMinimized());
    LOG_LAUNCHER_INFO("MainWindow native window ID={}",
                      static_cast<qulonglong>(mainWindow.winId()));
    QTimer::singleShot(0, &mainWindow, [&mainWindow]() {
        LOG_LAUNCHER_INFO("First UI event-loop turn; visible={}, size={}x{}",
                          mainWindow.isVisible(), mainWindow.width(),
                          mainWindow.height());
    });

    // Support --autoboot <rom_name> argument to start VM without blocking initial paint
    QStringList args = QApplication::arguments();
    int autobootIndex = args.indexOf("--autoboot");
    if (autobootIndex != -1 && autobootIndex + 1 < args.size()) {
        QString romName = args.at(autobootIndex + 1);
        QTimer::singleShot(0, &mainWindow, [&mainWindow, romName]() {
            mainWindow.autoLaunchRom(romName);
        });
    }

    return app.exec();
}
