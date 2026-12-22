@echo off
:: Builds all of winzee from this folder through the central project, package\
:: (a DIL bundle: the Explorer side with MSVC, the DIL shell and the DIL
:: installer), with the DIL checkout's build.bat <winzee>\package -LocalDil (dil-root.txt: ..\dil), into
:: out\winzee-win64[-debug]\: winzee_setup.exe with the files it installs.
:: -Part core|shell|setup|package builds one part on its own, as before, for
:: development (into build\).
:: Options are build.ps1's: -Part all|core|shell|setup|package  -Release  -Clean
::                          -Run  -DilRoot <dir>  -Compiler clang|msvc
::
::   build-all                  everything, debug   -> out\winzee-win64-debug\
::   build-all -Release         everything, release -> out\winzee-win64\
::   build-all -Part shell -Run only the shell, then start it
::   build-all -Part setup      only the installer, then build\package-debug\
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" %*
exit /b %ERRORLEVEL%
