// winzee's own notification area: the icons winzee.dll
// sees reaching Explorer (IpcTrayIcon), drawn on the primary monitor's bar as
// Windows draws its tray, and clicks sent back to their apps as Explorer
// would send them (NOTIFYICON_VERSION_4 or the older form). Frame thread,
// except on_record()'s pixels, made in the link's WM_COPYDATA handler.
#pragma once

#include "api_tray.dil.h"
#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include "winzee/ipc.h"

#include <string>

namespace wz {
namespace tray {

void start();

// From the link window, inside its WM_COPYDATA (the record's HICON is only
// valid there): draws the icon, then hands the rest to the frame thread.
void on_record(const IpcTrayIcon& rec);

// Every icon forgotten: a new Explorer (DllHello) sends its own snapshot.
void reset();

// Whether an icon's owner is the window `hwnd` (a destroyed one: tasks.cpp
// tells winzee.dll, which drops the icon).
bool owns_icon(uint32_t hwnd);

// The icons for the bar on that monitor: every visible one on the bar that
// has the tray (trayIconsOn: the primary monitor's as Windows 11, the one
// trayIconsMonitor names, or every bar), none on the others. Each bar its own
// rows, filled or emptied as that changes.
dil::Model<ui::TrayRow>* rows_for(const std::string& screen);
// The monitors changed (another is the primary now): which bar has the tray
// is worked out again.
void screens_changed();
// The bar's overflow icons (behind its chevron); empty with
// showOverflowTrayIcons on, and for a bar without the tray.
dil::Model<ui::TrayRow>* overflow_for(const std::string& screen);
// Every icon now in the tray, for the settings window: on the bar, then in
// the overflow, each marked.
dil::Model<ui::TrayPickRow>* pick_rows();

// Dragged on the bar to slot `to`; into the overflow; out of it, to slot `to`
// (-1: where the saved order puts it). Order and overflow are saved.
void move(const std::string& key, int to);
void hide(const std::string& key);
void show(const std::string& key, int to);
// From the settings window: 0 on the bar, 1 in the overflow, 2 shown nowhere.
void set_place(const std::string& key, int place);

// A click on an icon: button 1 left, 2 right, 3 middle; `doubled` a
// double click.
void click(const std::string& key, int button, bool doubled);
// The pointer came onto an icon (`on`) or left it: its app is told as
// Explorer tells it -- WM_MOUSEMOVE on arrival; for a NOTIFYICON_VERSION_4
// icon with no standard tooltip, NIN_POPUPOPEN after the hover time and
// NIN_POPUPCLOSE when the pointer leaves (the app's own pop-up).
void hover(const std::string& key, bool on);
// The pointer moved over the icon it is on (hover(key, true) came first):
// WM_MOUSEMOVE again, as Explorer sends it.
void hover_move(const std::string& key);
// The wheel turned over an icon, `notches` up (negative: down). Over Windows'
// own volume icon: the default playback device's volume, a step a notch
// (IAudioEndpointVolume, as the volume keys step it). Any other: nothing.
void wheel(const std::string& key, int notches);

// The keyboard in the notification area (Win+B, taken from Explorer by
// winzee.dll): the bar with the tray takes the keyboard, its row moving along
// the icons (bar.dil), until Escape, a Tab out or another window in front.
void keyboard_enter();
// Enter or Space on an icon: its app told as Explorer tells it of a key --
// NIN_KEYSELECT at the icon's place (NOTIFYICON_VERSION 3 and 4); an older
// icon, or one of winzee's own, as a left click.
void key_select(const std::string& key);
// The menu key or Shift+F10: WM_CONTEXTMENU at the icon's place (3 and 4),
// else a right click; the network icon's own menu on the bar.
void key_menu(const std::string& key);
// The keyboard leaves the tray; `back`: to the window in front before Win+B.
void keyboard_done(bool back);
// Where the bar on `screen` shows its overflow chevron (dp within the bar
// window, as placed()); w or h 0: not shown. A key on an icon behind it is
// told to its app at the chevron's place.
void chevron_placed(const std::string& screen, double x, double y, double w, double h, double ratio);

// Where the bar shows an icon, in dp within the bar window (bar.dil reports
// it as it moves); placed_gone() when its button goes. winzee.dll is sent
// the places in screen pixels, to answer Shell_NotifyIconGetRect.
// `ratio`: the bar's px per dp (Screen.devicePixelRatio).
void placed(const std::string& key, const std::string& screen, double x, double y, double w, double h, double ratio);
void placed_gone(const std::string& key);
// Every place sent again (a new winzee.dll, or a Welcome after a Hello: the
// DLL forgets them when a shell says Hello).
void send_places_again();

} // namespace tray
} // namespace wz
