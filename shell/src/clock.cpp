#include "src/clock.h"
#include "src/clock_format.h"

#include "api_clock.dil.h"
#include "globals.dil.h"
#include "src/link.h"
#include "src/settings.h"
#include "src/shell_open.h"
#include "src/win_keys.h"
#include "winzee/ipc.h"

#include "src/store.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shellapi.h>
#include <shlwapi.h>   // SHLoadIndirectString

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <string>
#include <thread>
#include <vector>

#include <objbase.h>

#pragma comment(lib, "shlwapi.lib")

namespace wz {
namespace clock {

namespace {

// A word of the region's for the date `st` ("dddd": the weekday's name),
// by one of Windows' own date pictures.
std::wstring date_word(const SYSTEMTIME& st, const wchar_t* picture)
{
    wchar_t buf[80] = {};
    if (::GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, picture, buf, 80, nullptr) <= 0)
        return {};
    return buf;
}

// "EN-US" for a LANGID: ISO 639-1 + ISO 3166-1, upper case (winzoo's GetLangDisplayText).
std::wstring lang_text(LANGID id)
{
    LCID    lcid    = MAKELCID(id, SORT_DEFAULT);
    wchar_t lang[16] = {}, ctry[16] = {};
    if (::GetLocaleInfoW(lcid, LOCALE_SISO639LANGNAME, lang, 16) > 0 && lang[0])
    {
        ::CharUpperW(lang);
        if (::GetLocaleInfoW(lcid, LOCALE_SISO3166CTRYNAME, ctry, 16) > 0 && ctry[0])
        {
            ::CharUpperW(ctry);
            return std::wstring(lang) + L"-" + ctry;
        }
        return lang;
    }
    wchar_t abbr[16] = {};
    if (::GetLocaleInfoW(lcid, LOCALE_SABBREVLANGNAME, abbr, 16) > 0 && abbr[0])
    {
        abbr[3] = L'\0';
        ::CharUpperW(abbr);
        return abbr;
    }
    return {};
}

// Win+key as typed (src/win_keys.cpp, shared with pins.cpp's snaps).
using win_keys::win_plus;

} // namespace

std::string format(const std::string& pattern, bool is_time)
{
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    // No pattern (the default): as Windows writes it for this region -- its
    // short time (hours and minutes, 12- or 24-hour as the region has it)
    // and its short date. Winzoo's "$hh:$mm" and "$dd/$mm/$yyyy" were the
    // defaults: 24-hour and day-first wherever the user lives.
    if (pattern.empty())
    {
        wchar_t buf[128] = {};
        const int n = is_time ? ::GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, buf, 128)
                              : ::GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, buf, 128, nullptr);
        if (n > 0)
            return store::narrow(buf);
        // Windows gave none: Winzoo's own.
        return format(is_time ? "$hh:$mm" : "$dd/$mm/$yyyy", is_time);
    }
    ClockTime t;
    t.year   = st.wYear;
    t.month  = st.wMonth;
    t.day    = st.wDay;
    t.hour   = st.wHour;
    t.minute = st.wMinute;
    t.second = st.wSecond;
    // The region's words, read only for a pattern that shows one.
    ClockNames n;
    if (is_time && pattern.find("$ap") != std::string::npos)
    {
        wchar_t ap[16] = {};
        if (::GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_S1159, ap, 16) > 0 && ap[0])
            n.am = ap;
        if (::GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_S2359, ap, 16) > 0 && ap[0])
            n.pm = ap;
    }
    if (!is_time && pattern.find("$ddd") != std::string::npos)
    {
        n.weekday       = date_word(st, L"dddd");
        n.weekday_short = date_word(st, L"ddd");
    }
    if (!is_time && pattern.find("$mmm") != std::string::npos)
    {
        n.month       = date_word(st, L"MMMM");
        n.month_short = date_word(st, L"MMM");
    }
    return store::narrow(format_clock(store::widen(pattern), is_time, t, n));
}

int ms_to_next_tick(const std::string& pattern, bool seconds)
{
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    const bool by_second = seconds || shows_seconds(pattern);
    const int  left      = by_second ? 1000 - (int)st.wMilliseconds
                                     : (60 - (int)st.wSecond) * 1000 - (int)st.wMilliseconds;
    return std::max(left, 1) + 5;
}

// ---- The clock's tick (Clock.tick), one for every bar
//
// Each bar had a timer of its own that moved the shared tick, so every bar
// read its clock again on every bar's tick, and the timers ran on while the
// session was locked or the displays off. Now one chain of
// dil::after here, to each second's or minute's start; none while unseen.

int  g_seconds_wanted = 0;   // bars showing seconds (their calendar open)
int  g_tick_gen       = 0;   // bumped to drop a wait that is no longer due
bool g_clock_paused   = false;

void tick_now();

void schedule_tick()
{
    const int gen = ++g_tick_gen;
    if (g_clock_paused)
        return;
    const int ms = ms_to_next_tick(ui::Cfg::clockTimeFormat(), g_seconds_wanted > 0);
    dil::after(ms, [gen] {
        if (gen == g_tick_gen)
            tick_now();
    });
}

// Every bar's clock and language read again, and the next tick set.
void tick_now()
{
    ui::Clock::set_tick(ui::Clock::tick() + 1);
    schedule_tick();
}

void nudge()
{
    if (!g_clock_paused)
        tick_now();
}

void want_seconds(bool on)
{
    const int before  = g_seconds_wanted;
    g_seconds_wanted  = std::max(0, g_seconds_wanted + (on ? 1 : -1));
    if ((before > 0) != (g_seconds_wanted > 0))
        nudge();   // read now, and tick at the new pace
}

namespace {
HKL front_layout();   // below, with the layouts
} // namespace

std::string language()
{
    // The language typing goes to in the window in front (front_layout).
    HKL hkl = front_layout();
    if (!hkl)
        return {};
    return store::narrow(lang_text(LOWORD((UINT_PTR)hkl)));
}

// Win+N for Windows itself: winzee.dll, which takes Explorer's Win+N hot key
// for winzee's own calendar, is told first that this one is not for it.
// The key is typed only once that has been said (or could not be): the
// record goes from the link's own thread now, and a key sent ahead of it was
// taken for winzee's calendar.
void open_calendar()
{
    link::pass_win_key('N', [] { win_plus('N'); });
}
void open_notifications() { open_calendar(); }

bool dismiss_windows_flyout()
{
    HWND  fg  = ::GetForegroundWindow();
    DWORD pid = 0;
    if (!fg || !::GetWindowThreadProcessId(fg, &pid) || !pid)
        return false;
    bool flyout = false;
    if (HANDLE p = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid))
    {
        wchar_t path[MAX_PATH];
        DWORD   n = MAX_PATH;
        if (::QueryFullProcessImageNameW(p, 0, path, &n))
        {
            const wchar_t* name = wcsrchr(path, L'\\');
            name                = name ? name + 1 : path;
            // Quick Settings and its pages (ShellHost); the Notification
            // Center (ShellExperienceHost).
            flyout = _wcsicmp(name, L"ShellHost.exe") == 0 || _wcsicmp(name, L"ShellExperienceHost.exe") == 0;
        }
        ::CloseHandle(p);
    }
    if (!flyout)
        return false;
    INPUT in[2] = {};
    for (auto& i : in)
    {
        i.type           = INPUT_KEYBOARD;
        i.ki.wVk         = VK_ESCAPE;
        i.ki.dwExtraInfo = kIpcInjectedInput;
    }
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    ::SendInput(2, in, sizeof(INPUT));
    return true;
}

// Off the frame thread, as every other launch (shell_open.h): ShellExecute
// can wait on a cold shell, and the bars with it. Settings may take the
// foreground.
void open_date_time_settings() { shell_open(L"ms-settings:dateandtime"); }

void calendar_key()
{
    // The bar of the monitor in front (as Windows' own flyouts open), or the
    // primary's when only it has a bar.
    HWND     fg  = ::GetForegroundWindow();
    HMONITOR mon = ui::Cfg::taskbarMonitorMode() == ui::MonitorMode::PrimaryOnly || ui::Cfg::position() == ui::BarPosition::Floating
                       ? ::MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY)
                       : ::MonitorFromWindow(fg ? fg : ::GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    ::GetMonitorInfoW(mon, &mi);
    ui::Clock::calendarAsked(store::narrow(mi.szDevice));
}

std::string long_date()
{
    wchar_t buf[128] = {};
    ::GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_LONGDATE, nullptr, nullptr, buf, 128, nullptr);
    return store::narrow(buf);
}

std::string time_with_seconds()
{
    wchar_t buf[64] = {};
    ::GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, 0, nullptr, nullptr, buf, 64);
    return store::narrow(buf);
}
void open_language_switcher() { win_plus(VK_SPACE); }
void open_quick_settings() { win_plus('A'); }

namespace {

std::vector<HKL> layouts()
{
    int              n = ::GetKeyboardLayoutList(0, nullptr);
    std::vector<HKL> out((size_t)std::max(n, 0));
    if (n > 0)
        out.resize((size_t)::GetKeyboardLayoutList(n, out.data()));
    return out;
}

// The keyboard layout's own name ("US-International"), from its registry key:
// an HKL's high word is the layout's language (KLID 0000xxxx) or, as
// 0xFnnn, a "Layout Id" one of the keys holds.
std::wstring layout_name(HKL hkl)
{
    const WORD   hi = HIWORD((UINT_PTR)hkl);
    std::wstring klid;
    const wchar_t* root = L"SYSTEM\\CurrentControlSet\\Control\\Keyboard Layouts";
    if ((hi & 0xF000) == 0xF000)
    {
        HKEY k = nullptr;
        if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, root, 0, KEY_READ, &k) == ERROR_SUCCESS)
        {
            wchar_t name[16];
            for (DWORD i = 0;; ++i)
            {
                DWORD len = 16;
                if (::RegEnumKeyExW(k, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
                    break;
                wchar_t id[16] = {};
                DWORD   sz     = sizeof id;
                if (::RegGetValueW(k, name, L"Layout Id", RRF_RT_REG_SZ, nullptr, id, &sz) == ERROR_SUCCESS &&
                    wcstoul(id, nullptr, 16) == (hi & 0x0FFFu))
                {
                    klid = name;
                    break;
                }
            }
            ::RegCloseKey(k);
        }
    }
    else if ((hi & 0xF000) == 0xE000)
    {
        // A legacy IME's: the HKL is its KLID ("E0200411").
        wchar_t buf[16];
        swprintf_s(buf, L"%08X", (unsigned)(UINT_PTR)hkl);
        klid = buf;
    }
    else
    {
        wchar_t buf[16];
        swprintf_s(buf, L"0000%04X", hi);
        klid = buf;
    }
    if (klid.empty())
        return {};
    std::wstring key = std::wstring(root) + L"\\" + klid;
    wchar_t      text[256] = {};
    DWORD        sz        = sizeof text;
    // "@%SystemRoot%\system32\input.dll,-5000": the name in the user's language.
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"Layout Display Name", RRF_RT_REG_SZ, nullptr, text, &sz) ==
        ERROR_SUCCESS)
    {
        wchar_t out[256] = {};
        if (SUCCEEDED(::SHLoadIndirectString(text, out, 256, nullptr)) && out[0])
            return out;
    }
    sz = sizeof text;
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"Layout Text", RRF_RT_REG_SZ, nullptr, text, &sz) ==
        ERROR_SUCCESS)
        return text;
    return {};
}

HKL g_seen_layout = nullptr;   // front_layout's answer as last seen (watch_layout, front_changed)

// The layout typing goes to in the window in front. The layout of the thread that
// has the keyboard focus there -- not simply the window's own thread: a
// packaged app's frame belongs to ApplicationFrameHost, its content (where
// the typing goes, and whose layout changes) to the app's process, and the
// frame's thread kept showing the layout it started with.
HKL front_layout()
{
    HWND fg = ::GetForegroundWindow();
    // Between two windows there is none in front: the layout as last seen.
    // Thread 0 is the caller's own, so the shell's layout was read for that
    // moment, and the indicator flicked to it and back.
    if (!fg && g_seen_layout)
        return g_seen_layout;
    DWORD tid = fg ? ::GetWindowThreadProcessId(fg, nullptr) : 0;
    GUITHREADINFO gi{ sizeof gi };
    if (tid && ::GetGUIThreadInfo(tid, &gi) && gi.hwndFocus)
        if (const DWORD focus = ::GetWindowThreadProcessId(gi.hwndFocus, nullptr))
            tid = focus;
    return ::GetKeyboardLayout(tid);
}

HKL foreground_layout() { return front_layout(); }

// Whether watch_layout is watching.
bool g_watching    = false;
bool g_locked      = false;   // the session is locked or the displays are off (set_locked)
bool g_paused_unseen = false; // the watch stopped only because of that (watch_layout): its return is not logged

// Worth watching: the indicator is shown and there is another layout to
// switch to. With one layout (the common case) the layout never changes.
// Not while the session is locked or the displays are off: nobody sees the bars then.
bool layout_worth_watching()
{
    return !g_locked && ui::Cfg::showLangIndicator() && ::GetKeyboardLayoutList(0, nullptr) > 1;
}

// Once a second: has the layout of the window in front changed? Windows
// tells nobody outside the app itself: tried live
// (tools\flash-and-language-test.ps1), a shell hook window got no
// HSHELL_LANGUAGE when the window in front switched layouts, and
// WM_INPUTLANGCHANGE goes to that app's own windows only. So it is looked
// at -- three calls, no drawing -- and the bars are told only when it is
// another one (nudge). Probed again (tools\layout-event-probe.py:
// a window's layout switched by WM_INPUTLANGCHANGEREQUEST, every WinEvent of
// every process and the shell hook logged): no WinEvent and no shell hook
// message says so; only TSF's helper windows being made, at a thread's first
// switch, and nothing at the next. A fallback by polling, plainly; with the bars' clock
// ticking once a minute, the indicator would otherwise be up to a minute late.
// Only while it can matter (layout_worth_watching): it stops by itself
// otherwise, and rewatch() starts it again -- a setting changed, or the
// window in front changed (a layout installed in Settings is seen once the
// user leaves it).
void watch_layout()
{
    if (!layout_worth_watching())
    {
        g_watching = false;
        // Out of sight (locked, or the displays off): paused, and back with
        // the bars -- not said: it was two lines of shell.log at every lock
        // and every time the displays went off.
        if (g_locked)
            g_paused_unseen = true;
        else
            dil::log_info("winzee", "clock: one keyboard layout, or no indicator: the layout is not watched");
        return;
    }
    const HKL now = front_layout();
    if (now != g_seen_layout)
    {
        g_seen_layout = now;
        nudge();
    }
    dil::after(1000, &watch_layout);
}

} // namespace

void rewatch()
{
    if (g_watching || !layout_worth_watching())
        return;
    g_watching    = true;
    g_seen_layout = front_layout();
    if (!g_paused_unseen)
        dil::log_info("winzee", "clock: watching the keyboard layout of the window in front");
    g_paused_unseen = false;
    dil::after(1000, &watch_layout);
}

void front_changed()
{
    // Another window in front: the bars are told only when its layout is
    // another one -- every switch redrew every bar's clock, twice (the shell
    // hook and the foreground event both say so). Compared before rewatch(),
    // which takes the layout as seen when it starts.
    const HKL now = front_layout();
    if (now != g_seen_layout)
    {
        g_seen_layout = now;
        nudge();
    }
    rewatch();   // a layout installed since: seen as the user comes back
}

void set_locked(bool locked)
{
    if (g_locked == locked)
        return;
    g_locked = locked;
    // The clock's tick paused while nobody sees the bars; back, read at once.
    g_clock_paused = locked;
    if (locked)
    {
        ++g_tick_gen;   // the wait under way is dropped
        return;         // the running layout watch stops at its next look (watch_layout)
    }
    // Back: the layout as it is now taken first, so the one read below shows
    // it -- front_changed() after the tick found it changed and read every
    // bar's clock a second time at every unlock. Then
    // watched again.
    g_seen_layout = front_layout();
    tick_now();
    rewatch();
}

void start()
{
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "showLangIndicator")
            rewatch();
        if (key.empty() || key == "clockTimeFormat")
            nudge();   // read in the new format, ticking each second if it shows them
    });
    rewatch();
    tick_now();   // the first read, and the clock's chain of ticks
}

std::vector<std::string> languages()
{
    std::vector<std::string> out;
    for (HKL h : layouts())
    {
        std::wstring s    = lang_text(LOWORD((UINT_PTR)h));
        std::wstring name = layout_name(h);
        if (!name.empty())
            s += L"   " + name;
        out.push_back(store::narrow(s));
    }
    return out;
}

int current_language()
{
    const HKL now = foreground_layout();
    auto      all = layouts();
    for (size_t i = 0; i < all.size(); ++i)
        if (all[i] == now)
            return (int)i;
    return -1;
}

void set_language(int index)
{
    auto all = layouts();
    if (index < 0 || (size_t)index >= all.size())
        return;
    // To the window in front: the bar never took the foreground from it. To
    // the window that has the keyboard there, whose thread's layout is the
    // one read (front_layout): a packaged app's frame is ApplicationFrameHost's,
    // its content -- where the typing goes -- the app's own process's.
    if (HWND fg = ::GetForegroundWindow())
    {
        HWND          to = fg;
        GUITHREADINFO gi{ sizeof gi };
        if (::GetGUIThreadInfo(::GetWindowThreadProcessId(fg, nullptr), &gi) && gi.hwndFocus)
            to = gi.hwndFocus;
        // Refused for a window running as administrator: said, or the pick
        // did nothing and left no trace.
        if (!::PostMessageW(to, WM_INPUTLANGCHANGEREQUEST, 0, (LPARAM)all[(size_t)index]))
            dil::log_warning("winzee", "clock: the window in front could not be asked for another layout (%lu)",
                             ::GetLastError());
    }
}

// (Off the frame thread, as open_date_time_settings.)
void open_language_settings() { shell_open(L"ms-settings:regionlanguage"); }

} // namespace clock
} // namespace wz
