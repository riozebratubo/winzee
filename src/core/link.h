// The DLL's half of the link with winzee_shell.exe (include/winzee/ipc.h).
//
// One thread of its own, so nothing here ever waits on an Explorer thread or
// makes one wait: it owns the message-only window the shell talks to, starts
// the shell once Explorer's tray exists, watches its process and starts it
// again when it dies. Windows' taskbar is hidden only once the shell says its
// bars are up, and shown again when the shell ends on purpose, dies three
// times within a minute, or does not bring its bars up in time.
#pragma once

#include "winzee/common.h"
#include "winzee/ipc.h"

namespace winzee::link {

// From WzStartup, once.
void Start();

// From the CreateWindowExW hook (any Explorer thread): Shell_TrayWnd was just
// made. Wakes the link thread, which waits for it before starting the shell.
void TrayCreated();

// From any thread: a line (printf-style) for the shell's log, shell.log --
// for what is worth keeping beyond OutputDebugString (a safety net's
// catches). Sent by the link thread; lost when no shell is connected.
void PostNote(const wchar_t* fmt, ...);

// From the tray window's thread: hands a tray record (tray.cpp) to the link
// thread. False when there is no link yet (the caller frees it).
bool PostTray(LPARAM posted);
// The same for the task band's records (taskband.cpp).
bool PostTaskband(LPARAM posted);

// From the task band's thread: an app's ITaskbarList::AddTab (`added`) or
// DeleteTab for `hwnd`, told to the shell (IpcTaskTab).
void PostTaskTab(DWORD hwnd, bool added);

// From the tray window's thread, for a WM_HOTKEY Explorer registered there
// (CTray::_RegisterGlobalHotkeys: Win+digit, Win+T, Win+N and the rest, each
// with MOD_NOREPEAT): true when it is one winzee's bar takes while it stands
// in for Windows' taskbar -- Win+1..9, Win+0 (with Ctrl, Shift or Alt too),
// Win+T, Win+Shift+T, and Win+N while winzee's own calendar has it. The
// shell is told (IpcWinKey) and Explorer's handler must not run. `mods`:
// WM_HOTKEY's MOD_* flags.
bool TakeWinKey(UINT vk, UINT mods);

// From any thread: whether a shell is connected (its link window is there).
bool ShellUp();

// From any thread: whether winzee's keyboard shortcut `key` (wz::kIpcKey*)
// is on, as the shell's settings last said (IpcShortcuts; all until then).
// One that is off is left to Windows.
bool KeyOn(uint32_t key);

// From any thread (Explorer's desktop thread, taskbar.cpp's Start key): asks
// the link thread to tell the shell "open or close the apps menu", as the
// keyboard hook does for the Win key. False when there is no link yet.
bool PostShowApps();

// Link thread: one record to the shell, when there is one. False only when
// there is a shell and the record did not reach it (hung, or busy past the
// send's timeout): the caller keeps it to send again. No shell is true --
// a new one asks for everything with its Hello.
bool SendToShell(wz::IpcKind kind, const void* body, uint32_t size);
// How long a record whose send did not reach the shell waits before it is
// tried again: 250 ms, doubled per failure in a row, up to 4 s. One rule for
// the tray's records and the task band's (each had its own copy).
inline ULONGLONG RetryGap(int fails)
{
    constexpr ULONGLONG kRetryMs = 250, kRetryMaxMs = 4000;
    const ULONGLONG     g        = kRetryMs << (fails > 1 ? (fails - 1 < 4 ? fails - 1 : 4) : 0);
    return g < kRetryMaxMs ? g : kRetryMaxMs;
}
// The link thread's window (null before it exists): what other modules post
// their link-thread work to.
HWND Window();

} // namespace winzee::link
