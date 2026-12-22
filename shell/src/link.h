// The shell's half of the link with winzee.dll in Explorer
// (include/winzee/ipc.h). Frame thread only.
//
// The shell says Hello when it starts and again whenever a new winzee.dll
// says DllHello (Explorer restarted; the shell outlives it). Once its bars are
// docked it says BarsUp, and winzee.dll hides Windows' taskbar; when that is
// done, the shell's bars take over their monitors' work areas. Without
// winzee.dll (the shell started on its own) nothing is hidden and nothing
// breaks.
#pragma once

#include <string>

#include "winzee/ipc.h"

namespace wz {
namespace link {

// Before Application::run(): the link window, and Hello if the DLL is there.
void start();

// The bars are docked (shell.dil, after it made them): `bars` of them.
void bars_up(int bars);

// The shell is ending: relaunch true for "Restart winzee" (the DLL starts a
// new one), false for Exit (Windows' taskbar comes back). False when no
// winzee.dll took it (none in Explorer, or it did not answer): nobody then
// starts the next shell.
bool bye(bool relaunch);

// Whether winzee.dll answered (a Welcome came).
bool connected();
// A new folder window opened by winzee.dll inside the shell's Explorer (a
// folder path or a shell name), even if one already shows that folder. False when there is no DLL to ask: the caller starts
// explorer.exe itself. With `on`, the window is made on that monitor (the
// DLL places it as Explorer makes it: IpcOpenFolder's place).
bool open_folder(const std::wstring& path, HMONITOR on = nullptr);
// A window was destroyed that winzee.dll keeps a tray icon or a task record
// of (or was found dead under the pointer): the DLL forgets them.
void window_gone(uint32_t hwnd);
// A Win shortcut the shell is about to send (SendInput) is meant for
// Windows itself, not winzee's bar: winzee.dll lets the next one through
// (IpcPassWinKey). Win+N for Windows' Notification Center, while winzee's
// own calendar has the key.
void pass_win_key(uint32_t vk);
// Where the bar shows the tray icons (IpcTrayRects), for winzee.dll's
// Shell_NotifyIconGetRect answers. False when the DLL is there and the
// record did not reach it (busy or hung): the caller sends it again later.
bool send_tray_rects(const IpcTrayRects& rects);
// Where the bar shows each window's button (IpcTaskRects), for
// HSHELL_GETMINRECT. False as send_tray_rects.
bool send_task_rects(const IpcTaskRects& rects);

} // namespace link
} // namespace wz
