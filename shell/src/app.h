// The shell process as a whole: start-up and ending. Frame thread.
#pragma once

#include "winzee/ipc.h"

#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace wz {
namespace app {

// Pixels per dp in `h`, one of Winzee's windows (null: at the system's DPI):
// its monitor's scale times Theme.desktopScale (shell.dil sets it from
// Cfg.uiScale), as DIL draws in it.
double dp_px(HWND h);
// Cfg.uiScale as a factor (1.0 at 100 %), for what is drawn here in pixels of
// its own and not in DIL's dp: the window previews (src/thumbs.cpp), whose
// sizes were pixels at 96 DPI before there was a size to set -- they grow
// with it, without the style's own 0.95 that dp_px has in it.
double zoom();

// The event that asks a running shell to end, cleanly: its bars give their
// screen space back (ABM_REMOVE) before it goes. Set by winzee_install
// (--uninstall, --quit-shell).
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
// reach its window. Its px per dp are dp_px's.
// place_floating_bar puts it at floatX, floatY (screen pixels, as Winzoo kept
// them), floatWidth (dp) wide and
// the bar's thickness tall; move_floating_bar shifts it by (dx, dy) dp and
// keeps its place in floatX and floatY.
void place_floating_bar(const std::string& screen);
void move_floating_bar(const std::string& screen, double dx, double dy, bool save);

} // namespace app
} // namespace wz
