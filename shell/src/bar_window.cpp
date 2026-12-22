#include "src/bar_window.h"

#include "src/engine/window_tracker.h"
#include "src/store.h"

#include "globals.dil.h"   // ui::Cfg (position, autoHide)

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_log.h"

#include <map>
#include <utility>

namespace wz {

namespace {

constexpr wchar_t kBarTitle[] = L"winzee bar";

// A window of this (the frame) thread's: the bars are its windows, as every
// DIL window is. Asked first, so the title is read only from those: for a
// window of another thread GetWindowText sends it WM_GETTEXT and waits -- the
// shell's own workers have windows too (a shell menu's owner, a file dialog,
// a picker), and one busy in a slow shell call held the frame thread, and
// every bar with it.
bool on_this_thread(HWND h) { return h && ::GetWindowThreadProcessId(h, nullptr) == ::GetCurrentThreadId(); }

bool is_bar(HWND h)
{
    wchar_t t[32] = {};
    return on_this_thread(h) && ::GetWindowTextW(h, t, 32) && wcscmp(t, kBarTitle) == 0;
}

// The last answer for each named screen (frame thread): asked for every
// button's place, every tray send and every mouse move of a floating bar's
// drag, and each answer walked every top-level window of the desktop. Used
// while it still is the answer -- one of ours, a bar, shown, on that monitor
// -- else looked for again.
std::map<std::string, HWND> g_bar_of;

} // namespace

HWND bar_window(const std::string& screen)
{
    const HMONITOR want = screen.empty() ? nullptr : engine::monitor_by_name(store::widen(screen));
    if (want)
        if (auto it = g_bar_of.find(screen); it != g_bar_of.end())
        {
            HWND h = it->second;
            if (::IsWindow(h) && ::IsWindowVisible(h) && is_bar(h) &&
                ::MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST) == want)
                return h;
            g_bar_of.erase(it);
        }
    // Only the windows titled so, by Windows' own copy of each title (no
    // message sent): every top-level window of the desktop was walked, and
    // each of the shell's own asked for its title.
    HWND shownHere  = nullptr;   // on that monitor, shown
    HWND shown      = nullptr;   // shown, anywhere
    int  shownCount = 0;
    for (HWND h = nullptr; (h = ::FindWindowExW(nullptr, h, nullptr, kBarTitle)) != nullptr;)
    {
        if (!on_this_thread(h) || !::IsWindowVisible(h))
            continue;
        shown = h;
        ++shownCount;
        if (!shownHere && want && ::MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST) == want)
            shownHere = h;
    }
    if (shownHere)
    {
        g_bar_of[screen] = shownHere;
        return shownHere;
    }
    // The floating bar, dragged to another monitor than the primary, whose it
    // is: looked for on the primary alone, it was not found -- no previews, no
    // minimize targets, no tray icon places, no Win+B.
    const bool floating = want && ui::Cfg::position() == ui::BarPosition::Floating &&
                          want == ::MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    // Any other named monitor with no bar shown is none: a hidden bar's buttons
    // still report places, which on another bar's window would be wrong ones.
    return (screen.empty() || floating) && shownCount == 1 ? shown : nullptr;
}

HMONITOR bar_monitor(const std::string& screen)
{
    const HMONITOR named = engine::monitor_by_name(store::widen(screen));
    if (!named || ui::Cfg::position() != ui::BarPosition::Floating)
        return named;
    const HWND bar = bar_window(screen);
    return bar ? ::MonitorFromWindow(bar, MONITOR_DEFAULTTONEAREST) : named;
}

namespace {

std::function<void()> g_bar_moved;

// Out of context: from the frame thread's message loop, not inside the move.
void CALLBACK on_location(HWINEVENTHOOK, DWORD, HWND hwnd, LONG obj, LONG child, DWORD, DWORD)
{
    if (!hwnd || obj != OBJID_WINDOW || child != CHILDID_SELF || !is_bar(hwnd))
        return;
    if (ui::Cfg::autoHide() && ui::Cfg::position() != ui::BarPosition::Floating)
        return;
    g_bar_moved();
}

} // namespace

void on_bar_moved(std::function<void()> moved)
{
    if (g_bar_moved || !moved)
        return;
    g_bar_moved = std::move(moved);
    if (!::SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, &on_location,
                           ::GetCurrentProcessId(), ::GetCurrentThreadId(), WINEVENT_OUTOFCONTEXT))
        dil::log_warning("winzee", "no hook for the bars' moves (%lu): the buttons' places are told only as they change",
                         ::GetLastError());
}

bool is_bar_window(HWND h) { return is_bar(h); }

namespace {

// The waits (when_own_window_shown), by title; the hook is there while any is.
std::map<std::wstring, std::function<void(HWND)>> g_waits;
HWINEVENTHOOK                                     g_show_hook = nullptr;

void unhook_if_idle()
{
    if (g_waits.empty() && g_show_hook)
    {
        ::UnhookWinEvent(g_show_hook);
        g_show_hook = nullptr;
    }
}

// Out of context: delivered from the frame thread's message loop (the hook
// is set there), possibly inside DIL's own ShowWindow -- the call is posted.
void CALLBACK on_show(HWINEVENTHOOK, DWORD, HWND hwnd, LONG obj, LONG child, DWORD, DWORD)
{
    // The windows waited for are DIL's, this thread's: another thread's
    // window (a worker's dialog being shown) is not asked its title -- that
    // asking waits on its thread (on_this_thread).
    if (!hwnd || obj != OBJID_WINDOW || child != CHILDID_SELF || g_waits.empty() || !on_this_thread(hwnd))
        return;
    wchar_t title[128] = {};
    if (!::GetWindowTextW(hwnd, title, 128))
        return;
    auto it = g_waits.find(title);
    if (it == g_waits.end())
        return;
    auto shown = std::move(it->second);
    g_waits.erase(it);
    unhook_if_idle();
    dil::post([shown = std::move(shown), hwnd] { shown(hwnd); });
}

} // namespace

bool when_own_window_shown(const std::wstring& title, std::function<void(HWND)> shown)
{
    if (!g_show_hook)
        g_show_hook = ::SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, &on_show,
                                        ::GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT);
    if (!g_show_hook)
    {
        dil::log_warning("winzee", "no show event hook (%lu)", ::GetLastError());
        return false;
    }
    g_waits[title] = std::move(shown);
    return true;
}

void stop_waiting_for(const std::wstring& title)
{
    g_waits.erase(title);
    unhook_if_idle();
}

} // namespace wz
