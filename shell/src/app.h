// The shell process as a whole: start-up and ending. Frame thread.
#pragma once

#include "winzee/ipc.h"

#include <string>

namespace wz {
namespace app {

// The event that asks a running shell to end, cleanly: its bars give their
// screen space back (ABM_REMOVE) before it goes. Set by winzee_install
// (--uninstall, --quit-shell) and by tools\probe-shell-windows.ps1.
// Never end the shell with TerminateProcess: a bar killed so can leave its
// strip reserved until Explorer restarts.
inline constexpr const wchar_t* kQuitEventName = kShellQuitEvent;

// Before Application::run(): the app's own window stays hidden (the bars are
// Window elements of their own), closing it only hides it, a thread waits on
// kQuitEventName, winzee.db is opened and the link to winzee.dll made.
void start();

// The bars are docked (shell.dil): winzee.dll may hide Windows' taskbar.
void bars_up(int bars);

// Ends the shell for real (the bar menu's Exit, the quit event): Windows'
// taskbar comes back.
void quit();

// Ends the shell and has winzee.dll start a new one ("Restart winzee").
void restart();

// Shows the settings window, in front (the bar's menu, the apps menu).
void open_settings();
// Winzoo's "Rebuild icon cache": every icon loaded afresh.
void rebuild_icons();

// The floating bar (position 4), placed and moved by its window directly:
// an AppBarWindow's x, y, width and height written from the .dil did not
// reach its window. `ratio`: the bar's px per dp (Screen.devicePixelRatio).
// place_floating_bar puts it at floatX, floatY (screen pixels, as Winzoo kept
// them), floatWidth (dp) wide and
// the bar's thickness tall; move_floating_bar shifts it by (dx, dy) dp and
// keeps its place in floatX and floatY.
void place_floating_bar(const std::string& screen, double ratio);
void move_floating_bar(const std::string& screen, double dx, double dy, double ratio, bool save);

} // namespace app
} // namespace wz
