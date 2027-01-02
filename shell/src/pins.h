// Pinned apps on the bar: winzoo's pins, in winzee.db
// (store::pins), one model of PinRow per bar. Frame thread.
//
// As winzoo: the pins come before the task buttons, as icons; a click
// launches (a running app keeps its own task button). A pinned group of apps
// -- winzoo's "pinned folder", its PinnedFolder.h token
// "\x01F<name>[\x02<cover>]\x01<child>..." -- shows its cover app's icon and
// opens a menu of its apps. ("Folder" is kept for pins of Explorer folders.) With pinnedAppsPerMonitor each monitor has its
// own list ("DISPLAY1"), else all share one ("").
#pragma once

#include "api_pins.dil.h"
#include "globals.dil.h"

#include "src/store.h"

#include "dil/runtime/dil_model.h"

#include <windows.h>

#include <string>
#include <vector>

namespace wz {
namespace pins {

void start();

dil::Model<ui::PinRow>* rows_for(const std::string& screen);
// The apps the menu lists changed (a scan): the pins named after them
// (apps::app_name) are named again.
void names_changed();
// The monitors changed (tasks.cpp, the tracker's on_displays): each bar's
// list read again. A bar is kept by its output's name (\\.\DISPLAYn), and
// Windows can give that name to the other monitor across a sleep: each bar
// must then show the list of the monitor that has its name now.
void displays_changed();

// The name a monitor's own pinned list (`list`) is kept under, for the bar
// or the apps menu on `screen` (Screen.name): the monitor's own id
// (engine::monitor_id), not its DISPLAYn name, which Windows can give to the
// other monitor. A list still under the DISPLAYn name is moved to it.
std::string monitor_list(store::PinList list, const std::string& screen);

// Starts a program, a shortcut or a document, off the frame thread.
// `screen` (Screen.name): the bar or menu it was started from; with
// openAppsOnSameMonitor on, the app is asked to open there.
// `open_in`: the folder it starts in, "" for its own (its program's folder,
// or a shortcut's Start in). `place`: its window layout (store::pin_place),
// "" as the app places it. `params`: what it is started with (after a
// shortcut's own), its %VAR%s expanded.
void launch(const std::string& path, const std::string& screen = {}, const std::string& open_in = {},
            const std::string& place = {}, const std::string& params = {});
// A pinned app (a bar pin, an app of a pinned group): launched with its
// options (store::pin_open_in, pin_place, pin_params; its Options window).
void launch_pin(const std::string& path, const std::string& screen = {});
// A folder (a path or a parsing name, "::{...}") opened as a pinned folder
// is: a new window of the shell's Explorer through winzee.dll, on the bar's
// monitor (openAppsOnSameMonitor), brought to the front. Not counted as a
// launch (the apps menu's most used).
void launch_folder(const std::string& path, const std::string& screen);

// The window's program pinned at the end of that bar's list (nothing when it
// is there already).
void pin_window(const std::string& screen, const std::string& task_key);
// The calls a menu (or a drag) makes for a pin name it by its place in the
// saved list and by its token there as the menu saw it (PinRow.token; a
// group's app also by its path): found again where it is now if the list
// changed meanwhile, and nothing done if it is gone. "" for a token: the
// place alone.
void unpin(const std::string& screen, int index, const std::string& token);
// A window's pins on that bar (is_pinned's), groups' apps too: its menu's Unpin.
void unpin_window(const std::string& screen, const std::string& task_key);
// A path (an apps-menu entry: a shortcut, a program, shell:AppsFolder\...)
// pinned at the end of that bar's list, or every pin of its app taken off;
// and whether its app is pinned there (by path, AppUserModelID or program).
void pin_path(const std::string& screen, const std::string& path);
void unpin_path(const std::string& screen, const std::string& path);
// The same at index `at` of that bar's saved list (-1 or past its end: at
// the end): a file dropped on the bar's pins. False when its app is pinned
// there already (nothing added).
bool pin_path_at(const std::string& screen, const std::string& path, int at);
// "Pin a program...": Windows' Open dialog, and the file chosen pinned at the
// end of that bar's list.
void ask_pin_program(const std::string& screen);
bool path_pinned(const std::string& screen, const std::string& path);
// The Recycle Bin as a pin ("shell:RecycleBinFolder", pinned by the bar's
// menu): a click opens it as any shell place; its icon follows whether it
// holds anything; files dropped on it go into it (open_with); its menu
// empties it, with Windows' own question. Whether a pinned path is the bin,
// whether that bar has it pinned, and whether it holds anything now (as last
// asked of the shell: its menu's "Empty" is offered by it).
bool is_recycle_bin(const std::string& path);
bool recycle_bin_pinned(const std::string& screen);
void pin_recycle_bin(const std::string& screen);
bool recycle_bin_full();
void empty_recycle_bin();
// Drag reorder: the pin at `from` put at `to` (indexes of that bar's list).
// Each also by its token (what it was there): found again if the list
// changed meanwhile, nothing done when it is gone.
void move(const std::string& screen, int from, const std::string& from_token, int to, const std::string& to_token);

// Whether the window's program is pinned on that bar (for "Pin" / "Unpin").
bool is_pinned(const std::string& screen, const std::string& task_key);
// ...and the pin it is there ("" none): the first of that bar's pins, a
// group's apps too, that the window runs as. A new instance asked from the
// window's button starts as that pin does (tasks.cpp launch_new).
std::string pinned_as(const std::string& screen, const std::string& task_key);
// Whether another instance of that window starts as `pin` (pinned_as's)
// does. Not when the pin is a shortcut with arguments of its own and the
// window is its program's only, not known to be the shortcut's (no
// AppUserModelID the two share): a shortcut to "powershell.exe -File
// deploy.ps1" runs as any PowerShell window, and a new instance asked from
// one of those ran the script. The app is then started as it was before
// (launch_target).
bool starts_as_pin(const std::string& pin, const std::string& task_key);

// What pinning a window saves -- the bar's "Pin to taskbar" and the apps
// menu's "Pin to apps menu" alike ("" none: a window not tracked, or one
// that may not be pinned). In order: nothing when the window says so
// (PKEY_AppUserModel_PreventPinning); the relaunch command its app set for
// the taskbar (RelaunchCommand, with its name and icon), saved as a shortcut
// of Winzee's own; its app's Start Menu shortcut, by AppUserModelID then by
// program (a helper's window: the program of the app that started it,
// TrackedWindow::app_exe); shell:AppsFolder\<aumid> for a packaged app; its
// program. And whether a pinned path (a shortcut, an exe,
// shell:AppsFolder\...) is the program of `hwnd`.
std::string pin_target(const std::string& task_key);
// What starts another instance of the window's app: pin_target's answer, a
// window that may not be pinned included ("" a window not tracked). Its
// relaunch shortcut may be made by it (only on a launch, then).
std::string launch_target(const std::string& task_key);
// Whether the window may be pinned at all (not PreventPinning): the window
// menu leaves its "Pin" items out otherwise.
bool can_pin_window(const std::string& task_key);
bool        runs_as(const std::string& path, HWND hwnd);

// Pinned groups (winzoo's pinned folders). A new one and a rename ask for a
// name (Pins.nameAsked: the name window); name_answered() is its OK. Each
// ask has a ticket, and an answer with another ticket than the ask's open
// now is dropped (api_pins.dil).
void ask_new_group(const std::string& screen);
void ask_rename_group(const std::string& screen, int index, const std::string& token);
void name_answered(int ticket, const std::string& text);
// A group's Options window (ui/groupoptions.dil; Pins.groupOptionsAsked):
// whether its popup shows its apps' icons only, in a grid, and the grid's
// columns. group_options_answered() is its OK (ok) or Cancel.
void ask_group_options(const std::string& screen, int index, const std::string& token);
void group_options_answered(int ticket, bool ok, bool icons_only, int columns);
// The bar's groups, by name, in order; move_into_group() takes an app pin
// (its index in the bar's list) into the group_ordinal-th of them -- the one
// named `group_name`, as the menu listed it.
std::vector<std::string> group_names(const std::string& screen);
void move_into_group(const std::string& screen, int app_index, const std::string& app_token, int group_ordinal,
                     const std::string& group_name);
// A group's apps back on the bar as pins of their own, where it was.
void ungroup(const std::string& screen, int index, const std::string& token);
// An app pin dragged onto a group pin (both indexes in the bar's list).
void drop_into_group(const std::string& screen, int app_index, const std::string& app_token, int group_index,
                     const std::string& group_token);
// Files dropped from Explorer onto a group's pin (one path a line): added to
// it as its apps, any already pinned on that bar left out. And an app of a
// group dragged in its popup from place `from` to `to` (the group's order).
// The group by its place and its token, the app dragged by its place and
// its path, as the menus' picks name theirs.
void add_files_to_group(const std::string& screen, int group_index, const std::string& group_token,
                        const std::string& files);
void move_in_group(const std::string& screen, int group_index, const std::string& group_token, int from,
                   const std::string& from_path, int to);
// Files dropped onto an app pin (one path a line), opened with it as Windows'
// taskbar does: a program (or a shortcut's target, with the shortcut's own
// arguments, folder and "run as administrator") started with the files as
// its arguments, a packaged app activated for them. A program dropped onto
// its own pin is left out. False when the pin takes no files (a folder, a
// shell place): the bar pins them instead.
bool open_with(const std::string& path, const std::string& files, const std::string& screen);
// One app out of a group, pinned right after it; and a group's cover (the
// icon its pin shows) set to one of its apps.
void take_out_of_group(const std::string& screen, int group_index, const std::string& group_token, int child,
                       const std::string& child_path);
void set_group_cover(const std::string& screen, int group_index, const std::string& group_token, int child,
                     const std::string& child_path);
// A group's icon of its own, from Windows' Change Icon dialog (imageres.dll
// first, or any .ico/.exe/.dll), saved as its cover "<file>|<index>"; and its
// cover taken off (the GridView glyph again).
void ask_group_icon(const std::string& screen, int index, const std::string& token);
void reset_group_icon(const std::string& screen, int index, const std::string& token);
// One app of a group unpinned (taken off the bar altogether).
void remove_from_group(const std::string& screen, int group_index, const std::string& group_token, int child,
                       const std::string& child_path);

// A pinned app's Options window (ui/pinoptions.dil; Pins.optionsAsked):
// opened for the path it is pinned as (a bar pin, an app of a group). Its
// options: "Name", its display name (one left as the default, or emptied, is
// saved as none); "Parameters", what it is started with; "Open in", the folder it starts in ("" for its own); "Window",
// its window's layout (`place`, the drop-down's index: as it opens,
// maximized, left/right/top/bottom half). options_answered() is its OK (ok)
// or Cancel; browse_open_in() is Windows' folder picker, its pick handed back
// as Pins.openInBrowsed. All by the ask's ticket, as the name window's.
void ask_options(const std::string& path);
void options_answered(int ticket, bool ok, const std::string& name, const std::string& params,
                      const std::string& open_in, int place);
void browse_open_in(int ticket, const std::string& start);

// Rows made again (their icon sources too): after "Rebuild icon cache".
void refresh_icons();

// After an apps scan: each bar pin (and group app) whose shortcut is gone
// and that `renamed` names a successor for ("" none) takes it, saved so.
void heal(std::string (*renamed)(const std::string&));

// Win+digit's numbering (tasks.cpp win_key): every pin of that bar's list,
// in order, a pin that steps aside for its running app included -- its
// number stays its own whether it shows or not, as Windows' taskbar keeps a
// running pinned app at its pin's place. And whether `hwnd`'s button is
// such a stepped-aside pin's (counted at the pin's number, not again among
// the task buttons).
std::vector<ui::PinRow> numbered_rows(const std::string& screen);
bool                    steps_aside_for(const std::string& screen, HWND hwnd);

// The tracked windows changed (tasks.cpp): the pins that step aside while
// their app runs (pinnedAppsAsButtonsWhenOpen off) follow -- worked out again
// only when the set of running apps changed, not on every title or progress
// step.
void windows_changed();

// Whether the (tracked) window `hwnd` is the pinned app at `path`: a
// shortcut by its target or its AppUserModelID, a packaged app
// ("shell:AppsFolder\<aumid>") by its AppUserModelID, a program by its path.
// Read once per path.
bool runs_as(const std::string& path, HWND hwnd);

// `hwnd` restored if minimized and put in front, past Windows' foreground
// lock (pins.cpp: a launch's new window, a stack's "Open all").
void bring_to_front(HWND hwnd);

} // namespace pins
} // namespace wz
