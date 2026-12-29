# Links Winzee's shell once more from the objects of its last build, with a link map, into
# another folder: the build folder and its winzee_shell.exe are left as they are.
#
#     tools\size-map.ps1 -Out <folder> [-Build <dil>\build\win64-winzee_shell] [-Extra '/opt:...']
#
# Gives <folder>\winzee_shell.exe and <folder>\winzee_shell.map (tools\size-buckets.py reads the map).
# After a release build of the shell (build-all.bat -Release -Part shell). (Filo's tools\size-map.ps1.)
# -Extra: more words for the linker, to try one (e.g. '/lto:3', '/mllvm:-...').
param(
    [Parameter(Mandatory)][string]$Out,
    [string]$Build = (Join-Path $PSScriptRoot '..\..\dil\build\win64-winzee_shell'),
    [string[]]$Extra = @(),
    # The exe's name without .exe: another DIL app's build folder can be read the same way.
    [string]$Name = 'winzee_shell'
)
$ErrorActionPreference = 'Stop'
$Build = (Resolve-Path $Build).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path

$lines = [IO.File]::ReadAllLines((Join-Path $Build 'build.ninja'))
$at = -1
for ($i = 0; $i -lt $lines.Length; $i++) { if ($lines[$i].StartsWith("build $Name.exe:")) { $at = $i; break } }
if ($at -lt 0) { throw "no 'build $Name.exe:' in build.ninja" }

# The statement: "build filo.exe: RULE in... | implicit... || order...".
$stmt = $lines[$at].Substring("build $Name.exe:".Length).Trim()
$stmt = ($stmt -split ' \|\|? ')[0]
$mark = [string][char]1
$words = ($stmt -replace '\$ ', $mark) -split ' ' | Where-Object { $_ }
$inputs = $words | Select-Object -Skip 1 | ForEach-Object { ($_ -replace $mark, ' ') -replace '\$:', ':' }

$vars = @{}
for ($i = $at + 1; $i -lt $lines.Length -and $lines[$i].StartsWith('  '); $i++) {
    $k, $v = $lines[$i].Trim() -split ' = ', 2
    $vars[$k] = $v
}

$rsp = Join-Path $Out 'link.rsp'
$body = @($inputs | ForEach-Object { '"' + $_ + '"' }) + @($vars['LINK_PATH'], $vars['LINK_LIBRARIES'])
[IO.File]::WriteAllLines($rsp, [string[]]$body)

$cache = Get-Content (Join-Path $Build 'CMakeCache.txt')
$lld = (($cache | Where-Object { $_ -like 'CMAKE_LINKER:*' }) -split '=', 2)[1] -replace '/', '\'
$vcvars = Join-Path ($lld -replace '\\VC\\Tools\\.*$', '') 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) { throw "no vcvars64.bat at $vcvars" }

$exe = Join-Path $Out "$Name.exe"
$map = Join-Path $Out "$Name.map"
$flags = $vars['LINK_FLAGS']
$more = $Extra -join ' '
$cmd = "call `"$vcvars`" >nul 2>&1 && cd /d `"$Build`" && `"$lld`" /nologo @`"$rsp`" /out:`"$exe`" /implib:`"$Out\$Name.lib`" /version:0.0 $flags /MAP:`"$map`" $more"
$t = [Diagnostics.Stopwatch]::StartNew()
cmd.exe /c $cmd
if ($LASTEXITCODE -ne 0) { throw "link failed ($LASTEXITCODE)" }
"{0}  {1:N0} bytes  ({2:N0} s)" -f $exe, (Get-Item $exe).Length, $t.Elapsed.TotalSeconds
