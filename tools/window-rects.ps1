# The windows of the running winzee_shell, hidden ones too: their class, title,
# GetWindowRect, DWM's visible frame and styles, and each monitor's work area.
# Reads only: nothing is clicked, moved or shown.
#   pwsh tools/window-rects.ps1 [-Name winzee_shell] [-Seconds 0]
# -Seconds N: looks for N seconds, printing each visible window as it comes up
# (open the menus by hand meanwhile).
param([string]$Name = 'winzee_shell', [int]$Seconds = 0)

Add-Type -TypeDefinition @"
using System; using System.Text; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class WzRects {
  public struct R { public int l, t, r, b; public override string ToString() { return l + "," + t + " - " + r + "," + b + " (" + (r-l) + "x" + (b-t) + ")"; } }
  [StructLayout(LayoutKind.Sequential)] public struct MI { public int cb; public R mon, work; public uint flags; }
  delegate bool EW(IntPtr h, IntPtr p);
  delegate bool EM(IntPtr m, IntPtr dc, IntPtr r, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumWindows(EW f, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumDisplayMonitors(IntPtr dc, IntPtr c, EM f, IntPtr p);
  [DllImport("user32.dll")] static extern bool GetMonitorInfoW(IntPtr m, ref MI mi);
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out R r);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] static extern int GetWindowLongW(IntPtr h, int i);
  [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr v);
  [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr v);
  [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(IntPtr h, int a, out R r, int cb);
  public static List<string> Windows(uint pid, bool hidden) {
    SetThreadDpiAwarenessContext((IntPtr)(-4));
    var o = new List<string>();
    EnumWindows((h, p) => { uint q; GetWindowThreadProcessId(h, out q); if (q != pid) return true;
      bool v = IsWindowVisible(h); if (!v && !hidden) return true;
      R r, d; GetWindowRect(h, out r); DwmGetWindowAttribute(h, 9, out d, 16);
      var t = new StringBuilder(200); var c = new StringBuilder(200); GetWindowTextW(h, t, 200); GetClassNameW(h, c, 200);
      o.Add((v ? "shown  " : "hidden ") + c + " '" + t + "' rect " + r + " dwm " + d + " style " + GetWindowLongW(h,-16).ToString("x") + " ex " + GetWindowLongW(h,-20).ToString("x"));
      return true; }, IntPtr.Zero);
    return o; }
  public static List<string> Monitors() {
    SetThreadDpiAwarenessContext((IntPtr)(-4));
    var o = new List<string>();
    EnumDisplayMonitors(IntPtr.Zero, IntPtr.Zero, (m, dc, r, p) => { var i = new MI(); i.cb = Marshal.SizeOf(i); GetMonitorInfoW(m, ref i);
      o.Add("monitor " + i.mon + " work " + i.work); return true; }, IntPtr.Zero);
    return o; }
}
"@

[WzRects]::Monitors()
foreach ($p in Get-Process $Name -ErrorAction Stop) {
    [WzRects]::Windows($p.Id, $true)
    $seen = @{}
    $end = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $end) {
        foreach ($w in [WzRects]::Windows($p.Id, $false)) {
            if (-not $seen[$w]) { $seen[$w] = $true; "+ $w" }
        }
        Start-Sleep -Milliseconds 100
    }
}
