// The windows a taskbar shows a button for -- winzoo's WindowTracker and
// WinEventNotifier copied and adapted:
// no icons (src/engine/win_icons.* draws them on demand) and no
// drawing. Plain Win32, no DIL types. Frame thread only: the shell-hook
// window, the out-of-context WinEvent hooks and the reconcile timer are all
// delivered by the frame thread's message loop.
//
// Push, then a safety net, as winzoo: shell-hook messages and WinEvents add,
// drop, retitle and activate at once; a debounced Reconcile() after them
// catches what was missed, dropping a live-but-untrackable window only after
// a grace period, so a minimize animation never blinks a button away.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "src/engine/window_places.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace wz {
namespace engine {

struct TrackedWindow
{
    HWND         hwnd = nullptr;
    std::wstring title;
    std::wstring exe;             // the owning process's image path
    // A helper's window (Steam's from steamwebhelper.exe): the program of the
    // app that started that process, whose window it is -- "" when the window
    // is its own process's (helper_parent, window_tracker.cpp).
    std::wstring app_exe;
    bool         active    = false;
    bool         minimized = false;
    HMONITOR     monitor   = nullptr;   // where it is (where it was, while minimized)
    uint32_t     iconGen   = 0;          // bumped when its icon may have changed
    // Asking for attention (FlashWindowEx, as the shell hook's HSHELL_FLASH
    // says): until it comes in front or stops flashing.
    bool         flashing  = false;
};

class WindowTracker
{
public:
    // Calls `changed` (frame thread) after any change to windows().
    bool start(std::function<void()> changed);
    void stop();

    const std::vector<TrackedWindow>& windows() const { return windows_; }
    const TrackedWindow*              find(HWND hwnd) const;

    // The window that acts for `hwnd` now: the one Windows put in its place,
    // else `hwnd` itself. An app that stops answering for ~5 s gets a ghost
    // window over its own (class "Ghost", dwm.exe's, "<title> (Not
    // Responding)"), and the shell hook says so: HSHELL_WINDOWREPLACING
    // naming the ghost, then HSHELL_WINDOWREPLACED naming the window; the
    // other way round as the app answers again and the ghost goes
    // (tools\hung-window-probe.ps1). The window keeps its button,
    // as on Windows' own taskbar -- the ghost had one of its own, generic icon
    // and all, beside it -- and what the button does goes to the ghost: posted
    // to the hung window, a minimize waited in its queue until it answered,
    // and SwitchToThisWindow on it left a minimized ghost down. Posted to the
    // ghost, SC_MINIMIZE minimizes it, and SwitchToThisWindow brings it back.
    HWND acting(HWND hwnd) const;

    // Calls `row` (frame thread) when only a tracked window's own state
    // changed -- its title, its icon, whether it is in front, minimized or
    // flashing (each window that changed is told) -- and nothing about which
    // windows there are, their order or where they are, in place of
    // `changed`: one button is drawn again, not every bar's (a terminal's or
    // a player's title changes many times a second; the front changes at
    // every click and Alt+Tab). Without it, `changed` is called.
    void on_row_changed(std::function<void(HWND)> row) { row_changed_ = std::move(row); }
    // Calls `gone` (frame thread) for every window Windows reports destroyed,
    // tracked or not (a tray icon's hidden owner window is not).
    void on_destroyed(std::function<void(HWND)> gone) { destroyed_ = std::move(gone); }
    // Calls `changed` (frame thread) when the input language may have
    // changed: the shell hook's HSHELL_LANGUAGE, and another window in front
    // (each has its own). Also when the system's time was set (WM_TIMECHANGE):
    // what the bars' clock and language indicator are read again for.
    // `front`: only another window in front -- the caller can tell whether
    // its language is another one (it usually is not), and leave the bars be.
    // The shell hook and the foreground event both say so: twice a switch.
    void on_language(std::function<void(bool front)> changed) { language_ = std::move(changed); }
    // Calls `changed` (frame thread) when Windows' accent colour or its
    // light or dark mode changed (the broadcasts every top-level window gets).
    void on_system_colors(std::function<void()> changed) { colors_ = std::move(changed); }
    // Calls `changed` (frame thread) as the bars go out of sight (true: the
    // session locked, or the displays turned off -- GUID_CONSOLE_DISPLAY_STATE)
    // and come back (false: unlocked with the displays on): what the shell's
    // own polls pause for.
    void on_session_lock(std::function<void(bool unseen)> changed) { lock_ = std::move(changed); }
    // Calls `changed` (frame thread) when the monitors changed
    // (WM_DISPLAYCHANGE: one plugged in or out, another made the primary),
    // the machine woke up or the session was unlocked: what is kept per
    // monitor is worked out again (the tray's bar, tray.cpp).
    void on_displays(std::function<void()> changed) { displays_ = std::move(changed); }
    // Calls `ending` (frame thread) as Windows ends the session (a sign-out, a
    // restart, a shut down): the process is ended after, with no call of its
    // own -- what is still to be written is written then or never.
    void on_session_end(std::function<void()> ending) { ending_ = std::move(ending); }
    // `hwnd`'s icon is another one now (engine::check_window_icon found so):
    // its picture is read again.
    void icon_changed(HWND hwnd);

    // An app told Windows' taskbar, through ITaskbarList, that `hwnd` has a
    // button (AddTab: `added`) or has none (DeleteTab) -- as winzee.dll
    // heard it at Explorer's task band (IpcTaskTab). Added: it gets a button
    // though its styles alone would give it none (a tool window, an owned
    // one), until it is destroyed or deleted again. Deleted: its button goes
    // at once. Without winzee.dll the second still holds, a little later:
    // DeleteTab marks the window (the ITaskList_Deleted property), which
    // should_track reads as Windows' own taskbar does.
    void tab_changed(HWND hwnd, bool added);

    // One of the shell's own windows with a button (the settings window) was
    // minimized, restored or moved: the WinEvents that say so for every other
    // window skip this process (WINEVENT_SKIPOWNPROCESS), and its button kept
    // its old state until some other event's reconcile.
    // Its owner tells, from its window procedure.
    void own_window_changed(HWND hwnd);

    // The windows of other virtual desktops get buttons too (setting
    // showAllDesktops); off, as Windows' own taskbar by default: only the
    // desktop in front's.
    void set_all_desktops(bool on);

    // The windows are put back where they were once the monitors that went
    // away while nobody looked (the displays off, the session locked) are
    // back as they were (setting keepWindowPlaces; window_places.h).
    void set_keep_places(bool on);

    static WindowTracker& instance();

private:
    static LRESULT CALLBACK sink_proc(HWND, UINT, WPARAM, LPARAM);
    static void CALLBACK    win_event(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);

    bool should_track(HWND hwnd) const;
    int  index_of(HWND hwnd) const;
    bool add_quietly(HWND hwnd);
    void add(HWND hwnd);
    void remove(HWND hwnd);
    void set_active(HWND hwnd);
    void mark_active(HWND hwnd);
    // An activation event: lights the window in front now (read again), not
    // the one the event named; `via` says which event, for the log.
    void front_event(HWND told, const char* via);
    void refresh(HWND hwnd, bool icon);
    void on_shell_message(WPARAM code, HWND hwnd);
    void on_win_event(DWORD event, HWND hwnd);
    // Windows put `now` in the place of `old` (the shell hook's
    // HSHELL_WINDOWREPLACING / REPLACED pair): see acting().
    void replaced(HWND old, HWND now);
    // `hwnd` gone: its replacement pair, if any, forgotten.
    void forget_replacement(HWND hwnd);
    // The whole desktop is looked through after a display change, an unlock
    // or a setting (full_due_); otherwise only the windows events named
    // (dirty_) and those in their grace (stale_since_). True while a window
    // is still in its grace (looked at again then).
    bool reconcile();
    // Minimized / monitor of each; true when any changed. `displays_changed`:
    // every window's monitor read again, a minimized one's too.
    bool update_states(bool displays_changed = false);
    // The same for one tracked window.
    bool update_state(HWND hwnd);
    void displays_changed(const char* why);
    // The session locked or unlocked, the displays off or on: the shell's
    // polls (lock_) paused while nobody can see the bars.
    void set_unseen(bool locked, bool display_off);
    // A reconcile soon, of `hwnd` (an event named it) or of everything.
    void schedule(HWND hwnd, UINT ms);
    void schedule_full(UINT ms);
    // The reconcile timer set (a timer already set keeps its time, unless
    // this one is sooner).
    void arm(UINT ms);
    void notify();
    void reindex();
    // A cloaked window that is merely on another virtual desktop (not a
    // packaged app's suspended frame), as IVirtualDesktopManager says.
    bool on_other_desktop(HWND hwnd) const;

    std::vector<TrackedWindow>          windows_;
    // Each window's place in windows_: find() is asked for every window on
    // every refresh (tasks.cpp, pins.cpp), a linear search each time before.
    std::unordered_map<HWND, size_t>    index_;
    std::unordered_map<HWND, ULONGLONG> stale_since_;
    // A window replaced (acting): its stand-in, and back.
    std::unordered_map<HWND, HWND>      stand_in_;     // the window -> what stands in for it
    std::unordered_map<HWND, HWND>      stands_for_;   // the stand-in -> the window
    // HSHELL_WINDOWREPLACING's window, waiting for the HSHELL_WINDOWREPLACED
    // that names the one it replaces (replaced).
    HWND                                replacing_ = nullptr;
    // Windows an app asked a button for (ITaskbarList::AddTab), while they live.
    std::unordered_set<HWND>            told_;
    bool                                all_desktops_ = false;
    std::vector<HWINEVENTHOOK>          hooks_;
    std::function<void()>               changed_;
    std::function<void(HWND)>           row_changed_;
    void notify_row(HWND hwnd);
    std::function<void(HWND)>           destroyed_;
    std::function<void(bool front)>     language_;
    std::function<void()>               colors_;
    std::function<void(bool locked)>    lock_;
    std::function<void()>               displays_;
    std::function<void()>               ending_;
    // The window Windows last said is in front, tracked or not: one that
    // gets its button only afterwards (made with no title yet) is marked in
    // front as it is added.
    HWND                                front_      = nullptr;
    // Each tracked window's iconGen starts at a number of its own: a handle
    // Windows gives out again names another picture (its source differs).
    uint32_t                            next_gen_   = 0;
    HWND                                sink_       = nullptr;
    UINT                                shell_msg_  = 0;
    bool                                due_        = false;   // a reconcile is scheduled soon
    ULONGLONG                           due_at_     = 0;       // ...for then (GetTickCount64)
    // What the next reconcile looks at: the windows events named, or (with
    // full_due_) every window on the desktop. A reconcile after a single
    // window's event walked every top-level window before.
    std::unordered_set<HWND>            dirty_;
    bool                                full_due_   = false;
    // A reconcile is under way. With showAllDesktops it asks Explorer about
    // each cloaked window (on_other_desktop, a call into another process),
    // and the frame thread handles messages while it waits: a window event
    // handled then added or removed a window under the reconcile's own walk
    // of windows_. What comes meanwhile is kept
    // (deferred_) and handled once the reconcile is done.
    bool                                reconciling_ = false;
    std::vector<std::function<void()>>  deferred_;
    // True when `f` was kept for after the reconcile under way (the caller
    // then does nothing now); false when there is none. A template: `f` is
    // made a std::function only when it is kept -- one was made (and thrown
    // away) for every window event on the desktop, a child window's destroy
    // among them, with no reconcile under way.
    template <class F>
    bool defer(F&& f)
    {
        if (!reconciling_)
            return false;
        deferred_.emplace_back(std::forward<F>(f));
        return true;
    }
    // Where the windows were (set_keep_places): kept as the bars go out of
    // sight and followed while in sight (keep_places, after each reconcile).
    bool                                keep_places_  = false;
    WindowPlaces                        places_;
    // The displays changed since: the windows may be anywhere, and are put
    // back when the monitors kept are back.
    bool                                places_moved_ = false;
    void                                keep_places(bool full, const std::vector<HWND>& read);
    std::vector<HWND>                   handles() const;
    bool                                locked_     = false;   // the session is locked
    bool                                display_off_ = false;  // the displays are off
    HPOWERNOTIFY                        display_note_ = nullptr;

    static constexpr ULONGLONG kStaleGraceMs   = 800;
    static constexpr UINT      kDebounceMs     = 120;
    // No safety-net timer: a look through the whole desktop every 60 s (the
    // "heartbeat", 10 s before that) logged what it caught that no event had
    // told of, and in 129 shell runs it caught
    // nothing and dropped nothing. Gone since. The whole desktop is
    // still looked through when something says it may have changed unseen:
    // the displays, a wake, an unlock, the displays back on, a setting.
};

// A monitor's device name ("\\.\DISPLAY1"), as DIL's Screen.name says it.
std::wstring monitor_name(HMONITOR m);
// The monitor on that device name's output, as a name that stays its own
// ("GSM5C8A#4&1749cc3e&3&UID4167": model, then port): Windows numbers the
// DISPLAYn names again after a driver reload or a reconnect, swapping two
// monitors' names. "" when it cannot be read.
std::wstring monitor_id(const std::wstring& name);
// The monitor of that device name (Screen.name); null when there is none.
HMONITOR monitor_by_name(const std::wstring& name);
// When `hwnd` is drawn by a helper process of another app (Steam's window by
// steamwebhelper.exe), that app's program, as TrackedWindow::app_exe says it
// for a tracked window; "" otherwise. Tracked or not. Frame thread.
std::wstring helper_app(HWND hwnd);
// The process that started `pid` (its parent's id, which may have ended since)
// and when `pid` itself started (FILETIME ticks). False when it cannot be read.
// Any thread.
bool process_origin(DWORD pid, DWORD& parent, uint64_t& created);

} // namespace engine
} // namespace wz
