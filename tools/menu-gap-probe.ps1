# How far a bar menu is drawn from the bar, in pixels: a click is posted to the
# primary bar (the mouse does not move), a small strip of the screen where the
# bar and the menu meet is read, and the menu is closed with a second click.
#   pwsh tools/menu-gap-probe.ps1 -X 1880 -Out strip.png
# -X: where along a top bar to click, in pixels. -SampleX: the column whose
# colours are printed (default: 40 px left of -X). For a bar at the top.
param([int]$X = 1880, [int]$SampleX = -1, [string]$Out = "$env:TEMP\menu-gap.png", [int]$W = 380, [int]$H = 50)
if ($SampleX -lt 0) { $SampleX = $X - 40 }

Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @"
using System; using System.Text; using System.Runtime.InteropServices;
public static class WzGap {
  public struct R { public int l, t, r, b; }
  delegate bool EW(IntPtr h, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumWindows(EW f, IntPtr p);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out R r);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr v);
  public static IntPtr Bar() { IntPtr f = IntPtr.Zero;
    EnumWindows((h, p) => { var t = new StringBuilder(99); GetWindowTextW(h, t, 99); R r; GetWindowRect(h, out r);
      if (t.ToString() == "winzee bar" && IsWindowVisible(h) && r.l == 0) { f = h; return false; } return true; }, IntPtr.Zero);
    return f; }
  public static void Click(IntPtr h, int x, int y) { IntPtr l = (IntPtr)((y << 16) | (x & 0xffff));
    PostMessageW(h, 0x200, IntPtr.Zero, l); PostMessageW(h, 0x201, (IntPtr)1, l); System.Threading.Thread.Sleep(60); PostMessageW(h, 0x202, IntPtr.Zero, l); }
}
"@
[void][WzGap]::SetThreadDpiAwarenessContext([IntPtr](-4))
$bar = [WzGap]::Bar()
if ($bar -eq [IntPtr]::Zero) { throw 'no visible winzee bar on the primary monitor' }
$r = New-Object WzGap+R
[void][WzGap]::GetWindowRect($bar, [ref]$r)
"bar $($r.l),$($r.t) - $($r.r),$($r.b)"

[WzGap]::Click($bar, $X, 20)
Start-Sleep -Milliseconds 900
& "$PSScriptRoot\window-rects.ps1" | Where-Object { $_ -like 'shown*' }
$left = [Math]::Max(0, $r.r - $W)
$top = $r.b - 10
$bmp = New-Object System.Drawing.Bitmap $W, $H
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.CopyFromScreen($left, $top, 0, 0, $bmp.Size)
$g.Dispose()
[WzGap]::Click($bar, $X, 20)

"column x=$SampleX, from the bar's last pixels down:"
for ($y = 6; $y -lt [Math]::Min(26, $H); $y++) { "y=$($top + $y)  $($bmp.GetPixel($SampleX - $left, $y).Name)" }
"row y=$($top + $H - 1), the last pixels before the screen's right edge:"
(($W - 10)..($W - 1) | ForEach-Object { $bmp.GetPixel($_, $H - 1).Name }) -join ' '
$bmp.Save($Out)
$bmp.Dispose()
$Out
