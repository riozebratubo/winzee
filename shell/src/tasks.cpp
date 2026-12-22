#include "src/tasks.h"

#include "src/link.h"
#include "src/bar_window.h"
#include "src/clock.h"
#include "src/end_task_setting.h"
#include "src/thumbs.h"
#include "src/tray.h"

#include "src/pins.h"

#include "src/engine/path_util.h"   // IsQuickLocalPath (the saved order's gone apps)
#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/model_sync.h"
#include "src/saved_order.h"
#include "src/settings.h"
#include "src/store.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include <objbase.h>
#include <appmodel.h>   // GetApplicationUserModelId (End task)
#include <shellapi.h>
#include <shobjidl.h>
#include <propsys.h>
#include <propkey.h>

namespace wz {
namespace tasks {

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
        // (RetroBar reads it so; tools\progressprobe shows it).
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

// ---- The buttons' order (reorderTaskButtons, keepAppOrder)
//
// With reorderTaskButtons the bars show the windows in g_order, not in the
// tracker's order: a window the tracker lists again elsewhere (Explorer
// restarted, a window hidden and shown) keeps its button's place. One order
// for every bar; each shows its own windows of it.
std::vector<HWND> g_order;

// Each window's app: its AppUserModelID when it has one (a packaged app's,
// or one an app set on its window), else its exe's path in lower case. An ID
// found is kept for the window's life (a property store each read).
std::unordered_map<HWND, std::string> g_apps;

// A window that had no ID when last asked: what it was then -- its title,
// icon generation and whether it was in front -- and the exe-based answer.
// Asked again (its window only) once any of them changed, never on every
// refresh. An app may set its window's ID after showing it, and Windows says
// nothing when it does: no shell hook message, no WinEvent for the window
// (tools/aumid-change-probe.ps1). Read once at first sight, its
// windows went by their exe for good -- another profile's pin stepped aside
// for them, Win+digit went to them. A packaged app's frame before its
// content came in is one of these too (its content's ID comes onto it, and
// retitles it). Its process is asked only at first sight: a process's
// package identity never changes.
struct Unsure
{
    std::wstring title;
    uint32_t     iconGen = 0;
    bool         active  = false;
    std::string  app;
    // When it was last asked (GetTickCount64), and whether an ask held back
    // since is still owed (app_of).
    ULONGLONG    askedAt = 0;
    bool         owed    = false;
};
std::unordered_map<HWND, Unsure> g_unsure;

// A window with no ID is asked again at most once in kAskGapMs, the last ask
// always made: each is a read of its property store on the frame thread, and
// a busy title asked as often as it moved.
constexpr ULONGLONG kAskGapMs = 300;
void refresh_soon();   // below
std::string app_of(HWND hwnd);

// Bumped whenever a window's app (app_of's answer) is new or another one:
// what the pins' stepping aside and the saved order depend on (refresh_all).
uint32_t g_app_gen = 0;

std::wstring process_aumid(DWORD pid);   // below, with End task's helpers

// A window's app by its program, when it has no ID: the exe's path in lower
// case -- its app's, for a helper's window (TrackedWindow::app_exe): it goes
// by that app's buttons and keeps that app's place. (Also the key an older
// build gave every window: seed_order.)
std::string program_key(const TrackedWindow& w)
{
    std::wstring exe = w.app_exe.empty() ? w.exe : w.app_exe;
    for (auto& c : exe)
        c = (wchar_t)towlower(c);
    return store::narrow(exe);
}

std::string app_of(const TrackedWindow& w)
{
    auto it = g_apps.find(w.hwnd);
    if (it != g_apps.end())
        return it->second;
    const auto unsure = g_unsure.find(w.hwnd);
    if (unsure != g_unsure.end() && unsure->second.title == w.title && unsure->second.iconGen == w.iconGen &&
        unsure->second.active == w.active)
        return unsure->second.app;
    // Asked a moment ago: what it was then, and asked once more when the gap
    // is over -- its app another one by then, the bars are made again (its
    // place, its pin).
    const ULONGLONG tick = ::GetTickCount64();
    if (unsure != g_unsure.end() && tick - unsure->second.askedAt < kAskGapMs)
    {
        if (!unsure->second.owed)
        {
            unsure->second.owed = true;
            const HWND      hwnd = w.hwnd;
            const ULONGLONG left = kAskGapMs - (tick - unsure->second.askedAt);
            dil::after((int)left + 1, [hwnd] {
                auto u = g_unsure.find(hwnd);
                if (u == g_unsure.end())
                    return;
                u->second.owed           = false;
                const std::string before = u->second.app;
                if (app_of(hwnd) != before)
                    refresh_soon();
            });
        }
        return unsure->second.app;
    }
    const bool      first = unsure == g_unsure.end();
    std::wstring    id;
    IPropertyStore* ps = nullptr;
    if (SUCCEEDED(::SHGetPropertyStoreForWindow(w.hwnd, IID_PPV_ARGS(&ps))) && ps)
    {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(ps->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
            id = pv.pwszVal;
        PropVariantClear(&pv);
        ps->Release();
    }
    // None on the window: its process's package identity. A packaged desktop
    // app (Windows Terminal) puts its ID on its process only -- it went by its
    // exe under WindowsApps, so its shell:AppsFolder pin never stepped aside,
    // Win+digit started a second copy, and "Pin to taskbar" pinned that exe
    // (tools\window-aumid.ps1 shows both). Not for a
    // packaged app's frame: ApplicationFrameHost has none of its own, and its
    // content's ID comes onto the frame (asked again below). At first sight
    // only (Unsure).
    if (id.empty() && first)
    {
        static const std::wstring kHost = L"applicationframehost.exe";
        std::wstring              low   = w.exe;
        for (auto& c : low)
            c = (wchar_t)towlower(c);
        const bool frame = low.size() >= kHost.size() && low.compare(low.size() - kHost.size(), kHost.size(), kHost) == 0;
        if (!frame)
        {
            DWORD pid = 0;
            ::GetWindowThreadProcessId(w.hwnd, &pid);
            if (pid)
                id = process_aumid(pid);
        }
    }
    std::string app;
    if (!id.empty())
        app = "aumid:" + store::narrow(id);
    else
    {
        app = program_key(w);
        // No ID yet: asked again as the window changes (Unsure).
        if (first || unsure->second.app != app)
            ++g_app_gen;
        const bool owed = !first && unsure->second.owed;
        g_unsure[w.hwnd] = Unsure{ w.title, w.iconGen, w.active, app, tick, owed };
        return app;
    }
    ++g_app_gen;
    if (!first)
        dil::log_info("winzee", "tasks: window %s took its app ID %s after it showed", key_of(w.hwnd).c_str(),
                      app.c_str());
    g_unsure.erase(w.hwnd);
    g_apps[w.hwnd] = app;
    return app;
}

std::string app_of(HWND hwnd)
{
    const TrackedWindow* w = WindowTracker::instance().find(hwnd);
    return w ? app_of(*w) : std::string();
}

// The saved order of apps (store::task_order) as ranks, read once.
std::unordered_map<std::string, int> g_ranks;
bool                                 g_ranks_read = false;

int rank_of(const std::string& app)
{
    if (!g_ranks_read)
    {
        g_ranks_read = true;
        g_ranks.clear();
        int r = 0;
        for (const auto& k : store::task_order())
            g_ranks.emplace(k, r++);
    }
    auto it = g_ranks.find(app);
    return it == g_ranks.end() ? -1 : it->second;
}

// A window new to g_order: at the end; with keepAppOrder, after its app's
// last button, else (its app saved) before the first button of an app saved
// after it.
void place_new(const TrackedWindow& w)
{
    if (ui::Cfg::keepAppOrder())
    {
        const std::string app = app_of(w);
        for (size_t i = g_order.size(); i-- > 0;)
            if (app_of(g_order[i]) == app)
            {
                g_order.insert(g_order.begin() + (ptrdiff_t)i + 1, w.hwnd);
                return;
            }
        const int r = rank_of(app);
        if (r >= 0)
            for (size_t i = 0; i < g_order.size(); ++i)
                if (rank_of(app_of(g_order[i])) > r)
                {
                    g_order.insert(g_order.begin() + (ptrdiff_t)i, w.hwnd);
                    return;
                }
    }
    g_order.push_back(w.hwnd);
}

// ---- Stacks (stackTaskButtons; needs reorderTaskButtons, by which they are made)
//
// A task button dragged onto the middle of another stacks them
// (user request): the bar shows the stack's first window's button; hovered,
// a column of the others grows out of it, glued to the bar (taskbutton.dil).
// A stack is a run of windows next to each other in g_order, each marked with
// the stack's id: moving the stack's button moves the run, breaking the stack
// forgets the ids -- its buttons spread where it was, in its order. A stack
// lives as long as two of its windows do; nothing is saved.
std::unordered_map<HWND, int> g_stackOf;   // window -> its stack's id
int                           g_nextStack = 1;
// Each stack's column: its windows after the first (Tasks.stack_rows). Kept
// for the life of the shell: a bar's binding holds the pointer.
std::map<int, std::unique_ptr<dil::VecModel<ui::TaskRow>>> g_stackRows;

bool stacks_on() { return ui::Cfg::reorderTaskButtons() && ui::Cfg::stackTaskButtons(); }

// stackStyle 1 (the default, user's choice): a stack's button on
// the bar stands for the stack -- a stack glyph and the title of the window
// of it last in front; a click opens the column, which holds every window.
// 0: the button is the stack's first window's, the column the others.
bool stack_buttons() { return ui::Cfg::stackStyle() == ui::StackStyle::StackButton; }

// Each stack's window last in front (for its stack button's title).
std::unordered_map<int, HWND> g_stackLast;

// Each stack's button's identity on the bars (sync_rows): the key it had as
// the stack was first shown, kept while the stack lives. Its key is its first
// window's, and that one closing re-keyed it: the bar made the button again,
// and a column open on it closed. Matched by its anchor,
// the row is the same one with a new key. The button the stack was made on
// keeps its delegate too (its anchor is that button's key).
std::unordered_map<int, std::string> g_stackAnchor;

// A stack left with one window (the others closed, or popped out of it) is
// no stack any more -- but on the bars it is still that one button, which the
// window left takes over. Kept for the refresh that follows (normalize_stacks
// notes them, refresh_all forgets them): the gone stack's anchor by its id
// (the row the bars still hold names the stack), and the same anchor by the
// key of the window left (its new row names no stack). Without them the two
// were different rows: a stack of two whose first window closed shrank its
// button away and grew the other window's in at the same place, and its
// delegate was made anew -- what g_stackAnchor already spares a stack of
// three or more.
std::unordered_map<int, std::string>         g_dissolved;   // stack id -> the anchor it had
std::unordered_map<std::string, std::string> g_heirs;       // the window left's key -> that anchor

// What makes a bar's row the same row from one refresh to the next: its key,
// or -- a stack's button -- its stack's anchor (a stack just gone: the one it
// had, which the window left of it answers to as well). One rule for the rows
// (sync_rows) and for which buttons came and went (mark_comings_and_goings).
std::string row_identity(const ui::TaskRow& r)
{
    if (r.stack)
    {
        if (auto a = g_stackAnchor.find(r.stack); a != g_stackAnchor.end())
            return a->second;
        if (auto d = g_dissolved.find(r.stack); d != g_dissolved.end())
            return d->second;
    }
    else if (auto h = g_heirs.find(r.key); h != g_heirs.end())
        return h->second;
    return r.key;
}

int stack_of(HWND h)
{
    auto it = g_stackOf.find(h);
    return it == g_stackOf.end() ? 0 : it->second;
}

// A stack's windows, in their order.
std::vector<HWND> members_of(int id)
{
    std::vector<HWND> out;
    if (id)
        for (HWND h : g_order)
            if (stack_of(h) == id)
                out.push_back(h);
    return out;
}

// What a button on the bar stands for: a stack's windows, or the window.
std::vector<HWND> block_of(HWND h)
{
    const int id = stack_of(h);
    return id ? members_of(id) : std::vector<HWND>{ h };
}

size_t order_index(HWND h)
{
    return (size_t)(std::find(g_order.begin(), g_order.end(), h) - g_order.begin());
}

void erase_from_order(const std::vector<HWND>& hs)
{
    g_order.erase(std::remove_if(g_order.begin(), g_order.end(),
                                 [&](HWND h) { return std::find(hs.begin(), hs.end(), h) != hs.end(); }),
                  g_order.end());
}

// The stacks kept right: closed windows out, a stack of one no stack, and each
// stack's windows together where its first one is (a window placed between
// them -- keepAppOrder's -- goes after the run).
void normalize_stacks()
{
    if (!stacks_on())
    {
        g_stackOf.clear();
        g_stackAnchor.clear();
        return;
    }
    const std::unordered_set<HWND> live(g_order.begin(), g_order.end());
    std::unordered_map<int, int>   count;
    for (auto it = g_stackOf.begin(); it != g_stackOf.end();)
    {
        if (!live.count(it->first))
            it = g_stackOf.erase(it);
        else
        {
            ++count[it->second];
            ++it;
        }
    }
    // A stack left with one window: its button is that window's from now on
    // (g_dissolved, g_heirs). The window answers to the anchor only when it
    // is not the anchor itself and the anchor's own window is gone: one that
    // is still open (popped out of the stack) has a row of its own by that key.
    for (const auto& [h, id] : g_stackOf)
        if (count[id] == 1)
            if (auto a = g_stackAnchor.find(id); a != g_stackAnchor.end())
            {
                g_dissolved[id] = a->second;
                if (a->second != key_of(h) && !WindowTracker::instance().find(hwnd_of(a->second)))
                    g_heirs[key_of(h)] = a->second;
            }
    for (auto it = g_stackOf.begin(); it != g_stackOf.end();)
        it = count[it->second] < 2 ? g_stackOf.erase(it) : std::next(it);
    // A gone stack's last window forgotten.
    for (auto it = g_stackLast.begin(); it != g_stackLast.end();)
        it = count[it->first] < 2 ? g_stackLast.erase(it) : std::next(it);
    for (auto it = g_stackAnchor.begin(); it != g_stackAnchor.end();)
        it = count[it->first] < 2 ? g_stackAnchor.erase(it) : std::next(it);
    std::vector<HWND>       order;
    std::unordered_set<int> placed;
    order.reserve(g_order.size());
    for (HWND h : g_order)
    {
        const int id = stack_of(h);
        if (!id)
            order.push_back(h);
        else if (placed.insert(id).second)
            for (HWND m : g_order)
                if (stack_of(m) == id)
                    order.push_back(m);
    }
    g_order = std::move(order);
}

// ---- An app's windows combined by themselves (combineTaskButtons)
//
// Windows' "combine taskbar buttons", with the stacks there already are: each
// app's windows (app_of) are given a stack of their app's own as the order is
// brought up to date -- made again from the windows each time, so a window
// that opens, closes or takes another app ID is where it belongs with nothing
// to undo. Stacks made by hand (a drag) are the user's: their windows are
// left where they are. So is a window taken out of its app's stack by hand
// (dragged out of the column, popped, the stack broken): it stays out
// (g_loose) until it is dragged back or the setting is switched.
//
// "When the bar is full" (combineWhen): only while a bar has more buttons
// than fit at their narrowest -- counted with nothing combined, against what
// each bar says fits (bar_fits), which does not depend on how many buttons
// there are: combining does not change the answer back.
std::unordered_map<std::string, int> g_autoStacks;   // app -> its automatic stack's id
std::unordered_set<int>              g_autoIds;      // ...those ids
std::unordered_set<HWND>             g_loose;        // taken out of its app's stack by hand
std::map<std::string, int>           g_fits;         // Screen.name -> the buttons that fit on its bar (0: no bar up)

bool is_auto_stack(int id) { return id && g_autoIds.count(id) != 0; }

// ---- Windows away for a while
//
// A window may leave the tracker and still be open: its virtual desktop left
// (without showAllDesktops), hidden to the tray. It left g_order with that,
// and came back as a new one -- every switch of desktops and back undid the
// order the user had dragged the buttons into, and took their stacks apart.
// Its place is kept now, and the stack made by hand it
// was in. Nothing is kept while no window is away.
//
// Every window's place, those away among the ones shown: g_order as it stands
// with each one away after what it came after.
std::vector<HWND>             g_row;
// The stack made by hand each was in as one of its windows left (the ones that
// stayed too: a stack of two left with one is none until the other is back).
std::unordered_map<HWND, int> g_awayStack;
// Each one's app as it left: a packaged app's frame may come back as another
// app's (ApplicationFrameHost keeps them), which is a new window to the bar.
std::unordered_map<HWND, std::string> g_awayApp;

bool keeps_place(HWND h) { return std::find(g_row.begin(), g_row.end(), h) != g_row.end(); }

// g_order is about to lose the windows not in `live`: those still open noted.
void note_away(const std::unordered_set<HWND>& live)
{
    bool leaving = false;
    for (HWND h : g_order)
    {
        if (live.count(h) || !::IsWindow(h))
            continue;
        leaving = true;
        // (Not app_of: the tracker no longer has it. Its answer is still kept.)
        if (const auto a = g_apps.find(h); a != g_apps.end())
            g_awayApp[h] = a->second;
        else if (const auto u = g_unsure.find(h); u != g_unsure.end())
            g_awayApp[h] = u->second.app;
        const int id = stack_of(h);
        if (id && !is_auto_stack(id))   // (an app's own is made again by itself)
            for (const auto& [m, s] : g_stackOf)
                if (s == id)
                    g_awayStack[m] = id;
    }
    if (!leaving && g_row.empty())
        return;
    std::vector<HWND> row;
    for (HWND h : g_order)
        if (live.count(h) || ::IsWindow(h))
            row.push_back(h);
    std::unordered_set<HWND> in(row.begin(), row.end());
    size_t                   at = 0;   // after the one before it in the old row
    for (HWND h : g_row)
    {
        if (in.count(h))
        {
            at = (size_t)(std::find(row.begin(), row.end(), h) - row.begin()) + 1;
            continue;
        }
        if (!::IsWindow(h))
            continue;
        row.insert(row.begin() + (ptrdiff_t)at, h);
        in.insert(h);
        ++at;
    }
    g_row = std::move(row);
}

// Destroyed, or another app's window by now: its place is not kept.
void away_gone(HWND h)
{
    if (g_row.empty())
        return;
    g_row.erase(std::remove(g_row.begin(), g_row.end(), h), g_row.end());
    g_awayStack.erase(h);
    g_awayApp.erase(h);
}

// A window the tracker lists again: back after the nearest one before it that
// is shown, else before the nearest after it; and in its stack, once another
// of that stack is shown too. False: it was not away.
bool place_back(const TrackedWindow& w)
{
    const HWND h = w.hwnd;
    if (!keeps_place(h))
        return false;
    // Read first: it may ask the window's property store, and nothing here is
    // held across that.
    const std::string app = app_of(w);
    if (const auto a = g_awayApp.find(h); a != g_awayApp.end() && a->second != app)
    {
        away_gone(h);
        return false;
    }
    const auto me = std::find(g_row.begin(), g_row.end(), h);
    if (me == g_row.end())
        return false;
    if (const auto s = g_awayStack.find(h); s != g_awayStack.end() && stacks_on())
    {
        const int id = s->second;
        for (const auto& [m, kept] : g_awayStack)
            if (m != h && kept == id && order_index(m) < g_order.size() && (!stack_of(m) || stack_of(m) == id))
            {
                g_stackOf[m] = id;
                g_stackOf[h] = id;
            }
    }
    for (auto p = me; p != g_row.begin();)
        if (const size_t at = order_index(*--p); at < g_order.size())
        {
            g_order.insert(g_order.begin() + (ptrdiff_t)at + 1, h);
            return true;
        }
    for (auto n = std::next(me); n != g_row.end(); ++n)
        if (const size_t at = order_index(*n); at < g_order.size())
        {
            g_order.insert(g_order.begin() + (ptrdiff_t)at, h);
            return true;
        }
    g_order.push_back(h);
    return true;
}

// Every window back: nothing to keep.
void forget_away_when_back()
{
    if (!g_row.empty() &&
        std::all_of(g_row.begin(), g_row.end(), [](HWND h) { return order_index(h) < g_order.size(); }))
    {
        g_row.clear();
        g_awayStack.clear();
        g_awayApp.clear();
    }
}

std::unordered_set<std::string> live_screens();   // below

// A bar has more buttons than fit, were nothing combined by itself: a window
// each, a hand-made stack one (called with the automatic stacks taken apart).
// Only the bars of monitors there are now: a name Windows no longer uses (a
// monitor unplugged, the DISPLAYn names given out again after a wake) keeps
// the fit its bar last told, and every window was counted against it.
// `live`: live_screens(), as the caller has it this refresh.
bool a_bar_is_full(const std::unordered_set<std::string>& live)
{
    const bool   only_here = ui::Cfg::showCurrentMonitorAppsOnly() && ui::Cfg::taskbarMonitorMode() == ui::MonitorMode::EveryMonitor;
    MonitorNames names;
    for (const auto& [screen, fits] : g_fits)
    {
        if (fits <= 0 || !live.count(screen))
            continue;
        int                     buttons = 0;
        std::unordered_set<int> stacks;
        for (HWND h : g_order)
        {
            const TrackedWindow* w = WindowTracker::instance().find(h);
            if (!w || (only_here && name_of(names, w->monitor) != screen))
                continue;
            const int id = stack_of(h);
            if (!id || stacks.insert(id).second)
                ++buttons;
        }
        if (buttons > fits)
            return true;
    }
    return false;
}

// `screens`: the monitors there are, when the caller has read them this
// refresh (refresh_all); null: read here, and only when "when the bar is
// full" asks.
void auto_combine(const std::unordered_set<std::string>* screens)
{
    // Out of their automatic stacks first: what follows is made from the
    // windows as they are now.
    for (auto it = g_stackOf.begin(); it != g_stackOf.end();)
        it = g_autoIds.count(it->second) ? g_stackOf.erase(it) : std::next(it);
    const bool wanted = stacks_on() && ui::Cfg::combineTaskButtons();
    if (!wanted)
    {
        // Their ids forgotten (the anchors go with the stacks: normalize_stacks).
        g_loose.clear();
        g_autoStacks.clear();
        g_autoIds.clear();
        return;
    }
    // Not full: nothing combined, but each app keeps its stack's id for when
    // the bar is full again. Forgotten here, every switch between full and
    // not full made new ids, and each stack shown leaves a model of its rows
    // behind for the life of the shell (g_stackRows).
    if (ui::Cfg::combineWhen() == ui::CombineWhen::WhenFull &&
        !(screens ? a_bar_is_full(*screens) : a_bar_is_full(live_screens())))
        return;
    const std::unordered_set<HWND> live(g_order.begin(), g_order.end());
    for (auto it = g_loose.begin(); it != g_loose.end();)
        it = live.count(*it) || keeps_place(*it) ? std::next(it) : g_loose.erase(it);
    // Each app's windows, in the bar's order: not those in a stack made by
    // hand, nor those taken out by hand.
    std::vector<std::string>                           apps;
    std::unordered_map<std::string, std::vector<HWND>> of_app;
    for (HWND h : g_order)
    {
        if (g_stackOf.count(h) || g_loose.count(h))
            continue;
        const std::string app = app_of(h);
        if (app.empty())
            continue;
        auto [it, fresh] = of_app.try_emplace(app);
        if (fresh)
            apps.push_back(app);
        it->second.push_back(h);
    }
    for (const std::string& app : apps)
    {
        const std::vector<HWND>& windows = of_app[app];
        auto                     known   = g_autoStacks.find(app);
        if (windows.size() < 2 && known == g_autoStacks.end())
            continue;
        const int id = known != g_autoStacks.end() ? known->second : g_nextStack++;
        for (HWND h : windows)
            g_stackOf[h] = id;
        // Down to one window: marked once more, so normalize_stacks sees the
        // stack go and hands its button to the window left; a later pair of
        // the app's windows is a new stack.
        if (windows.size() < 2)
            g_autoStacks.erase(known);
        else if (known == g_autoStacks.end())
            g_autoStacks.emplace(app, id);
    }
    // An app with no window left to combine has no stack.
    for (auto it = g_autoStacks.begin(); it != g_autoStacks.end();)
        it = of_app.count(it->first) ? std::next(it) : g_autoStacks.erase(it);
    g_autoIds.clear();
    for (const auto& [app, id] : g_autoStacks)
        g_autoIds.insert(id);
}

// ---- The order kept across the shell's restarts
//
// The windows outlive the shell (a rebuild, "Restart Winzee", an Explorer
// restart): its order and stacks did not -- three Terminal windows came back
// in Windows' order. Saved in winzee.db's meta, one window a
// line, "<hwnd>\t<app>\t<stack id>", whenever it changes; read back once, at
// the first refresh with windows. A line counts only if that window is open
// and still its app's: a handle Windows gave out again (after a reboot) is
// another window.
constexpr const char* kOrderMeta = "tasks.order";
bool        g_seeded = false;
std::string g_savedOrder;

void seed_order()
{
    g_seeded = true;
    const std::string saved = store::meta(kOrderMeta);
    g_savedOrder            = saved;
    std::unordered_map<int, int> stackIds;   // saved id -> this run's
    // A window saved under the key an older build gave its app: its exe's
    // path, before that build read the process's AppUserModelID (Windows
    // Terminal's). Matched by the key alone, its line was
    // skipped after the upgrade and its button went to the end, the others
    // keeping their places. Still the same window by its program; the saved
    // order of apps (task_order, keepAppOrder) is moved to the new key too.
    std::map<std::string, std::string> renamed;   // old key -> new
    size_t                       at = 0;
    while (at < saved.size())
    {
        size_t            end  = saved.find('\n', at);
        const std::string line = saved.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at                     = end == std::string::npos ? saved.size() : end + 1;
        const size_t t1 = line.find('\t'), t2 = line.rfind('\t');
        if (t1 == std::string::npos || t2 == t1)
            continue;
        const HWND           h  = (HWND)(uintptr_t)strtoull(line.c_str(), nullptr, 10);
        const TrackedWindow* w  = WindowTracker::instance().find(h);
        if (!w || std::find(g_order.begin(), g_order.end(), h) != g_order.end())
            continue;
        const std::string savedApp = line.substr(t1 + 1, t2 - t1 - 1);
        const std::string app      = app_of(*w);
        if (app != savedApp)
        {
            if (savedApp != program_key(*w))
                continue;   // another window under a handle given out again
            renamed.emplace(savedApp, app);
        }
        g_order.push_back(h);
        if (const int id = atoi(line.c_str() + t2 + 1); id > 0)
        {
            auto [it, fresh] = stackIds.emplace(id, 0);
            if (fresh)
                it->second = g_nextStack++;
            g_stackOf[h] = it->second;
        }
    }
    if (!renamed.empty())
    {
        std::vector<std::string>        order = store::task_order();
        std::unordered_set<std::string> have(order.begin(), order.end());
        bool                            moved = false;
        for (auto& k : order)
            if (auto r = renamed.find(k); r != renamed.end() && !have.count(r->second))
            {
                have.insert(r->second);
                k     = r->second;
                moved = true;
            }
        if (moved)
        {
            store::set_task_order(order);
            g_ranks_read = false;
        }
        dil::log_info("winzee", "tasks: %zu app(s) of the saved order known by a new key now", renamed.size());
    }
}

void save_order()
{
    if (!ui::Cfg::reorderTaskButtons())
        return;
    // (A stack made by combineTaskButtons is not saved: it is made again from
    // the windows; read back as a saved one it would be a hand-made stack,
    // kept after the setting was switched off.)
    std::string out;
    for (HWND h : g_order)
        out += std::to_string((unsigned long long)(uintptr_t)h) + "\t" + app_of(h) + "\t" +
               std::to_string(is_auto_stack(stack_of(h)) ? 0 : stack_of(h)) + "\n";
    if (out == g_savedOrder)
        return;
    g_savedOrder = out;
    store::set_meta(kOrderMeta, out);
}

// g_order brought up to the tracker's windows: closed ones out, new ones in.
// Without reorderTaskButtons, simply the tracker's order. `screens`: the
// monitors, when the caller has read them already (auto_combine).
void update_order(const std::unordered_set<std::string>* screens = nullptr)
{
    const auto& ws = WindowTracker::instance().windows();
    if (ui::Cfg::reorderTaskButtons() && !g_seeded && !ws.empty())
        seed_order();
    if (!ui::Cfg::reorderTaskButtons())
    {
        g_order.clear();
        g_row.clear();
        g_awayStack.clear();
        g_awayApp.clear();
        for (const auto& w : ws)
            g_order.push_back(w.hwnd);
    }
    else
    {
        std::unordered_set<HWND> live;
        for (const auto& w : ws)
            live.insert(w.hwnd);
        note_away(live);   // those that leave but are still open: their places kept
        g_order.erase(std::remove_if(g_order.begin(), g_order.end(), [&](HWND h) { return !live.count(h); }),
                      g_order.end());
        std::unordered_set<HWND> have(g_order.begin(), g_order.end());
        for (const auto& w : ws)
            if (!have.count(w.hwnd) && !place_back(w))
                place_new(w);
        forget_away_when_back();
    }
    // A closed window's app forgotten (a reused HWND is another app's).
    for (auto it = g_apps.begin(); it != g_apps.end();)
        it = WindowTracker::instance().find(it->first) ? std::next(it) : g_apps.erase(it);
    for (auto it = g_unsure.begin(); it != g_unsure.end();)
        it = WindowTracker::instance().find(it->first) ? std::next(it) : g_unsure.erase(it);
    auto_combine(screens);   // each app's windows in its own stack (combineTaskButtons)
    normalize_stacks();
}

// The apps' saved order after a drag: the apps on the bar take the places in
// the saved list that they held (new ones at its end), in the bar's order;
// apps not running keep theirs.
void save_app_order()
{
    std::vector<std::string>        now;
    std::unordered_set<std::string> seen;
    for (HWND h : g_order)
    {
        std::string app = app_of(h);
        if (!app.empty() && seen.insert(app).second)
            now.push_back(app);
    }
    std::vector<std::string> saved = keep_places(store::task_order(), now);   // saved_order.h
    // Apps that are gone leave the list: it kept every app that ever ran
    // during a drag, for good. Only a program by its
    // path, not running, on this machine's own disk (asked of no share or
    // removable drive, which may be away for now) and no longer there.
    saved.erase(std::remove_if(saved.begin(), saved.end(),
                               [&](const std::string& key) {
                                   if (seen.count(key) || key.compare(0, 6, "aumid:") == 0)
                                       return false;
                                   const std::wstring path = store::widen(key);
                                   return IsQuickLocalPath(path) &&
                                          ::GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
                               }),
                saved.end());
    store::set_task_order(saved);
    g_ranks_read = false;   // read again from what was just written
}

// A bar's buttons coming and going (animateButtonOpenClose), before its
// rows become `want`: the rows new to a bar that has had buttons are a batch
// of arrivals (TaskArrival), growing in; the rows leaving it leave a batch of
// ghosts where their buttons were (TaskGhost), shrinking away. The bar is
// told of each (buttonsCame, ghostsCame) before the rows change, so the
// buttons after them move in step with the growing or shrinking from the
// first frame -- one clock each, over buttonOpenCloseMs. A new batch
// replaces the one before (its last bit skipped): one batch of each a bar at
// most, also for a bar that draws no frames (hidden) and so never says it is
// done.
int g_ghostIds = 0;

void mark_comings_and_goings(Bar& bar, std::vector<ui::TaskRow>& want)
{
    const bool animate = ui::Cfg::animateButtonOpenClose() && bar.filled;
    if (!want.empty())
        bar.filled = true;
    if (!animate || !bar.ghosts || !bar.arrivals)
        return;
    // A stack's button is keyed by its first window: that one closed, the
    // stack lives on under the next one's key. Still the same button -- it
    // shrank away and grew back in at once in the same place. A row stays by what
    // sync_rows keeps it by (row_identity: its
    // key, a stack's anchor) -- the same rule, so what is drawn coming or
    // going is what the rows then do. (By "its key, or its stack on both
    // sides", a window popped out of a stack whose anchor it was counted as
    // staying while its row was made anew: it appeared without growing in.)
    std::unordered_set<std::string> had;
    for (const auto& r : bar.rows->rows())
        had.insert(row_identity(r));
    std::unordered_set<std::string> keys;
    for (const auto& r : want)
        keys.insert(row_identity(r));
    auto stays_new = [&](const ui::TaskRow& r) { return had.count(row_identity(r)) != 0; };
    auto stays_old = [&](const ui::TaskRow& r) { return keys.count(row_identity(r)) != 0; };
    std::vector<ui::TaskArrival> came;
    for (size_t j = 0; j < want.size(); ++j)
    {
        if (!stays_new(want[j]))
        {
            ui::TaskArrival a;
            a.at = (int)j;
            came.push_back(a);
        }
    }
    // A new batch replaces the one before (its last bit of growing skipped):
    // one batch a bar at most, also for a bar that draws no frames (hidden).
    if (!came.empty())
    {
        bar.arrivals->assign(std::move(came));
        ui::Tasks::buttonsCame(bar.screen);
    }

    // The batch before goes now (below): its copies of pictures with it.
    std::vector<int> before;
    before.swap(bar.ghostIcons);
    std::vector<ui::TaskGhost> batch;
    const auto&                old = bar.rows->rows();
    // The buttons that stay, by their places in the new row (in their order,
    // which is the old one's). A ghost's `at` is in the new row's places, as
    // the bar reads it (bar.dil ghostsBefore): it was the old row's, less the
    // ghosts before it -- the same only while no button came before it in the
    // same refresh. With one that did (keepAppOrder puts a new window by its
    // app's), the buttons between were counted a place off: they jumped and
    // were drawn over the ghost.
    std::vector<int> stayAt;
    for (size_t j = 0; j < want.size(); ++j)
        if (stays_new(want[j]))
            stayAt.push_back((int)j);
    size_t stayed = 0;   // of the old rows before `i`, those that stay
    for (size_t i = 0; i < old.size(); ++i)
    {
        if (stays_old(old[i]))
        {
            ++stayed;
            continue;
        }
        ui::TaskGhost g;
        g.ghostId = ++g_ghostIds;
        g.title   = old[i].title;
        // A copy of the picture its button shows now, not its window asked
        // again: closing, or gone, that is not the icon it had (win_icons.h).
        g.icon = engine::ghost_icon_source(hwnd_of(old[i].key), g.ghostId);
        if (g.icon.empty())
            g.icon = old[i].icon;   // never drawn (the bar not drawing): as it was named
        else
            bar.ghostIcons.push_back(g.ghostId);
        g.active  = old[i].active;
        g.rank    = (int)batch.size();
        // The first button after it, where it is now; none after: past the
        // last before it.
        g.at = stayed < stayAt.size() ? stayAt[stayed] : stayAt.empty() ? 0 : stayAt.back() + 1;
        batch.push_back(std::move(g));
    }
    if (batch.empty())
    {
        bar.ghostIcons.swap(before);   // no new batch: the one before stays
        return;
    }
    engine::drop_ghost_icons(before);
    bar.ghosts->assign(std::move(batch));
    ui::Tasks::ghostsCame(bar.screen);
}

// A stack's button on a bar: `r`, its first window's row, made the stack's --
// in front while any of its windows is, asking for attention when any does.
void stack_row(ui::TaskRow& r, int id, const std::vector<HWND>& members)
{
    r.stack      = id;
    r.stackCount = (int)members.size();
    bool all_minimized = true;
    for (HWND m : members)
        if (const TrackedWindow* mw = WindowTracker::instance().find(m))
        {
            if (mw->active)
            {
                r.active        = true;
                g_stackLast[id] = m;
            }
            all_minimized = all_minimized && mw->minimized;
            r.flashing    = r.flashing || mw->flashing;   // the stack's button asks for any of them
        }
    if (stack_buttons())
    {
        // Named after the window last in front (the first until one
        // has been); its key stays the first's, the stack's handle.
        // Minimized only when all its windows are.
        auto last = g_stackLast.find(id);
        if (last != g_stackLast.end() && std::find(members.begin(), members.end(), last->second) != members.end())
            if (const TrackedWindow* lw = WindowTracker::instance().find(last->second))
                r.title = store::narrow(lw->title);
        r.minimized = all_minimized;
    }
}

void refresh_bar(Bar& bar, MonitorNames& names)
{
    // Winzoo's filterByMonitor: only with a bar on every monitor -- the
    // primary's only bar shows every window.
    const bool only_here = ui::Cfg::showCurrentMonitorAppsOnly() && ui::Cfg::taskbarMonitorMode() == ui::MonitorMode::EveryMonitor;
    // Each stack's windows, gathered in one pass (members_of looked through
    // g_order again for every window of every stack).
    std::unordered_map<int, std::vector<HWND>> runs;
    for (HWND h : g_order)
        if (const int id = stack_of(h))
            runs[id].push_back(h);
    // Each stack's anchor (g_stackAnchor): its first window's key when it is
    // first shown. Taken again from its first window when the anchor's own
    // window is open outside the stack (popped out of it, or a handle given
    // out again): that window has a row of its own under that key.
    for (const auto& [id, run] : runs)
    {
        auto a = g_stackAnchor.find(id);
        if (a == g_stackAnchor.end())
        {
            g_stackAnchor.emplace(id, key_of(run.front()));
            continue;
        }
        const HWND anchor = hwnd_of(a->second);
        if (WindowTracker::instance().find(anchor) && std::find(run.begin(), run.end(), anchor) == run.end())
            a->second = key_of(run.front());
    }
    std::vector<ui::TaskRow> want;
    for (HWND h : g_order)
    {
        // A stack: one button, its first window's key (the stack's handle),
        // on every bar with one of its windows on its monitor; in front while
        // any of its windows is. (Only on the first window's bar: with the
        // windows apart, the others had no button anywhere.)
        const int id = stack_of(h);
        if (id && runs[id].front() != h)
            continue;
        static const std::vector<HWND> kNone;
        const std::vector<HWND>&       members = id ? runs[id] : kNone;
        const TrackedWindow* w = WindowTracker::instance().find(h);
        if (!w)
            continue;
        if (only_here)
        {
            bool here = name_of(names, w->monitor) == bar.screen;
            for (size_t k = 1; k < members.size() && !here; ++k)
                if (const TrackedWindow* mw = WindowTracker::instance().find(members[k]))
                    here = name_of(names, mw->monitor) == bar.screen;
            if (!here)
                continue;
        }
        ui::TaskRow r = row_of(*w);
        if (id)
            stack_row(r, id, members);
        want.push_back(std::move(r));
    }
    mark_comings_and_goings(bar, want);
    // Row by row: a button keeps its hover while another comes or goes -- and
    // a stack's button its column, matched by its anchor as its key changes.
    sync_rows(*bar.rows, want, &row_identity);

    // A bar left with no buttons while windows it should show are open:
    // logged once, with where the windows are (both bars empty
    // after a sleep with the monitors off, every app still running). With
    // per-monitor buttons only a window on its own monitor counts: every
    // window being on the other monitor is no fault, and was 186 lines of
    // shell.log in 10 days.
    bool expected = !g_order.empty();
    if (only_here)
    {
        expected = false;
        for (HWND h : g_order)
            // ...or on no monitor at all (a gone HMONITOR).
            if (const TrackedWindow* w = WindowTracker::instance().find(h);
                w && (name_of(names, w->monitor) == bar.screen || name_of(names, w->monitor).empty()))
            {
                expected = true;
                break;
            }
    }
    const bool none = want.empty() && expected;
    // Not while nobody sees the bars (locked, or the displays off): as the
    // displays come back Windows names the monitors again behind the lock
    // screen, and for a moment the windows are on none -- all 18 of these lines
    // in five days came then, each over before the unlock. The
    // bars are looked at again as they come back in sight (on_session_lock):
    // one still empty then is logged.
    if (!g_unseen && none && !bar.shownNone)
    {
        std::string where;
        int         n = 0;
        for (HWND h : g_order)
            if (const TrackedWindow* w = WindowTracker::instance().find(h); w && n++ < 6)
                where += " " + key_of(h) + "@" + (name_of(names, w->monitor).empty() ? std::string("(no monitor)")
                                                                                     : name_of(names, w->monitor));
        dil::log_info("winzee", "tasks: the bar on %s shows none of %zu window(s) (per monitor: %s):%s",
                         bar.screen.empty() ? "(no screen)" : bar.screen.c_str(), g_order.size(),
                         only_here ? "on" : "off", where.c_str());
    }
    else if (!g_unseen && !none && bar.shownNone)
        dil::log_info("winzee", "tasks: the bar on %s shows %zu button(s) again", bar.screen.c_str(), want.size());
    if (!g_unseen)
        bar.shownNone = none;

    // This bar's places of buttons it no longer has.
    std::unordered_set<std::string> shown;
    for (const auto& r : want)
        shown.insert(r.key);
    for (auto it = g_places.begin(); it != g_places.end();)
    {
        if (!shown.count(it->first))
            it->second.erase(bar.screen);
        it = it->second.empty() ? g_places.erase(it) : std::next(it);
    }
}

void refresh_bar(Bar& bar)
{
    update_order();
    MonitorNames names;
    refresh_bar(bar, names);
    // A stack that went in this look (update_order noted it): the other bars
    // have its rows only after a whole refresh, which also forgets the note --
    // left here, it stayed until some window's event, and a handle given out
    // again meanwhile could answer to the old anchor.
    if (!g_dissolved.empty() || !g_heirs.empty())
        refresh_soon();
}

// Each stack's column: its windows after the first (with a stack button,
// every one of them); a gone stack's emptied, once. (The models stay -- a
// bar's binding may hold one -- but a gone stack's empty one is skipped, not
// looked through g_order again on every refresh for the life of the shell.)
void refresh_stacks()
{
    std::unordered_set<int> live;
    for (const auto& [h, id] : g_stackOf)
        live.insert(id);
    for (auto& [id, model] : g_stackRows)
    {
        if (!live.count(id) && model->rows().empty())
            continue;
        std::vector<ui::TaskRow> want;
        const auto               members = members_of(id);
        for (size_t i = stack_buttons() ? 0 : 1; i < members.size(); ++i)
            if (const TrackedWindow* w = WindowTracker::instance().find(members[i]))
            {
                ui::TaskRow r = row_of(*w);
                r.stack       = id;
                want.push_back(std::move(r));
            }
        sync_rows(*model, want);
    }
}

// The monitors there are now, by Screen.name: one EnumDisplayMonitors a
// refresh.
std::unordered_set<std::string> live_screens()
{
    std::unordered_set<std::string> out;
    ::EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
            reinterpret_cast<std::unordered_set<std::string>*>(lp)->insert(store::narrow(engine::monitor_name(m)));
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&out));
    return out;
}

void refresh_all()
{
    // A bar's rows stay (its binding may hold them; rows_for hands them back
    // when that monitor returns) but are not made again for a monitor that
    // is gone: every display name seen stayed refreshed for the life of the
    // shell. Read once for the whole refresh: "when the
    // bar is full" (auto_combine) enumerated the monitors again before.
    const std::unordered_set<std::string> live = live_screens();
    update_order(&live);
    MonitorNames names;
    for (auto& [name, bar] : g_bars)
        if (name.empty() || live.count(name))
            refresh_bar(bar, names);
    // The stacks that just went have their rows now: no longer told apart
    // from any other (a handle given out again must not answer to an old anchor).
    g_dissolved.clear();
    g_heirs.clear();
    refresh_stacks();
    // What follows depends only on which windows there are, in what order,
    // on which monitor, in which stack and of which app: done again only
    // when one of those changed -- a window coming in front or a progress
    // step did all of it before.
    static std::vector<uintptr_t> s_layout;
    std::vector<uintptr_t>        layout;
    layout.reserve(g_order.size() * 3 + 1);
    layout.push_back(g_app_gen);
    layout.push_back(ui::Cfg::reorderTaskButtons() ? 1 : 0);   // save_order writes only with it on
    for (HWND h : g_order)
    {
        const TrackedWindow* w = WindowTracker::instance().find(h);
        layout.push_back((uintptr_t)h);
        layout.push_back((uintptr_t)(w ? w->monitor : nullptr));
        layout.push_back((uintptr_t)stack_of(h));
    }
    const bool laid_out = layout != s_layout;
    if (laid_out)
        s_layout = std::move(layout);
    // The buttons' pictures of windows gone (each bar's ghosts took copies
    // of theirs above, as their buttons left).
    if (laid_out)
    {
        std::vector<HWND> tracked;
        for (const auto& w : WindowTracker::instance().windows())
            tracked.push_back(w.hwnd);
        engine::keep_window_pictures(tracked);
    }
    // Which windows are in which stack: their minimize targets are their
    // stack's button (send_places), sent again when that changes -- no
    // button need move for it.
    {
        static std::vector<std::pair<HWND, int>> s_stacked;
        std::vector<std::pair<HWND, int>>        now;
        for (HWND h : g_order)
            if (const int id = stack_of(h))
                now.emplace_back(h, id);
        if (now != s_stacked)
        {
            s_stacked = std::move(now);
            send_places_again();
        }
    }
    if (laid_out)
    {
        save_order();
        // Pins that step aside while their app runs follow the windows too
        // (when the running apps changed: not on every title or progress step).
        pins::windows_changed();
    }
    // A window preview that is up: its title as it is now.
    thumbs::windows_changed();
#if WZ_SWITCH_DIAGNOSTICS
    check_click();   // a click's timing: whether its button shows it now
#endif
}

// The windows changed (a title, the front window, a progress step): the rows
// made again once, a frame later, however many changes came meanwhile -- a
// file copy reports its progress many times a second, a busy title often.
bool g_refresh_due = false;

void refresh_soon()
{
    if (g_refresh_due)
        return;
    g_refresh_due = true;
    dil::after(16, [] {
        g_refresh_due = false;
        refresh_all();
    });
}

// One window's button changed and nothing else (its title, its icon, its
// progress or overlay; whether it is in front, minimized or flashing): its
// row made again on each bar that shows it, a
// frame later, however many changes came meanwhile -- not every bar's rows,
// the order, the stacks and the pins (refresh_all). A window in a stack has
// its column's row and its stack's button set; one whose app comes with its
// new title (Unsure) goes the whole way.
std::unordered_set<HWND> g_rows_due;
bool                     g_patch_due = false;

void patch_rows()
{
    std::unordered_set<HWND> due;
    due.swap(g_rows_due);
    if (g_refresh_due)
        return;   // the whole refresh on its way covers them
    bool any = false;
    for (HWND h : due)
    {
        const TrackedWindow* w = WindowTracker::instance().find(h);
        if (!w)
            continue;
        if (auto u = g_unsure.find(h); u != g_unsure.end())
        {
            const std::string before = u->second.app;
            if (app_of(*w) != before)
            {
                refresh_soon();   // its app is known now: its place, its pin
                return;
            }
        }
        // A window in a stack: its row in the stack's column, and the stack's
        // button on each bar that has it, made again from its windows. Every
        // bar's rows, the order and every column were (refresh_all), at each
        // title change and each progress step of a stacked window.
        if (const int id = stack_of(h))
        {
            if (auto col = g_stackRows.find(id); col != g_stackRows.end())
            {
                ui::TaskRow cr = row_of(*w);
                cr.stack       = id;
                const auto& rows = col->second->rows();
                for (size_t i = 0; i < rows.size(); ++i)
                    if (rows[i].key == cr.key)
                    {
                        if (!(rows[i] == cr))
                        {
                            col->second->set((int)i, cr);
                            any = true;
                        }
                        break;
                    }
            }
            const std::vector<HWND> members = members_of(id);
            const TrackedWindow*    first   = members.empty() ? nullptr : WindowTracker::instance().find(members.front());
            if (!first)
            {
                refresh_soon();   // not as the bars have it: the whole way
                return;
            }
            ui::TaskRow sr = row_of(*first);
            stack_row(sr, id, members);
            for (auto& [name, bar] : g_bars)
            {
                const auto& rows = bar.rows->rows();
                for (size_t i = 0; i < rows.size(); ++i)
                    if (rows[i].stack == id)
                    {
                        if (!(rows[i] == sr))
                        {
                            bar.rows->set((int)i, sr);
                            any = true;
                        }
                        break;
                    }
            }
            continue;
        }
        const ui::TaskRow r = row_of(*w);
        for (auto& [name, bar] : g_bars)
        {
            const auto& rows = bar.rows->rows();
            for (size_t i = 0; i < rows.size(); ++i)
                if (rows[i].key == r.key && !rows[i].stack)
                {
                    if (!(rows[i] == r))
                    {
                        bar.rows->set((int)i, r);
                        any = true;
                    }
                    break;
                }
        }
    }
    if (any)
        thumbs::windows_changed();   // a preview up: its title as it is now
#if WZ_SWITCH_DIAGNOSTICS
    check_click();   // the front and minimizing come this way
#endif
}

void patch_soon(HWND hwnd)
{
    if (g_refresh_due)
        return;
    g_rows_due.insert(hwnd);
    if (g_patch_due)
        return;
    g_patch_due = true;
    dil::after(16, [] {
        g_patch_due = false;
        patch_rows();
    });
}

// The button Win+T is on, `key` ("" none): the rows of the button it leaves
// and the one it comes to set again, on every bar and stack column -- every
// bar's rows, the order, the stacks and the pins were made again (refresh_all)
// at each press of T, at Win's release and at a lock.
void set_chosen(const std::string& key)
{
    if (key == g_chosen)
        return;
    const std::string old = g_chosen;
    g_chosen               = key;
    auto fix = [&](dil::VecModel<ui::TaskRow>& model) {
        const auto& rows = model.rows();
        for (size_t i = 0; i < rows.size(); ++i)
        {
            const bool chosen = !key.empty() && rows[i].key == key;
            if (rows[i].chosen != chosen && (chosen || rows[i].key == old))
            {
                ui::TaskRow r = rows[i];
                r.chosen      = chosen;
                model.set((int)i, r);
            }
        }
    };
    for (auto& [name, bar] : g_bars)
        fix(*bar.rows);
    for (auto& [id, model] : g_stackRows)
        fix(*model);
}

} // namespace

void refresh_icons() { refresh_all(); }

std::string app_id(HWND hwnd) { return app_of(hwnd); }

void start()
{
    if (g_started)
        return;
    g_started = true;
    engine::start_window_icons();
    dil::add_image_sized_provider("wzoverlay", &provide_overlay);
    // The clock and the language indicator follow what the tracker hears
    // (the input language, the window in front, the system's time).
    WindowTracker::instance().on_language([](bool front) {
        if (front)
            clock::front_changed();   // the bars told only if its layout differs
        else
            clock::nudge();
    });
    // The "Windows" theme follows Windows' colours as they change.
    WindowTracker::instance().on_system_colors([] { settings::system_colors_changed(); });
    // The keyboard layout's 1 s look pauses while the session is locked or the displays are off.
    // A Win+T walk ends with the lock too: Win's release goes to the lock
    // screen, never to winzee.dll's hook, and the outline stayed on its button.
    WindowTracker::instance().on_session_lock([](bool locked) {
        clock::set_locked(locked);
        // The bars back in sight: looked at again, so one left empty is logged
        // (refresh_bar's "shows none", held back while unseen).
        g_unseen = locked;
        if (!locked)
            refresh_soon();
        if (locked && !g_chosen.empty())
            set_chosen("");
    });
    // A destroyed window that winzee.dll keeps something of -- a tray icon,
    // what ITaskbarList3 said of it -- is told to it (the DLL forgets it and
    // answers with the "gone" records): as it happens, not looked for on a
    // timer there.
    // Its thumbnail toolbar too: a window with only that (a media player: no
    // progress, no tray icon) was never told, and its buttons stayed on both
    // sides -- shown, and clicked, for whichever window Windows next gave
    // that handle.
    WindowTracker::instance().on_destroyed([](HWND h) {
        away_gone(h);   // a window away for a while (its place kept): gone for good
        g_loose.erase(h);   // ...and one taken out of its app's stack: its handle may be another window's next
        const uint32_t id = (uint32_t)(uintptr_t)h;
        if (g_info.count(id) || tray::owns_icon(id) || thumbs::has_buttons(h))
            link::window_gone(id);
    });
    // The monitors changed: which bar has the tray (the primary's) may have,
    // and which monitor's pins a bar shows (pins::displays_changed).
    WindowTracker::instance().on_displays([] {
        tray::screens_changed();
        pins::displays_changed();
    });
    WindowTracker::instance().set_all_desktops(ui::Cfg::showAllDesktops());
    WindowTracker::instance().set_keep_places(ui::Cfg::keepWindowPlaces());
    // The buttons' pictures, for their shrinking copies: kept only while
    // they shrink (win_icons.h keep_button_pictures).
    engine::keep_button_pictures(ui::Cfg::animateButtonOpenClose());
    // A title or an icon alone: that button only (patch_soon).
    WindowTracker::instance().on_row_changed(&patch_soon);
    if (!WindowTracker::instance().start(&refresh_soon))
        dil::log_warning("winzee", "tasks: the window tracker did not start");
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "showAllDesktops")
            WindowTracker::instance().set_all_desktops(ui::Cfg::showAllDesktops());
        if (key.empty() || key == "keepWindowPlaces")
            WindowTracker::instance().set_keep_places(ui::Cfg::keepWindowPlaces());
        if (key.empty() || key == "animateButtonOpenClose")
            engine::keep_button_pictures(ui::Cfg::animateButtonOpenClose());
        if (key.empty())   // a backup read in: its saved order of apps
            g_ranks_read = false;
        // Combining switched: the windows taken out of their apps' stacks by
        // hand are free to combine again.
        if (key.empty() || key == "combineTaskButtons" || key == "combineWhen")
            g_loose.clear();
        if (key.empty() || key == "showCurrentMonitorAppsOnly" || key == "taskbarMonitorMode" ||
            key == "reorderTaskButtons" || key == "stackTaskButtons" || key == "stackStyle" ||
            key == "combineTaskButtons" || key == "combineWhen")
            refresh_all();
    });
}

namespace {

Bar& bar_named(const std::string& screen)
{
    auto it = g_bars.find(screen);
    if (it == g_bars.end())
    {
        // A monitor name not seen before: a new monitor, or Windows naming
        // them again after they went (a sleep with the monitors off).
        dil::log_info("winzee", "tasks: buttons for the bar on %s", screen.empty() ? "(no screen)" : screen.c_str());
        Bar bar;
        bar.screen = screen;
        bar.rows   = std::make_unique<dil::VecModel<ui::TaskRow>>();
        bar.ghosts   = std::make_unique<dil::VecModel<ui::TaskGhost>>();
        bar.arrivals = std::make_unique<dil::VecModel<ui::TaskArrival>>();
        it         = g_bars.emplace(screen, std::move(bar)).first;
    }
    return it->second;
}

} // namespace

dil::Model<ui::TaskRow>* rows_for(const std::string& screen)
{
    Bar& bar = bar_named(screen);
    // Made now -- a known one too: its monitor may be back after a while
    // gone, in which its rows were not kept up (refresh_all).
    refresh_bar(bar);
    return bar.rows.get();
}

dil::Model<ui::TaskGhost>* ghosts_for(const std::string& screen)
{
    return bar_named(screen).ghosts.get();
}

dil::Model<ui::TaskArrival>* arrivals_for(const std::string& screen)
{
    return bar_named(screen).arrivals.get();
}

void bar_fits(const std::string& screen, int fits)
{
    auto it = g_fits.find(screen);
    if (it != g_fits.end() && it->second == fits)
        return;
    g_fits[screen] = fits;
    // Only "when the bar is full" reads it (a_bar_is_full).
    if (ui::Cfg::combineTaskButtons() && ui::Cfg::combineWhen() == ui::CombineWhen::WhenFull)
        refresh_soon();
}

void arrivals_done(const std::string& screen)
{
    auto it = g_bars.find(screen);
    if (it != g_bars.end() && it->second.arrivals && !it->second.arrivals->rows().empty())
        it->second.arrivals->clear();
}

void ghosts_gone(const std::string& screen)
{
    auto it = g_bars.find(screen);
    if (it == g_bars.end())
        return;
    engine::drop_ghost_icons(it->second.ghostIcons);
    it->second.ghostIcons.clear();
    if (it->second.ghosts && !it->second.ghosts->rows().empty())
        it->second.ghosts->clear();
}

namespace {

// The primary monitor's bar's name (Screen.name).
std::string primary_screen()
{
    return store::narrow(engine::monitor_name(::MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY)));
}

void send_places()
{
    g_places_due = false;
    IpcTaskRects out;
    // Each bar's window and rectangle looked up once per send (an EnumWindows
    // each), not once per button.
    struct BarAt { bool ok = false; RECT rc{}; HWND h = nullptr; };
    std::map<std::string, BarAt> bars;
    auto bar_at = [&bars](const std::string& screen) -> const BarAt& {
        auto it = bars.find(screen);
        if (it == bars.end())
        {
            BarAt b;
            b.h  = bar_window(screen);
            b.ok = b.h && ::GetWindowRect(b.h, &b.rc);
            it   = bars.emplace(screen, b).first;
        }
        return it->second;
    };
    MonitorNames      names;
    const std::string primary = primary_screen();
    // One window's row: its button `byScreen` on the window's own monitor's
    // bar, else the primary's, else any -- where the eye expects it to go.
    auto put = [&](HWND hwnd, const TrackedWindow& w, const std::map<std::string, Place>& byScreen) {
        if (out.count >= kIpcMaxTaskRects || byScreen.empty())
            return;
        const std::string& own = name_of(names, w.monitor);
        std::string        screen;
        if (byScreen.count(own))
            screen = own;
        else if (byScreen.count(primary))
            screen = primary;
        else
            screen = byScreen.begin()->first;
        const BarAt& b = bar_at(screen);
        if (!b.ok)
            return;
        const RECT&  br = b.rc;
        const Place& p  = byScreen.at(screen);
        const double s  = scale_of(p, b.h);
        IpcTaskRect& r  = out.rects[out.count++];
        r.hwnd   = (uint32_t)(uintptr_t)hwnd;
        r.left   = IpcCoord(br.left + std::lround(p.x * s));
        r.top    = IpcCoord(br.top + std::lround(p.y * s));
        r.right  = IpcCoord(br.left + std::lround((p.x + p.w) * s));
        r.bottom = IpcCoord(br.top + std::lround((p.y + p.h) * s));
    };
    for (auto pit = g_places.begin(); pit != g_places.end();)
    {
        const HWND           hwnd = hwnd_of(pit->first);
        const TrackedWindow* w    = WindowTracker::instance().find(hwnd);
        if (!w || pit->second.empty())
        {
            pit = g_places.erase(pit);   // a window the tracker dropped
            continue;
        }
        put(hwnd, *w, pit->second);
        ++pit;
    }
    // A stack's other windows have no button of their own: the stack's (its
    // first window's) is theirs. Without a row they minimized toward
    // Windows' hidden taskbar, Explorer's own answer.
    // Each stack's first window found in one pass (g_order was looked through
    // again for every window of every stack).
    std::unordered_map<int, HWND> firsts;
    for (HWND h : g_order)
        if (const int id = stack_of(h))
            firsts.try_emplace(id, h);
    for (HWND h : g_order)
    {
        const int id = stack_of(h);
        if (!id || g_places.count(key_of(h)))
            continue;
        const HWND head = firsts[id];
        if (head == h)
            continue;
        auto                 first = g_places.find(key_of(head));
        const TrackedWindow* w     = WindowTracker::instance().find(h);
        if (first != g_places.end() && w)
            put(h, *w, first->second);
    }
    // Not reached (winzee.dll's thread busy or hung): sent again a while
    // later, as they are then -- it answered minimizes from stale places.
    if (!link::send_task_rects(out) && !g_places_due)
    {
        g_places_due = true;
        dil::after(1000, &send_places);
    }
}

void places_changed()
{
    if (g_places_due)
        return;
    g_places_due = true;
    dil::after(150, &send_places);
}

} // namespace

void placed(const std::string& key, const std::string& screen, double x, double y, double w, double h, double ratio)
{
    Place& p = g_places[key][screen];
    if (p.x == x && p.y == y && p.w == w && p.h == h && p.ratio == ratio)
        return;
    p = Place{ x, y, w, h, ratio };
    places_changed();
}

bool button_rect(const std::string& key, const std::string& screen, RECT& out)
{
    auto k = g_places.find(key);
    if (k == g_places.end())
        return false;
    auto s = k->second.find(screen);
    if (s == k->second.end())
        return false;
    HWND bar = bar_window(screen);
    RECT br{};
    if (!bar || !::GetWindowRect(bar, &br))
        return false;
    const Place& p = s->second;
    const double r = scale_of(p, bar);
    out = RECT{ br.left + (LONG)std::lround(p.x * r), br.top + (LONG)std::lround(p.y * r),
                br.left + (LONG)std::lround((p.x + p.w) * r), br.top + (LONG)std::lround((p.y + p.h) * r) };
    return true;
}

HWND window_of(const std::string& key) { return hwnd_of(key); }

void send_places_again()
{
    if (!g_places.empty())
        places_changed();
}

namespace {

// A bar's menu opened from the keyboard (Win+Alt+digit): the bar on `screen`
// opens it -- a task button's (`key`) or a pin's (`at`, its place in the
// bar's saved list); api_tasks.dil MenuKind.
void ask_menu(const std::string& screen, ui::MenuKind kind, const std::string& key)
{
    ui::Tasks::menuAsked(screen, kind, key, -1);
}
void ask_menu(const std::string& screen, ui::MenuKind kind, int at)
{
    ui::Tasks::menuAsked(screen, kind, std::string(), at);
}

// What starts another copy of a window's app: a packaged app by its
// AppUserModelID (its frame's exe is ApplicationFrameHost's), else its exe.
std::string launch_path_of(HWND hwnd)
{
    const TrackedWindow* w = WindowTracker::instance().find(hwnd);
    if (!w)
        return {};
    std::wstring exe = w->exe;
    for (auto& c : exe)
        c = (wchar_t)towlower(c);
    const std::string app      = app_of(*w);
    const bool        packaged = exe.find(L"\\windowsapps\\") != std::wstring::npos ||
                          (exe.size() >= 24 && exe.compare(exe.size() - 24, 24, L"applicationframehost.exe") == 0);
    if (packaged && app.compare(0, 6, "aumid:") == 0)
        return "shell:AppsFolder\\" + app.substr(6);
    return store::narrow(w->exe);
}

// What a button on the bar brings forward: a stack button (stackStyle 1)
// the window of its stack last in front -- the one it is named after --
// else the button's own window.
std::string front_key_of(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id || !stack_buttons())
        return key;
    auto last = g_stackLast.find(id);
    if (last == g_stackLast.end())
        return key;
    const std::vector<HWND> members = members_of(id);
    return std::find(members.begin(), members.end(), last->second) != members.end() ? key_of(last->second) : key;
}

} // namespace

namespace {

// Where an app started from the keyboard opens (openAppsOnSameMonitor): the
// monitor of the window in front, as Windows opens it, when that monitor has
// a bar; else the primary's. (Win+digit counts the primary bar's items, but
// the new window went to the primary even with the window in front elsewhere.)
std::string launch_screen(const std::string& primary)
{
    HWND fg = ::GetForegroundWindow();
    if (!fg)
        return primary;
    const std::string here = store::narrow(engine::monitor_name(::MonitorFromWindow(fg, MONITOR_DEFAULTTOPRIMARY)));
    return !here.empty() && bar_window(here) ? here : primary;
}

bool in_front(HWND hwnd, HWND fg);   // below, with activate()

} // namespace

static HWND acting_of(HWND hwnd);   // below, with bring_forward()

void win_key(int vk, int mods)
{
    if (vk == VK_LWIN)   // Win let go after Win+T: to that window
    {
        // Before the primary bar is looked for: its outline goes even when
        // that bar went (a display change) during the walk.
        const std::string key = g_chosen;
        set_chosen("");
        // Its release never came (Win+L locked the session first): the
        // outline goes, and nothing is switched to.
        if (mods & kIpcWinKeyCancel)
            return;
        if (!key.empty())
        {
            // A stack button (stackStyle 1) stands for the window of it last
            // in front, whose title it shows: that one, not the stack's first.
            // In front already -- its window, or any window of a stack's
            // button -- nothing is switched: activate() takes a click on a
            // button in front as "minimize". Asked of that window alone, a
            // stack's first-window button (stackStyle 0) with another of its
            // windows in front had that one minimized as Win was let go, and
            // so had a packaged app whose inner window is the foreground.
            const std::string to    = front_key_of(key);
            const HWND        fg    = ::GetForegroundWindow();
            bool              front = hwnd_of(to) == fg;
            // Minimized as the window acting for it has it (a hung app's
            // ghost), as activate() reads it.
            for (HWND m : block_of(hwnd_of(key)))
                front = front || (in_front(m, fg) && !::IsIconic(acting_of(m)));
            if (!front)
                activate(to);
        }
        return;
    }
    const std::string primary = primary_screen();
    auto              bit     = g_bars.find(primary);
    if (bit == g_bars.end())
        return;
    const auto& tasks = bit->second.rows->rows();
    if (vk == 'T')   // along the buttons, from the one in front (Shift: backwards)
    {
        if (tasks.empty())
            return;
        const size_t n    = tasks.size();
        const size_t step = (mods & kIpcModShift) ? n - 1 : 1;
        size_t       at   = (mods & kIpcModShift) ? n - 1 : 0;
        auto cur = std::find_if(tasks.begin(), tasks.end(), [](const ui::TaskRow& r) { return r.key == g_chosen; });
        auto act = std::find_if(tasks.begin(), tasks.end(), [](const ui::TaskRow& r) { return r.active; });
        if (cur != tasks.end())
            at = ((size_t)(cur - tasks.begin()) + step) % n;
        else if (act != tasks.end())
            at = ((size_t)(act - tasks.begin()) + step) % n;
        const std::string next = tasks[at].key;   // copied: the rows change below
        set_chosen(next);
        return;
    }
    // Win+1..9, Win+0 the tenth: the primary bar's items, its pins first.
    const int n = vk == '0' ? 10 : vk - '0';
    if (n < 1)
        return;
    // Every pin has its number, a pin stepped aside for its running app too
    // (pinnedAppsAsButtonsWhenOpen off): with only the pins shown counted,
    // starting an app moved every later pin's number down one.
    const std::vector<ui::PinRow> pinRows = pins::numbered_rows(primary);
    const bool shift = (mods & kIpcModShift) != 0, ctrl = (mods & kIpcModCtrl) != 0, alt = (mods & kIpcModAlt) != 0;
    if ((size_t)n <= pinRows.size())
    {
        const ui::PinRow& p = pinRows[(size_t)n - 1];
        // A group: its apps' menu (Alt: its own menu), as a click opens them.
        if (p.group)
        {
            ask_menu(primary, alt ? ui::MenuKind::PinMenu : ui::MenuKind::GroupApps, p.at);
            return;
        }
        if (p.path.empty())
            return;
        if (alt)   // its jump list: the pin's menu -- or, stepped aside, its window's button's
        {
            bool shown = false;
            if (auto* pm = pins::rows_for(primary))
                for (int i = 0; i < pm->count() && !shown; ++i)
                    shown = pm->row(i).at == p.at;
            if (!shown)
                for (const auto& r : tasks)
                    if (pins::runs_as(p.path, hwnd_of(r.key)))
                    {
                        ask_menu(primary, ui::MenuKind::WindowMenu, r.key);
                        return;
                    }
            ask_menu(primary, ui::MenuKind::PinMenu, p.at);
            return;
        }
        if (shift)   // a new instance, whatever runs
        {
            pins::launch_pin(p.path, launch_screen(primary));
            return;
        }
        // A pin whose app has a window: to that window, as Windows does (in
        // the bar's order). Ctrl: the next of its windows after the one in
        // front, round.
        std::vector<HWND> mine;
        for (HWND h : g_order)
            if (pins::runs_as(p.path, h))
                mine.push_back(h);
        if (mine.empty())
        {
            pins::launch_pin(p.path, launch_screen(primary));
            return;
        }
        size_t at = 0;
        if (ctrl)
        {
            // In front as a click reads it (in_front): its dialog, a packaged
            // app's inner window or a hung app's ghost counts as the window.
            // Asked of the foreground alone, those started again at the first.
            const HWND fg  = ::GetForegroundWindow();
            auto       cur = std::find_if(mine.begin(), mine.end(), [fg](HWND h) { return in_front(h, fg); });
            if (cur != mine.end())
                at = ((size_t)(cur - mine.begin()) + 1) % mine.size();
        }
        activate(key_of(mine[at]));
        return;
    }
    // Then the task buttons, without those a stepped-aside pin's number
    // already reaches.
    std::vector<const ui::TaskRow*> buttons;
    for (const auto& r : tasks)
        if (!pins::steps_aside_for(primary, hwnd_of(r.key)))
            buttons.push_back(&r);
    const size_t t = (size_t)n - pinRows.size() - 1;
    if (t >= buttons.size())
        return;
    const ui::TaskRow& row = *buttons[t];
    if (alt)
        ask_menu(primary, ui::MenuKind::WindowMenu, row.key);
    else if (shift)
        launch_new(row.key, launch_screen(primary));
    else if (row.stack && stack_buttons())
        // A stack button: its column, as its click opens it (taskbutton.dil).
        ask_menu(primary, ui::MenuKind::StackColumn, row.key);
    else
        activate(row.key);
}

void activate_button(const std::string& key) { activate(front_key_of(key)); }

void launch_new(const std::string& key, const std::string& screen)
{
    // A window of the shell's own (its Settings): another winzee_shell.exe
    // only waits for this one and ends (app.cpp only_one_shell) -- nothing
    // came of the click. Brought forward instead, as a single-instance app
    // answers it.
    DWORD pid = 0;
    if (::GetWindowThreadProcessId(hwnd_of(key), &pid) && pid == ::GetCurrentProcessId())
    {
        bring_forward(key);   // never minimized, as activate() would one in front
        return;
    }
    // What pinning it would save (its app's relaunch command, its Start Menu
    // shortcut, its program), as Windows' own taskbar starts another one;
    // else its program or packaged ID as the window shows it.
    std::string path = pins::launch_target(key);
    if (path.empty())
        path = launch_path_of(hwnd_of(key));
    if (path.empty())
    {
        dil::log_info("winzee", "tasks: no app known to start again for window %s", key.c_str());
        return;
    }
    pins::launch(path, screen);
}

std::string front_key(const std::string& key) { return front_key_of(key); }

// What a button does goes to the window acting for its own (a hung app's
// ghost: WindowTracker::acting), each action below.
static HWND acting_of(HWND hwnd) { return WindowTracker::instance().acting(hwnd); }

// The window to put in front for `acts`: the popup it owns that was last
// active, when that is in sight -- as Windows' own taskbar, and
// pins::bring_to_front, do. With a dialog up the window itself is disabled:
// brought forward alone it was the active window and took no key, its dialog
// left without the focus. A popup with a button of its
// own is only meant when the window cannot take the focus itself.
static HWND front_target(HWND acts)
{
    if (::IsIconic(acts))
        return acts;   // its popups are hidden with it: restored, they come back
    const HWND popup = ::GetLastActivePopup(acts);
    if (!popup || popup == acts || !::IsWindowVisible(popup))
        return acts;
    if (::IsWindowEnabled(acts) && WindowTracker::instance().find(popup))
        return acts;
    return popup;
}

void bring_forward(const std::string& key) { switch_to(front_key_of(key)); }

void switch_to(const std::string& key)
{
    const HWND acts = acting_of(hwnd_of(key));
    if (!::IsWindow(acts))
        return;
    const HWND hwnd = front_target(acts);
    if (::GetForegroundWindow() == hwnd && !::IsIconic(hwnd))
        return;   // there already
    // activate()'s way forward, without its minimize: the user is still
    // holding the drag, Explorer's drag loop running -- no key is injected
    // (pins::bring_to_front's), which that loop would read.
    ::SwitchToThisWindow(hwnd, TRUE);
}

int mouse_hover_ms()
{
    UINT ms = 0;
    return ::SystemParametersInfoW(SPI_GETMOUSEHOVERTIME, 0, &ms, 0) && ms > 0 ? (int)ms : 400;
}

bool is_minimized(const std::string& key)
{
    const HWND hwnd = acting_of(hwnd_of(key));
    return ::IsWindow(hwnd) && ::IsIconic(hwnd);
}

namespace {

DWORD content_pid(HWND hwnd);   // below, with End task's helpers

// Whether `hwnd` counts as the window in front, `fg` being the foreground.
// The tracker's `active` is right where the foreground is an untracked inner
// window of the app's (ApplicationFrameWindow, WinUI 3): it is trusted then.
// But it stays on when the foreground goes to a window the tracker never
// marks -- the shell's own apps menu (its WinEvents skip this process), a
// tool window, another app's window -- and a click then minimized a window
// that was behind.
bool in_front(HWND hwnd, HWND fg)
{
    if (fg == hwnd || (fg && fg == acting_of(hwnd)))
        return true;
    const TrackedWindow* w = WindowTracker::instance().find(hwnd);
    if (!w || !w->active)
        return false;
    if (!fg)
        return true;
    DWORD pid = 0;
    ::GetWindowThreadProcessId(fg, &pid);
    if (pid == ::GetCurrentProcessId())
        return false;   // a window of the shell's: the apps menu, settings
    const HWND root  = ::GetAncestor(fg, GA_ROOT);
    const HWND owner = ::GetAncestor(fg, GA_ROOTOWNER);
    if (root == hwnd || owner == hwnd)
        return true;    // its dialog, or a part of it
    if (WindowTracker::instance().find(root) || WindowTracker::instance().find(owner))
        return false;   // another window with a button of its own
    // An untracked window: the app's own inner one counts as it (a packaged
    // app's content), one of another process's does not. A packaged app's
    // frame (ApplicationFrameHost's) counts its content's process only: any
    // process counted, and a click with an untracked popup of another app in
    // front (a launcher's) minimized Calculator.
    DWORD mine = 0;
    ::GetWindowThreadProcessId(hwnd, &mine);
    if (pid == mine)
        return true;
    wchar_t cls[64] = {};
    ::GetClassNameW(hwnd, cls, 64);
    if (wcscmp(cls, L"ApplicationFrameWindow") != 0)
        return false;
    const DWORD content = content_pid(hwnd);
    return content != 0 && pid == content;
}

} // namespace

void activate(const std::string& key)
{
    HWND hwnd = hwnd_of(key);
    if (!::IsWindow(hwnd))
        return;
    HWND fg = ::GetForegroundWindow();
    // A stack's button (its first window's key): it shows the stack in front
    // while any of its windows is, so its click is the stack's -- that window
    // minimized; none in front, the first brought forward. (It always went to
    // the first window: with another of the stack in front, a click brought
    // the first instead of minimizing -- "sometimes it works".)
    // (With a stack button, no window's key is the stack's button: each click
    // is a column entry's, for its own window.)
    if (const int id = stack_of(hwnd); id && !stack_buttons())
    {
        const std::vector<HWND> members = members_of(id);
        if (!members.empty() && members.front() == hwnd)
            for (HWND m : members)
            {
                if (in_front(m, fg) && !::IsIconic(acting_of(m)))
                {
                    // clickMinimizesFront off: the stack is in front already,
                    // and stays as it is.
                    if (ui::Cfg::clickMinimizesFront())
                        ::PostMessageW(acting_of(m), WM_SYSCOMMAND, SC_MINIMIZE, 0);
                    return;
                }
            }
    }
    // Both checks, as winzoo: `active` from the shell hook is right for
    // ApplicationFrameWindow apps, the foreground for every other -- `active`
    // only while nothing else with a say is in front (in_front).
    const bool front = in_front(hwnd, fg);
    const HWND acts  = acting_of(hwnd);
    if (front && !::IsIconic(acts) && !ui::Cfg::clickMinimizesFront())
        return;   // in front already, and a click does not minimize it
    const bool mini  = front && !::IsIconic(acts);
#if WZ_SWITCH_DIAGNOSTICS
    // The click's timing (ClickTrace): only when the button has something to
    // show for it (not lit already, not minimized already).
    const TrackedWindow* tw = WindowTracker::instance().find(hwnd);
    g_click.pending  = tw && (mini ? !tw->minimized : !tw->active);
    g_click.hwnd     = hwnd;
    g_click.minimize = mini;
    // In DWORD arithmetic, as GetMessageTime's own value is the tick count
    // cast: a signed subtraction overflowed once the count passed 2^31.
    g_click.input_ms = (long)(::GetTickCount() - (DWORD)::GetMessageTime());
    g_click.t0       = std::chrono::steady_clock::now();
#endif
    if (mini)
    {
        // Through the app's own window procedure: an ApplicationFrameWindow
        // app minimizes its frame and its content together.
        ::PostMessageW(acts, WM_SYSCOMMAND, SC_MINIMIZE, 0);
#if WZ_SWITCH_DIAGNOSTICS
        g_click.call_ms = ms_since(g_click.t0);
#endif
        return;
    }
    // Restores a minimized window or brings one forward, across integrity
    // levels, where SetForegroundWindow would only flash its button. Its
    // dialog, when it has one up (front_target).
    ::SwitchToThisWindow(front_target(acts), TRUE);
#if WZ_SWITCH_DIAGNOSTICS
    g_click.call_ms = ms_since(g_click.t0);
    const HWND after = ::GetForegroundWindow();
    if (after != hwnd)
        dil::log_info("winzee", "tasks: click on %p: not in front when SwitchToThisWindow returned (%p is)", (void*)hwnd,
                      (void*)after);
#endif
}

void move(const std::string& from, const std::string& to)
{
    if (!ui::Cfg::reorderTaskButtons() || from == to)
        return;
    const HWND f = hwnd_of(from), t = hwnd_of(to);
    if (order_index(f) >= g_order.size() || order_index(t) >= g_order.size())
        return;
    // What each button stands for: a stack moves as a whole, and lands
    // beside a stack, never inside it.
    const std::vector<HWND> moving = block_of(f), target = block_of(t);
    if (std::find(target.begin(), target.end(), f) != target.end())
        return;
    // Dragged towards the end: after `to`'s run; towards the start: before it.
    const bool later = order_index(moving.front()) < order_index(target.front());
    erase_from_order(moving);
    const size_t at = later ? order_index(target.back()) + 1 : order_index(target.front());
    g_order.insert(g_order.begin() + (ptrdiff_t)std::min(at, g_order.size()), moving.begin(), moving.end());
    save_app_order();
    refresh_all();
}

dil::Model<ui::TaskRow>* stack_rows(int id)
{
    auto& model = g_stackRows[id];
    if (!model)
    {
        model = std::make_unique<dil::VecModel<ui::TaskRow>>();
        refresh_stacks();
    }
    return model.get();
}

void stack_onto(const std::string& from, const std::string& onto)
{
    if (!stacks_on() || from == onto)
        return;
    const HWND f = hwnd_of(from), o = hwnd_of(onto);
    if (order_index(f) >= g_order.size() || order_index(o) >= g_order.size())
        return;
    if (stack_of(f) && stack_of(f) == stack_of(o))
        return;   // already together
    // The stack it joins: `onto`'s, or a new one with `onto` first.
    int id = stack_of(o);
    if (!id)
    {
        id           = g_nextStack++;
        g_stackOf[o] = id;
    }
    // What joins: a stack's whole run when its bar button was dragged (its
    // first window), else the window alone (one dragged out of a column).
    const std::vector<HWND> b = block_of(f);
    const std::vector<HWND> moving = (stack_of(f) && b.front() == f) ? b : std::vector<HWND>{ f };
    // Onto an app's automatic stack (combineTaskButtons): a window of that app
    // taken out earlier is simply back in it; anything else makes the stack
    // the user's own from here on (auto_combine leaves it alone, and makes the
    // app a new one when two more of its windows open).
    if (is_auto_stack(id))
    {
        const std::string app   = app_of(o);
        bool              other = false;
        for (HWND h : moving)
            other = other || app_of(h) != app;
        if (other)
        {
            g_autoStacks.erase(app);
            g_autoIds.erase(id);
        }
    }
    for (HWND h : moving)
    {
        g_loose.erase(h);
        g_awayStack.erase(h);   // the stack it was in before is not its any more
    }
    erase_from_order(moving);
    for (HWND h : moving)
        g_stackOf[h] = id;
    const std::vector<HWND> members = members_of(id);
    const size_t            at      = order_index(members.back()) + 1;
    g_order.insert(g_order.begin() + (ptrdiff_t)std::min(at, g_order.size()), moving.begin(), moving.end());
    save_app_order();
    refresh_all();
}

void stack_move(const std::string& key, int to)
{
    const HWND h  = hwnd_of(key);
    const int  id = stack_of(h);
    if (!id)
        return;
    std::vector<HWND> members = members_of(id);
    const auto        mine    = std::find(members.begin(), members.end(), h);
    if (mine == members.end())
        return;   // marked for the stack but not in the order (never, as they are kept): nothing to move
    const size_t first = order_index(members.front());
    members.erase(mine);
    members.insert(members.begin() + std::clamp<ptrdiff_t>(to, 0, (ptrdiff_t)members.size()), h);
    // The run rewritten in place: a stack's windows are side by side in g_order.
    std::copy(members.begin(), members.end(), g_order.begin() + (ptrdiff_t)first);
    // The apps' saved order too, as every other drag keeps it: a stack of
    // several apps reordered in its column put a new app first on the bar,
    // and a new window of those apps went by the order from before.
    save_app_order();
    refresh_all();
}

void stack_drop(const std::string& key, const std::string& screen)
{
    const HWND h  = hwnd_of(key);
    const int  id = stack_of(h);
    if (!id)
        return;
    const std::vector<HWND> members = members_of(id);
    if (members.empty())
        return;
    POINT                   pt{};
    ::GetCursorPos(&pt);
    RECT r{};
    // On the stack's own button: its first window from now on -- or, a stack
    // button standing for them all, it stays where it was.
    if (button_rect(key_of(members.front()), screen, r) && ::PtInRect(&r, pt))
    {
        if (!stack_buttons())
            stack_move(key, 0);
        return;
    }
    // Out of the stack. Over the bar: beside the button under the pointer,
    // before or after it by which half; elsewhere: right after the stack.
    // (Out of its app's automatic stack: it stays out, g_loose.)
    if (is_auto_stack(id))
        g_loose.insert(h);
    g_stackOf.erase(h);
    g_awayStack.erase(h);
    erase_from_order({ h });
    const std::vector<HWND> rest = members_of(id);
    size_t                  at   = rest.empty() ? g_order.size() : order_index(rest.back()) + 1;
    RECT                    br{};
    const HWND              bar  = bar_window(screen);
    if (bar && ::GetWindowRect(bar, &br) && ::PtInRect(&br, pt))
    {
        const bool vertical = ui::Cfg::vertical();
        auto       bit      = g_bars.find(screen);
        if (bit != g_bars.end())
            for (const auto& row : bit->second.rows->rows())
                if (button_rect(row.key, screen, r) &&
                    (vertical ? (pt.y >= r.top && pt.y < r.bottom) : (pt.x >= r.left && pt.x < r.right)))
                {
                    // Level with its own stack's button (its row still names
                    // this window, the stack's first until now, which is out
                    // of the order): after what is left of the stack, as
                    // above -- it went to the end of the row.
                    if (hwnd_of(row.key) == h)
                        break;
                    const std::vector<HWND> under = block_of(hwnd_of(row.key));
                    const bool after = vertical ? pt.y >= (r.top + r.bottom) / 2 : pt.x >= (r.left + r.right) / 2;
                    at = after ? order_index(under.back()) + 1 : order_index(under.front());
                    break;
                }
    }
    g_order.insert(g_order.begin() + (ptrdiff_t)std::min(at, g_order.size()), h);
    save_app_order();
    refresh_all();
}

bool pointer_on_own_popup()
{
    POINT pt{};
    if (!::GetCursorPos(&pt))
        return false;
    HWND at = ::WindowFromPoint(pt);
    HWND root = at ? ::GetAncestor(at, GA_ROOT) : nullptr;
    DWORD pid = 0;
    if (!root || !::GetWindowThreadProcessId(root, &pid) || pid != ::GetCurrentProcessId())
        return false;
    // Not a bar (the button's own hover covers that): a window of the shell's
    // that pops up -- the column. Told apart as bar_window.cpp tells its bars,
    // not by a second copy of their title here.
    return !is_bar_window(root);
}

void break_stack(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    // Its windows stay where they are, side by side in the stack's order:
    // spread on the bar where the stack was. (An app's automatic stack: its
    // windows stay out of it, g_loose; the app's later windows combine anew.)
    const bool automatic = is_auto_stack(id);
    for (auto it = g_stackOf.begin(); it != g_stackOf.end();)
    {
        if (it->second != id)
        {
            ++it;
            continue;
        }
        if (automatic)
            g_loose.insert(it->first);
        it = g_stackOf.erase(it);
    }
    // Broken for its windows away just now too.
    for (auto it = g_awayStack.begin(); it != g_awayStack.end();)
        it = it->second == id ? g_awayStack.erase(it) : std::next(it);
    refresh_all();
}

void stack_pop(const std::string& key, bool first)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    const std::vector<HWND> members = members_of(id);
    if (members.empty())
        return;
    // Its place in g_order is the run's first or last already: out of the
    // stack, its button comes right before or after the stack's. (A stack
    // left with one window is none: normalize_stacks.)
    const HWND out = first ? members.front() : members.back();
    if (is_auto_stack(id))
        g_loose.insert(out);   // out of its app's automatic stack: it stays out
    g_stackOf.erase(out);
    g_awayStack.erase(out);
    refresh_all();
}

void stack_open_all(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    const std::vector<HWND> members = members_of(id);
    // Each put in front in turn, the last first: the stack's order from the
    // top down, the first in front. Each the whole way (bring_to_front):
    // raised without the front (SetWindowPos, SWP_NOACTIVATE), Windows kept
    // other apps' windows under the one in front -- only one came forward.
    for (auto it = members.rbegin(); it != members.rend(); ++it)
        pins::bring_to_front(*it);
}

void stack_hide_all(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    for (HWND h : members_of(id))
        if (!::IsIconic(acting_of(h)))
            ::PostMessageW(acting_of(h), WM_SYSCOMMAND, SC_MINIMIZE, 0);
}

void stack_close_all(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    // Asked, as "Close window" asks each: an app may still ask to save.
    for (HWND h : members_of(id))
        ::PostMessageW(acting_of(h), WM_SYSCOMMAND, SC_CLOSE, 0);
}

namespace {

// The last process said in shell.log to be one that cannot be ended: said
// once, not at every right-click of its window.
DWORD g_end_refused_pid = 0;

// When the process started (FILETIME as a number), 0 not known.
ULONGLONG started_at(HANDLE p)
{
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!::GetProcessTimes(p, &created, &exited, &kernel, &user))
        return 0;
    return ((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime;
}

// Windows' End task setting is on, wherever this Windows keeps it (read each
// time a menu opens: the user may switch it with winzee running).
bool end_task_enabled() { return end_task_setting::on(); }

std::wstring image_of(DWORD pid)
{
    std::wstring exe;
    if (HANDLE p = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid))
    {
        // A longer path than MAX_PATH too (path_util.h, as the tracker's
        // process_path): a program deep in a long folder had no image here,
        // and so no End task.
        exe = GetProcessImagePath(p);
        ::CloseHandle(p);
    }
    return exe;
}

// The file name of an image path: "C:\...\Code.exe" -> "Code.exe".
const wchar_t* file_of(const std::wstring& exe)
{
    const size_t slash = exe.find_last_of(L"\\/");
    return exe.c_str() + (slash == std::wstring::npos ? 0 : slash + 1);
}

bool is_class(HWND hwnd, const wchar_t* cls)
{
    wchar_t name[64] = {};
    return ::GetClassNameW(hwnd, name, _countof(name)) && wcscmp(name, cls) == 0;
}

// A packaged app's AppUserModelID, from its process; "" for an unpackaged one.
std::wstring process_aumid(DWORD pid) { return GetProcessAumid(pid); }   // path_util.h

// The process that draws the window: its own, except for a packaged app's
// frame, which is ApplicationFrameHost's (every such app's -- never what to
// end). The app's process owns the frame's Windows.UI.Core.CoreWindow: a
// child of the frame while the app shows, a top-level window of its own while
// it is minimized, found then by the frame's AppUserModelID (Wisp's way,
// ..\wisp\src\commands\open_windows.rs owner). 0: not known.
DWORD content_pid(HWND hwnd)
{
    DWORD frame = 0;
    ::GetWindowThreadProcessId(hwnd, &frame);
    if (!frame || _wcsicmp(file_of(image_of(frame)), L"ApplicationFrameHost.exe") != 0)
        return frame;
    struct Find { DWORD frame; DWORD pid; } in{ frame, 0 };
    ::EnumChildWindows(hwnd, [](HWND child, LPARAM lp) -> BOOL {
        auto* f = reinterpret_cast<Find*>(lp);
        if (!is_class(child, L"Windows.UI.Core.CoreWindow"))
            return TRUE;
        DWORD pid = 0;
        ::GetWindowThreadProcessId(child, &pid);
        if (pid && pid != f->frame)
            f->pid = pid;
        return f->pid ? FALSE : TRUE;
    }, reinterpret_cast<LPARAM>(&in));
    if (in.pid)
        return in.pid;
    const std::string app = app_of(hwnd);
    if (app.compare(0, 6, "aumid:") != 0)
        return 0;
    const std::wstring aumid = store::widen(app.substr(6));
    HWND after = nullptr;
    while (HWND core = ::FindWindowExW(nullptr, after, L"Windows.UI.Core.CoreWindow", nullptr))
    {
        after     = core;
        DWORD pid = 0;
        ::GetWindowThreadProcessId(core, &pid);
        if (pid && pid != frame && _wcsicmp(process_aumid(pid).c_str(), aumid.c_str()) == 0)
            return pid;
    }
    return 0;
}

} // namespace

std::string end_task_target(const std::string& key)
{
    if (!end_task_enabled())
        return {};
    HWND hwnd = hwnd_of(key);
    if (!::IsWindow(hwnd))
        return {};
    const DWORD pid = content_pid(hwnd);
    if (!pid || pid == ::GetCurrentProcessId())
        return {};
    // Asked whether it could be ended -- and when it started, and its image
    // -- through one handle, then let go. (Its image was read through a
    // handle of its own first, the process opened twice at every right-click.)
    HANDLE p = ::OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!p)
    {
        const DWORD        err = ::GetLastError();
        const std::wstring exe = image_of(pid);   // for the line below only
        // Most often another integrity level (an elevated app): no item, as
        // the pick could only fail. Said once per process. (Explorer's is
        // never offered, below: not said either.)
        if (pid != g_end_refused_pid && !exe.empty() && _wcsicmp(file_of(exe), L"explorer.exe") != 0)
        {
            g_end_refused_pid = pid;
            dil::log_info("winzee", "tasks: End task: %s (pid %lu) cannot be opened (%lu): not offered",
                          store::narrow(file_of(exe)).c_str(), pid, err);
        }
        return {};
    }
    const std::wstring exe = GetProcessImagePath(p);
    // Explorer's windows (a folder window): ending it takes the desktop -- and
    // winzee.dll -- with it. Windows' own taskbar does not offer it either.
    if (exe.empty() || _wcsicmp(file_of(exe), L"explorer.exe") == 0)
    {
        ::CloseHandle(p);
        return {};
    }
    const bool      running = ::WaitForSingleObject(p, 0) != WAIT_OBJECT_0;
    const ULONGLONG started = started_at(p);
    ::CloseHandle(p);
    if (!running || !started)
        return {};
    return std::to_string(pid) + "/" + std::to_string(started);
}

void end_task(const std::string& target)
{
    // "<pid>/<start>", as end_task_target named it.
    const size_t slash = target.find('/');
    if (slash == std::string::npos)
        return;
    const DWORD     pid     = (DWORD)strtoul(target.c_str(), nullptr, 10);
    const ULONGLONG started = strtoull(target.c_str() + slash + 1, nullptr, 10);
    if (!pid || !started)
        return;
    HANDLE p = ::OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!p)
    {
        // ERROR_INVALID_PARAMETER: no such process any more. Anything else is a
        // refusal, which was said to be "gone" too.
        if (const DWORD err = ::GetLastError(); err == ERROR_INVALID_PARAMETER)
            dil::log_info("winzee", "tasks: End task: pid %lu is gone already", pid);
        else
            dil::log_warning("winzee", "tasks: End task: pid %lu cannot be opened (%lu): not ended", pid, err);
        return;
    }
    const std::string name = store::narrow(file_of(GetProcessImagePath(p)));   // through the handle held
    if (started_at(p) != started)
    {
        // The menu's process exited meanwhile and Windows gave its ID to another.
        dil::log_info("winzee", "tasks: End task: pid %lu exited meanwhile (now %s): nothing ended", pid,
                      name.c_str());
        ::CloseHandle(p);
        return;
    }
    // TerminateProcess's own error, read before the wait below: the message
    // gave whatever that wait left.
    const bool  ended = ::TerminateProcess(p, 1) != FALSE;
    const DWORD err   = ended ? 0 : ::GetLastError();
    if (ended || ::WaitForSingleObject(p, 0) == WAIT_OBJECT_0)
        dil::log_info("winzee", "tasks: End task: %s (pid %lu) ended", name.c_str(), pid);
    else
        dil::log_warning("winzee", "tasks: End task: %s (pid %lu) not ended (%lu)", name.c_str(), pid, err);
    ::CloseHandle(p);
}

void close(const std::string& key)
{
    HWND hwnd = acting_of(hwnd_of(key));
    if (::IsWindow(hwnd))
        ::PostMessageW(hwnd, WM_SYSCOMMAND, SC_CLOSE, 0);
}

void on_info(const IpcTaskInfo& rec)
{
    // The overlay's HICON is the DLL's, valid only until this WM_COPYDATA returns.
    // Drawn only when it changed: a progress step carries the same overlay.
    std::shared_ptr<Pixels> px;
    auto                    known = g_info.find(rec.hwnd);
    const bool same_overlay = known != g_info.end() && known->second.overlay && known->second.gen == rec.overlayGen;
    if (!rec.gone && rec.overlay && !same_overlay)
    {
        px = std::make_shared<Pixels>();
        if (!engine::icon_to_rgba((HICON)(uintptr_t)rec.overlay, 32, px->rgba, px->w, px->h))
            px.reset();
    }
    // A new overlay that could not be drawn: none is shown. The one before
    // stayed under the new one's number -- an old badge for a new count.
    const bool has_overlay = rec.overlay != 0 && (px || same_overlay);
    dil::post([rec, px, has_overlay] {
        {
            std::lock_guard<std::mutex> lock(g_overlays_lock);
            if (rec.gone || !has_overlay)
                g_overlays.erase(rec.hwnd);
            else if (px)
                g_overlays[rec.hwnd] = std::move(*px);
        }
        if (rec.gone)
            g_info.erase(rec.hwnd);
        else
        {
            Info&      i      = g_info[rec.hwnd];
            const bool ending = rec.progressState == 0 && i.state != 0;
            i.gen     = rec.overlayGen;
            i.overlay = has_overlay;
            if (ending)
            {
                // Shown as it was until the end holds (or new progress came).
                // Held once: every later record that still says "none" (an
                // overlay changed meanwhile) started the hold again, and an
                // app changing its overlay more often than the hold lasts
                // kept its bar for good.
                if (!i.ending)
                {
                    i.ending            = true;
                    const uint32_t hold = i.hold = ++g_hold_seq;
                    const uint32_t hwnd = rec.hwnd;
                    dil::after(kProgressHoldMs, [hwnd, hold] {
                        auto it = g_info.find(hwnd);
                        if (it == g_info.end() || it->second.hold != hold)
                            return;
                        it->second.state  = 0;
                        it->second.value  = 0;
                        it->second.ending = false;
                        if (!it->second.overlay)
                            g_info.erase(it);   // nothing left of it to show
                        patch_soon(IpcHwnd(hwnd));   // its button only
                    });
                }
            }
            else
            {
                // New progress (or none where none shows): a held end is off.
                i.hold = ++g_hold_seq;
                i.ending = false;
                i.state  = rec.progressState;
                i.value  = rec.progressValue;
                // No progress and no overlay: nothing to keep (winzee.dll
                // forgets it too).
                if (i.state == 0 && i.value == 0 && !i.overlay)
                    g_info.erase(rec.hwnd);
            }
        }
        patch_soon(IpcHwnd(rec.hwnd));   // its button only
    });
}

void reset_info()
{
    g_info.clear();
    {
        std::lock_guard<std::mutex> lock(g_overlays_lock);
        g_overlays.clear();
    }
    refresh_all();
}

bool is_primary(const std::string& screen)
{
    return screen == primary_screen();
}

void minimize(const std::string& key)
{
    HWND hwnd = acting_of(hwnd_of(key));
    if (::IsWindow(hwnd) && !::IsIconic(hwnd))
        ::PostMessageW(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
}

} // namespace tasks
} // namespace wz
