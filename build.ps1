<#
.SYNOPSIS
    Builds winzee: the Explorer side (loader, core DLL, command-line tool), the
    DIL shell app (winzee_shell.exe) and the DIL installer (winzee_setup.exe),
    from winzee's own folder, and puts what the installer installs in one
    folder with it.

.DESCRIPTION
    -Part all (the default) builds the central project, package\ (a DIL
    bundle: the three below in sub-builds of one CMake build), through
    <DilRoot>\build.bat package -Platform windows -LocalDil:
                      output: out\winzee-win64[-debug]\ -- winzee_setup.exe
                      and the files it installs (with their PDBs when debug).
                      Its build tree is DIL's: <DilRoot>\build\win64-winzee[-debug]\.

    The other parts are quick builds for development, each on its own:

    Explorer side  -> build.bat (CMake presets, MSVC, static CRT)
                      output: build\x64-<config>\bin\
    Shell (DIL)    -> <DilRoot>\build.bat <winzee>\shell -Platform windows -LocalDil
                      output: build\shell\winzee_shell-win64[-debug]\
    Setup (DIL)    -> <DilRoot>\build.bat <winzee>\setup -Platform windows -LocalDil
                      output: build\setup\winzee_setup-win64[-debug]\
    Package        -> build\package[-debug]\: winzee_setup.exe and the files it
                      installs (winzee_loader.dll, winzee.dll, winzee_xaml.dll,
                      winzee_shell.exe, winzee_install.exe), gathered from the
                      part builds above. Run winzee_setup.exe from there.

    -LocalDil is always passed, so the DIL apps build against the DIL working
    tree in <DilRoot>\dil. DIL and winzee change together during development.
    The DIL checkout is -DilRoot, else DIL_ROOT, else the dil-root.txt at or above
    winzee (..\dil: keep it out of git, it is this machine's).

.EXAMPLE
    .\build.ps1                     # everything, debug -> out\winzee-win64-debug\
    .\build.ps1 -Release            # everything, release -> out\winzee-win64\
    .\build.ps1 -Run                # everything, then start winzee_setup.exe
    .\build.ps1 -Part shell -Run    # only the DIL shell, then start it
    .\build.ps1 -Part core          # only the Explorer DLLs + winzee_install
    .\build.ps1 -Part setup         # only the installer, then build\package
    .\build.ps1 -Part package       # only build\package, from the part builds
    .\build.ps1 -Clean              # clean rebuild of everything
#>
param(
    # What to build: all (package\, the whole of winzee into out\), or one part
    # for development: core (Explorer side), shell or setup (DIL apps), or
    # package (only gather the part builds into build\package). setup also
    # gathers.
    [ValidateSet('all', 'core', 'shell', 'setup', 'package')]
    [string] $Part = 'all',

    # Release instead of debug, for every part.
    [switch] $Release,

    # Clean before building.
    [switch] $Clean,

    # Start what was built: winzee_shell.exe (-Part shell), or winzee_setup.exe
    # from out\ (-Part all).
    [switch] $Run,

    # The DIL checkout (the folder holding dil\ and build.ps1). Without it: DIL_ROOT, else the
    # dil-root.txt at or above winzee (..\dil), as DIL's own scripts look for it.
    [string] $DilRoot = '',

    # Windows compiler for the DIL parts: clang (DIL's default) or msvc.
    [ValidateSet('clang', 'msvc')]
    [string] $Compiler = 'clang'
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$cfgName = if ($Release) { 'release' } else { 'debug' }

# Re-entry guard: this script calls DIL's build.bat, and a bat that resolves the
# wrong build.ps1 (it happened: `shift` moves %0) would call this one again,
# forever. The variable is inherited by every child process.
if ($env:WINZEE_BUILD_ACTIVE) {
    throw "build.ps1 was re-entered from its own DIL build (a script resolved the wrong build.ps1); stopping."
}
$env:WINZEE_BUILD_ACTIVE = '1'

# The DIL checkout: -DilRoot, else DIL_ROOT (not one a DIL build script left in this session),
# else the nearest dil-root.txt at or above winzee -- its first line that is neither empty nor a
# # comment, relative to its folder (DIL's BUILD.md, "Which DIL builds an app").
function Get-DilRoot {
    if ($DilRoot) { return $DilRoot }
    if ($env:DIL_ROOT -and $env:DIL_ROOT -ne $env:DIL_ROOT_SET_BY_SCRIPT) { return $env:DIL_ROOT }
    $d = $root
    while ($d) {
        $f = Join-Path $d 'dil-root.txt'
        if (Test-Path -LiteralPath $f -PathType Leaf) {
            $line = Get-Content -LiteralPath $f | ForEach-Object { $_.Trim() } |
                Where-Object { $_ -and -not $_.StartsWith('#') } | Select-Object -First 1
            if (-not $line) { throw "$f names no folder" }
            if ([IO.Path]::IsPathRooted($line)) { return $line }
            return (Join-Path $d $line)
        }
        $up = Split-Path -Parent $d
        if (-not $up -or $up -eq $d) { break }
        $d = $up
    }
    # a checkout at or above winzee, or a dil\ beside one of those (as find-dil.cmake looks)
    for ($d = $root; $d; $d = Split-Path -Parent $d) {
        foreach ($c in $d, (Join-Path $d 'dil')) { if (Test-Path -LiteralPath (Join-Path $c 'dil-use.cmake')) { return $c } }
    }
    throw 'no DIL checkout: pass -DilRoot <folder>, set DIL_ROOT, or name it in winzee\dil-root.txt (..\dil)'
}

function Build-Core {
    Write-Host "=== winzee: Explorer side ($cfgName) ==="
    if ($Clean) {
        & cmd /c "`"$root\build.bat`" clean"
        if ($LASTEXITCODE) { throw "build.bat clean failed ($LASTEXITCODE)" }
    }
    & cmd /c "`"$root\build.bat`" $cfgName"
    if ($LASTEXITCODE) { throw "Explorer-side build failed ($LASTEXITCODE)" }
}

# A DIL project of winzee's (shell\, setup\, or package\, the bundle of all of
# it): the DIL checkout's build.bat on it, its output in
# <outFolder>\<app>-win64[-debug]\ (by default build\<folder>\).
function Build-DilApp([string] $folder, [bool] $run, [string] $outFolder = '') {
    $project = Join-Path $root $folder
    if (-not (Test-Path -LiteralPath (Join-Path $project 'CMakeLists.txt'))) {
        Write-Host "=== winzee: $folder\ has no CMakeLists.txt yet, skipping it ==="
        return
    }

    $dilAsked = Get-DilRoot
    $dil = (Resolve-Path -LiteralPath $dilAsked -ErrorAction SilentlyContinue)
    if (-not $dil -or -not (Test-Path -LiteralPath (Join-Path $dil 'build.bat'))) {
        throw "DIL not found at '$dilAsked' (a DIL checkout holds build.bat and dil\: -DilRoot, DIL_ROOT or winzee\dil-root.txt)"
    }
    $dil = $dil.Path

    # DIL joins -OutDir onto its own root, so hand it a path relative to that root.
    $outAbs = if ($outFolder) { Join-Path $root $outFolder } else { Join-Path $root "build\$folder" }
    New-Item -ItemType Directory -Force -Path $outAbs | Out-Null
    # (Resolve-Path -Relative, not [IO.Path]::GetRelativePath: build-all.bat runs
    # Windows PowerShell 5.1, whose .NET Framework has no GetRelativePath.)
    Push-Location -LiteralPath $dil
    try   { $outRel = Resolve-Path -LiteralPath $outAbs -Relative }
    finally { Pop-Location }

    Write-Host "=== winzee: $folder (DIL, $cfgName, -LocalDil) ==="
    Write-Host "dil root    $dil"
    Write-Host "out         $outAbs"

    # the DIL checkout's build.bat <app folder> [build.ps1 options...]
    $dilArgs = @("`"$project`"", '-Platform', 'windows', '-LocalDil',
                 '-Compiler', $Compiler, '-OutDir', "`"$outRel`"")
    if (-not $Release) { $dilArgs += '-Debug' }
    if ($Clean)        { $dilArgs += '-Clean' }
    if ($run)          { $dilArgs += '-Run' }

    $global:LASTEXITCODE = 0
    $saved = $env:DIL_ROOT, $env:DIL_ROOT_SET_BY_SCRIPT
    try {
        # this checkout builds it, where -OutDir points: DIL's build.ps1 follows DIL_ROOT
        $env:DIL_ROOT = $dil
        $env:DIL_ROOT_SET_BY_SCRIPT = $null
        & cmd /c "`"$(Join-Path $dil 'build.bat')`" $($dilArgs -join ' ')"
    } finally {
        $env:DIL_ROOT, $env:DIL_ROOT_SET_BY_SCRIPT = $saved
    }
    if ($LASTEXITCODE) { throw "DIL $folder build failed ($LASTEXITCODE)" }
}

# build\package[-debug]\: the installer with the files it installs beside it
# (setup\src\installer.cpp, kPayload). Copied fresh each time.
function Build-Package {
    $suffix = if ($Release) { '' } else { '-debug' }
    $bin    = Join-Path $root "build\x64-$cfgName\bin"
    $files  = [ordered]@{
        'winzee_loader.dll'  = Join-Path $bin 'winzee_loader.dll'
        'winzee.dll'         = Join-Path $bin 'winzee.dll'
        'winzee_xaml.dll'    = Join-Path $bin 'winzee_xaml.dll'
        'winzee_install.exe' = Join-Path $bin 'winzee_install.exe'
        'winzee_shell.exe'   = Join-Path $root "build\shell\winzee_shell-win64$suffix\winzee_shell.exe"
        'winzee_setup.exe'   = Join-Path $root "build\setup\winzee_setup-win64$suffix\winzee_setup.exe"
    }
    $missing = @($files.Keys | Where-Object { -not (Test-Path -LiteralPath $files[$_]) })
    if ($missing.Count) {
        throw "Package: not built yet: $($missing -join ', ') (build-all -Part core, -Part shell, -Part setup$(if ($Release) { ', each -Release' }); or build-all for out\ instead)"
    }

    $out = Join-Path $root "build\package$suffix"
    Write-Host "=== winzee: package ($cfgName) ==="
    Write-Host "out         $out"
    New-Item -ItemType Directory -Force -Path $out | Out-Null
    foreach ($name in $files.Keys) {
        Copy-Item -LiteralPath $files[$name] -Destination (Join-Path $out $name) -Force
        Write-Host "  $name"
    }
}

# Everything: package\, the bundle, into out\winzee-win64[-debug]\.
if ($Part -eq 'all')                { Build-DilApp 'package' ([bool]$Run) 'out' }
# The parts, for development.
if ($Part -eq 'core')               { Build-Core }
if ($Part -eq 'setup')              { Build-DilApp 'setup' $false }
if ($Part -eq 'shell')              { Build-DilApp 'shell' ([bool]$Run) }
if ($Part -in 'setup', 'package')   { Build-Package }

Write-Host ''
Write-Host 'winzee build done.'
