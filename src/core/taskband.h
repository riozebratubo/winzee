// What apps tell the taskbar through ITaskbarList3: a
// window's progress (SetProgressValue / SetProgressState) and its overlay icon
// (SetOverlayIcon).
//
// The ITaskbarList code inside each app finds the window Shell_TrayWnd's
// "TaskbandHWND" property names -- Explorer's task band -- and sends it
// private messages (as ManagedShell documents them, in its
// TasksService.cs): WM_USER+64 progress value, +65 progress state, +79
// overlay icon, wParam the app's window. That window is subclassed on its own
// thread; Explorer handles every message as always, and what winzee needs is
// copied (the icon with CopyIcon) and posted to the link thread, which keeps
// each window's state and sends it to the shell.
//
// ITaskbarList::AddTab and DeleteTab come the same way, as the shell hook's
// "window created" / "window destroyed" sent (not posted) to the band: the
// link tells the shell (IpcTaskTab), whose button list then follows what
// apps tell Windows' taskbar.
#pragma once

#include "winzee/ipc.h"

#include "winzee/common.h"

namespace winzee::taskband {

// From the CreateWindowExW hook, on the thread that made `band`, a window of
// the task band's class: subclassed when it is the primary taskbar's.
void OnWindowCreated(HWND band);

// From the primary bar's first pass, on its thread: a task band that was
// there before winzee, found through TaskbandHWND and subclassed (on its own
// thread). One made later is taken as it is made (OnWindowCreated).
void Watch(HWND tray);

// Link thread: a record the subclass posted. True when a progress step was
// held back (sent too soon after the last): Flush() is then due within
// kFlushMs.
bool Apply(LPARAM posted);
// Link thread: the progress steps held back whose time has come, sent. True
// while some are still held (Flush again after kFlushMs).
bool Flush();
inline constexpr unsigned kFlushMs = 50;

// Link thread: every window's state to the shell (after a Welcome).
void SendAll();
// Link thread: a record not sent yet -- held back, or its send failed (the
// shell busy or hung) and it is to go again: Flush() due.
bool Pending();

// Link thread: windows that are gone, forgotten (before each snapshot).
void DropDead();

// Link thread: the window `hwnd` was destroyed (the shell saw it: ipc.h
// IpcWindowGone): forgotten, and the shell told.
void DropWindow(DWORD hwnd);

// Link thread: where winzee's bar shows each window's button (IpcTaskRects).
// The task band answers HSHELL_GETMINRECT from it -- the rectangle Windows
// animates a minimizing window into -- for windows winzee shows.
void SetRects(const wz::IpcTaskRects& rects);

} // namespace winzee::taskband
