@echo off
setlocal
title BMW CarPlay HUD Installer - Install, Update and Download Logs
if not exist "%~dp0tools\windows_installer.ps1" (
    echo ERROR: Required installer files are missing.
    echo Please extract ALL files from the ZIP archive to a folder before running installer.bat.
    echo Do not run installer.bat directly from inside the ZIP preview window.
    echo.
    echo Press any key to close...
    pause >nul
    exit /b 1
)
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\windows_installer.ps1"
set "result=%errorlevel%"
echo.
echo Press any key to close...
pause >nul
exit /b %result%
