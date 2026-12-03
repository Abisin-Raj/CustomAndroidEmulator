@echo off
setlocal
set "PATH=C:\msys64\mingw64\bin;C:\msys64\usr\bin;%PATH%"
set "QT_PLUGIN_PATH=C:\msys64\mingw64\share\qt6\plugins"
set "QT_QPA_PLATFORM_PLUGIN_PATH=C:\msys64\mingw64\share\qt6\plugins\platforms"
cd /d "%~dp0build\launcher"
start "" "%~dp0build\launcher\launcher.exe" --autoboot PixelExperience_violet-13.0-20240127-0711-OFFICIAL
