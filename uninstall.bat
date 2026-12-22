@echo off
REM ---------------------------------------------------------------------------
REM uninstall.bat — Unregister winzee from Explorer and restart it.
REM
REM Removes the COM server and ShellServiceObject registry entries, then
REM restarts Explorer so it comes back without winzee loaded.
REM Requires administrator privileges (HKLM registry writes).
REM ---------------------------------------------------------------------------
setlocal

REM --- Check for admin ---
net session >nul 2>&1
if errorlevel 1 (
    echo Requesting administrator privileges...
    powershell -Command "Start-Process '%~f0' -Verb RunAs -WorkingDirectory '%~dp0'"
    exit /b
)

cd /d "%~dp0"

REM --- Find the install exe ---
set "BINDIR=%~dp0build\x64-debug\bin"
if not exist "%BINDIR%\winzee_install.exe" (
    REM Try release build.
    set "BINDIR=%~dp0build\x64-release\bin"
)
if not exist "%BINDIR%\winzee_install.exe" (
    echo ERROR: winzee_install.exe not found. Build the project first.
    pause
    exit /b 1
)

echo === Uninstalling winzee ===
echo.
"%BINDIR%\winzee_install.exe" --uninstall
if errorlevel 1 (
    echo.
    echo Uninstallation failed.
    pause
    exit /b 1
)

echo.
echo Winzee uninstalled. Explorer restarted without winzee.
echo.
pause
endlocal
