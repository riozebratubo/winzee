// The clock's text and the input-language indicator, as
// winzoo makes them (TaskbarWindow.cpp: ApplyClockPattern,
// GetCurrentInputLanguage). Frame thread.
#pragma once

#include <string>
#include <vector>

namespace wz {
namespace clock {

// winzoo's patterns: time "$hh", "$mm", "$ss"; date "$yyyy", "$yy", "$dd",
// "$mm" (the month). Everything else is kept as it is. Local time, now.
std::string format(const std::string& pattern, bool is_time);

// The foreground window's input language, "EN-US" / "PT-BR"; "" when unknown.
std::string language();

// The milliseconds until the bars' clock should be read again: to the start
// of the next second when the time's `pattern` shows seconds ("$ss") or
// `seconds` asks for them (the open calendar's time), else to the start of
// the next minute. A few ms past it, so the read lands in the new one.
int ms_to_next_tick(const std::string& pattern, bool seconds);

// Once, at start: the window in front's layout is watched (once a second; no
// event tells of it) and the bars nudged when it changes -- only while the
// language indicator is on and more than one layout is installed.
void start();
// The watch started again if it stopped and is worth it now (another
// layout installed, the indicator turned on). Cheap: for every foreground
// change.
void rewatch();
// Another window came in front: the bars nudged only when its keyboard
// layout is another one than last seen; then rewatch().
void front_changed();
// The bars out of sight (true: the session locked, or the displays off) or
// back: the layout is not looked at meanwhile (nothing shows the indicator); back, the watch starts
// again and the layout is compared at once.
void set_locked(bool locked);

// The clock and the language indicator read again now, on every bar (one
// Clock.tick): the input language changed, another window came in front
// (each has its own), or the system's time was set.
void nudge();

// The shell's one clock (Clock.tick): moved at each minute's start -- each
// second's while the format shows seconds or a bar asks for them
// (want_seconds: its calendar open) -- for every bar at once; paused while
// the bars are out of sight (set_locked). Started by start().
void want_seconds(bool on);

// winzoo's clicks: the clock opens the notification centre with its calendar
// (Win+N); the language indicator the input switcher (Win+Space).
void open_calendar();
// Windows' own Notification Center (Win+N, marked as winzee's own input so
// winzee.dll lets it through), also while winzee's own calendar has Win+N.
void open_notifications();
// Windows' Settings, Time & language > Date & time.
void open_date_time_settings();

// Windows closes its flyouts (Quick Settings and its Wi-Fi list, the
// Notification Center) when they lose activation -- and winzee's bars never
// take it, so clicking them left a flyout open (the Wi-Fi list
// stayed, covering the network icon's own menu). When one is in front, it is
// closed with Esc (winzee's own input) and true is returned: a click on what
// opened it then closes it, as on Windows' taskbar.
bool dismiss_windows_flyout();

// Winzee's own calendar (setting useOwnCalendar): Win+N, taken by winzee.dll,
// opens it on the bar of the monitor in front (Clock.calendarAsked; the bar
// opens its clock's calendar).
void calendar_key();
// Today in the user's long date format ("Wednesday, 25 November 2026"), and
// the time now with seconds, as Windows formats them. `tick` is the bar's
// clock tick: a binding passing it is worked out again each second.
std::string long_date();
std::string time_with_seconds();
// Quick Settings (Win+A): what Windows 11's volume icon opens.
void open_quick_settings();

// The installed input languages, for the indicator's menu (winzoo's
// ShowLangMenu): "EN-US  US-International" each, and which is in use.
std::vector<std::string> languages();
int                      current_language();
// Switches the window in front to languages()[index] (WM_INPUTLANGCHANGEREQUEST).
void set_language(int index);
void open_language_settings();

} // namespace clock
} // namespace wz
