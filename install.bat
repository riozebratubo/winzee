@echo off
REM ---------------------------------------------------------------------------
REM install.bat — Build winzee and register it in Explorer.
REM
REM Builds the debug configuration, then runs winzee_install --install which
REM registers the COM server (a drive folder extension) and restarts Explorer.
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

REM --- Build first ---
echo === Building winzee ===
echo.
call "%~dp0build.bat"
if errorlevel 1 (
    echo.
    echo Build failed. Not installing.
    pause
    exit /b 1
)

REM --- Install ---
set "BINDIR=%~dp0build\x64-debug\bin"
if not exist "%BINDIR%\winzee_install.exe" (
    echo ERROR: winzee_install.exe not found in %BINDIR%
    pause
    exit /b 1
)

REM --- Reset crash guard (frequent restarts during dev are normal) ---
reg add "HKCU\Software\Winzee" /v BootCount /t REG_DWORD /d 0 /f >nul 2>&1

echo.
echo === Installing winzee ===
echo.
"%BINDIR%\winzee_install.exe" --install
if errorlevel 1 (
    echo.
    echo Installation failed.
    pause
    exit /b 1
)

echo.
echo Winzee installed. Use DebugView or attach a debugger to explorer.exe
echo to see [winzee] log messages.
echo.
echo Run uninstall.bat to remove.
pause
endlocal
