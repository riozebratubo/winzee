# Builds probe.cs (its own comment says what it finds out) into the temp folder
# and runs it once the user has been idle for -IdleSeconds: it takes the mouse
# for some 4 s a way. Gives up after -WaitSeconds.
# TAKES THE REAL MOUSE: only with the word of the person at the computer, given
# for that run (-TakeTheMouse).
param(
    [Parameter(Mandatory)] [switch] $TakeTheMouse,
    [string[]] $Ways = @('switch', 'key+switch', 'key+set', 'attach', 'switch'),
    [int] $IdleSeconds = 8,
    [int] $WaitSeconds = 90
)
$ErrorActionPreference = 'Stop'
if (-not $TakeTheMouse) { throw 'not run: it takes the real mouse, ask first' }
$dir = Join-Path ([IO.Path]::GetTempPath()) 'winzee-drag-forward-probe'
New-Item -ItemType Directory -Force $dir | Out-Null
$exe = Join-Path $dir 'probe.exe'
$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
& $csc /nologo /target:exe "/out:$exe" /r:System.Windows.Forms.dll /r:System.Drawing.dll (Join-Path $PSScriptRoot 'probe.cs')
if ($LASTEXITCODE) { throw 'probe.cs did not compile' }

Add-Type -Namespace WzProbe -Name Idle -MemberDefinition @'
[StructLayout(LayoutKind.Sequential)] public struct LII { public uint cb; public uint t; }
[DllImport("user32.dll")] static extern bool GetLastInputInfo(ref LII i);
public static uint Ms() { var i = new LII(); i.cb = 8; GetLastInputInfo(ref i); return unchecked((uint)Environment.TickCount - i.t); }
'@
$until = (Get-Date).AddSeconds($WaitSeconds)
while ([WzProbe.Idle]::Ms() -lt $IdleSeconds * 1000) {
    if ((Get-Date) -gt $until) { 'the mouse and keyboard were in use all along: not run'; exit 2 }
    Start-Sleep -Milliseconds 250
}
& $exe drive (Join-Path $dir 'log') @Ways
