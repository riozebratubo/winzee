@echo off
setlocal

:: Winzee build script
:: Usage:
::   build              Debug build (default)
::   build release      Release build
::   build clean        Remove build directories
::   build vs           Generate Visual Studio solution

set CONFIG=%1
if "%CONFIG%"=="" set CONFIG=debug

if /i "%CONFIG%"=="clean" (
    echo Cleaning build directories...
    if exist build rd /s /q build
    echo Done.
    exit /b 0
)

:: Find the installed Visual Studio with the MSVC x64 tools: vswhere, newest
:: first, a prerelease only when there is no release. WINZEE_VS=<install
:: folder> picks one by hand. (Outside any ( ) block: %ProgramFiles(x86)%
:: has a ")" in its name.)
set "VSINSTALL=%WINZEE_VS%"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if defined VSINSTALL goto vs_found
if not exist "%VSWHERE%" goto vs_missing
set "VSREQ=-requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64"
for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * %VSREQ% -property installationPath`) do set "VSINSTALL=%%I"
if not defined VSINSTALL for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -prerelease -products * %VSREQ% -property installationPath`) do set "VSINSTALL=%%I"
if not defined VSINSTALL goto vs_missing
:vs_found
set "VSDEVCMD=%VSINSTALL%\Common7\Tools\VsDevCmd.bat"
if not exist "%VSDEVCMD%" (
    echo ERROR: no VsDevCmd.bat in the Visual Studio at: %VSINSTALL%
    exit /b 1
)
echo Visual Studio: %VSINSTALL%

:: Set up VS environment for x64.
call "%VSDEVCMD%" -arch=amd64 -no_logo
if errorlevel 1 (
    echo ERROR: Failed to set up VS environment.
    exit /b 1
)
where cl.exe >nul 2>nul
if errorlevel 1 (
    echo ERROR: no cl.exe after VsDevCmd: install "Desktop development with C++" in %VSINSTALL%
    exit /b 1
)

if /i "%CONFIG%"=="vs" goto vs_solution
goto vs_done

:vs_missing
echo ERROR: no Visual Studio with the MSVC x64 tools found.
echo        Install "Desktop development with C++" (any edition, or Build Tools),
echo        or set WINZEE_VS to a Visual Studio install folder.
exit /b 1

:: A solution for the Visual Studio found above: its generator is "Visual Studio
:: <major version>" (CMake takes it without the year), its instance that one.
:vs_solution
:: (VisualStudioVersion, e.g. 18.0, is set by VsDevCmd.)
set "VSVER="
for /f "tokens=1 delims=." %%V in ("%VisualStudioVersion%") do set "VSVER=%%V"
if not defined VSVER (
    echo ERROR: VsDevCmd set no VisualStudioVersion.
    exit /b 1
)
echo Generating Visual Studio %VSVER% solution...
cmake -S . -B build\vs -G "Visual Studio %VSVER%" -A x64 "-DCMAKE_GENERATOR_INSTANCE=%VSINSTALL%" "-DCMAKE_INSTALL_PREFIX=%~dp0install"
if errorlevel 1 exit /b 1
echo.
echo Solution at: build\vs\
dir /b build\vs\*.sln build\vs\*.slnx 2>nul
exit /b 0

:vs_done

if /i "%CONFIG%"=="release" (
    set PRESET=x64-release
) else (
    set PRESET=x64-debug
)

echo Configuring [%PRESET%]...
cmake --preset %PRESET%
if errorlevel 1 (
    echo ERROR: CMake configure failed.
    exit /b 1
)

:: winzee.dll and winzee_loader.dll are usually mapped by Explorer, and
:: winzee_xaml.dll by ShellExperienceHost, so the linker cannot overwrite them
:: (LNK1168). A mapped file can still be renamed: move it aside and the next
:: start of its process picks up the fresh build. Copies
:: no longer mapped are removed. (Each DLL is relinked only when it changed;
:: moved aside unchanged, it is relinked anyway -- harmless.)
set "BIN=build\%PRESET%\bin"
for %%D in (winzee.dll winzee_loader.dll winzee_xaml.dll) do (
    if exist "%BIN%\%%D.old-*" del /q "%BIN%\%%D.old-*" >nul 2>&1
    if exist "%BIN%\%%D" ren "%BIN%\%%D" "%%D.old-%RANDOM%%RANDOM%" >nul 2>&1
)

echo.
echo Building...
cmake --build build\%PRESET%
if errorlevel 1 (
    echo ERROR: Build failed.
    exit /b 1
)

echo.
echo Build complete. Binaries in: build\%PRESET%\bin\
dir /b build\%PRESET%\bin\*.dll build\%PRESET%\bin\*.exe 2>nul
