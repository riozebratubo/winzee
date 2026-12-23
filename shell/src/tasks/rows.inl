// A bar's state, a window's row, and a click's timing for shell.log.
//
// A part of src/tasks.cpp, included there inside namespace wz::tasks: not a
// translation unit of its own. It sees what the parts before it declare
// (src/tasks.cpp lists them in order).

namespace {

using engine::TrackedWindow;
using engine::WindowTracker;

struct Bar
{
    std::string                              screen;
    std::unique_ptr<dil::VecModel<ui::TaskRow>> rows;
    bool                                     shownNone = false;   // logged: it shows none of the windows
    // Buttons coming and going, drawn (animateButtonOpenClose): only once the
    // bar has had buttons -- its first ones (the shell starting, a monitor
    // plugged in) just appear. `arrivals`: the last batch of rows that came,
    // growing in (TaskArrival). `ghosts`: the last batch that went, shrinking
    // away where they were (TaskGhost).
    bool                                            filled = false;
    std::unique_ptr<dil::VecModel<ui::TaskArrival>> arrivals;
    std::unique_ptr<dil::VecModel<ui::TaskGhost>>   ghosts;
    // The ghosts' copies of their buttons' pictures (engine::ghost_icon_source),
    // let go with the ghosts.
    std::vector<int>                              ghostIcons;
};

std::map<std::string, Bar> g_bars;
bool                       g_started = false;
bool                       g_unseen  = false;   // the session locked or the displays off (on_session_lock)

std::string key_of(HWND hwnd) { return std::to_string((unsigned long long)(uintptr_t)hwnd); }

HWND hwnd_of(const std::string& key)
{
    return (HWND)(uintptr_t)strtoull(key.c_str(), nullptr, 10);
}

// What apps said through ITaskbarList3 (winzee.dll's task band), per window.
struct Info
{
    uint32_t state = 0;
    uint32_t value = 0;
    uint32_t gen   = 0;
    bool     overlay = false;
    uint32_t hold  = 0;   // bumped by each record that is no end of progress: an end held back (kProgressHoldMs) is still due when it matches
    bool     ending = false;   // an end of progress is held back now
};
std::map<uint32_t, Info> g_info;   // frame thread
// Info::hold's numbers, one sequence for every window: an entry is dropped
// once it holds nothing, and a new one's count starting over could match a
// stale held end of the old one's.
uint32_t g_hold_seq = 0;

// File Explorer ends a copy's progress for a moment between files (TBPF_
// NOPROGRESS, then a new state): the bar blinked (HeMiDock found it). An end
// of progress is shown only once no new progress came for this long; one
// that came back meanwhile never showed it.
constexpr int kProgressHoldMs = 2000;

// Overlay pictures, read by the provider on DIL's worker.
struct Pixels
{
    std::vector<uint8_t> rgba;
    int                  w = 0, h = 0;
};
std::mutex                    g_overlays_lock;
std::map<uint32_t, Pixels>    g_overlays;

bool provide_overlay(const char* id, int, int, std::vector<uint8_t>& rgba, int& width, int& height)
{
    const uint32_t              hwnd = (uint32_t)strtoul(id, nullptr, 10);
    std::lock_guard<std::mutex> lock(g_overlays_lock);
    auto                        it = g_overlays.find(hwnd);
    if (it == g_overlays.end() || it->second.rgba.empty())
        return false;
    rgba   = it->second.rgba;
    width  = it->second.w;
    height = it->second.h;
    return true;
}

// The button Win+T is on (its key), "" none.
std::string g_chosen;

// ---- A click's timing, to shell.log (a click on a button looked
// more than half a second late to light). activate() notes the click, how
// old its input was when the handler ran (GetMessageTime) and how long the
// call took; refresh_all() notes when the button shows the result (lit, or
// minimized). Switched off once the cause was found; 1 logs it again.
//
// The lines it writes:
//   "tasks: click on X (bring forward | minimize): input N ms old at the
//   handler, the call took N ms, the button lit | dimmed N ms after the call
//   began" -- "input" is approximate (the thread's last message time);
//   "the call" is SwitchToThisWindow or the SC_MINIMIZE post; "lit" is when
//   the tracker's state reached the rows (refresh_all).
//   "tasks: click on X: not in front when SwitchToThisWindow returned (Y is)"
//   -- normal: the switch is asynchronous, the foreground follows ~20 ms on.
//
// What it found: handler to lit 20-34 ms, the call
// ~1 ms, no ForegroundStaging (a click is no Alt+Tab). The half second was
// the button's colour: hover took precedence over active, so a clicked
// button looked unlit until the pointer left it (fixed in taskbutton.dil and
// stackitem.dil).
#ifndef WZ_SWITCH_DIAGNOSTICS
#define WZ_SWITCH_DIAGNOSTICS 0
#endif
#if WZ_SWITCH_DIAGNOSTICS
struct ClickTrace
{
    HWND                                  hwnd     = nullptr;
    bool                                  minimize = false;
    bool                                  pending  = false;
    long                                  input_ms = 0;
    double                                call_ms  = 0;
    std::chrono::steady_clock::time_point t0;
};
ClickTrace g_click;

double ms_since(std::chrono::steady_clock::time_point t)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

void check_click()
{
    if (!g_click.pending)
        return;
    const TrackedWindow* w       = WindowTracker::instance().find(g_click.hwnd);
    const double         elapsed = ms_since(g_click.t0);
    if (!w)
    {
        g_click.pending = false;
        return;
    }
    const bool done = g_click.minimize ? w->minimized : w->active;
    if (done || elapsed > 5000.0)
    {
        dil::log_info("winzee",
                      "tasks: click on %p (%s): input %ld ms old at the handler, the call took %.1f ms, the button %s "
                      "%.0f ms after the call began",
                      (void*)g_click.hwnd, g_click.minimize ? "minimize" : "bring forward", g_click.input_ms,
                      g_click.call_ms, done ? (g_click.minimize ? "dimmed" : "lit") : "still not showing it",
                      elapsed);
        g_click.pending = false;
    }
}
#endif // WZ_SWITCH_DIAGNOSTICS

ui::TaskRow row_of(const TrackedWindow& w)
{
    ui::TaskRow r;
    r.key       = key_of(w.hwnd);
    r.title     = store::narrow(w.title);
    r.icon      = engine::window_icon_source(w.hwnd, w.iconGen);
    r.active    = w.active;
    r.minimized = w.minimized;
    r.flashing  = w.flashing;
    r.chosen    = !g_chosen.empty() && r.key == g_chosen;
    auto it = g_info.find((uint32_t)(uintptr_t)w.hwnd);
    if (it != g_info.end())
    {
        r.progressState = (ui::Progress)it->second.state;
        // The task band's value is the app's done/total scaled to 0..65534
        // (RetroBar reads it so).
        r.progress = std::min(1.0, it->second.value / 65534.0);
        if (it->second.overlay)
            r.overlay = "image://wzoverlay/" + std::to_string(it->first) + "/" + std::to_string(it->second.gen);
    }
    return r;
}

// Each button's place on a bar (dp within the bar window, its ratio), for
// HSHELL_GETMINRECT: key -> screen -> place. A bar's entries for windows it
// no longer shows are dropped as its rows are made (refresh_bar): a closed
// window's, or one moved to another monitor's -- else they piled up for the
// life of the shell, and a reused HWND or a moved window took a stale place.
struct Place
{
    double x = 0, y = 0, w = 0, h = 0, ratio = 1;
};

// Pixels per dp for a place on `bar`: as the bar said it, else the bar
// window's own DPI -- as the tray's places are worked out (tray.cpp
// send_places). A place with no ratio was taken at 96 DPI here alone, and on
// a scaled monitor a window minimized toward a point short of its button.
double scale_of(const Place& p, HWND bar)
{
    if (p.ratio > 0)
        return p.ratio;
    const UINT dpi = bar ? ::GetDpiForWindow(bar) : 0;
    return dpi ? dpi / 96.0 : 1.0;
}
std::map<std::string, std::map<std::string, Place>> g_places;
bool                                                g_places_due = false;

// Monitor names (Screen.name) by handle, for one refresh: GetMonitorInfo once
// per monitor, not once per window per bar.
using MonitorNames = std::map<HMONITOR, std::string>;

const std::string& name_of(MonitorNames& names, HMONITOR m)
{
    auto it = names.find(m);
    if (it == names.end())
        it = names.emplace(m, store::narrow(engine::monitor_name(m))).first;
    return it->second;
}
