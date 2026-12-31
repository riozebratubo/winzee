#include "src/settings_ui.h"
#include "src/bar_window.h"   // when_own_window_shown

#include "src/end_task_setting.h"
#include "src/engine/fuzzy.h"            // fold (the search)
#include "src/engine/window_tracker.h"   // the window's button
#include "src/model_sync.h"
#include "src/settings.h"
#include "src/store.h"      // narrow, widen
#include "src/tr.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>   // SetWindowSubclass

#pragma comment(lib, "comctl32.lib")

#if defined(__has_include)
#if __has_include("dil_windows_app.h")
#include "dil_windows_app.h"
#endif
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace wz {
namespace settings_ui {

namespace {

// One row of the window. `choices`: a number shown as a drop-down, '|' between
// the names (the stored number is the index). `live` false: winzoo has it and
// winzee keeps it, but nothing uses it yet -- shown dimmed, saying so.
// `parent`: a switch this one depends on, shown indented under it.
// `tenths`: an int kept in tenths, shown with one decimal.
// `themeAtMin`: the number's lowest value means "the theme's own", shown as "Default".
// `firstChoice`: the stored number of the drop-down's first entry (the setting's
// lowest value, when it is not 0), and `choiceStep` from one entry to the next.
struct Ui
{
    const char* key;
    const char* category;
    const char* label;
    const char* hint;
    const char* choices     = nullptr;
    bool        live        = true;
    const char* parent      = nullptr;
    bool        tenths      = false;
    bool        themeAtMin  = false;
    int         firstChoice = 0;
    int         choiceStep  = 1;
};

const Ui kUi[] = {
    // ---- Taskbar
    { "uiScale", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Size"), WZ_TR_NOOP("How large Winzee draws everything -- the bars, their icons and text, the menus, the settings -- as a share of its usual size."), WZ_TR_NOOP("50 %|55 %|60 %|65 %|70 %|75 %|80 %|85 %|90 %|95 %|100 %|105 %|110 %|115 %|120 %|125 %|130 %|135 %|140 %|145 %|150 %|155 %|160 %|165 %|170 %|175 %|180 %|185 %|190 %|195 %|200 %|205 %|210 %|215 %|220 %|225 %|230 %|235 %|240 %|245 %|250 %"), true, nullptr, false, false, 50, 5 },
    { "thickness", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Thickness"), WZ_TR_NOOP("How tall the bar is. It grows with Size.") },
    { "position", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Position"), WZ_TR_NOOP("Which edge of the screen the bar sits on, or Floating: a bar that reserves no room, moved by dragging an empty spot (on the primary monitor only)."), WZ_TR_NOOP("Top|Bottom|Left|Right|Floating") },
    { "taskbarMonitorMode", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Bars on"), WZ_TR_NOOP("A bar on every monitor, or on the primary one only (which then shows every window)."), WZ_TR_NOOP("All monitors|The primary monitor") },
    { "showCurrentMonitorAppsOnly", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Each bar shows its own monitor's windows"), WZ_TR_NOOP("Off: every bar shows every window.") },
    { "showAllDesktops", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Windows from every virtual desktop"), WZ_TR_NOOP("Buttons for the windows of the other virtual desktops too; a click on one switches to its desktop. Off, as Windows: only the desktop in front's.") },
    { "showAppMenuOnAllMonitors", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Apps menu button on every bar"), WZ_TR_NOOP("Off: only the primary monitor's bar has it (the Win key still opens the menu anywhere).") },
    { "openAppsOnSameMonitor", WZ_TR_NOOP("Taskbar"),WZ_TR_NOOP("Open apps on the bar's monitor"), WZ_TR_NOOP("An app started from a bar or the apps menu opens on that monitor (apps that remember their own place keep it).") },
    { "keepWindowPlaces", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Windows back on their monitors after a sleep"), WZ_TR_NOOP("When the monitors come back after the displays were off, each window is put back where it was as they went off.") },
    { "showTitlesOnVertical", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Titles on a vertical bar"), WZ_TR_NOOP("Left or right: the windows' titles beside their icons (the bar as wide as below); off, icons only."), nullptr, true },
    { "leftRightHeight", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Width when on the left or right"), WZ_TR_NOOP("With titles shown on a vertical bar."), nullptr, true, "showTitlesOnVertical" },
    { "floatWidth", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Floating bar width"), WZ_TR_NOOP("Drag the bar by an empty spot to move it."), nullptr, true },
    { "autoHide", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Hide the bar automatically"), WZ_TR_NOOP("The bar stays out of sight, a thin line of it left at the screen's edge, and windows take the whole screen. It comes back when the mouse reaches that edge, with the apps menu, with the bar's keyboard shortcuts and while a window asks for attention. Not for a floating bar.") },
    { "autoHideDelay", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Hides after"), WZ_TR_NOOP("How long after the mouse left the bar (and its menus) it goes, in milliseconds."), nullptr, true, "autoHide" },
    { "autoHideSlideMs", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Slide time"), WZ_TR_NOOP("How long the bar takes to slide in or out, in milliseconds. 0: at once."), nullptr, true, "autoHide" },

    // ---- Buttons
    { "maxButtonWidth", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Widest button"), WZ_TR_NOOP("Task buttons share the bar's room, each at most this wide.") },
    { "minButtonWidth", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Narrowest button"), WZ_TR_NOOP("Below about an icon and a few letters, only the icon shows.") },
    { "appButtonIconSize", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Icon size"), WZ_TR_NOOP("The task buttons' icons, kept within the bar: a larger size than fits shows at the largest that does. Pinned apps have their own.") },
    { "taskButtonSpacing", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Gap between buttons"), WZ_TR_NOOP("In pixels.") },
    { "adaptiveButtonSizes", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Adaptive sizes when adding or closing windows"), WZ_TR_NOOP("While the mouse is on the task buttons, closing a window leaves the others their width, so the next button slides in under the mouse; they spread out once the mouse leaves the bar. A window opened still makes them narrower if it must. Off: they resize at once.") },
    { "animateTaskButtons", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Animate task buttons"), WZ_TR_NOOP("The buttons slide to their new places and sizes as windows open and close. Off: they jump there.") },
    { "taskButtonAnimationMs", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Animation time"), WZ_TR_NOOP("How long the buttons take to slide, in milliseconds."), nullptr, true, "animateTaskButtons" },
    { "animateButtonOpenClose", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Animate opening and closing windows"), WZ_TR_NOOP("A window's button grows in as it opens and shrinks away as it closes. Off: it appears and disappears at once.") },
    { "buttonOpenCloseMs", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Open and close time"), WZ_TR_NOOP("How long a button takes to grow in or shrink away, in milliseconds; the buttons after it move over the same time."), nullptr, true, "animateButtonOpenClose" },
    { "keepFrontButtonShown", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Keep the window in front on the bar"), WZ_TR_NOOP("When there are more buttons than fit, the window in front shows in the last place on the row instead of behind \"+N\"; the button that was there goes behind \"+N\" meanwhile. Your order is kept.") },
    { "showThumbnails", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Window previews on hover"), WZ_TR_NOOP("A live picture of the window over its button while the mouse rests on it. A click on it switches to the window; its x closes it.") },
    { "thumbnailWidth", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Preview width"), WZ_TR_NOOP("At most this wide, in pixels at 100 % scaling."), nullptr, true, "showThumbnails" },
    { "peekOnPreview", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Peek from the preview"), WZ_TR_NOOP("While the mouse is on a preview, that window shows alone on the desktop, the others as outlines (Windows' Aero Peek). Needs \"Enable Peek\" on in Windows' Performance Options."), nullptr, true, "showThumbnails" },
    { "thumbnailShowDelay", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Preview shows after"), WZ_TR_NOOP("How long the mouse rests on a button before its preview shows, in milliseconds. From one button to the next while a preview is up, the next shows at once."), nullptr, true, "showThumbnails" },
    { "thumbnailHideDelay", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Preview stays for"), WZ_TR_NOOP("How long a preview stays up after the mouse left its button, in milliseconds: time to reach the preview or the next button. Too short, and the mouse can't get onto the preview."), nullptr, true, "showThumbnails" },
    { "menuGap", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Menu gap from the bar"), WZ_TR_NOOP("How far from the bar the menus of buttons, pins and the language open, in pixels. The bar's own right-click menu opens at the mouse, kept this far from the bar too.") },
    { "jumpListItems", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Jump list items"), WZ_TR_NOOP("At most this many recent, frequent and the app's own items in a button's or pin's right-click menu; the app's tasks come besides. Windows' own items pinned there are kept as well.") },
    // Was a switch ("Middle click closes the window"): its 0 and 1 are the
    // first two choices still (globals.dil MiddleClick).
    { "middleClickClose", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Middle click"), WZ_TR_NOOP("On a window's button. A new instance: on a pinned app too, as Windows does; otherwise a middle click on a pin does nothing."), WZ_TR_NOOP("Does nothing|Closes the window|Starts a new instance") },
    { "clickMinimizesFront", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("A click minimizes the window in front"), WZ_TR_NOOP("A click on the button of the window that is in front minimizes it, as Windows does. Off: the window stays as it is. The same for Win+1 to Win+9.") },
    { "dragOpensWindow", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Dragging onto a button opens its window"), WZ_TR_NOOP("Hold a file or text you are dragging over a window's button and the window comes to the front, so you can drop it inside, as Windows does.") },
    { "dragOpenDelay", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Opens after holding"), WZ_TR_NOOP("How long the drag is held over the button before its window comes to the front, in milliseconds."), nullptr, true, "dragOpensWindow" },
    { "reorderTaskButtons", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Reorder task buttons by dragging"), WZ_TR_NOOP("The buttons stay in the order you give them, whatever order Windows lists the windows in; a new window's button goes at the end. Off: Windows' order.") },
    { "stackTaskButtons", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Stack buttons"), WZ_TR_NOOP("Drag a button onto the middle of another and hold it there a moment to stack them: the stack's windows come out in a column while the mouse is on it. A right click breaks it."), nullptr, true, "reorderTaskButtons" },
    { "stackStyle", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("A stack shows"), WZ_TR_NOOP("On the bar, its first window's button (a click is that window's; the others in the column), or a stack button named after the window last in front (a click opens the column, with every window in it)."), WZ_TR_NOOP("Its first window|A stack button"), true, "stackTaskButtons" },
    { "stackOpenDelay", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Stack opens after"), WZ_TR_NOOP("How long the mouse rests on a stack before its column opens, in milliseconds."), nullptr, true, "stackTaskButtons" },
    { "stackCloseDelay", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Stack closes after"), WZ_TR_NOOP("How long a stack's column stays open after the mouse left it and its button, in milliseconds."), nullptr, true, "stackTaskButtons" },
    { "stackDragDelay", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Stacks after holding"), WZ_TR_NOOP("How long a dragged button is held over the middle of another before they stack, in milliseconds."), nullptr, true, "stackTaskButtons" },
    { "combineTaskButtons", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Combine an app's windows"), WZ_TR_NOOP("The windows of one app share one stack, made and kept by Winzee as they open and close, as Windows' \"combine taskbar buttons\". Stacks you made by dragging stay as they are."), nullptr, true, "stackTaskButtons" },
    { "combineWhen", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Combine"), WZ_TR_NOOP("Always, or only while the buttons no longer fit on a bar at their narrowest (where \"+N\" would show); they spread out again once they fit."), WZ_TR_NOOP("Always|When the bar is full"), true, "combineTaskButtons" },
    { "keepAppOrder", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Keep each app's place"), WZ_TR_NOOP("A new window goes beside its app's other buttons; an app opened again goes where you last left its buttons (remembered between runs)."), nullptr, true, "reorderTaskButtons" },
    { "buttonOutlineRadius", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Corner radius"), WZ_TR_NOOP("Of the task buttons, the pinned apps' and the bar's other highlights. Default: the theme's own (4 px); a number overrides it."), nullptr, true, nullptr, false, true },
    { "showMinimizedIndicator", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Mark minimized windows"), "" },
    { "minimizedIndicatorType", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("How"), WZ_TR_NOOP("A small bar under the button, or the button dimmed."), WZ_TR_NOOP("A small bar|The button dimmed"), true, "showMinimizedIndicator" },
    { "minimizedIndicatorW", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Bar width"), "", nullptr, true, "showMinimizedIndicator" },
    { "minimizedIndicatorH", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Bar height"), "", nullptr, true, "showMinimizedIndicator" },
    { "minimizedIndicatorDim", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Dimmed by (%)"), "", nullptr, true, "showMinimizedIndicator" },
    { "showRightClickGap", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Gap for right clicks"), WZ_TR_NOOP("Some empty bar left before the tray, to right-click for the bar's menu however many buttons there are.") },
    { "showSeparators", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Separators"), WZ_TR_NOOP("Thin lines after the pinned apps, before the notification area, between it and the language, and before the clock.") },
    { "separatorColor", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Separator colour"), WZ_TR_NOOP("Left at its default, a light bar shows a softer line in the theme's colours."), nullptr, true, "showSeparators" },
    { "showProgressBars", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Progress on buttons"), WZ_TR_NOOP("What apps report on their taskbar button (a copy, a download): green while it runs, yellow while paused, red on an error.") },
    { "progressBarStyle", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Shown as"), WZ_TR_NOOP("The whole button filled as far as the progress has come, or a thin bar along its bottom."), WZ_TR_NOOP("The whole button|A bar along the bottom"), true, "showProgressBars" },
    { "progressBarHeight", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Bar height"), WZ_TR_NOOP("Of the bar along the bottom."), nullptr, true, "showProgressBars" },
    { "progressBarOpacityInactive", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Fill opacity (%)"), WZ_TR_NOOP("How solid the whole-button fill is on the other windows' buttons; lower lets the title show through more."), nullptr, true, "showProgressBars" },
    { "progressBarOpacityActive", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Fill opacity, window in front (%)"), WZ_TR_NOOP("How solid the whole-button fill is on the button of the window in front."), nullptr, true, "showProgressBars" },

    // ---- Pinned
    { "pinnedAppsPerMonitor", WZ_TR_NOOP("Pinned"), WZ_TR_NOOP("Each monitor has its own pinned apps"), WZ_TR_NOOP("Off: one list on every bar.") },
    { "showPinnedAppsAsButtons", WZ_TR_NOOP("Pinned"), WZ_TR_NOOP("Pinned apps look like buttons"), WZ_TR_NOOP("A button's background behind each pinned icon.") },
    { "pinnedIconSize", WZ_TR_NOOP("Pinned"), WZ_TR_NOOP("Icon size"), WZ_TR_NOOP("The pinned apps' icons, kept within the bar.") },
    { "pinnedSpacing", WZ_TR_NOOP("Pinned"), WZ_TR_NOOP("Gap between pinned apps"), WZ_TR_NOOP("In pixels.") },
    { "pinnedAppsAsButtonsWhenOpen", WZ_TR_NOOP("Pinned"), WZ_TR_NOOP("Keep a pin while its app runs"), WZ_TR_NOOP("Off: a pinned app's pin steps aside while it has a window open (its button stands for it).") },
    // ---- Tray and clock
    { "showTrayIcons", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Show the notification area"), WZ_TR_NOOP("Apps' icons, as Windows' own tray.") },
    { "showNetworkIcon", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Network icon"), WZ_TR_NOOP("Windows' own network icon, as Windows 11 draws it in its taskbar: a click opens the list of networks, a right click its menu."), nullptr, true, "showTrayIcons" },
    { "ownVolumeIcon", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Winzee's volume icon"), WZ_TR_NOOP("Windows' volume icon drawn in the theme's colour, with the level as it is now. Its clicks, its menu and the wheel stay the same. Off: Windows' own picture."), nullptr, true, "showTrayIcons" },
    { "showBatteryIcon", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Battery icon"), WZ_TR_NOOP("On a computer with a battery: its charge, the bolt while plugged in, the leaf with the battery saver on. A click opens Quick Settings, a right click the power settings."), nullptr, true, "showTrayIcons" },
    { "showSecurityIcon", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Windows Security icon"), WZ_TR_NOOP("A shield with Windows Security's state: green when all is well, yellow when something is not watched, red when something needs you. A click opens Windows Security. Left out while Windows' own Security icon is in the tray."), nullptr, true, "showTrayIcons" },
    { "showUpdatesIcon", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Updates waiting icon"), WZ_TR_NOOP("Shows only while Windows Update waits for a restart to finish installing updates. A click opens Windows Update. Left out while Windows' own update icon is in the tray."), nullptr, true, "showTrayIcons" },
    { "trayIconsOn", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Notification area on"), WZ_TR_NOOP("Windows 11 shows it on the primary monitor's bar only."), WZ_TR_NOOP("The primary monitor|The monitor chosen below|Every bar"), true, "showTrayIcons" },
    { "trayIconsMonitor", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Monitor"), WZ_TR_NOOP("One of the monitors connected now. While it is not plugged in, the primary monitor's bar has the notification area."), nullptr, true, "showTrayIcons" },
    { "trayIconFallbackExe", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Program icon for a blank one"), WZ_TR_NOOP("An app's tray icon that comes with no picture shows its program's icon instead."), nullptr, true, "showTrayIcons" },
    { "trayIconSize", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Icon size"), "", nullptr, true, "showTrayIcons" },
    { "trayIconPadding", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Padding around each icon"), "", nullptr, true, "showTrayIcons" },
    { "trayIconMargin", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Gap between icons"), "", nullptr, true, "showTrayIcons" },
    { "showOverflowTrayIcons", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Every icon on the bar"), WZ_TR_NOOP("No overflow: the icons put there show on the bar too, and there is no chevron."), nullptr, true, "showTrayIcons" },
    { "showLangIndicator", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Show the input language"), WZ_TR_NOOP("Clicked: the installed layouts, to switch.") },
    { "showClock", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Show the clock"), WZ_TR_NOOP("Clicked: the calendar and notifications.") },
    { "useOwnCalendar", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Use Winzee's own calendar"), WZ_TR_NOOP("On: the clock and Win+N open Winzee's calendar, by the bar on any edge; Windows' notifications stay a click away in it. Off: Windows' calendar and notifications, opening by Winzee's bar when it is at the top.") },
    { "showDoNotDisturb", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Mark do not disturb"), WZ_TR_NOOP("A small moon in the clock's corner while Windows' do not disturb is on."), nullptr, true, "showClock" },
    { "clockTimeFormat", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Time"), WZ_TR_NOOP("Empty: as Windows writes the time for your region. Or a pattern of your own: $hh hours (24-hour), $HH or $H hours (12-hour, with or without a leading zero), $mm minutes, $ss seconds, $ap AM or PM (as your region writes it). Example: $hh:$mm:$ss"), nullptr, true, "showClock" },
    { "clockDateFormat", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Date"), WZ_TR_NOOP("Empty: as Windows writes the date for your region. Or a pattern of your own: $dddd or $ddd the weekday, $dd or $d the day, $mmmm or $mmm the month's name, $MM or $M its number, $yyyy or $yy the year. Example: $ddd $dd/$MM/$yyyy"), nullptr, true, "showClock" },
    { "clockTimeFontSize", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Time size (pt)"), "", nullptr, true, "showClock" },
    { "clockDateFontSize", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Date size (pt)"), "", nullptr, true, "showClock" },
    { "clockTimeColor", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Time colour"), WZ_TR_NOOP("Left at its default, a light bar shows the time in the theme's text colour."), nullptr, true, "showClock" },
    { "clockDateColor", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Date colour"), WZ_TR_NOOP("Left at its default, a light bar shows the date in the theme's dimmed text colour."), nullptr, true, "showClock" },
    { "clockWidth", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Width"), "", nullptr, true, "showClock" },
    { "clockLineSpacing", WZ_TR_NOOP("Tray and clock"), WZ_TR_NOOP("Line spacing"), WZ_TR_NOOP("Between the time and the date, in pixels; below 0 the lines draw closer."), nullptr, true, "showClock" },

    // ---- Apps menu
    { "appMenuOpenOn", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("The Win key opens it on"), WZ_TR_NOOP("The monitor of the window in front, as Windows' Start, or where the mouse is."), WZ_TR_NOOP("The window in front's monitor|The mouse's monitor") },
    { "appMenuLayout", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Layout"), WZ_TR_NOOP("The list (folders open in place, as a tree), a grid of tiles (a folder's tile opens it), or classic: Windows 7's two columns."), WZ_TR_NOOP("List|Grid|Classic|Classic, rounded") },
    { "appMenuGridCols", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Grid columns"), WZ_TR_NOOP("Tiles across the grid."), nullptr, true },
    { "appMenuGridRows", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Grid rows"), WZ_TR_NOOP("Tiles down the grid before it scrolls."), nullptr, true },
    { "appMenuClassicPanelWidth", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: right column width"), WZ_TR_NOOP("In pixels."), nullptr, true },
    { "appMenuClassicMostUsed", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: most used apps"), WZ_TR_NOOP("How many of the apps you start most show under the pins in the left column. 0: none."), nullptr, true },
    { "appMenuClassicShowDocuments", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Documents"), "", nullptr, true },
    { "appMenuClassicShowPictures", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Pictures"), "", nullptr, true },
    { "appMenuClassicShowMusic", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Music"), "", nullptr, true },
    { "appMenuClassicShowDownloads", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Downloads"), "", nullptr, true },
    { "appMenuClassicShowRecentItems", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Recent items"), "", nullptr, true },
    { "appMenuClassicShowThisPC", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: This PC"), "", nullptr, true },
    { "appMenuClassicShowControlPanel", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Control Panel"), "", nullptr, true },
    { "appMenuClassicShowWinSettings", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Windows Settings"), "", nullptr, true },
    { "appMenuClassicShowRun", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Run..."), "", nullptr, true },
    { "appMenuClassicShowShutDown", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Shut down"), WZ_TR_NOOP("The Shut down button at the bottom of the right column. Off, Shut down is in the menu of the arrow beside it, with the other power choices."), nullptr, true },
    { "appMenuCorners", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Corners"), WZ_TR_NOOP("Windows 11's own, with its border and shadow. Default: the theme's rounding (8 px)."), WZ_TR_NOOP("Default (8 px)|Small (4 px)|Square") },
    { "appMenuFlattenMode", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Folders"), WZ_TR_NOOP("Start Menu folders opening in place, or every app in one list."), WZ_TR_NOOP("Folders|One list"), true, nullptr, false, false, 1 },
    { "appMenuPinnedPerMonitor", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Each monitor has its own menu pins"), "" },
    { "appMenuWidth", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Width"), "" },
    { "appMenuMaxHeight", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Height"), "" },
    { "appMenuEntryHeight", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Row height"), "" },
    { "appMenuFontSize", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Text size"), WZ_TR_NOOP("Every layout: the list, the grid's tiles, classic's columns, the search box."), nullptr, true, nullptr, true },
    { "appMenuPadding", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Padding"), "" },
    { "appMenuMargin", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Gap from the bar"), WZ_TR_NOOP("How far from the bar the menu opens, in pixels.") },
    { "appMenuSearchEnabled", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Search box"), "" },
    { "appMenuSearchFuzzy", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Partial matches"), WZ_TR_NOOP("\"vsc\" finds Visual Studio Code."), nullptr, true, "appMenuSearchEnabled" },
    // The apps' limit before the tools' settings: it was listed after them,
    // under the tools' switch it does not depend on.
    { "appMenuSearchMaxApps", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Apps found, at most"), WZ_TR_NOOP("The best matches of a search, first."), nullptr, true, "appMenuSearchEnabled" },
    { "appMenuSearchSystem", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Search Windows' tools too"), WZ_TR_NOOP("Device Manager, Services, Registry Editor, Control Panel's applets and the like, after the apps."), nullptr, true, "appMenuSearchEnabled" },
    { "appMenuSearchSystemDynamic", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Every Control Panel task"), WZ_TR_NOOP("Windows' own list of them (its \"All Tasks\" folder), in your language: \"firewall\", \"mouse speed\"... Off: a short fixed list of tools."), nullptr, true, "appMenuSearchSystem" },
    { "appMenuSearchMaxTools", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Windows' tools found, at most"), WZ_TR_NOOP("Shown after the apps a search finds."), nullptr, true, "appMenuSearchSystem" },
    { "appMenuSidebarEnabled", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Sidebar"), WZ_TR_NOOP("Explorer, Settings and Power, at the left.") },
    { "appMenuSidebarWidth", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Sidebar width"), "", nullptr, true, "appMenuSidebarEnabled" },
    { "appMenuSidebarShowExplorer", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("File Explorer"), "", nullptr, true, "appMenuSidebarEnabled" },
    { "appMenuSidebarShowSettings", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Windows Settings"), "", nullptr, true, "appMenuSidebarEnabled" },
    { "appMenuSidebarShowPower", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Power"), "", nullptr, true, "appMenuSidebarEnabled" },

    // ---- Appearance
    { "textRender", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Text rendering"), WZ_TR_NOOP("Winzee's own: smooth and slightly soft. DirectWrite: Windows' letters, sharp, in grey. DirectWrite + ClearType: as Explorer draws them."), WZ_TR_NOOP("Winzee's own (smooth)|DirectWrite|DirectWrite + ClearType") },
    { "barFontSize", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Bar text size"), WZ_TR_NOOP("The bar's texts: task titles, the language. The clock has its own."), nullptr, true, nullptr, true },
    { "fontSize", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Text size"), WZ_TR_NOOP("Winzee's windows and menus: this window, the bar's menus, tooltips. The apps menu has its own."), nullptr, true, nullptr, true },
    { "tooltipDelay", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Tooltips show after"), WZ_TR_NOOP("How long the mouse rests on a button, pin, tray icon or apps menu entry before its tooltip shows, in milliseconds.") },
    { "hideTooltips", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Hide tooltips"), WZ_TR_NOOP("No tooltips on the bar's buttons, pins and tray icons, nor in the apps menu. An app that draws its own pop-up for its tray icon still shows it.") },
    { "hideTaskbarTooltips", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Hide tooltips on the taskbar"), WZ_TR_NOOP("Only on the bar itself: its task buttons, pinned apps and tray icons. The apps menu, a stack's column and a pinned group's popup keep theirs.") },
    { "hideTaskButtonTooltips", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Hide tooltips on app buttons"), WZ_TR_NOOP("Only the windows' buttons on the bar (the title of one too narrow to show it). Pinned apps and tray icons keep theirs.") },
    { "hidePinnedTooltips", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Hide tooltips on pinned apps"), WZ_TR_NOOP("Only the pinned apps and groups on the bar (their names). Task buttons and tray icons keep theirs.") },
    { "theme", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Theme"), WZ_TR_NOOP("Winzoo's colour presets. Every colour comes from two: the taskbar's and the accent. Windows: its own light or dark mode and accent colour, followed as they change."), WZ_TR_NOOP("Default|Light|Ocean|Forest|Sunset|Midnight|Rose|Nord|Slate|Mocha|Custom|Windows") },
    { "customThemeTaskbar", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Custom theme: taskbar"), WZ_TR_NOOP("Used by the Custom theme.") },
    { "customThemeAccent", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Custom theme: accent"), WZ_TR_NOOP("Used by the Custom theme.") },
    { "useCustomTaskbarColor", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Own taskbar colour"), WZ_TR_NOOP("Over any theme: the bar's colour only, the rest still the theme's.") },
    { "customTaskbarColor", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Taskbar colour"), "", nullptr, true, "useCustomTaskbarColor" },
    { "barTranslucent", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Translucent bar"), WZ_TR_NOOP("The desktop and the windows behind the bar show through it. The bar's own colour is the theme's, laid over them as solid as below. Switching it makes the bars anew (they blink once).") },
    { "barBackdrop", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Behind the bar"), WZ_TR_NOOP("What shows through: the desktop as it is, a blur of it, or Windows' acrylic (a wider blur with a fine grain)."), WZ_TR_NOOP("Clear|Blurred|Acrylic"), true, "barTranslucent" },
    { "barOpacity", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Bar opacity (%)"), WZ_TR_NOOP("How solid the bar's colour is: 0 none of it, 100 as a bar that is not translucent."), nullptr, true, "barTranslucent" },
    { "barButtonOpacity", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Button opacity (%)"), WZ_TR_NOOP("How solid the task buttons' faces are (and the pinned apps', when they look like buttons). The button of the window in front, a hovered one and one asking for attention stay solid."), nullptr, true, "barTranslucent" },
    { "barSolidWithMenu", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Solid with the apps menu"), WZ_TR_NOOP("While the apps menu is open on its monitor the bar takes its full colour, so the two read as one."), nullptr, true, "barTranslucent" },

    // ---- Shortcuts: each one Winzee takes from Windows; off, Windows' own again.
    { "keyWinOpensAppsMenu", WZ_TR_NOOP("Shortcuts"), WZ_TR_NOOP("Win key: the apps menu"), WZ_TR_NOOP("The Win key pressed alone opens Winzee's apps menu. Off: Windows' own Start.") },
    { "keyCtrlEscOpensAppsMenu", WZ_TR_NOOP("Shortcuts"), WZ_TR_NOOP("Ctrl+Esc: the apps menu"), WZ_TR_NOOP("As the Win key alone. Off: Windows' own Start.") },
    { "keyWinDigits", WZ_TR_NOOP("Shortcuts"), WZ_TR_NOOP("Win+1 to Win+9, Win+0: the bar's items"), WZ_TR_NOOP("The primary bar's pinned apps, then its task buttons, by number: to the app's window, or started. Shift: a new instance; Ctrl: the app's next window; Alt: its menu. Off: Windows handles them as it would without its taskbar.") },
    { "keyWinT", WZ_TR_NOOP("Shortcuts"), WZ_TR_NOOP("Win+T: along the task buttons"), WZ_TR_NOOP("Each press moves to the next button (Shift: back); letting go of Win switches to its window. Off: Windows' own.") },
    { "keyWinB", WZ_TR_NOOP("Shortcuts"), WZ_TR_NOOP("Win+B: the notification area"), WZ_TR_NOOP("The tray's icons take the keyboard: arrows move, Enter or Space clicks, the menu key or Shift+F10 opens an icon's menu, Esc leaves. Off: Windows' own.") },
    { "shiftClickNewInstance", WZ_TR_NOOP("Shortcuts"), WZ_TR_NOOP("Shift+click: a new instance"), WZ_TR_NOOP("As Windows' taskbar: Shift held while clicking a task button starts another instance of its app.") },
};

constexpr size_t kUiCount = sizeof kUi / sizeof kUi[0];

// ---- Windows' own settings, switched from here
//
// Not Winzee's settings: no row in winzee.db, not reset by Reset nor written
// by Backup -- read from Windows each time the list is drawn, written straight
// back to it. Their keys start with "win." (set_bool tells them so). On/off only.
// `where`: the place in Windows' Settings ("" when this Windows has none),
// told in the hint after `hint`.
struct WinUi
{
    const char* key;
    const char* category;
    const char* label;
    const char* hint;
    bool (*get)();
    bool (*set)(bool on);
    std::string (*where)();
};

const WinUi kWinUi[] = {
    // End task (src/end_task_setting.h: where each Windows keeps it).
    { "win.taskbarEndTask", WZ_TR_NOOP("Advanced"), WZ_TR_NOOP("Include 'Force close' in the window menu"),
      WZ_TR_NOOP("A window button's menu offers Force close, which force-ends the app as Task Manager does: unsaved work is lost."),
      &end_task_setting::on, &end_task_setting::set, &end_task_setting::windows_page },
};

const WinUi* win_ui(const std::string& key)
{
    for (const auto& w : kWinUi)
        if (key == w.key)
            return &w;
    return nullptr;
}

ui::SettingRow win_row_of(const WinUi& w)
{
    ui::SettingRow r;
    r.key   = w.key;
    r.label = tr(w.label);
    r.hint  = tr(w.hint);
    const std::string page = w.where();
    if (page.empty())
        r.hint += " " + tr("This version of Windows has no such setting of its own: only Winzee's menu offers it.");
    else
        // The page put into its own sentence, not looked for in the whole
        // hint: a "%1" in the hint's first part would have taken it. tr_args,
        // as the other filled-in texts (it was a find-and-replace of its own).
        r.hint += " " + tr_args("Windows' own setting, switched here too (%1 > End task).", { page });
    r.kind  = ui::SettingKind::OnOff;
    r.on    = w.get();
    r.live  = true;
    return r;
}

std::unique_ptr<dil::VecModel<ui::SettingRow>> g_rows;
// The categories the window treats specially, by the names the table and
// categories() give them (page_of): the tray's list has the icons above it,
// the last three are pages of their own.
constexpr char kCatTray[]   = "Tray and clock";
constexpr char kCatBackup[] = "Backup";
constexpr char kCatReset[]  = "Reset";
constexpr char kCatAbout[]  = "About";

std::string                                    g_category = kUi[0].category;
std::string                                    g_search;
// The settings window is shown: window_shown() to its hiding (place_proc).
// The list follows the settings only then -- it was made again for every
// setting changed with the window closed; shown, it is made
// first (window_shown).
bool                                           g_shown = false;

// The choices, translated as the one text they are extracted as
// ("Top|Bottom|..."; a translation keeps the '|'s): the stored number is the
// index, whatever the words.
std::vector<std::string> split(const char* source)
{
    std::vector<std::string> out;
    if (!source)
        return out;
    const std::string shown = tr(source);
    const char*       p     = shown.c_str();
    while (true)
    {
        const char* bar = strchr(p, '|');
        out.emplace_back(p, bar ? (size_t)(bar - p) : strlen(p));
        if (!bar)
            break;
        p = bar + 1;
    }
    return out;
}

// Text as the search compares it: every letter's case (a translation's "É"
// too: the bytes' tolower folded only A-Z) and its accents
// aside -- "configuracao" finds "configuração", as the apps menu's search
// finds an app (engine::fold). UTF-8 in and out.
std::string lower(const std::string& s)
{
    if (s.empty())
        return s;
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0)
        return s;
    std::wstring w((size_t)n, L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    const std::wstring low = engine::fold(w);
    const int          k   = ::WideCharToMultiByte(CP_UTF8, 0, low.data(), (int)low.size(), nullptr, 0, nullptr, nullptr);
    std::string        out((size_t)(k > 0 ? k : 0), '\0');
    if (k > 0)
        ::WideCharToMultiByte(CP_UTF8, 0, low.data(), (int)low.size(), out.data(), k, nullptr, nullptr);
    return out;
}

// lower() of a label, hint or category, kept by the text: the search folded
// every one of them, as written and as translated, at each key typed.
// The table's texts and their translations: a few hundred.
const std::string& lower_kept(const std::string& s)
{
    static std::unordered_map<std::string, std::string> kept;
    auto it = kept.find(s);
    if (it == kept.end())
        it = kept.emplace(s, lower(s)).first;
    return it->second;
}

// ---- "Notification area on: the monitor chosen below" (trayIconsMonitor)
//
// The setting is a monitor's name as Windows gives it (as \\.\DISPLAY2), and
// its row was a box to type that into -- a name nobody knows by heart. Shown
// as a drop-down of the monitors connected now instead: the primary first,
// then left to right, top to bottom, each by its number and where it is. The
// one saved, when it is not connected, stays in the list (and stays saved)
// marked so.
struct MonitorChoice
{
    std::string name;    // the setting's value
    std::string label;   // the drop-down's entry
};

std::vector<MonitorChoice> monitor_choices()
{
    struct Mon
    {
        std::wstring name;
        RECT         rc{};
        bool         primary = false;
    };
    std::vector<Mon> mons;
    ::EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof mi;
            if (::GetMonitorInfoW(m, &mi))
                reinterpret_cast<std::vector<Mon>*>(lp)->push_back(
                    Mon{ mi.szDevice, mi.rcMonitor, (mi.dwFlags & MONITORINFOF_PRIMARY) != 0 });
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&mons));
    std::stable_sort(mons.begin(), mons.end(), [](const Mon& a, const Mon& b) {
        if (a.primary != b.primary)
            return a.primary;
        return a.rc.left != b.rc.left ? a.rc.left < b.rc.left : a.rc.top < b.rc.top;
    });
    // DISPLAY2 -> "2": the number Windows' own Display settings show.
    auto number = [](const std::wstring& name) {
        size_t at = name.size();
        while (at > 0 && name[at - 1] >= L'0' && name[at - 1] <= L'9')
            --at;
        return store::narrow(name.substr(at));
    };
    std::vector<MonitorChoice> out;
    for (const Mon& m : mons)
    {
        const std::string n    = number(m.name);
        const std::string size = std::to_string(m.rc.right - m.rc.left) + " x " + std::to_string(m.rc.bottom - m.rc.top);
        std::string       label = n.empty() ? store::narrow(m.name) : tr_args("Display %1", { n });
        label += " (" + size + (m.primary ? ", " + tr("primary") : std::string()) + ")";
        out.push_back({ store::narrow(m.name), label });
    }
    const std::string saved = settings::s("trayIconsMonitor");
    if (!saved.empty() &&
        std::none_of(out.begin(), out.end(), [&](const MonitorChoice& c) { return c.name == saved; }))
    {
        const std::string n = number(store::widen(saved));
        out.push_back({ saved, (n.empty() ? saved : tr_args("Display %1", { n })) + " (" + tr("not connected") + ")" });
    }
    return out;
}

// The row of trayIconsMonitor as that drop-down: its index is the saved
// monitor's place in the list (none saved: the first, the primary).
void monitor_row(ui::SettingRow& r)
{
    const std::vector<MonitorChoice> all   = monitor_choices();
    const std::string                saved = settings::s("trayIconsMonitor");
    r.kind = ui::SettingKind::Choice;
    r.text.clear();
    r.choices.clear();
    r.num = 0;
    for (size_t i = 0; i < all.size(); ++i)
    {
        r.choices.push_back(all[i].label);
        if (all[i].name == saved)
            r.num = (int)i;
    }
}

ui::SettingRow row_of(const Ui& u)
{
    ui::SettingRow r;
    r.key    = u.key;
    // The table's words are its source texts: shown translated (src/tr.h).
    r.label  = tr(u.label);
    r.hint   = u.hint[0] ? tr(u.hint) : std::string();
    if (!u.live)
        r.hint += (r.hint.empty() ? "" : " ") + tr("Not used by Winzee yet.");
    r.live   = u.live;
    r.sub    = u.parent != nullptr;
    r.tenths = u.tenths;
    r.themeAtMin = u.themeAtMin;
    r.choices = split(u.choices);
    switch (settings::kind(u.key))
    {
    case settings::Bool:
        r.kind = ui::SettingKind::OnOff;
        r.on   = settings::b(u.key);
        break;
    case settings::Int:
        r.kind = u.choices ? ui::SettingKind::Choice : ui::SettingKind::Number;
        r.num  = u.choices ? (settings::i(u.key) - u.firstChoice) / u.choiceStep : settings::i(u.key);   // a drop-down's index
        break;
    case settings::Text:
        r.kind = ui::SettingKind::TextEntry;
        r.text = settings::s(u.key);
        break;
    case settings::Color:
        r.kind = ui::SettingKind::ColourEntry;
        r.text = settings::s(u.key);
        break;
    }
    if (r.kind == ui::SettingKind::Number)
    {
        settings::range(u.key, r.min, r.max);
    }
    if (strcmp(u.key, "trayIconsMonitor") == 0)
        monitor_row(r);
    r.changed = !settings::is_default(u.key);
    return r;
}

// Every switch above it is on: its parent's, and that one's own parent's --
// a row under a row that is itself hidden showed with the direct parent alone
// asked ("Combine" with combining on and stacking off).
bool shown_under_parent(const Ui& u)
{
    if (!u.parent)
        return true;
    if (!settings::b(u.parent))
        return false;
    for (const Ui& p : kUi)
        if (strcmp(p.key, u.parent) == 0)
            return shown_under_parent(p);
    return true;
}

// The search's words, as lower() compares them.
std::vector<std::string> search_words()
{
    std::vector<std::string> out;
    const std::string        all = lower(g_search);
    for (size_t at = all.find_first_not_of(" \t"); at != std::string::npos;)
    {
        const size_t end = all.find_first_of(" \t", at);
        out.push_back(all.substr(at, end == std::string::npos ? end : end - at));
        at = end == std::string::npos ? end : all.find_first_not_of(" \t", end);
    }
    return out;
}

// Whether a setting has every one of `words` in its label, its hint or its
// category, as shown (translated) or in the source's own words. The text typed
// was looked for whole: "tray size" found nothing, nor did "clock " for the
// space after it.
bool holds_words(const std::vector<std::string>& words, const char* label, const char* hint, const char* category)
{
    for (const std::string& word : words)
    {
        bool hit = false;
        for (const char* text : { label, hint, category })
            hit = hit || (text[0] && (lower_kept(text).find(word) != std::string::npos ||
                                      lower_kept(tr(text)).find(word) != std::string::npos));
        if (!hit)
            return false;
    }
    return true;
}

void refresh()
{
    if (!g_rows)
        return;
    std::vector<ui::SettingRow>    want;
    const std::vector<std::string> words = search_words();
    for (size_t i = 0; i < kUiCount; ++i)
    {
        const Ui& u = kUi[i];
        if (!settings::has(u.key))
            continue;
        if (words.empty() ? g_category != u.category || !shown_under_parent(u)
                          : !holds_words(words, u.label, u.hint, u.category))
            continue;
        want.push_back(row_of(u));
    }
    for (const WinUi& w : kWinUi)
    {
        if (words.empty() ? g_category != w.category : !holds_words(words, w.label, w.hint, w.category))
            continue;
        want.push_back(win_row_of(w));
    }
    // Row by row (src/model_sync.h): a switch that shows or hides the settings
    // under it inserts or removes their rows, and the list keeps its scroll
    // position and the controls their state -- assigning the whole list made
    // it again, at the top. Another category is a wholly new list: one assign.
    sync_rows(*g_rows, want);
}

} // namespace

void start()
{
    g_rows = std::make_unique<dil::VecModel<ui::SettingRow>>();
    refresh();
    settings::on_change([](const std::string&) {
        if (g_shown)
            refresh();
    });
}

dil::Model<ui::SettingRow>* rows() { return g_rows.get(); }

std::vector<std::string> categories()
{
    std::vector<std::string> out;
    for (const auto& u : kUi)
        if (std::find(out.begin(), out.end(), u.category) == out.end())
            out.emplace_back(u.category);
    for (const auto& w : kWinUi)
        if (std::find(out.begin(), out.end(), w.category) == out.end())
            out.emplace_back(w.category);   // Advanced: Windows' own, switched from here
    // (Named here too for the translations' extraction: kCatBackup and its kin.)
    out.emplace_back(WZ_TR_NOOP("Backup"));   // export / import, a page of its own as Reset
    out.emplace_back(WZ_TR_NOOP("Reset"));   // a page of its own: a button under the list read as resetting the page in view
    out.emplace_back(WZ_TR_NOOP("About"));
    return out;
}

std::string first_category() { return kUi[0].category; }

ui::SettingsPage page_of(const std::string& category)
{
    if (category == kCatTray)
        return ui::SettingsPage::TrayList;
    if (category == kCatBackup)
        return ui::SettingsPage::Backup;
    if (category == kCatReset)
        return ui::SettingsPage::Reset;
    if (category == kCatAbout)
        return ui::SettingsPage::About;
    return ui::SettingsPage::List;
}

void show_category(const std::string& name)
{
    g_category = name;
    refresh();
}

void search(const std::string& text)
{
    g_search = text;
    refresh();
}

void set_bool(const std::string& key, bool v)
{
    if (const WinUi* w = win_ui(key))
    {
        w->set(v);
        refresh();   // read back: the switch shows what Windows has now
        return;
    }
    settings::set_bool(key.c_str(), v);
}
void set_int(const std::string& key, int v)
{
    // The monitors' drop-down (monitor_row): its index is a monitor's name.
    if (key == "trayIconsMonitor")
    {
        const std::vector<MonitorChoice> all = monitor_choices();
        if (v >= 0 && (size_t)v < all.size())
            settings::set_text("trayIconsMonitor", all[(size_t)v].name);
        return;
    }
    // A drop-down says its index: the stored number is firstChoice on, by choiceStep.
    for (const Ui& u : kUi)
        if (u.choices && key == u.key)
        {
            v = u.firstChoice + v * u.choiceStep;
            break;
        }
    settings::set_int(key.c_str(), v);
}
void set_text(const std::string& key, const std::string& v) { settings::set_text(key.c_str(), v); }

void set_color(const std::string& key, uint32_t abgr)
{
    const uint32_t r = abgr & 0xFF, g = (abgr >> 8) & 0xFF, b = (abgr >> 16) & 0xFF;
    settings::set_color(key.c_str(), (r << 16) | (g << 8) | b);
}

void reset_all() { settings::reset_all(); }

void reset(const std::string& key)
{
    if (!win_ui(key) && settings::has(key.c_str()))
        settings::reset(key.c_str());
}

std::string tenths_text(int v)
{
    // The sign by itself: -5 is "-0.5" (its whole part, 0, carried no sign,
    // and it read "0.5").
    char buf[32];
    snprintf(buf, sizeof buf, "%s%d.%d", v < 0 ? "-" : "", abs(v / 10), abs(v % 10));
    return buf;
}

int parse_tenths(const std::string& text)
{
    std::string t = text;
    std::replace(t.begin(), t.end(), ',', '.');
    char*        end = nullptr;
    const double d   = strtod(t.c_str(), &end);
    if (end == t.c_str() || !std::isfinite(d))
        return INT32_MIN;
    // Kept within an int: strtod reads "1e300" (and "inf", refused above),
    // and a double past INT_MAX made an int undefined. The
    // SpinBox clamps the value to its range afterwards.
    const double tenths = std::clamp(d * 10.0 + (d < 0 ? -0.5 : 0.5), (double)INT32_MIN + 1, (double)INT32_MAX);
    return (int)tenths;
}

// ---- The window: its button on the bar, its icons
//
// Its window is the .dil's; found by its title and subclassed here, so the
// window tracker hears of it (its WinEvents skip the shell's own windows).
// Its place and size are not kept between runs (the user's rule:
// a secondary window remembers only when it opts in -- DIL's rememberAs);
// within a run, DIL keeps the size it was left at. It saved them itself
// once (settingsDlgX/Y/W/H), and saved a screen-sized one that came back on
// every first open.
namespace {

constexpr UINT_PTR kPlaceSubclass = 0x577A5357;   // 'WzSW'

// ui/settings.dil's title, as dTr shows it (the same catalog as tr()).
std::wstring settings_title()
{
    const std::string t = tr("Winzee settings");
    const int         n = ::MultiByteToWideChar(CP_UTF8, 0, t.data(), (int)t.size(), nullptr, 0);
    std::wstring      w((size_t)(n > 0 ? n : 0), L'\0');
    if (n > 0)
        ::MultiByteToWideChar(CP_UTF8, 0, t.data(), (int)t.size(), w.data(), n);
    return w;
}

HWND settings_window()
{
    const std::wstring title = settings_title();
    HWND               h     = nullptr;
    while ((h = ::FindWindowExW(nullptr, h, nullptr, title.c_str())) != nullptr)
    {
        DWORD pid = 0;
        ::GetWindowThreadProcessId(h, &pid);
        if (pid == ::GetCurrentProcessId())
            return h;
    }
    return nullptr;
}

LRESULT CALLBACK place_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR)
{
    if (msg == WM_EXITSIZEMOVE)
        engine::WindowTracker::instance().own_window_changed(h);   // maybe on another monitor now
    else if (msg == WM_SIZE && (wp == SIZE_MINIMIZED || wp == SIZE_RESTORED || wp == SIZE_MAXIMIZED))
        // Its button dims or lights again at once: the tracker's minimize
        // events skip the shell's own windows.
        engine::WindowTracker::instance().own_window_changed(h);
    else if (msg == WM_SHOWWINDOW && !wp)
    {
        // Closed (the .dil hides it): its button goes at once.
        g_shown = false;
        engine::WindowTracker::instance().tab_changed(h, false);
    }
    else if (msg == WM_NCDESTROY)
        ::RemoveWindowSubclass(h, place_proc, kPlaceSubclass);
    return ::DefSubclassProc(h, msg, wp, lp);
}

// The apps menu's Winzee settings glyph (two gears, Segoe Fluent Icons E9F5),
// drawn `side` px square as an icon in `rgb` (0xRRGGBB): a straight-alpha
// 32-bit colour bitmap, its coverage the alpha (the glyph drawn white on
// black, greyscale anti-aliased). DIL gives its windows a generic icon.
HICON gear_icon(int side, uint32_t rgb)
{
    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth       = side;
    bi.bmiHeader.biHeight      = -side;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void*   bits  = nullptr;
    HDC     dc    = ::CreateCompatibleDC(nullptr);
    HBITMAP color = dc ? ::CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    // The mask all zeros (opaque everywhere: the colour bitmap's alpha says
    // what shows), its rows padded to 16 bits. Made with no bits given, its
    // content is undefined (CreateBitmap), for whatever draws by the mask.
    const std::vector<uint8_t> zeros((size_t)((side + 15) / 16) * 2 * (size_t)side, 0);
    HBITMAP mask  = ::CreateBitmap(side, side, 1, 1, zeros.data());
    HICON   icon  = nullptr;
    // The glyph fills the cell as the menu's does (its em box, a little in).
    // No font, no icon (the window keeps DIL's): drawn with the DC's default
    // font, the private-use glyph came out as a box.
    HFONT font = ::CreateFontW(-(side * 15 / 16), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH,
                               L"Segoe Fluent Icons");
    if (dc && color && bits && mask && font)
    {
        HGDIOBJ oldBmp = ::SelectObject(dc, color);
        memset(bits, 0, (size_t)side * (size_t)side * 4);
        HGDIOBJ oldFont = ::SelectObject(dc, font);
        ::SetBkMode(dc, TRANSPARENT);
        ::SetTextColor(dc, RGB(255, 255, 255));
        RECT           r{ 0, 0, side, side };
        const wchar_t  glyph[] = { 0xE9F5, 0 };
        ::DrawTextW(dc, glyph, 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        ::GdiFlush();
        ::SelectObject(dc, oldFont);
        auto* px = static_cast<uint8_t*>(bits);
        for (size_t k = 0; k < (size_t)side * (size_t)side; ++k)
        {
            const uint8_t a = std::max({ px[k * 4], px[k * 4 + 1], px[k * 4 + 2] });
            px[k * 4]     = (uint8_t)(rgb & 0xFF);
            px[k * 4 + 1] = (uint8_t)((rgb >> 8) & 0xFF);
            px[k * 4 + 2] = (uint8_t)((rgb >> 16) & 0xFF);
            px[k * 4 + 3] = a;
        }
        ::SelectObject(dc, oldBmp);
        ICONINFO ii{};
        ii.fIcon    = TRUE;
        ii.hbmMask  = mask;
        ii.hbmColor = color;
        icon        = ::CreateIconIndirect(&ii);
    }
    if (font)
        ::DeleteObject(font);
    if (mask)
        ::DeleteObject(mask);
    if (color)
        ::DeleteObject(color);
    if (dc)
        ::DeleteDC(dc);
    return icon;
}

// The window's icons (its title bar, its button on the bar, Alt+Tab): the
// gear, in the bar's text colour (Look) so it shows on the bar it is on.
// Made again at each showing -- the look may have changed meanwhile -- and
// the last ones let go once replaced.
void set_gear_icons(HWND h)
{
    static HICON g_big = nullptr, g_small = nullptr;
    const uint32_t rgb = ui::Look::dark() ? 0xE8E8E8u : 0x141414u;
    // At the window's own monitor's scale: GetSystemMetrics answers for the
    // primary monitor's scale as the shell started (it is per-monitor
    // aware), and the small icon came out blurred or cut on a monitor at
    // another scale. The big one at least 64 px, scaled down where shown.
    const UINT dpi = std::max(96u, ::GetDpiForWindow(h));
    HICON      b   = gear_icon(std::max(64, ::GetSystemMetricsForDpi(SM_CXICON, dpi)), rgb);
    HICON      s   = gear_icon(std::max(16, ::GetSystemMetricsForDpi(SM_CXSMICON, dpi)), rgb);
    if (!b || !s)
    {
        if (b)
            ::DestroyIcon(b);
        if (s)
            ::DestroyIcon(s);
        return;
    }
    ::SendMessageW(h, WM_SETICON, ICON_BIG, (LPARAM)b);
    ::SendMessageW(h, WM_SETICON, ICON_SMALL, (LPARAM)s);
    if (g_big)
        ::DestroyIcon(g_big);
    if (g_small)
        ::DestroyIcon(g_small);
    g_big   = b;
    g_small = s;
}

void place_window()
{
    HWND h = settings_window();
    if (!h || !::IsWindowVisible(h))
    {
        // Its window comes a frame or more after show(): its showing is
        // awaited, not looked for again on every frame (60 times at most).
        when_own_window_shown(settings_title(), [](HWND) { place_window(); });
        return;
    }
    stop_waiting_for(settings_title());
    ::SetWindowSubclass(h, place_proc, kPlaceSubclass, 0);
    // A button on the bar, as any app's window has. DIL makes it owned by
    // the app's hidden main window ("Winzee"), and an owned window gets none:
    // WS_EX_APPWINDOW says it wants one,
    // and the tracker is told directly -- its WinEvents skip the shell's own
    // windows. Still one window: a second ask shows and raises it (shell.dil).
    const LONG_PTR ex = ::GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (!(ex & WS_EX_APPWINDOW))
        ::SetWindowLongPtrW(h, GWL_EXSTYLE, ex | WS_EX_APPWINDOW);
    set_gear_icons(h);   // before the button is made: it draws this
    engine::WindowTracker::instance().tab_changed(h, true);
}

} // namespace

void window_shown()
{
    // Windows' own settings (kWinUi) read again: switched in Windows'
    // Settings since the window was last open.
    g_shown = true;
    refresh();
    dil::post([] { place_window(); });
}

std::string version()
{
    // dil_app()'s generated dil_windows_app.h: Manifest.json's "version".
#ifdef DIL_WIN_VERSION
    return DIL_WIN_VERSION;
#else
    return "1.0.0";
#endif
}

std::string third_party_notices()
{
    // Not translated: a licence is read as its authors wrote it.
    static const char kMinHook[] =
        "MinHook - The Minimalistic API Hooking Library for x64/x86\n"
        "Used by winzee.dll and winzee_xaml.dll.\n"
        "\n"
        "Copyright (C) 2009-2017 Tsuda Kageyu.\n"
        "All rights reserved.\n"
        "\n"
        "Redistribution and use in source and binary forms, with or without modification, are permitted provided "
        "that the following conditions are met:\n"
        "\n"
        " 1. Redistributions of source code must retain the above copyright notice, this list of conditions and "
        "the following disclaimer.\n"
        " 2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and "
        "the following disclaimer in the documentation and/or other materials provided with the distribution.\n"
        "\n"
        "THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS \"AS IS\" AND ANY EXPRESS OR IMPLIED "
        "WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A "
        "PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY "
        "DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, "
        "PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) "
        "HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING "
        "NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE "
        "POSSIBILITY OF SUCH DAMAGE.\n"
        "\n"
        "Portions of this software (Hacker Disassembler Engine 32 C and 64 C) are Copyright (c) 2008-2009, "
        "Vyacheslav Patkov. All rights reserved. Redistributed under the same two conditions and disclaimer as above "
        "(\"THE REGENTS OR CONTRIBUTORS\" in place of \"THE COPYRIGHT HOLDER OR CONTRIBUTORS\").";

    static const char kSqlite[] =
        "SQLite\n"
        "Keeps Winzee's settings and pins (winzee.db).\n"
        "\n"
        "The author disclaims copyright to this source code. In place of a legal notice, here is a blessing:\n"
        "\n"
        "   May you do good and not evil.\n"
        "   May you find forgiveness for yourself and forgive others.\n"
        "   May you share freely, never taking more than you give.";

    static const char kStb[] =
        "stb_truetype and stb_rect_pack\n"
        "By Sean Barrett. Available under two licences -- choose whichever you prefer.\n"
        "\n"
        "Alternative A - MIT License. Copyright (c) 2017 Sean Barrett. Permission is hereby granted, free of charge, "
        "to any person obtaining a copy of this software and associated documentation files (the \"Software\"), to "
        "deal in the Software without restriction, including without limitation the rights to use, copy, modify, "
        "merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the "
        "Software is furnished to do so, subject to the following conditions: The above copyright notice and this "
        "permission notice shall be included in all copies or substantial portions of the Software. THE SOFTWARE IS "
        "PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE "
        "WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE "
        "AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF "
        "CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER "
        "DEALINGS IN THE SOFTWARE.\n"
        "\n"
        "Alternative B - Public Domain (www.unlicense.org). This is free and unencumbered software released into the "
        "public domain. Anyone is free to copy, modify, publish, use, compile, sell, or distribute this software, "
        "either in source code form or as a compiled binary, for any purpose, commercial or non-commercial, and by "
        "any means.\n"
        "\n"
        "The copies built into Winzee carry downstream bug and warning fixes, covered by the MIT License, "
        "Copyright (c) 2014-2025 Omar Cornut, on the same terms as above.";

    static const char kUnicode[] =
        "Unicode data (UCD)\n"
        "Text case, normalisation and direction tables.\n"
        "\n"
        "UNICODE LICENSE V3. COPYRIGHT AND PERMISSION NOTICE. Copyright (c) 1991-2025 Unicode, Inc.\n"
        "\n"
        "NOTICE TO USER: Carefully read the following legal agreement. BY DOWNLOADING, INSTALLING, COPYING OR "
        "OTHERWISE USING DATA FILES, AND/OR SOFTWARE, YOU UNEQUIVOCALLY ACCEPT, AND AGREE TO BE BOUND BY, ALL OF THE "
        "TERMS AND CONDITIONS OF THIS AGREEMENT. IF YOU DO NOT AGREE, DO NOT DOWNLOAD, INSTALL, COPY, DISTRIBUTE OR "
        "USE THE DATA FILES OR SOFTWARE.\n"
        "\n"
        "Permission is hereby granted, free of charge, to any person obtaining a copy of data files and any "
        "associated documentation (the \"Data Files\") or software and any associated documentation (the "
        "\"Software\") to deal in the Data Files or Software without restriction, including without limitation the "
        "rights to use, copy, modify, merge, publish, distribute, and/or sell copies of the Data Files or Software, "
        "and to permit persons to whom the Data Files or Software are furnished to do so, provided that either (a) "
        "this copyright and permission notice appear with all copies of the Data Files or Software, or (b) this "
        "copyright and permission notice appear in associated Documentation.\n"
        "\n"
        "THE DATA FILES AND SOFTWARE ARE PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, "
        "INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND "
        "NONINFRINGEMENT OF THIRD PARTY RIGHTS.\n"
        "\n"
        "IN NO EVENT SHALL THE COPYRIGHT HOLDER OR HOLDERS INCLUDED IN THIS NOTICE BE LIABLE FOR ANY CLAIM, OR ANY "
        "SPECIAL INDIRECT OR CONSEQUENTIAL DAMAGES, OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR "
        "PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN "
        "CONNECTION WITH THE USE OR PERFORMANCE OF THE DATA FILES OR SOFTWARE.\n"
        "\n"
        "Except as contained in this notice, the name of a copyright holder shall not be used in advertising or "
        "otherwise to promote the sale, use or other dealings in these Data Files or Software without prior written "
        "authorization of the copyright holder.";

    std::string s;
    for (const char* part : { kMinHook, kSqlite, kStb, kUnicode }) {
        if (!s.empty())
            s += "\n\n\n";
        s += part;
    }
    return s;
}

} // namespace settings_ui
} // namespace wz
