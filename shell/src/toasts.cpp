// See toasts.h.
//
// What the banner is (tools/toast-events.py, Windows 26300):
// a topmost Windows.UI.Core.CoreWindow of ShellExperienceHost.exe ("New
// notification" in English), one window kept for every banner. EnumWindows
// does not list it (it lives in a band of its own). For each notification
// Windows uncloaks it (EVENT_OBJECT_UNCLOAKED), often still 0 px high, then
// sizes and places it in the corner (EVENT_OBJECT_LOCATIONCHANGE:
// 1425,890-1920,1080 on a 1920x1080 monitor, its shadow included, flush with
// the monitor's bottom and right); it is cloaked again when it goes. Another
// process may move it: SetWindowPos from tools/toast-events.py --move put it
// at the top right, and it stayed there until it went (the user saw it).
// Newer Windows 11 builds show it from ShellHost.exe (HeMiDock's finding):
// both are taken.
//
// So: one hook for uncloaks, from every process (rare), which finds the
// banner; then that window's own moves, hooked on its thread alone, and each
// placing of Windows' answered with Winzee's. The Notification Center
// (Win+N) is a CoreWindow of the same process too: told apart as HeMiDock
// does, by its height (the monitor's whole work area, a banner far less).

#include "src/toasts.h"

#include "src/settings.h"

#include "globals.dil.h"

#include "dil/runtime/dil_log.h"

#include <windows.h>
#include <dwmapi.h>

#include <string>

#ifndef EVENT_OBJECT_UNCLOAKED
#define EVENT_OBJECT_UNCLOAKED 0x8018
#endif

namespace wz {
namespace toasts {

namespace {

HWINEVENTHOOK g_uncloak = nullptr;
HWINEVENTHOOK g_moves   = nullptr;   // the banner's thread's moves
HWND          g_banner  = nullptr;   // the banner window once found
DWORD         g_bannerThread = 0;    // ...and its thread: the handle given out again (its host restarted) is another window's

// Where the bar is now: only a top bar moves the banner (Windows' corner is
// right for a bottom one, and a side bar keeps Windows' place).
bool wanted() { return ui::Cfg::position() == ui::BarPosition::Top; }

std::wstring process_name(HWND hwnd)
{
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    HANDLE p = pid ? ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (!p)
        return {};
    wchar_t buf[MAX_PATH] = {};
    DWORD   n             = MAX_PATH;
    std::wstring name;
    if (::QueryFullProcessImageNameW(p, 0, buf, &n))
    {
        name = buf;
        const size_t slash = name.find_last_of(L'\\');
        if (slash != std::wstring::npos)
            name.erase(0, slash + 1);
    }
    ::CloseHandle(p);
    return name;
}

bool cloaked(HWND hwnd)
{
    DWORD c = 0;
    return SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &c, sizeof c)) && c;
}

// A shell CoreWindow, always on top: the banner's (or the Notification
// Center's) kind of window. Read once per window.
bool shell_core_window(HWND hwnd)
{
    wchar_t cls[64] = {};
    if (!::GetClassNameW(hwnd, cls, 64) || wcscmp(cls, L"Windows.UI.Core.CoreWindow") != 0)
        return false;
    if (!(::GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST))
        return false;
    const std::wstring name = process_name(hwnd);
    return _wcsicmp(name.c_str(), L"ShellExperienceHost.exe") == 0 || _wcsicmp(name.c_str(), L"ShellHost.exe") == 0;
}

// Whether `r` lies in the lower half of `work`: where Windows puts the banner
// when it goes by a bottom taskbar. Only such a window is Winzee's to move.
// Quick Settings and the other flyouts follow TaskbarLocation, which Winzee
// sets to its bar's edge (src/core/location.h): with the bar at the top they
// open at the top already, and are not moved -- any short topmost CoreWindow
// of ShellHost's was taken for the banner before, and on a build where
// Quick Settings is ShellHost's it would have been pushed into the corner.
// The banner itself, at the top already
// (tools/out/toast-events.txt: 1425,40-1920,230), is left there.
bool in_lower_half(const RECT& r, const RECT& work)
{
    return r.top + r.bottom > work.top + work.bottom;
}

// The banner as Windows has just placed it: moved to the top right of its
// monitor's work area -- under Winzee's top bar -- keeping its size and its
// right edge as Windows has it (its shadow's room included). A banner not
// placed yet (0 px high), cloaked, or as tall as the work area (the
// Notification Center) is left alone; one in place already too (our own
// move comes back as an event), and anything Windows put in the upper half.
void place(HWND hwnd)
{
    if (!wanted() || !::IsWindowVisible(hwnd) || cloaked(hwnd))
        return;
    RECT r{};
    if (!::GetWindowRect(hwnd, &r) || r.bottom - r.top <= 0)
        return;
    MONITORINFO mi{ sizeof mi };
    if (!::GetMonitorInfoW(::MonitorFromRect(&r, MONITOR_DEFAULTTOPRIMARY), &mi))
        return;
    const RECT& work = mi.rcWork;
    if (r.bottom - r.top >= (work.bottom - work.top) * 9 / 10 || !in_lower_half(r, work))
        return;
    const int x = work.right - (r.right - r.left);
    const int y = work.top;
    if (r.left == x && r.top == y)
        return;
    // Asked, not waited for (as winzee.dll moves Explorer's Win+X menu): the
    // banner is ShellExperienceHost's or ShellHost's, and a synchronous
    // SetWindowPos on it waited on that process from the frame thread --
    // every bar with it, for as long as the process was busy or hung.
    // Its own move comes back as an event, as before.
    ::SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

void CALLBACK on_move(HWINEVENTHOOK, DWORD, HWND hwnd, LONG obj, LONG child, DWORD, DWORD)
{
    if (hwnd == g_banner && obj == OBJID_WINDOW && child == CHILDID_SELF)
        place(hwnd);
}

// The banner found (its first uncloak): its own thread's moves hooked.
void adopt(HWND hwnd)
{
    DWORD       pid = 0;
    const DWORD tid = ::GetWindowThreadProcessId(hwnd, &pid);
    if (hwnd == g_banner && tid == g_bannerThread)
        return;
    if (g_moves)
        ::UnhookWinEvent(g_moves);
    g_moves        = nullptr;
    g_banner       = hwnd;
    g_bannerThread = tid;
    if (tid)
        g_moves = ::SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, &on_move, pid,
                                    tid, WINEVENT_OUTOFCONTEXT);
    dil::log_info("winzee", "toasts: the banner window is %p%s", (void*)hwnd, g_moves ? "" : " (its moves not hooked)");
}

void CALLBACK on_uncloak(HWINEVENTHOOK, DWORD, HWND hwnd, LONG obj, LONG child, DWORD, DWORD)
{
    if (!hwnd || obj != OBJID_WINDOW || child != CHILDID_SELF)
        return;
    if (hwnd != g_banner || ::GetWindowThreadProcessId(hwnd, nullptr) != g_bannerThread)
    {
        if (!shell_core_window(hwnd))
            return;
        // The Notification Center is such a window too: only one that is
        // not the work area's height becomes the banner (a 0 px high one,
        // not placed yet, is taken: the Notification Center is never that).
        // Nor one placed in the upper half as it uncloaks (Quick Settings by
        // a top bar, in_lower_half): it took the banner's move hook.
        RECT        r{};
        MONITORINFO mi{ sizeof mi };
        if (!::GetWindowRect(hwnd, &r) ||
            !::GetMonitorInfoW(::MonitorFromRect(&r, MONITOR_DEFAULTTOPRIMARY), &mi) ||
            r.bottom - r.top >= (mi.rcWork.bottom - mi.rcWork.top) * 9 / 10 ||
            (r.bottom > r.top && !in_lower_half(r, mi.rcWork)))
            return;
        adopt(hwnd);
    }
    place(hwnd);
}

} // namespace

namespace {

// The uncloak hook there only while a top bar wants the banner moved: it was
// set whatever the bar's edge, called for every window uncloaked by any
// process, to do nothing by a bottom or side bar. Off, the
// banner found before is forgotten with its own hook: found again at the
// first uncloak once the bar is at the top again.
void follow_position()
{
    if (wanted() && !g_uncloak)
    {
        g_uncloak = ::SetWinEventHook(EVENT_OBJECT_UNCLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr, &on_uncloak, 0, 0,
                                      WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (!g_uncloak)
            dil::log_warning("winzee", "toasts: no uncloak hook (%lu): banners stay in Windows' corner", ::GetLastError());
    }
    else if (!wanted() && g_uncloak)
    {
        ::UnhookWinEvent(g_uncloak);
        g_uncloak = nullptr;
        if (g_moves)
            ::UnhookWinEvent(g_moves);
        g_moves        = nullptr;
        g_banner       = nullptr;
        g_bannerThread = 0;
    }
}

} // namespace

void start()
{
    static bool started = false;
    if (started)
        return;
    started = true;
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "position")
            follow_position();
    });
    follow_position();
}

} // namespace toasts
} // namespace wz
