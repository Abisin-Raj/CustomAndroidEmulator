@echo off
setlocal
title Custom Android Emulator - Redmi Note 7 Pro

:: Share the PowerShell launcher's portable paths and snapshot relocation checks.
set "BOOT_MODE=%~1"
if defined BOOT_MODE (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0run_emulator.ps1" -Mode "%BOOT_MODE%"
) else (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0run_emulator.ps1"
)
set "LAUNCH_EXIT=%ERRORLEVEL%"
pause
exit /b %LAUNCH_EXIT%
