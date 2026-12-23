// Finding one of winzee's own bar windows ("winzee bar", shell.dil's
// BarWindow) by the monitor it is on. One lookup for tasks.cpp (minimize
// targets), tray.cpp (icon places) and app.cpp (the floating bar): the three
// copies it replaces disagreed on whether a hidden bar counted.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>
#include <string>

namespace wz {

// A bar window's title: what ui/bar.dil's BarWindow says in `title`, and what
// its windows are found by. Keep the two the same.
inline constexpr wchar_t kBarTitle[] = L"winzee bar";

// The bar shown on the monitor named `screen` (Screen.name, "\\.\DISPLAY1").
// A hidden bar (one not wanted there) never counts: nothing it says about
// where things are is on screen. "" (the floating bar, dragged anywhere):
// the one bar shown, when exactly one is. A floating bar answers to the
// primary monitor's name too, whichever monitor it was dragged to: it is that
// monitor's bar (bar.dil `wanted`), and tells its places under that name.
// Null when there is none. Frame thread.
HWND bar_window(const std::string& screen);

// The monitor the bar named `screen` is on now -- another than the one so
// named for a floating bar dragged there -- for what opens "on the bar's
// monitor". Null when there is no such monitor. Frame thread.
HMONITOR bar_monitor(const std::string& screen);

// Frame thread, once: calls `moved` each time a bar's window moved or took
// another size (the floating bar dragged, another edge, another resolution).
// What is told in screen pixels from places kept within the bar -- the
// buttons', the tray's icons' -- is then told again. Not for an auto-hide
// bar, whose window moves as it goes and comes back.
void on_bar_moved(std::function<void()> moved);

// Whether `h` is one of this process's bar windows, shown or not. Frame
// thread, as bar_window: the bars are that thread's windows, and only its
// windows are asked their title (no message waits on another thread).
bool is_bar_window(HWND h);

// Frame thread. Calls `shown` (posted, on the frame thread) the next time a
// window of the frame thread's titled `title` is shown (EVENT_OBJECT_SHOW,
// this process only) -- for a .dil window that show() makes a frame or more
// later, in place of looking for it again and again. Returns false (and
// never calls it) when Windows gave no hook. One wait per title: asked again
// before it came, the newer `shown` replaces the older.
bool when_own_window_shown(const std::wstring& title, std::function<void(HWND)> shown);
// The wait for `title` given up (its window will not come, or no longer matters).
void stop_waiting_for(const std::wstring& title);

} // namespace wz
