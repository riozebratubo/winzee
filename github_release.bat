@echo off
:: Makes a release: asks for the version (default: shell\Manifest.json's), builds
:: the installer (build_package.bat), tags the current commit with the version and
:: drafts the GitHub release "Winzee <version>" from the tag, described by the
:: commits since the previous one. Needs the GitHub CLI (gh), logged in.
:: Options are github_release.ps1's:  -Version <x.y.z>  -Clean  -AllowDirty
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0github_release.ps1" %*
exit /b %ERRORLEVEL%
