@echo off
setlocal
title BMW CarPlay HUD Installer
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\windows_installer.ps1"
set "result=%errorlevel%"
echo.
echo Press any key to close...
pause >nul
exit /b %result%
