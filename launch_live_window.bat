@echo off
setlocal
set "PATH=C:\msys64\mingw64\bin;C:\msys64\usr\bin;%PATH%"
cd /d "%~dp0"
"%~dp0build\emulator.exe" --gpu=swiftshader --cores=4 --mttcg --cold-boot
pause
