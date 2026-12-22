// Where the windows were, to put them back after the monitors went away and
// came back (a sleep, the displays off): Windows 11 gathers every window on
// whatever monitor is left at each step, and its own "remember window
// locations" does not bring them all back when the monitors return in steps
// (shell.log: one at 1024x768, one at 1920x1080, three, then
// the two there were -- with other \\.\DISPLAYn names).
//
// What is kept: the desktop's layout (each monitor's rectangle) and, for each
// window, its state and rectangle in it. Put back only when the layout is the
// same one again, and only for a window still in the state it was kept in.
// Plain Win32, no DIL types beyond the log. Frame thread only. The tracker
// (window_tracker.cpp) says when: see WindowTracker::keep_places.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <unordered_map>
#include <vector>

namespace wz {
namespace engine {

// What turns `hwnd`'s WINDOWPLACEMENT::rcNormalPosition into screen
// coordinates (added) and back (subtracted): it is in workspace coordinates
// for a window that is no tool window -- from the primary monitor's work
// area, not the screen's corner.
POINT workspace_origin(HWND hwnd);

class WindowPlaces
{
public:
    // Nothing kept.
    bool empty() const { return layout_.empty(); }
    void clear();
    // Every one of `windows` as it is now, in the layout as it is now, in the
    // place of what was kept. `say`: each one logged.
    void remember(const std::vector<HWND>& windows, bool say = false);
    // These read again or added, when the layout is still the one kept
    // (nothing otherwise: a window is not where its user put it then).
    void note(const std::vector<HWND>& windows);
    // `hwnd` is kept no longer: its user placed it since (a drag's end while
    // the monitors were other ones), and it is not put back over that.
    // True when it was kept.
    bool forget(HWND hwnd);
    // The monitors are the ones kept again.
    bool layout_is_back() const;
    // Each window kept that still lives and is somewhere else, or was
    // minimized since (as Windows does to the windows of a monitor that goes
    // away): asked back to its place and state (not waited for: a hung
    // app's window does not hold the caller). Returns how many were asked.
    //
    // The ones asked are then held (kHoldMs): something moves a window again
    // after the monitors are back -- once, a maximized Firefox
    // window was on the other monitor 5 s after it was put back, and the pass
    // at the unlock set it right; another time the monitors came back AT
    // the unlock, no pass followed, and it stayed there. So each move of a
    // held window, as Windows reports it (EVENT_OBJECT_LOCATIONCHANGE on its
    // thread alone), is said in the log and undone, up to kHoldAsks times --
    // until its user takes it (a mouse press in it, a drag, a Win+Arrow).
    int put_back();
    // No window held any longer.
    void end_hold();

    WindowPlaces() = default;
    ~WindowPlaces() { end_hold(); }
    WindowPlaces(const WindowPlaces&)            = delete;
    WindowPlaces& operator=(const WindowPlaces&) = delete;

private:
    struct Monitor
    {
        RECT rc{};
        bool primary = false;
    };
    enum class State { Normal, Maximized, Minimized };
    struct Place
    {
        DWORD pid   = 0;               // the handle may name another window later
        State state = State::Normal;
        RECT  rect{};                  // on screen (not for a minimized one)
        RECT  normal{};                // where it is restored to, on screen
        UINT  flags = 0;               // WPF_RESTORETOMAXIMIZED
    };
    static std::vector<Monitor> layout_now();
    static bool                 same(const std::vector<Monitor>& a, const std::vector<Monitor>& b);
    static bool                 read(HWND hwnd, Place& out);
    static bool                 settle(Place& p);

    enum class Put { Same, Asked, Refused, Left, Gone };
    // `hwnd` asked back to `was`, if it is somewhere else; said in the log.
    static Put put_one(HWND hwnd, const Place& was);

    struct Held
    {
        Place was;
        int   asks = 0;       // times put back again since the pass
        bool  up   = false;   // seen not minimized since the pass
    };
    static constexpr ULONGLONG kHoldMs   = 10000;
    static constexpr int       kHoldAsks = 3;
    static void CALLBACK on_hold_event(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG obj, LONG child, DWORD, DWORD);
    void                 hold_event(DWORD event, HWND hwnd, LONG obj, LONG child);
    void                 hold(const std::vector<HWND>& asked);
    void                 keep_held();

    std::vector<Monitor>            layout_;   // sorted by place
    std::unordered_map<HWND, Place> places_;
    std::unordered_map<HWND, Held>  held_;
    std::vector<HWINEVENTHOOK>      hold_hooks_;
    ULONGLONG                       held_at_ = 0;   // GetTickCount64 of the pass
};

} // namespace engine
} // namespace wz
