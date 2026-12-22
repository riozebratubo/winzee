@echo off
REM ---------------------------------------------------------------------------
REM build_package.bat -- Build all of winzee and put the files to ship in out\.
REM
REM   build_package              release build -> out\winzee-<version>\
REM   build_package debug        debug build   -> out\winzee-<version>-debug\
REM   build_package clean        release, clean rebuild
REM   build_package debug clean  debug, clean rebuild
REM
REM Runs build-all.bat, which builds the central project package\ (the Explorer
REM side, the DIL shell and the DIL installer) into out\winzee-win64[-debug]\,
REM then copies that folder to out\winzee-<version>[-debug]\, which is emptied
REM first. <version> is shell\Manifest.json's "version".
REM Then package\pack_setup.py (Python 3: py or python) packs the files into
REM out\winzee-<version>[-debug]-setup.exe, a one-file installer (LZMS; a
REM debug build uses XPRESS, much faster to pack). Its "Packed files..." button
REM lists what it carries; "py -3 package\pack_setup.py --list <exe>" too.
REM Either installs: the one-file installer from its pack, winzee_setup.exe in
REM the out folder from the files beside it.
REM ---------------------------------------------------------------------------
setlocal

cd /d "%~dp0"

set "BUILD_ARGS=-Release"
set "SUFFIX="
set "CLEAN="
:args
if "%~1"=="" goto args_done
if /i "%~1"=="debug" (
    set "BUILD_ARGS="
    set "SUFFIX=-debug"
) else if /i "%~1"=="clean" (
    set "CLEAN=-Clean"
) else (
    echo Unknown option: %~1
    echo Usage: build_package [debug] [clean]
    exit /b 1
)
shift
goto args
:args_done

REM --- The version, from shell\Manifest.json ---
for /f "usebackq delims=" %%V in (`powershell -NoProfile -Command "(Get-Content -Raw 'shell\Manifest.json' | ConvertFrom-Json).version"`) do set "VERSION=%%V"
if "%VERSION%"=="" (
    echo ERROR: could not read the version from shell\Manifest.json
    exit /b 1
)

REM --- Build everything (ends with out\winzee-win64[-debug]\) ---
echo === Building winzee %VERSION% (build-all %BUILD_ARGS% %CLEAN%) ===
echo.
call "%~dp0build-all.bat" -Part all %BUILD_ARGS% %CLEAN%
if errorlevel 1 (
    echo.
    echo Build failed. Nothing copied.
    exit /b 1
)

set "PKG=%~dp0out\winzee-win64%SUFFIX%"
set "OUT=%~dp0out\winzee-%VERSION%%SUFFIX%"
if not exist "%PKG%\winzee_setup.exe" (
    echo ERROR: %PKG% has no winzee_setup.exe
    exit /b 1
)

REM --- Copy the package to its versioned folder ---
echo.
echo === Copying to %OUT% ===
if exist "%OUT%" rd /s /q "%OUT%"
if exist "%OUT%" (
    echo ERROR: could not empty %OUT% -- is winzee_setup.exe running from it?
    exit /b 1
)
mkdir "%OUT%"
for %%F in ("%PKG%\*") do (
    copy /y "%%~fF" "%OUT%\" >nul
    if errorlevel 1 (
        echo ERROR: could not copy %%~nxF
        exit /b 1
    )
    echo   %%~nxF
)

REM --- Pack the files into a one-file installer ---
set "SETUP=%~dp0out\winzee-%VERSION%%SUFFIX%-setup.exe"
set "METHOD=lzms"
if "%SUFFIX%"=="-debug" set "METHOD=xpress"
set "PY="
where py >nul 2>nul && set "PY=py -3"
if not defined PY where python >nul 2>nul && set "PY=python"
if not defined PY (
    echo.
    echo ERROR: no Python 3 ^(py or python^) to run package\pack_setup.py.
    echo The unpacked files are in %OUT%.
    exit /b 1
)
echo.
echo === Packing %SETUP% (%METHOD%) ===
if exist "%SETUP%" del /f /q "%SETUP%"
%PY% "%~dp0package\pack_setup.py" --dir "%OUT%" --out "%SETUP%" --method %METHOD%
if errorlevel 1 (
    echo ERROR: packing failed. The unpacked files are in %OUT%.
    exit /b 1
)

echo.
echo Winzee %VERSION% is in %OUT%
echo   one file:  %SETUP%
echo   or run winzee_setup.exe in the folder, which installs the files beside it.
endlocal
