// Hiding the Windows 11 taskbar.
//
// Every Shell_TrayWnd / Shell_SecondaryTrayWnd is subclassed on its own thread
// and, once Explorer has had time to finish setting it up and winzee_shell's
// bars are up (SetWanted), hidden; the primary
// bar is switched to auto-hide so its work area is released. From then on the
// subclass refuses to let the window be shown again (WM_WINDOWPOSCHANGING) and
// a slow watchdog timer re-hides it should something get past that. A hidden
// bar also has an empty window region: a show that gets past all of it (the
// auto-hide bar coming up under the pointer as a full-screen app goes) draws
// nothing and takes no clicks. Explorer's own region goes back with the show.
//
// By default (HKCU\Software\Winzee\CloakTaskbar absent or 1, ipc.h
// kRegCloakTaskbar) the bars are cloaked rather than hidden (DWM: not drawn,
// no input, yet "visible" to Explorer, as a window on another virtual desktop
// is): Explorer has no hidden bar to show again, so nothing is refused and
// there is no watchdog. Should Explorer take the cloak off, Windows says so
// (EVENT_OBJECT_UNCLOAKED) and it is put back (the watchdog does it only when
// Windows refused the hook for that event). CloakTaskbar = 0: hidden, with
// everything described above (the older way).
#pragma once

#include "winzee/common.h"

namespace winzee::taskbar {

// From the CreateWindowExW hook, on the thread that created `hwnd`: adopts it
// when it is one of Explorer's taskbar windows.
void OnWindowCreated(HWND hwnd);

// From WzStartup: adopts the taskbar windows that already exist (a late load,
// or a secondary monitor's bar made before we were loaded).
void AdoptExisting();

// Whether hiding is switched on (HKCU\Software\Winzee\HideTaskbar, default 1).
bool Enabled();

// HKCU\Software\Winzee\StartFromDesktop = 1 (ipc.h kRegStartFromDesktop, read
// once): the Win key alone and Ctrl+Esc are left to Windows, and the "open
// Start" it posts to Explorer's desktop thread is taken there for winzee's
// apps menu. The keyboard hook (link.cpp) then leaves both alone.
bool StartFromDesktop();

// From any thread (the link's): hide the bars (winzee_shell's bars are up) or
// show them again (it is gone). Off at start: the Windows taskbar stays until
// the shell says so. Each bar applies it on its own thread; a bar adopted
// later applies it when Explorer has laid it out.
void SetWanted(bool hidden);
bool Wanted();

// Whether the primary bar's subclass is in place: from then on every
// Shell_NotifyIcon call reaches winzee's tray (tray::OnCopyData).
bool TrayAdopted();

// The primary bar posts `msg` (wParam 1 hidden, 0 shown) to `wnd` once it has
// applied SetWanted -- the link tells the shell after the fact, so the shell's
// work-area fix runs after the auto-hide change, not before.
void SetNotify(HWND wnd, UINT msg);

// From the ShellMessageBoxW hook (hooks.cpp), on whichever thread showed it:
// Explorer just said "a toolbar is already hidden on this side" -- one of its
// bars could not be auto-hidden. The primary bar's auto-hide is looked at
// again, on its own thread, at the next move of one of Explorer's bars or the
// next display change (when the monitors have come back, the edge is free),
// and asked for again if it is off while winzee hides the bar.
void AutoHideCollision();

} // namespace winzee::taskbar
