// The notification area, seen from inside Explorer.
//
// Shell_NotifyIcon reaches Explorer as a WM_COPYDATA (dwData 1) sent to
// Shell_TrayWnd, which taskbar.cpp has subclassed. Explorer handles it as
// always (its answer goes back to the app, and it keeps balloons/toasts
// working); when it took it, the record is copied -- the icon with CopyIcon,
// before the app can free its own -- and posted to the link thread, which
// keeps every icon's merged state and sends it to the shell.
#pragma once

#include "winzee/common.h"
#include "winzee/ipc.h"

namespace winzee::tray {

// On the tray window's thread, after Explorer handled it with `result`.
void OnCopyData(const COPYDATASTRUCT* cds, LRESULT result);

// Link thread: a record OnCopyData posted (kMsgTray, lParam). True when a
// change to an icon was held back (sent too soon after its last): Flush() is
// then due within kFlushMs. An animated icon (a sync spinner) changed its
// picture ten or more times a second, each a synchronous send and a drawing
// in the shell; now each icon goes at most every kGapMs, with its newest
// state. Adds and deletes go at once.
bool Apply(LPARAM posted);

// Link thread: the held icons whose gap is over, sent. True while some are
// still held (Flush again after kFlushMs).
bool Flush();
inline constexpr unsigned kFlushMs = 50;

// Link thread: every icon to the shell (after a Welcome).
void SendAll();
// Link thread: an icon change or a removal not sent yet -- held back, or its
// send failed (the shell busy or hung) and it is to go again: Flush() due.
bool Pending();

// Link thread: icons whose window is gone without a NIM_DELETE, dropped
// (before each snapshot).
void DropDead();

// Link thread: the window `hwnd` was destroyed (the shell saw it, or found it
// dead under the pointer as Explorer does: ipc.h IpcWindowGone): its icons
// dropped, and the shell told.
void DropWindow(DWORD hwnd);

// Link thread: where winzee's bar shows each icon (IpcTrayRects), kept for
// AnswerIconRect.
void SetRects(const wz::IpcTrayRects& rects);
// Tray window's thread, for Shell_TrayWnd's WM_COPYDATA 3
// (Shell_NotifyIconGetRect): true, with `result` set, when winzee shows the
// icon asked for; false lets Explorer answer.
bool AnswerIconRect(const COPYDATASTRUCT* cds, LRESULT& result);

} // namespace winzee::tray
