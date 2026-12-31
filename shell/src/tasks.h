// The task buttons: the engine's WindowTracker as one
// model of TaskRow per bar, and what a button does when clicked. Frame thread.
//
// Each bar shows the windows on its own monitor (winzoo's
// showCurrentMonitorAppsOnly, the default), or every window when that is off.
// A minimized window counts as on the monitor it goes back to.
#pragma once

#include "api_tasks.dil.h"
#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include "winzee/ipc.h"

#include <string>

namespace wz {
namespace tasks {

// Starts the tracker and the window-icon provider. After settings::load().
void start();

// The rows of the bar on the monitor named `screen` ("\\.\DISPLAY1", DIL's
// Screen.name). The same model for the same name, for the life of the shell.
dil::Model<ui::TaskRow>* rows_for(const std::string& screen);
// The buttons that left that bar, shrinking away (TaskGhost,
// animateButtonOpenClose); out once the bar says their shrinking is done.
dil::Model<ui::TaskGhost>* ghosts_for(const std::string& screen);
void ghosts_gone(const std::string& screen);
// The buttons that came onto that bar, growing in (TaskArrival); out once
// the bar says their growing is done.
dil::Model<ui::TaskArrival>* arrivals_for(const std::string& screen);
void arrivals_done(const std::string& screen);
// How many buttons fit on that bar at their narrowest (0: the bar is not up),
// told by the bar as it changes: with combineTaskButtons "when the bar is
// full", an app's windows are combined while a bar has more buttons than fit.
void bar_fits(const std::string& screen, int fits);

// winzoo's click: the active window is minimized, any other is brought to
// the front (restored when minimized).
void activate(const std::string& key);
// A bar button picked by other means than its own click (the "+N" menu of
// buttons that do not fit): activate(), but a stack button (stackStyle 1)
// goes to the window of its stack last in front, whose title it shows.
void activate_button(const std::string& key);
// Another instance of the window's app, opening on `screen`'s monitor
// (openAppsOnSameMonitor): Shift+click on its button, the window
// menu's "New window", Win+Shift+digit.
void launch_new(const std::string& key, const std::string& screen);
// The window activate_button goes to: a stack button's (stackStyle 1) window
// last in front, else `key` itself (the "+N" menu's right click).
std::string front_key(const std::string& key);
// A file drag resting on a bar button (bar.dil's taskDrop), as on Windows'
// own taskbar: the button's window (a stack button's, the one last in front)
// restored and brought forward -- never minimized, whatever is in front.
void bring_forward(const std::string& key);
// The same for the window `key` itself, not its stack's: a click on its
// preview (src/thumbs.cpp).
void switch_to(const std::string& key);
// Windows' mouse hover time (SPI_GETMOUSEHOVERTIME, ms; 400 by default):
// how long the pointer rests on a tray icon before its pop-up is asked for.
int mouse_hover_ms();
// Asks the window to close (WM_SYSCOMMAND SC_CLOSE), as the window menu does.
void close(const std::string& key);
void minimize(const std::string& key);
bool is_minimized(const std::string& key);

// "End task", as Windows' taskbar offers it: only while Windows does
// (Settings > System > For developers > End task, HKCU ...\Explorer\Advanced\
// TaskbarDeveloperSettings TaskbarEndTask = 1). As the window's menu opens,
// end_task_target finds the process that draws the window -- a packaged app's
// own, not ApplicationFrameHost's; never Explorer's or the shell's -- checks
// it can be ended, and names it by its ID and start time, "<pid>/<start>"
// (no handle is held: it kept an exited app's process object alive until the
// next menu). The menu keeps that and hands it to
// end_task, which opens the process again and ends it only if it is still the
// one that started then -- an ID Windows gave out again is another program's.
// "": no item (the setting is off, or that process cannot be ended). The end
// is forced, as Task Manager's (unsaved work is lost).
std::string end_task_target(const std::string& key);
void        end_task(const std::string& target);

// Drag reorder (reorderTaskButtons): the window `from` put at the place of
// `to` (after it when dragged rightwards/down, before it otherwise). Task
// keys; the order is one for every bar, each showing its own windows of it.
void move(const std::string& from, const std::string& to);

// Stacks (stackTaskButtons, tasks.cpp). The column of stack `id`: its windows
// after the first (one model per stack, for the life of the shell).
dil::Model<ui::TaskRow>* stack_rows(int id);
// `from` dragged onto the middle of `onto`'s button: stacked with it (`onto`
// first). A stack's button brings its whole stack; a window dragged out of a
// column comes alone.
void stack_onto(const std::string& from, const std::string& onto);
// Within a stack: the window put at place `to` (0: the stack's first, its
// button on the bar).
void stack_move(const std::string& key, int to);
// A window dragged out of its stack's column and let go: on the stack's own
// button it becomes the first; over the bar on `screen`, out of the stack
// beside the button under the pointer; elsewhere, out, right after the stack.
void stack_drop(const std::string& key, const std::string& screen);
// "Break the stack": its windows spread on the bar where it was, in its order.
void break_stack(const std::string& key);
// A stack button's menu (stackStyle 1): its first or last window out of the
// stack (beside it, on its side); every window brought forward, the first in
// front; every window minimized; every window asked to close (once the user
// said yes: taskbutton.dil asks).
void stack_pop(const std::string& key, bool first);
void stack_open_all(const std::string& key);
void stack_hide_all(const std::string& key);
void stack_close_all(const std::string& key);
// Whether the pointer is on one of the shell's own popup windows (a stack's
// column is one): what keeps the column open. DIL's hover reached the
// column's entries late or not at all, and it closed under the pointer
// (traced).
bool pointer_on_own_popup();

// Whether `screen` (Screen.name) is the primary monitor.
bool is_primary(const std::string& screen);

// What an app told the taskbar about a window (winzee.dll's task band,
// IpcTaskInfo): its progress and overlay icon. From the link's WM_COPYDATA,
// where the record's icon is valid: drawn there, the rest posted on.
void on_info(const IpcTaskInfo& rec);
// A new Explorer (DllHello): what the old one said is forgotten; the new
// one's snapshot follows.
void reset_info();

// Where a bar shows a window's button (dp within the bar window, its px per
// dp), for winzee.dll's HSHELL_GETMINRECT answers; the table is sent again
// after a Welcome.
void placed(const std::string& key, const std::string& screen, double x, double y, double w, double h, double ratio);
void send_places_again();
// Where a bar shows a window's button now, in screen pixels (as last told).
bool button_rect(const std::string& key, const std::string& screen, RECT& out);
HWND window_of(const std::string& key);
// A Win key shortcut from winzee.dll (IpcWinKey): '1'..'9', '0' the primary
// bar's nth item (pins first); 'T' the next button; VK_LWIN (Win let go
// after Win+T) to the window it is on. `mods` (kIpcMod*), as Windows' own
// taskbar: Shift+digit a new instance, Ctrl+digit the app's next window,
// Alt+digit its menu (the jump list); Shift+T the previous button.
// VK_LWIN with kIpcWinKeyCancel: the Win+T walk ended without Win's release
// (the session locked first): its outline goes, no window is switched to.
void win_key(int vk, int mods);

// Rows made again (their icon sources too): after "Rebuild icon cache".
void refresh_icons();

// A tracked window's app: "aumid:<AppUserModelID>" when it has one, else its
// exe's path in lower case; "" for a window not tracked.
std::string app_id(HWND hwnd);

} // namespace tasks
} // namespace wz
