// The apps menu (winzoo's AppMenuWindow, list layout):
// the Start Menu's apps as a tree whose folders open in place, the apps
// pinned to its top (per monitor, winzoo's appMenuPinned*), and a search over
// every app. One menu for the whole shell, opened over the bar it was asked
// from (ui/appsmenu.dil, a frameless tool Window in shell.dil). Frame thread.
//
// The list comes from winzee.db's `app` table at once, then from a scan on a
// worker (engine/app_scanner), run again when the Start Menu's folders or the
// user's packages change (apps.cpp watch_app_sources).
#pragma once

#include "api_apps.dil.h"
#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include <string>
#include <vector>

namespace wz {
namespace apps {

void start();

dil::Model<ui::AppRow>* rows();

// The bar on `screen` (Screen.name) asked: opens there, or closes when open.
void toggle(const std::string& screen);
// The same from the keyboard (winzee.dll's Win key): on the monitor holding
// that desktop point.
void toggle_at(int x, int y);
void close();

void set_query(const std::string& text);
// A row picked: a folder opens or closes, an app starts (and the menu goes).
void activate(const std::string& key);
// The first row's key (Enter in the search box).
std::string first_key();

// Pinned to the menu's top on the monitor it is open on, or taken off.
void pin(const std::string& key);
void unpin(const std::string& key);
bool is_pinned(const std::string& key);
// A task button's window's app (task key) pinned to the menu of the bar's
// monitor (`screen`, Screen.name), and whether it is already.
void pin_window(const std::string& screen, const std::string& task_key);
bool window_pinned(const std::string& screen, const std::string& task_key);
// ...and taken off it (a window's menu's Unpin).
void unpin_window(const std::string& screen, const std::string& task_key);
// The Start Menu shortcut of an app (its name and icon, as the menu lists
// it): by AppUserModelID ("" none) first, then by the program a shortcut
// points at -- one that starts it plainly, with no arguments. "" when it has
// none (pins::pin_target asks).
std::string start_menu_entry(const std::string& aumid, const std::wstring& exe);
// An app's name as the menu lists it, by its path (a shortcut, or a packaged
// app's "shell:AppsFolder\<aumid>"); "" when the scan has no such app. A
// pin's name (pins.cpp): a packaged app's path says only its ID.
std::string app_name(const std::string& path);
// The Start Menu shortcut whose program is `exe` (its plain start before one
// with arguments), "" none: what the jump lists' fallback search asks for.
std::string shortcut_of_program(const std::wstring& exe);
// A row's app (an "a:" or "p:" key) pinned to the taskbar of the monitor the
// menu is open on, or taken off it; whether it is, and whether it can be.
bool can_pin_to_bar(const std::string& key);
bool bar_pinned(const std::string& key);
void pin_to_bar(const std::string& key);
void unpin_from_bar(const std::string& key);
// The rest of a row's own menu, each with whether the row has it. The menu
// closes as any of them runs.
// - Run as administrator: a shortcut or a program on a disk, started
//   elevated (Windows asks).
// - Open file location: its folder, with it selected (a Start Menu shortcut:
//   the Start Menu folder it is in).
// - Uninstall: a packaged app's own uninstall (Windows asks); for any other
//   app, Windows' list of installed apps.
// - More options: the shell's own menu for it, at the pointer (the entries
//   Shift adds when Shift is held).
bool can_run_as_admin(const std::string& key);
void run_as_admin(const std::string& key);
bool has_file_location(const std::string& key);
void open_file_location(const std::string& key);
bool can_uninstall(const std::string& key);
void uninstall(const std::string& key);
bool has_more_options(const std::string& key);
void more_options(const std::string& key);

// The sidebar: 0 Explorer, 1 Windows Settings, and the power menu's
// 10 lock, 11 sign out, 12 sleep, 13 restart, 14 shut down; the bar's menu:
// 20 Windows' Run dialog, 21 Task Manager; and, while updates wait,
// 15 update and shut down, 16 update and restart.
void action(int what);
// Windows Update has updates waiting for a restart (its own marks: the
// Orchestrator's ShutdownFlyoutOptions, Auto Update\RebootRequired). Read
// as a power menu opens.
bool updates_pending();

// Rows made again (their icon sources too): after "Rebuild icon cache".
void refresh_icons();

// The ID list of a task of Windows' "All Tasks" folder, by its parsing name
// (the system search's "g:" rows), as read this run: false when not known.
// Any thread.
bool shell_item_idlist(const std::wstring& parsing, std::vector<unsigned char>& out);

} // namespace apps
} // namespace wz
