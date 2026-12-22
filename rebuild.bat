@echo off
REM ---------------------------------------------------------------------------
REM rebuild.bat -- Close winzee, build everything, and reinstall it.
REM
REM   1. Asks winzee_shell to end (winzee_install --quit-shell: it says Bye, so
REM      winzee.dll does not start it again) and waits for it to be gone --
REM      the shell build cannot replace a running winzee_shell.exe.
REM   2. build-all.bat -Part core, then -Part shell: the Explorer side
REM      (build\x64-debug\bin\) and the DIL shell (build\shell\), debug -- the
REM      folders winzee_install registers. Not plain build-all: that builds the
REM      package into out\, which nothing here registers.
REM   3. winzee_install --install: registers winzee and restarts Explorer, which
REM      loads the new winzee.dll and starts the new shell. Watched for 120 s by
REM      tools\hang-watch.ps1 in a window of its own (freezes, both logs).
REM
REM Requires administrator privileges (HKLM registry writes), asked for once.
REM ---------------------------------------------------------------------------
setlocal

REM --- Check for admin ---
net session >nul 2>&1
if errorlevel 1 (
    echo Requesting administrator privileges...
    powershell -NoProfile -Command "Start-Process '%~f0' -Verb RunAs -WorkingDirectory '%~dp0'"
    exit /b
)

cd /d "%~dp0"
set "BINDIR=%~dp0build\x64-debug\bin"

REM --- 1. Close winzee ---
echo === Closing winzee ===
echo.
set "QUITTER=%BINDIR%\winzee_install.exe"
if exist "%QUITTER%" goto have_quitter
REM Not built here yet (a fresh checkout): a winzee that is running is an
REM installed one, or another folder's build. Its own winzee_install closes
REM it: beside the running winzee_shell.exe (installed), or in that folder's
REM build\x64-*\bin (a development build's shell is in build\shell\<app>\).
set "QUITTER="
for /f "usebackq delims=" %%Q in (`powershell -NoProfile -Command "$p = (Get-Process winzee_shell -ErrorAction SilentlyContinue | Select-Object -First 1).Path; if ($p) { $d = Split-Path $p; foreach ($c in @($d, (Join-Path $d '..\..\x64-debug\bin'), (Join-Path $d '..\..\x64-release\bin'))) { $f = Join-Path $c 'winzee_install.exe'; if (Test-Path -LiteralPath $f) { (Resolve-Path -LiteralPath $f).Path; break } } }"`) do set "QUITTER=%%Q"
if not defined QUITTER (
    echo winzee_install.exe is not built here yet, and none was found by a running winzee_shell: nothing to close with.
    goto quit_asked
)
echo Closing with %QUITTER%
:have_quitter
"%QUITTER%" --quit-shell
:quit_asked

set /a WAITED=0
:wait_shell
tasklist /fi "imagename eq winzee_shell.exe" 2>nul | find /i "winzee_shell.exe" >nul || goto shell_closed
set /a WAITED+=1
if %WAITED% geq 15 goto shell_stuck
timeout /t 1 /nobreak >nul
goto wait_shell

:shell_stuck
echo.
echo winzee_shell.exe is still running after 15 s. Exit it from its menu and run this again.
pause
exit /b 1

:shell_closed
echo winzee_shell is not running.

REM --- 2. Build ---
echo.
echo === Building winzee (build-all -Part core, then -Part shell) ===
echo.
call "%~dp0build-all.bat" -Part core
if not errorlevel 1 call "%~dp0build-all.bat" -Part shell
if errorlevel 1 (
    echo.
    echo Build failed. Not installing: winzee stays closed, Windows' taskbar is shown.
    pause
    exit /b 1
)

if not exist "%BINDIR%\winzee_install.exe" (
    echo ERROR: winzee_install.exe not found in %BINDIR%
    pause
    exit /b 1
)

REM --- Reset crash guard (frequent restarts during dev are normal) ---
reg add "HKCU\Software\Winzee" /v BootCount /t REG_DWORD /d 0 /f >nul 2>&1

REM --- Hang watch, in a window of its own (tools\hang-watch.ps1) ---
REM Which windows stop answering while Explorer restarts, beside what
REM winzee.dll and the shell log meanwhile; also written to
REM tools\hang-watch.log. Elevated as this script is, so this console's own
REM freezes are seen too. Its window stays open to be read; close it when done.
REM A thread of Explorer's or the shell's that stalls has its wait chain and
REM stack logged (STALL lines). Do not select text in that window before
REM "done": a selection pauses it, and the rest of the watch goes unwatched.
REM Given a moment to compile its helper before the install begins.
REM The script is a development tool, not part of the public repository.
where pwsh >nul 2>&1
if errorlevel 1 (
    echo pwsh not found: no hang watch this time.
) else if not exist "%~dp0tools\hang-watch.ps1" (
    echo tools\hang-watch.ps1 not here: no hang watch this time.
) else (
    start "Winzee hang watch" pwsh -NoProfile -NoExit -File "%~dp0tools\hang-watch.ps1" -Seconds 120
    timeout /t 3 /nobreak >nul
)

REM --- 3. Install (restarts Explorer) ---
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
echo Winzee rebuilt and reinstalled.
pause
endlocal
