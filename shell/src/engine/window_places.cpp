// See window_places.h.

#include "src/engine/window_places.h"

#include "dil/runtime/dil_log.h"

#include <algorithm>

namespace wz {
namespace engine {

POINT workspace_origin(HWND hwnd)
{
    if (::GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)
        return { 0, 0 };
    MONITORINFO mi{ sizeof mi };
    if (!::GetMonitorInfoW(::MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi))
        return { 0, 0 };
    return { mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top };
}

std::vector<WindowPlaces::Monitor> WindowPlaces::layout_now()
{
    std::vector<Monitor> out;
    ::EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
            MONITORINFO mi{ sizeof mi };
            if (::GetMonitorInfoW(m, &mi))
                reinterpret_cast<std::vector<Monitor>*>(lp)->push_back(
                    { mi.rcMonitor, (mi.dwFlags & MONITORINFOF_PRIMARY) != 0 });
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&out));
    // By place, not by name or handle: both are other ones after a wake.
    std::sort(out.begin(), out.end(), [](const Monitor& a, const Monitor& b) {
        return a.rc.left != b.rc.left ? a.rc.left < b.rc.left : a.rc.top < b.rc.top;
    });
    return out;
}

bool WindowPlaces::same(const std::vector<Monitor>& a, const std::vector<Monitor>& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (!::EqualRect(&a[i].rc, &b[i].rc) || a[i].primary != b[i].primary)
            return false;
    return true;
}

bool WindowPlaces::read(HWND hwnd, Place& out)
{
    WINDOWPLACEMENT wp{ sizeof wp };
    if (!::IsWindow(hwnd) || !::GetWindowPlacement(hwnd, &wp))
        return false;
    ::GetWindowThreadProcessId(hwnd, &out.pid);
    out.state = ::IsIconic(hwnd) ? State::Minimized : ::IsZoomed(hwnd) ? State::Maximized : State::Normal;
    out.flags = wp.flags & WPF_RESTORETOMAXIMIZED;
    const POINT o = workspace_origin(hwnd);
    out.normal    = wp.rcNormalPosition;
    ::OffsetRect(&out.normal, o.x, o.y);
    out.rect = {};
    return out.state == State::Minimized || ::GetWindowRect(hwnd, &out.rect);
}

// A maximized window whose restore rectangle is on another monitor than the
// one it is maximized on: no arrangement of its user's, and Windows goes by
// that rectangle when it maximizes the window again (up from minimized, and
// -- the suspect of one such case -- as it fits the maximized windows to a
// work area that changed: the left Firefox window was put back on the left and
// went to the right monitor after). Kept with that rectangle moved onto the
// window's own monitor, the same way off its work area's corner; put_back
// then sets it. True when it was moved.
bool WindowPlaces::settle(Place& p)
{
    if (p.state != State::Maximized)
        return false;
    const HMONITOR on = ::MonitorFromRect(&p.rect, MONITOR_DEFAULTTONEAREST);
    const HMONITOR to = ::MonitorFromRect(&p.normal, MONITOR_DEFAULTTONEAREST);
    MONITORINFO    a{ sizeof a }, b{ sizeof b };
    if (on == to || !::GetMonitorInfoW(on, &a) || !::GetMonitorInfoW(to, &b))
        return false;
    ::OffsetRect(&p.normal, a.rcWork.left - b.rcWork.left, a.rcWork.top - b.rcWork.top);
    // Inside it, when that monitor is the smaller one.
    const LONG dx = p.normal.right > a.rcWork.right ? a.rcWork.right - p.normal.right : 0;
    const LONG dy = p.normal.bottom > a.rcWork.bottom ? a.rcWork.bottom - p.normal.bottom : 0;
    ::OffsetRect(&p.normal, std::max(dx, a.rcWork.left - p.normal.left), std::max(dy, a.rcWork.top - p.normal.top));
    return true;
}

void WindowPlaces::clear()
{
    end_hold();
    layout_.clear();
    places_.clear();
}

// A held window's place is the one it is held at, not where a reconcile
// happens to find it on its way there (or moved off it, not yet undone).
void WindowPlaces::keep_held()
{
    for (const auto& [h, held] : held_)
        if (places_.count(h))
            places_[h] = held.was;
}

void WindowPlaces::remember(const std::vector<HWND>& windows, bool say)
{
    layout_ = layout_now();
    places_.clear();
    for (HWND h : windows)
    {
        Place p;
        if (!read(h, p))
            continue;
        const RECT read_normal = p.normal;
        if (settle(p) && say)
            dil::log_info("winzee",
                          "places: %p is maximized at (%ld,%ld)-(%ld,%ld) and restored to (%ld,%ld)-(%ld,%ld), another "
                          "monitor: kept as restored to (%ld,%ld)-(%ld,%ld)",
                          (void*)h, p.rect.left, p.rect.top, p.rect.right, p.rect.bottom, read_normal.left, read_normal.top,
                          read_normal.right, read_normal.bottom, p.normal.left, p.normal.top, p.normal.right, p.normal.bottom);
        places_[h] = p;
    }
    keep_held();
    // Each, to read beside what put_back says later.
    if (!say)
        return;
    for (const auto& [h, p] : places_)
    {
        const RECT& r = p.state == State::Minimized ? p.normal : p.rect;
        dil::log_info("winzee", "places: kept %p %s at (%ld,%ld)-(%ld,%ld), restored to (%ld,%ld)-(%ld,%ld)", (void*)h,
                      p.state == State::Minimized ? "minimized, back to" : p.state == State::Maximized ? "maximized" : "normal",
                      r.left, r.top, r.right, r.bottom, p.normal.left, p.normal.top, p.normal.right, p.normal.bottom);
    }
}

void WindowPlaces::note(const std::vector<HWND>& windows)
{
    if (windows.empty() || empty() || !layout_is_back())
        return;
    for (HWND h : windows)
    {
        Place p;
        if (read(h, p))
        {
            settle(p);
            places_[h] = p;
        }
        else
            places_.erase(h);
    }
    keep_held();
}

bool WindowPlaces::forget(HWND hwnd)
{
    return places_.erase(hwnd) != 0;
}

bool WindowPlaces::layout_is_back() const
{
    return !empty() && same(layout_, layout_now());
}

WindowPlaces::Put WindowPlaces::put_one(HWND hwnd, const Place& was)
{
    // Asked, not waited for (SWP_ASYNCWINDOWPOS, WPF_ASYNCWINDOWPLACEMENT):
    // both are answered by the window's own thread, and a hung app's would
    // hold this one.
    constexpr UINT kMove = SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS;
    auto name = [](State st) { return st == State::Minimized ? "minimized" : st == State::Maximized ? "maximized" : "normal"; };
    {
        Place now;
        if (!read(hwnd, now) || now.pid != was.pid)
            return Put::Gone;   // gone, or another window by that handle
        // Minimized since, and it was not: Windows minimizes the windows of a
        // monitor that goes away ("Minimize windows when a monitor is
        // disconnected") and does not always bring them back. Any other
        // change of state is its app's own: left, and said.
        const bool shrunk = now.state == State::Minimized && was.state != State::Minimized;
        if (now.state != was.state && !shrunk)
        {
            dil::log_info("winzee", "places: %p was %s and is %s now: left as it is", (void*)hwnd, name(was.state),
                          name(now.state));
            return Put::Left;
        }
        const bool normal_off = !::EqualRect(&now.normal, &was.normal);
        const bool rect_off   = was.state != State::Minimized && (shrunk || !::EqualRect(&now.rect, &was.rect));
        if (!rect_off && !(normal_off && was.state != State::Normal))
            return Put::Same;

        bool ok = true;
        // Where it is restored to -- all there is to a minimized window; a
        // maximized one is told so it does not jump monitors when restored.
        // A normal window's is its rectangle (below; a snapped one's is left
        // as it is: setting it would un-snap the window).
        if (shrunk || (normal_off && was.state != State::Normal))
        {
            WINDOWPLACEMENT wp{ sizeof wp };
            ::GetWindowPlacement(hwnd, &wp);
            const POINT o       = workspace_origin(hwnd);
            wp.rcNormalPosition = was.normal;
            ::OffsetRect(&wp.rcNormalPosition, -o.x, -o.y);
            wp.flags = (shrunk ? (was.state == State::Maximized ? WPF_RESTORETOMAXIMIZED : 0) : was.flags) |
                       WPF_ASYNCWINDOWPLACEMENT;
            // Neither activates a window already in that state.
            wp.showCmd = now.state == State::Minimized ? SW_SHOWMINNOACTIVE : SW_SHOWMAXIMIZED;
            ok = ::SetWindowPlacement(hwnd, &wp) != FALSE;
            // Back up from minimized, to what it was (maximized: the flag
            // above), behind the windows in front.
            if (ok && shrunk)
                ok = ::ShowWindowAsync(hwnd, SW_SHOWNOACTIVATE) != FALSE;
        }
        if (ok && rect_off)
        {
            const int w = was.rect.right - was.rect.left, h = was.rect.bottom - was.rect.top;
            // Onto another monitor: asked twice. An app that scales itself for
            // the monitor's DPI (WM_DPICHANGED) resizes the rectangle it was
            // just given; the second, with no DPI change left, sets it.
            const RECT& from    = shrunk ? now.normal : now.rect;
            const bool  crosses = ::MonitorFromRect(&from, MONITOR_DEFAULTTONEAREST) !=
                                  ::MonitorFromRect(&was.rect, MONITOR_DEFAULTTONEAREST);
            ok = ::SetWindowPos(hwnd, nullptr, was.rect.left, was.rect.top, w, h, kMove) != FALSE;
            if (ok && crosses)
                ::SetWindowPos(hwnd, nullptr, was.rect.left, was.rect.top, w, h, kMove);
        }
        const DWORD err  = ok ? 0 : ::GetLastError();
        const RECT& from = now.state == State::Minimized ? now.normal : now.rect;
        const RECT& to   = was.state == State::Minimized ? was.normal : was.rect;
        if (ok)
        {
            // Both rectangles, and which was off: "from X to X" was all the
            // log had when only the one it is restored to differed.
            dil::log_info("winzee",
                          "places: %p (%s, was %s) back from (%ld,%ld)-(%ld,%ld) to (%ld,%ld)-(%ld,%ld)%s; restored to "
                          "(%ld,%ld)-(%ld,%ld), kept (%ld,%ld)-(%ld,%ld)",
                          (void*)hwnd, name(now.state), name(was.state), from.left, from.top, from.right, from.bottom, to.left,
                          to.top, to.right, to.bottom, rect_off ? "" : " (in place)", now.normal.left, now.normal.top,
                          now.normal.right, now.normal.bottom, was.normal.left, was.normal.top, was.normal.right,
                          was.normal.bottom);
            return Put::Asked;
        }
        // An elevated app's window takes no placing from this process.
        dil::log_info("winzee", "places: %p (%s) at (%ld,%ld)-(%ld,%ld) could not be put back (error %lu)", (void*)hwnd,
                      name(now.state), from.left, from.top, from.right, from.bottom, err);
        return Put::Refused;
    }
}

int WindowPlaces::put_back()
{
    end_hold();
    int               refused = 0, left = 0;
    std::vector<HWND> asked;
    for (const auto& [hwnd, was] : places_)
    {
        switch (put_one(hwnd, was))
        {
        case Put::Asked: asked.push_back(hwnd); break;
        case Put::Refused: ++refused; break;
        case Put::Left: ++left; break;
        default: break;
        }
    }
    dil::log_info("winzee", "places: the monitors are back as they were: %zu of %zu window(s) put back, %d refused, %d left",
                  asked.size(), places_.size(), refused, left);
    hold(asked);
    return static_cast<int>(asked.size());
}

namespace {
WindowPlaces* g_holding = nullptr;   // the one whose hooks are set (frame thread)
}

void WindowPlaces::end_hold()
{
    for (HWINEVENTHOOK h : hold_hooks_)
        ::UnhookWinEvent(h);
    hold_hooks_.clear();
    held_.clear();
    if (g_holding == this)
        g_holding = nullptr;
}

void WindowPlaces::hold(const std::vector<HWND>& asked)
{
    std::vector<DWORD> threads;
    for (HWND h : asked)
    {
        DWORD       pid = 0;
        const DWORD tid = ::GetWindowThreadProcessId(h, &pid);
        if (!tid)
            continue;
        held_[h].was = places_[h];
        held_[h].up  = !::IsIconic(h);
        if (std::find(threads.begin(), threads.end(), tid) != threads.end())
            continue;   // several windows of one thread: hooked once
        threads.push_back(tid);
        // Its moves; and CAPTURESTART (a mouse press in it) through
        // MOVESIZESTART (a drag): the user's own.
        const HWINEVENTHOOK hooks[] = {
            ::SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, &on_hold_event, pid, tid,
                              WINEVENT_OUTOFCONTEXT),
            ::SetWinEventHook(EVENT_SYSTEM_CAPTURESTART, EVENT_SYSTEM_MOVESIZESTART, nullptr, &on_hold_event, pid, tid,
                              WINEVENT_OUTOFCONTEXT),
        };
        for (HWINEVENTHOOK hook : hooks)
            if (hook)
                hold_hooks_.push_back(hook);
    }
    if (held_.empty())
        return;
    held_at_  = ::GetTickCount64();
    g_holding = this;
}

void CALLBACK WindowPlaces::on_hold_event(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG obj, LONG child, DWORD, DWORD)
{
    if (g_holding && hwnd)
        g_holding->hold_event(event, hwnd, obj, child);
}

// Out of context: from this thread's message loop, not inside the move.
void WindowPlaces::hold_event(DWORD event, HWND hwnd, LONG obj, LONG child)
{
    // Over: found at the first event after (these threads tell their caret's
    // and their windows' moves all the time), with no timer of its own.
    const ULONGLONG since = ::GetTickCount64() - held_at_;
    if (since > kHoldMs)
    {
        end_hold();
        return;
    }
    auto taken = [&](HWND h, const char* how) {
        if (held_.erase(h))
            dil::log_info("winzee", "places: %p %s %llu ms after it was put back: its user's from now on", (void*)h, how, since);
        if (held_.empty())
            end_hold();
    };
    // A press of the mouse in the window (capture may go to a child): the
    // user is at it, and a change that follows is theirs.
    if (event == EVENT_SYSTEM_CAPTURESTART)
    {
        taken(::GetAncestor(hwnd, GA_ROOT), "was clicked");
        return;
    }
    const auto it = held_.find(hwnd);
    if (it == held_.end() || obj != OBJID_WINDOW || child != CHILDID_SELF)
        return;
    if (event == EVENT_SYSTEM_MOVESIZESTART)
    {
        taken(hwnd, "was dragged");
        return;
    }
    if (event != EVENT_OBJECT_LOCATIONCHANGE)
        return;   // CAPTUREEND, between the two in the hooked range
    // Moved with Win held: the user's own Win+Shift+Arrow or Win+Arrow, which
    // no MOVESIZESTART comes before (as pins.cpp's hold).
    if ((::GetAsyncKeyState(VK_LWIN) & 0x8000) || (::GetAsyncKeyState(VK_RWIN) & 0x8000))
    {
        taken(hwnd, "was moved with the Win key");
        return;
    }
    // Minimized after the pass: by its user (its button on the bar, with no
    // press in the window itself). Windows minimizes as a monitor goes, which
    // is before the pass -- bringing it up again here would undo the user.
    // Not one still on its way up from the pass (asked, not waited for).
    if (it->second.was.state != State::Minimized)
    {
        if (!::IsIconic(hwnd))
            it->second.up = true;
        else if (it->second.up)
        {
            taken(hwnd, "was minimized");
            return;
        }
        else
            return;
    }
    // Its own way back tells moves too: nothing is asked for those (Same).
    switch (put_one(hwnd, it->second.was))
    {
    case Put::Asked:
        ++it->second.asks;
        dil::log_info("winzee", "places: %p was off its place %llu ms after it was put back: asked again (%d of %d)", (void*)hwnd,
                      since, it->second.asks, kHoldAsks);
        if (it->second.asks < kHoldAsks)
            return;
        [[fallthrough]];   // not fought over any longer
    case Put::Refused:
    case Put::Left:
    case Put::Gone:
        held_.erase(it);
        if (held_.empty())
            end_hold();
        break;
    default:
        break;
    }
}

} // namespace engine
} // namespace wz
