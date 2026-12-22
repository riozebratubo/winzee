// Hiding the Windows 11 taskbar. See taskbar.h. The bars
// are hidden only while winzee_shell's own bars are up (SetWanted).
//
// Threading: a window can only be subclassed (SetWindowSubclass) from the
// thread that owns it. Bars made after we load are caught in the
// CreateWindowExW hook, which runs on the creating thread. Bars that already
// exist may belong to another thread than WzStartup's: for those a one-shot
// WH_GETMESSAGE hook is put on the owning thread and a registered message is
// posted to the bar, so the adoption runs there -- of every bar that thread
// owns, at once. Posting (not sending) means that thread can never deadlock
// on us.
//
// Each bar's state (BarState) is the subclass's reference data: made when the
// bar is adopted, freed with the window, and only ever touched on the bar's
// own thread.

#include "taskbar.h"
#include "hooks.h"
#include "link.h"
#include "location.h"
#include "taskband.h"
#include "tray.h"
#include "winzee/ipc.h"
#include "winzee/taskbar_state.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <cstdarg>
#include <cstdio>
#include <atomic>
#include <mutex>
#include <vector>

extern HMODULE g_hModule;

#ifndef EVENT_OBJECT_UNCLOAKED
#define EVENT_OBJECT_UNCLOAKED 0x8018
#endif

namespace winzee::taskbar {
namespace {

constexpr UINT_PTR kSubclassId = 0x577A4545;   // 'WzEE'
constexpr UINT_PTR kTimerId    = 0x577A0001;
// Explorer is still laying the bar out when it is created: the first hide waits
// this long, then the same timer keeps watch at kWatchdogMs.
constexpr UINT kFirstHideMs = 1500;
// Not shorter, even with winzee's bars already up (an Explorer restarted under
// a running shell): hidden 0.3 s after Explorer showed it, while Explorer was
// still starting, its bar and the work area flipped for six seconds instead
// of one blip (tried; tools/out/restart9*).
constexpr UINT kWatchdogMs  = 2000;

// Restoring the auto-hide state: checked kRestoreCheckMs after each ask, asked
// at most kRestoreTries times (ShowAgain).
constexpr UINT_PTR kRestoreTimerId = 0x577A0002;
constexpr UINT     kRestoreCheckMs = 700;
constexpr unsigned kRestoreTries   = 6;

enum class Kind { None, Primary, Secondary };

// One adopted bar: the subclass's reference data.
struct BarState {
    Kind     kind         = Kind::None;
    // winzee has hidden it: from then on it is refused shows.
    bool     hidden       = false;
    // Its first timer has run: Explorer has laid it out.
    bool     ready        = false;
    // A first-pass apply message is on its way.
    bool     firstPosted  = false;
    // When it was adopted (GetTickCount): the first pass is due kFirstHideMs
    // later. Also done from a posted message (FirstPassDue), since WM_TIMER
    // comes only when the thread's queue is otherwise empty -- and a busy one
    // (Explorer fighting docked bars over the work area right after a
    // restart) never is.
    DWORD    adoptedAt    = 0;
    // The auto-hide restore's asks so far; 0: none under way.
    unsigned restoreTries = 0;
    // The flags of a WM_WINDOWPOSCHANGED that showed it while winzee kept it
    // hidden (0: none seen since the last report): which way Explorer
    // brought it back, for the log (ReportShown).
    UINT     shownFlags   = 0;
    // When (GetTickCount, 0: never) a show was last refused while hidden:
    // by WM_WINDOWPOSCHANGING (SWP_SHOWWINDOW taken off) and by
    // WM_STYLECHANGING (WS_VISIBLE taken off). The watchdog's catch says how
    // long ago each was, to tell which way the show it found came.
    DWORD    posRefusedAt   = 0;
    DWORD    styleRefusedAt = 0;
    // The empty window region winzee gives the hidden bar (Clip): Explorer's
    // own region from before it, to give back (Unclip). `clipped`: winzee's
    // empty one is on (or was, should Explorer have set its own since).
    // `explorerRgn` null: Explorer had none. `explorerRgnFull`: it was the
    // whole window, so it is given back at the window's size then.
    bool     clipped         = false;
    HRGN     explorerRgn     = nullptr;
    bool     explorerRgnFull = false;
    // Explorer setting its own region over winzee's empty one, counted per
    // second (retakeAt: when this second began): should it answer each empty
    // region with its own, the two would trade them without end. Past
    // kMaxRetakes in a second winzee stops (clipGaveUp) until the bar is
    // next shown; the refusals and the watchdog still keep it hidden.
    DWORD    retakeAt        = 0;
    unsigned retakes         = 0;
    bool     clipGaveUp      = false;
};

// g_applyMsg's wParam: what the message asks.
constexpr WPARAM kApplyWanted = 0;   // hide or show, as g_wanted says (SetWanted)
constexpr WPARAM kApplyQuiet  = 1;   // its cloak came off (OnUncloaked): put back, no news for the link
constexpr WPARAM kApplyShown  = 2;   // it was shown while hidden (OnShown, WM_WINDOWPOSCHANGED): hidden again
constexpr WPARAM kApplyAutoHide = 3; // to the primary: its auto-hide looked at again (CheckAutoHide)
// kApplyShown's lParam: who saw it.
constexpr LPARAM kShownByEvent  = 1;   // EVENT_OBJECT_SHOW
constexpr LPARAM kShownByPosMsg = 2;   // its own WM_WINDOWPOSCHANGED
constexpr LPARAM kShownByStyle  = 3;   // its own WM_STYLECHANGED: WS_VISIBLE set directly
constexpr LPARAM kShownByRefusal = 4;  // a show WM_WINDOWPOSCHANGING refused: looked at once it returned

UINT g_adoptMsg = 0;   // RegisterWindowMessageW, set by AdoptExisting()
UINT g_applyMsg = 0;   // "hide or show now", posted to each bar by SetWanted()

// Whether the bars should be hidden: only while winzee_shell's bars are up.
// Written by the link thread, read on the bars' threads.
std::atomic<bool> g_wanted{ false };

// The primary bar, once its subclass is in place (TrayAdopted, read by the
// link thread).
std::atomic<HWND> g_primary{ nullptr };

// Told when the primary bar has been hidden or shown again (link.cpp).
std::atomic<HWND> g_notifyWnd{ nullptr };
std::atomic<UINT> g_notifyMsg{ 0 };

// ---- The primary bar's auto-hide, lost to a collision
//
// Waking from sleep the monitors come back in steps, and Explorer moves its
// auto-hide bars across them; one of its secondary bars can hold the edge the
// primary asks for, and the primary is left off auto-hide (ABM_GETSTATE 0 after
// the "already hidden on this side" message, tools/autohide-probe.py) -- its strip
// reserved again under winzee's bar. HideNow switches
// auto-hide on only as it first hides the bar, so nothing put it back.
//
// Armed by what says it may be lost -- that message (AutoHideCollision), a
// display change -- and acted on at the next move of one of Explorer's bars
// or display change, on the primary's own thread (kApplyAutoHide): read, and
// asked for again only when it is off while winzee hides the bar. No timer:
// each try follows a bar actually moving. At most kAutoHideTries per display
// change, should the edge stay held (each try that collides arms it again).
std::atomic<bool> g_autoHideArmed{ false };    // it may be lost: look at the next bar move
std::atomic<bool> g_autoHidePosted{ false };   // a kApplyAutoHide is on its way to the primary
std::atomic<int>  g_autoHideTries{ 0 };        // asks since the last display change
constexpr int     kAutoHideTries = 8;

// One-shot WH_GETMESSAGE hooks waiting to run on other threads.
std::mutex                              g_hooksLock;
std::vector<std::pair<DWORD, HHOOK>>    g_hooks;

void Log(const wchar_t* fmt, ...)
{
    // One line in one call (see link.cpp's Log).
    static constexpr wchar_t kPrefix[] = L"[winzee] ";
    constexpr size_t         kPre      = _countof(kPrefix) - 1;
    wchar_t buf[320];
    wcscpy_s(buf, kPrefix);
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnwprintf_s(buf + kPre, _countof(buf) - kPre - 2, _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) n = static_cast<int>(wcslen(buf + kPre));
    buf[kPre + n]     = L'\n';
    buf[kPre + n + 1] = L'\0';
    OutputDebugStringW(buf);
}

Kind KindOf(HWND hwnd)
{
    wchar_t cls[64];
    if (!GetClassNameW(hwnd, cls, _countof(cls)))
        return Kind::None;
    if (wcscmp(cls, L"Shell_TrayWnd") == 0)          return Kind::Primary;
    if (wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) return Kind::Secondary;
    return Kind::None;
}

// The bars are cloaked, not hidden (taskbar.h): the default.
// CloakTaskbar = 0 hides them instead.
bool Cloaking()
{
    static const bool on = wz::ReadRegDword(wz::kRegCloakTaskbar, 1) != 0;
    return on;
}

// Whether the watchdog timer is kept on while a bar is hidden: not for cloaked
// ones, whose cloak coming off is an event -- unless Windows refused the hook
// for it (WatchShows): nothing then put the cloak back.
std::atomic<bool> g_noUncloakEvent{ false };
bool NeedsWatchdog() { return !Cloaking() || g_noUncloakEvent.load(); }

bool IsCloaked(HWND hwnd)
{
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked;
}

void SetCloak(HWND hwnd, bool on)
{
    BOOL          v  = on ? TRUE : FALSE;
    const HRESULT hr = DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &v, sizeof v);
    if (FAILED(hr))
        Log(L"taskbar %p: %s failed (0x%08X)", hwnd, on ? L"cloak" : L"uncloak", static_cast<unsigned>(hr));
}

// Out of sight: cloaked, or hidden. True when it was in sight.
bool PutAway(HWND hwnd)
{
    if (Cloaking()) {
        if (!IsCloaked(hwnd)) {
            SetCloak(hwnd, true);
            return true;
        }
    } else if (IsWindowVisible(hwnd)) {
        ShowWindow(hwnd, SW_HIDE);
        return true;
    }
    return false;
}

// ---- The hidden bar's empty window region
//
// Hidden is not always enough: leaving a full-screen app with the pointer at
// the bottom of the screen, the auto-hide bar came up there and stayed until
// the pointer left it -- by a way none of the refusals below caught. Every
// show is undone only after it has drawn. An empty window region makes such
// a show draw nothing and take no clicks, whichever way it came (Wisp's way:
// ..\wisp\src\taskbar.rs clip). Set only once the bar is hidden: a region
// changed on a shown bar makes Explorer show it again (Wisp). Not for a
// cloaked bar, which DWM draws nothing of anyway.

bool IsClipped(HWND hwnd)
{
    RECT box{};
    return GetWindowRgnBox(hwnd, &box) == NULLREGION;
}

void ForgetExplorerRgn(BarState& bar)
{
    if (bar.explorerRgn)
        DeleteObject(bar.explorerRgn);
    bar.explorerRgn     = nullptr;
    bar.explorerRgnFull = false;
}

// Gives the hidden bar an empty region, keeping the one Explorer gave it.
// Idempotent: HideNow runs it on every hide.
void Clip(HWND hwnd, BarState& bar)
{
    if (Cloaking() || bar.clipGaveUp || IsClipped(hwnd))
        return;
    // Not clipped, though winzee had clipped it: Explorer set a region of its
    // own since. Said in shell.log (the first few), to learn when it does.
    if (bar.clipped) {
        constexpr unsigned kMaxRetakes = 5;
        const DWORD        now         = GetTickCount();
        if (now - bar.retakeAt > 1000) {
            bar.retakeAt = now;
            bar.retakes  = 0;
        }
        if (++bar.retakes > kMaxRetakes) {
            bar.clipGaveUp = true;
            Log(L"taskbar %p: Explorer keeps setting its own window region (%u in a second): left to it while hidden",
                hwnd, bar.retakes);
            link::PostNote(L"taskbar %p: Explorer keeps setting its own window region (%u in a second): left to it "
                           L"while hidden",
                           hwnd, bar.retakes);
            return;
        }
        static LONG retaken = 0;
        const LONG  n       = InterlockedIncrement(&retaken);
        Log(L"taskbar %p: Explorer set its own window region: emptied again (%ld so far)", hwnd, n);
        if (n <= 20)
            link::PostNote(L"taskbar %p: Explorer set its own window region: emptied again (%ld so far)", hwnd, n);
    }
    // Explorer's region now, which is what goes back.
    ForgetExplorerRgn(bar);
    HRGN copy = CreateRectRgn(0, 0, 0, 0);
    const int type = copy ? GetWindowRgn(hwnd, copy) : ERROR;
    if (type == ERROR || type == NULLREGION) {
        if (copy)
            DeleteObject(copy);
    } else {
        bar.explorerRgn = copy;
        RECT box{}, wr{};
        GetRgnBox(copy, &box);
        GetWindowRect(hwnd, &wr);
        bar.explorerRgnFull = type == SIMPLEREGION && box.left == 0 && box.top == 0 &&
                              box.right == wr.right - wr.left && box.bottom == wr.bottom - wr.top;
    }
    HRGN empty = CreateRectRgn(0, 0, 0, 0);
    if (!empty)
        return;
    // The system owns the region only once it is set.
    if (!SetWindowRgn(hwnd, empty, FALSE)) {
        Log(L"taskbar %p: empty window region refused (%lu)", hwnd, GetLastError());
        DeleteObject(empty);
        return;
    }
    if (!bar.clipped)
        Log(L"taskbar %p: window region emptied%s", hwnd,
            bar.explorerRgn ? L" (Explorer's own kept to give back)" : L"");
    bar.clipped = true;
}

// Gives the bar back Explorer's region (or none), before it is shown again.
void Unclip(HWND hwnd, BarState& bar)
{
    // Shown: the next hide tries the empty region again.
    bar.clipGaveUp = false;
    bar.retakes    = 0;
    if (!bar.clipped)
        return;
    bar.clipped = false;
    if (!IsClipped(hwnd)) {
        ForgetExplorerRgn(bar);   // Explorer set its own since: that one stays
        return;
    }
    HRGN back = nullptr;
    if (bar.explorerRgnFull) {
        // The whole window, at the size it has now (a display change in between).
        RECT wr{};
        GetWindowRect(hwnd, &wr);
        back = CreateRectRgn(0, 0, wr.right - wr.left, wr.bottom - wr.top);
    } else if (bar.explorerRgn) {
        back            = bar.explorerRgn;   // handed to the system below
        bar.explorerRgn = nullptr;
    }
    if (!SetWindowRgn(hwnd, back, TRUE)) {
        Log(L"taskbar %p: window region not given back (%lu)", hwnd, GetLastError());
        if (back)
            DeleteObject(back);
    } else {
        Log(L"taskbar %p: window region given back", hwnd);
    }
    ForgetExplorerRgn(bar);
}

// Hides the bar (and the first time, releases the primary bar's work area).
// Idempotent: the watchdog calls it every kWatchdogMs.
bool HideNow(HWND hwnd, BarState& bar)
{
    if (!bar.hidden) {
        if (bar.kind == Kind::Primary) {
            if (wz::SaveAndSetTaskbarAutoHide(hwnd))
                Log(L"taskbar %p: switched to auto-hide (work area released)", hwnd);
            else
                Log(L"taskbar %p: auto-hide was on already", hwnd);
        }
        bar.hidden = true;
        Log(L"taskbar %p: %s", hwnd, Cloaking() ? L"cloaked" : L"hidden");
        // The watchdog, on again for as long as it stays hidden (the timer
        // stops while the bar is shown). Before the first pass the timer is
        // the first pass's own: left alone.
        if (bar.ready && NeedsWatchdog())
            SetTimer(hwnd, kTimerId, kWatchdogMs, nullptr);
    }
    const bool was = PutAway(hwnd);
    Clip(hwnd, bar);   // hidden now: the region may change (Clip)
    return was;
}

// Undoes HideNow: the bar may show again, and the primary bar gets the user's
// own auto-hide setting back (which gives its strip back to it).
void ShowAgain(HWND hwnd, BarState& bar)
{
    if (!bar.hidden)
        return;
    bar.hidden = false;
    if (bar.kind == Kind::Primary && wz::RestoreTaskbarState(hwnd, false)) {
        Log(L"taskbar %p: auto-hide state put back, checking it took", hwnd);
        bar.restoreTries = 1;
        SetTimer(hwnd, kRestoreTimerId, kRestoreCheckMs, nullptr);
    }
    Unclip(hwnd, bar);   // still hidden: its region back before it shows
    if (IsCloaked(hwnd))
        SetCloak(hwnd, false);
    ShowWindow(hwnd, SW_SHOWNA);   // a no-op for a bar that was only cloaked
    Log(L"taskbar %p: shown again", hwnd);
}

// CloakTaskbar: Windows says when a window's cloak comes off. A bar winzee
// keeps cloaked is cloaked again, on its own thread (the apply message) --
// the event in place of the hidden bar's watchdog timer. One hook for the
// process, set from the first bar's thread (whose message loop delivers it).
void CALLBACK OnUncloaked(HWINEVENTHOOK, DWORD, HWND hwnd, LONG obj, LONG child, DWORD, DWORD)
{
    if (!hwnd || obj != OBJID_WINDOW || child != CHILDID_SELF || !g_wanted.load() || !g_applyMsg)
        return;
    if (KindOf(hwnd) == Kind::None)
        return;
    Log(L"taskbar %p: Explorer took its cloak off: put back", hwnd);
    PostMessageW(hwnd, g_applyMsg, kApplyQuiet, 0);
}

// Hidden (not cloaked): Windows says when a window of Explorer's is shown,
// whichever way its WS_VISIBLE was set. A bar winzee keeps hidden is hidden
// again on its own thread -- at once, where the watchdog took up to 2 s.
// Found (shell.log, 25 watchdog catches): Explorer's handling of a
// full-screen app (Focus Assist turning on or off with it) showed the bar by a
// way that neither WM_WINDOWPOSCHANGING nor WM_STYLECHANGING sees.
// Explorer's Win+X menu is placed against its own taskbar, hidden for
// winzee's: with winzee's bar at the top it still opened at the primary
// monitor's bottom-left, hanging past the bottom edge (an Xaml_WindowedPopupClass
// at 2,195-285,1086 on a 1080-high monitor; tools/winx-probe.py).
// A popup of Explorer's that reaches past its monitor's bottom edge is one
// placed against that hidden bar -- an ordinary menu Windows keeps on the
// monitor -- so it is moved to just under winzee's bar (the work area's
// top), keeping its x. Asynchronously: its thread may be busy with it.
void MoveOffHiddenBar(HWND hwnd)
{
    if (!location::FlyoutsAtTop())
        return;
    wchar_t cls[40] = {};
    if (!GetClassNameW(hwnd, cls, _countof(cls)) || wcscmp(cls, L"Xaml_WindowedPopupClass") != 0)
        return;
    RECT r{};
    if (!GetWindowRect(hwnd, &r))
        return;
    MONITORINFO mi{ sizeof mi };
    if (!GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi) || r.bottom <= mi.rcMonitor.bottom)
        return;
    SetWindowPos(hwnd, nullptr, r.left, mi.rcWork.top, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    Log(L"taskbar: popup %p (past the monitor's bottom, %ld) moved under winzee's bar, to %ld", hwnd, r.bottom,
        mi.rcWork.top);
}

void CALLBACK OnShown(HWINEVENTHOOK, DWORD, HWND hwnd, LONG obj, LONG child, DWORD, DWORD)
{
    if (!hwnd || obj != OBJID_WINDOW || child != CHILDID_SELF || !g_wanted.load() || !g_applyMsg)
        return;
    MoveOffHiddenBar(hwnd);
    if (KindOf(hwnd) == Kind::None)
        return;
    PostMessageW(hwnd, g_applyMsg, kApplyShown, kShownByEvent);
}

// Cloaked bars: the show event only for Explorer's popups placed against
// its bar (MoveOffHiddenBar) -- the Win+X menu by winzee's top bar. A
// cloaked bar itself is never hidden, so its shows mean nothing.
void CALLBACK OnShownCloaked(HWINEVENTHOOK, DWORD, HWND hwnd, LONG obj, LONG child, DWORD, DWORD)
{
    if (!hwnd || obj != OBJID_WINDOW || child != CHILDID_SELF || !g_wanted.load())
        return;
    MoveOffHiddenBar(hwnd);
}

// The event that stands for the hidden bar's watchdog: the cloak coming off
// (CloakTaskbar) or the bar being shown. One hook for the process, set from
// the first bar's thread (whose message loop delivers it).
void WatchShows()
{
    static std::atomic<bool> set{ false };
    if (set.exchange(true))
        return;
    if (Cloaking() && !SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, &OnShownCloaked,
                                       GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT))
        Log(L"taskbar: no show event hook (%lu): Explorer's Win+X menu stays by its own bar", GetLastError());
    const DWORD event = Cloaking() ? EVENT_OBJECT_UNCLOAKED : EVENT_OBJECT_SHOW;
    if (!SetWinEventHook(event, event, nullptr, Cloaking() ? &OnUncloaked : &OnShown, GetCurrentProcessId(), 0,
                         WINEVENT_OUTOFCONTEXT)) {
        const DWORD err = GetLastError();
        if (Cloaking())
            g_noUncloakEvent = true;
        Log(L"taskbar: no %s event hook (%lu): the watchdog alone keeps the bar hidden",
            Cloaking() ? L"uncloak" : L"show", err);
        // In shell.log too: a hook that never went in looked like one that
        // never fired.
        link::PostNote(L"taskbar: no %s event hook (%lu): the watchdog alone keeps the bar hidden",
                       Cloaking() ? L"uncloak" : L"show", err);
    }
}

// How long ago `at` was, for the watchdog's report: "never" or "<n> ms".
void AgoText(wchar_t (&out)[24], DWORD at)
{
    if (!at)
        wcscpy_s(out, L"never");
    else
        swprintf_s(out, L"%lu ms ago", GetTickCount() - at);
}

// The bar was found shown while hidden, and hidden again: said in both logs,
// with the way it came back. The first few in shell.log (a full-screen app
// does it each time it comes and goes); all of them in the debug output.
void ReportShown(HWND hwnd, BarState& bar, const wchar_t* by)
{
    static LONG  seen = 0;
    const LONG   n    = InterlockedIncrement(&seen);
    wchar_t      how[96];
    if (bar.shownFlags)
        swprintf_s(how, L"WM_WINDOWPOSCHANGED flags 0x%04X%s", bar.shownFlags,
                   (bar.shownFlags & SWP_NOSENDCHANGING) ? L" (SWP_NOSENDCHANGING)" : L"");
    else
        wcscpy_s(how, L"no WM_WINDOWPOSCHANGED showed it");
    bar.shownFlags = 0;
    Log(L"taskbar %p: shown by Explorer, hidden again (%s; %s; %ld so far)", hwnd, by, how, n);
    if (n <= 20)
        link::PostNote(L"taskbar %p: shown by Explorer, hidden again (%s; %s; %ld so far)", hwnd, by, how, n);
}

// An armed check due (a bar moved, the displays changed): one message to the
// primary bar, however many bars moved meanwhile.
void PostAutoHideCheck()
{
    if (!g_autoHideArmed.load() || !g_wanted.load() || !g_applyMsg)
        return;
    HWND primary = g_primary.load();
    if (!primary || g_autoHidePosted.exchange(true))
        return;
    if (!PostMessageW(primary, g_applyMsg, kApplyAutoHide, 0))
        g_autoHidePosted = false;
}

// On the primary bar's thread: its auto-hide as Explorer has it now, asked for
// again when it is off while winzee hides the bar. The user's own state saved
// before is kept (SaveAndSetTaskbarAutoHide never writes over it).
void CheckAutoHide(HWND hwnd, BarState& bar)
{
    g_autoHidePosted = false;
    if (bar.kind != Kind::Primary || !bar.ready || !bar.hidden || !g_wanted.load() || !g_autoHideArmed.exchange(false))
        return;
    APPBARDATA abd = { sizeof abd };
    abd.hWnd       = hwnd;
    if (SHAppBarMessage(ABM_GETSTATE, &abd) & ABS_AUTOHIDE)
    {
        g_autoHideTries = 0;
        return;   // it holds: nothing was lost, or Explorer put it back
    }
    const int tries = ++g_autoHideTries;
    if (tries > kAutoHideTries)
    {
        if (tries == kAutoHideTries + 1)
        {
            Log(L"taskbar %p: auto-hide still off after %d asks: left until the displays change", hwnd, kAutoHideTries);
            link::PostNote(L"taskbar %p: auto-hide still off after %d asks: left until the displays change", hwnd,
                           kAutoHideTries);
        }
        return;
    }
    wz::SaveAndSetTaskbarAutoHide(hwnd);   // a collision now shows the message again: armed again (hooks.cpp)
    APPBARDATA q = { sizeof q };
    q.hWnd       = hwnd;
    const bool held = (SHAppBarMessage(ABM_GETSTATE, &q) & ABS_AUTOHIDE) != 0;
    if (held)
        g_autoHideTries = 0;
    else
        g_autoHideArmed = true;   // the next bar move tries again
    Log(L"taskbar %p: auto-hide was off while hidden: asked again (%s)", hwnd, held ? L"it holds" : L"not yet");
    link::PostNote(L"taskbar %p: auto-hide was off while hidden: asked again (%s)", hwnd,
                   held ? L"it holds" : L"not yet");
}

// Brings the bar to what g_wanted says, on its own thread. The primary bar
// tells the link what it did.
void Apply(HWND hwnd, BarState& bar)
{
    const bool want = g_wanted.load();
    if (want)
        HideNow(hwnd, bar);
    else
        ShowAgain(hwnd, bar);
    if (bar.kind == Kind::Primary) {
        HWND to = g_notifyWnd.load();
        if (to)
            PostMessageW(to, g_notifyMsg.load(), want ? 1 : 0, 0);
    }
}

// The first pass is due: adopted kFirstHideMs ago, not done yet.
bool FirstPassDue(const BarState& bar)
{
    return !bar.ready && GetTickCount() - bar.adoptedAt >= kFirstHideMs;
}

// The bar laid out: from now on it follows g_wanted. From the first timer or,
// if that is starved, the apply message.
void FirstPass(HWND hwnd, BarState& bar)
{
    bar.ready       = true;
    bar.firstPosted = false;
    Log(L"taskbar %p: ready", hwnd);
    // The task band, when it was there before winzee (made after, it is
    // taken as it is made: hooks.cpp).
    if (bar.kind == Kind::Primary)
        taskband::Watch(hwnd);
    Apply(hwnd, bar);
}

LRESULT CALLBACK TraySubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                  UINT_PTR, DWORD_PTR ref)
{
    BarState& bar = *reinterpret_cast<BarState*>(ref);

    if (msg == g_applyMsg && g_applyMsg) {
        // Before the first pass Explorer is still laying the bar out: the
        // first pass applies g_wanted itself.
        if (bar.ready && wp == kApplyQuiet) {
            // Its cloak came off (OnUncloaked), or Explorer set a window
            // region of its own (WM_WINDOWPOSCHANGED): put back, quietly.
            if (g_wanted.load())
                HideNow(hwnd, bar);
        } else if (bar.ready && wp == kApplyShown) {
            // Shown while hidden (OnShown or WM_WINDOWPOSCHANGED; both may
            // come for one show: the second finds it hidden already).
            if (g_wanted.load() && bar.hidden && HideNow(hwnd, bar))
                ReportShown(hwnd, bar,
                            lp == kShownByEvent     ? L"show event"
                            : lp == kShownByStyle   ? L"WM_STYLECHANGED"
                            : lp == kShownByRefusal ? L"after a refused show"
                                                    : L"WM_WINDOWPOSCHANGED");
        } else if (wp == kApplyAutoHide) {
            CheckAutoHide(hwnd, bar);
        } else if (bar.ready && wp == kApplyWanted)
            Apply(hwnd, bar);
        else if (FirstPassDue(bar))
            FirstPass(hwnd, bar);
        else
            bar.firstPosted = false;
        return 0;
    }
    if (msg == g_adoptMsg && g_adoptMsg)
        return 0;   // adopted already, with the thread's other bars (AdoptMsgHook)

    switch (msg) {
    case WM_COPYDATA:
        // Shell_NotifyIcon and its kin: Explorer answers as always, and the
        // tray module copies what it said for winzee's own tray.
        if (bar.kind == Kind::Primary) {
            // Shell_NotifyIconGetRect: where winzee's bar shows the icon,
            // when it does (else Explorer's own, hidden, answer).
            LRESULT mine = 0;
            if (tray::AnswerIconRect(reinterpret_cast<const COPYDATASTRUCT*>(lp), mine))
                return mine;
            LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
            tray::OnCopyData(reinterpret_cast<const COPYDATASTRUCT*>(lp), r);
            return r;
        }
        break;

    case WM_HOTKEY: {
        // Explorer's global hot keys. CTray::_RegisterGlobalHotkeys registers
        // them on this window from a table of (key, modifiers), ids 500 up,
        // each with MOD_NOREPEAT: Win+1..9 and Win+0 alone and
        // with Ctrl, Shift, Alt or Ctrl+Shift, Win+T, Win+Shift+T, Win+N
        // among them. The message says the key and modifiers itself (lParam),
        // so the ids -- which move between builds -- are not needed: the
        // ones winzee's bar stands in for are taken here and Explorer's
        // handler, which would work its own hidden taskbar, does not run.
        static const bool trace = wz::ReadRegDword(L"Trace", 0) != 0;
        const UINT mods = LOWORD(lp), vk = HIWORD(lp);
        const bool took = bar.kind == Kind::Primary && link::TakeWinKey(vk, mods);
        if (trace)
            Log(L"taskbar %p: WM_HOTKEY id %u, modifiers 0x%X, key 0x%X%s", hwnd, static_cast<unsigned>(wp), mods, vk,
                took ? L": winzee's" : L"");
        if (took)
            return 0;
        break;
    }

    case WM_WINDOWPOSCHANGED:
        // The bar is busy moving (and timers may never come): the first pass
        // by a posted message once it is due.
        if (g_applyMsg && FirstPassDue(bar) && !bar.firstPosted) {
            bar.firstPosted = true;
            PostMessageW(hwnd, g_applyMsg, kApplyWanted, 0);
        }
        // Shown though WM_WINDOWPOSCHANGING took the show off (or never came:
        // SWP_NOSENDCHANGING skips it): hidden again once this returns, and
        // the flags kept to say how (ReportShown).
        if (g_applyMsg && bar.ready && bar.hidden && !Cloaking() &&
            (reinterpret_cast<const WINDOWPOS*>(lp)->flags & SWP_SHOWWINDOW)) {
            bar.shownFlags = reinterpret_cast<const WINDOWPOS*>(lp)->flags;
            PostMessageW(hwnd, g_applyMsg, kApplyShown, kShownByPosMsg);
        }
        // SetWindowRgn ends in a WM_WINDOWPOSCHANGED: Explorer's own region
        // set over winzee's empty one is emptied again once this returns
        // (kApplyQuiet's HideNow; Clip logs it). Winzee's own SetWindowRgn
        // finds it clipped.
        if (g_applyMsg && bar.ready && bar.hidden && bar.clipped && !bar.clipGaveUp && !Cloaking() &&
            !IsClipped(hwnd))
            PostMessageW(hwnd, g_applyMsg, kApplyQuiet, 0);
        // One of Explorer's bars moved: an edge a collision held may be free
        // now (armed: AutoHideCollision, WM_DISPLAYCHANGE).
        PostAutoHideCheck();
        break;

    case WM_DISPLAYCHANGE:
        // The monitors changed (each step of a wake): auto-hide may be lost,
        // and a new layout gets a new budget of asks.
        if (bar.kind == Kind::Primary) {
            SubtractRectNotesAgain();   // the SubtractRect hook's next actions told (hooks.cpp)
            g_autoHideTries = 0;
            g_autoHideArmed = true;
        }
        PostAutoHideCheck();
        break;

    case WM_WINDOWPOSCHANGING:
        // Explorer shows the bar again on many occasions (auto-hide reveal,
        // a flashing window, settings and display changes). Every one of them
        // goes through SetWindowPos, so dropping SWP_SHOWWINDOW here stops
        // nearly all -- not every time (below).
        // A cloaked bar was never hidden: there is no show to refuse.
        if (bar.hidden && !Cloaking()) {
            auto* pos = reinterpret_cast<WINDOWPOS*>(lp);
            if (pos->flags & SWP_SHOWWINDOW) {
                pos->flags &= ~SWP_SHOWWINDOW;
                bar.posRefusedAt = GetTickCount() | 1;   // never 0 ("never")
                // The refusal does not always hold: after a full-screen app
                // came or went (Focus Assist flipping), every watchdog catch
                // had WS_VISIBLE set 0.1-0.8 s after a refusal here, with no
                // show event, no SWP_SHOWWINDOW on WM_WINDOWPOSCHANGED and no
                // style change to say so (shell.log). So
                // the bar looks at itself once this SetWindowPos has
                // returned, and is hidden again if it is shown after all
                // (HideNow does nothing to a hidden one).
                if (g_applyMsg && bar.ready)
                    PostMessageW(hwnd, g_applyMsg, kApplyShown, kShownByRefusal);
            }
        }
        break;

    case WM_STYLECHANGING:
        // The one way back to the screen that is no SetWindowPos: WS_VISIBLE
        // set directly (SetWindowLong). Refused the same way. Said in
        // shell.log (the first few), to learn whether Explorer goes this way
        // -- and, with WM_STYLECHANGED below, whether the refusal holds.
        if (bar.hidden && !Cloaking() && static_cast<int>(wp) == GWL_STYLE) {
            auto* ss = reinterpret_cast<STYLESTRUCT*>(lp);
            if ((ss->styleNew & WS_VISIBLE) && !(ss->styleOld & WS_VISIBLE)) {
                ss->styleNew &= ~WS_VISIBLE;
                bar.styleRefusedAt = GetTickCount() | 1;
                static LONG refused = 0;
                const LONG  n       = InterlockedIncrement(&refused);
                Log(L"taskbar %p: WS_VISIBLE set directly: refused (%ld so far)", hwnd, n);
                if (n <= 20)
                    link::PostNote(L"taskbar %p: WS_VISIBLE set directly: refused (%ld so far)", hwnd, n);
            }
        }
        break;

    case WM_STYLECHANGED:
        // WS_VISIBLE set directly all the same (the refusal above did not
        // hold, or WM_STYLECHANGING never came): neither the show event nor
        // WM_WINDOWPOSCHANGED says so. Hidden again once this returns.
        if (g_applyMsg && bar.ready && bar.hidden && !Cloaking() && static_cast<int>(wp) == GWL_STYLE) {
            const auto* ss = reinterpret_cast<const STYLESTRUCT*>(lp);
            if ((ss->styleNew & WS_VISIBLE) && !(ss->styleOld & WS_VISIBLE))
                PostMessageW(hwnd, g_applyMsg, kApplyShown, kShownByStyle);
        }
        break;

    case WM_TIMER:
        if (wp == kTimerId) {
            if (!bar.ready) {
                FirstPass(hwnd, bar);
            } else if (g_wanted.load() && bar.hidden) {
                // The watchdog: quietly, no news for the link. Every way back
                // to the screen is refused as it happens -- a show by
                // WM_WINDOWPOSCHANGING, WS_VISIBLE set directly by
                // WM_STYLECHANGING -- or undone at once: the show event
                // (OnShown) and WM_WINDOWPOSCHANGED. So this should find
                // nothing; a catch is a show none of them saw. Whether it
                // ever does decides if it can go: kept in shell.log too (this
                // log is OutputDebugString only, seen only by a listener),
                // with what the bar looked like and when each refusal last
                // ran -- the way the show came (the show event
                // and WM_WINDOWPOSCHANGED both missed every one).
                const LONG_PTR style   = GetWindowLongPtrW(hwnd, GWL_STYLE);
                const bool     cloaked = IsCloaked(hwnd);
                if (HideNow(hwnd, bar)) {
                    static LONG caught = 0;
                    const LONG  n      = InterlockedIncrement(&caught);
                    wchar_t     pos[24], sty[24];
                    AgoText(pos, bar.posRefusedAt);
                    AgoText(sty, bar.styleRefusedAt);
                    Log(L"taskbar %p: watchdog found it shown and hid it again (%ld so far; style 0x%08lX%s; "
                        L"show refused %s, WS_VISIBLE refused %s)",
                        hwnd, n, static_cast<unsigned long>(style), cloaked ? L", cloaked" : L"", pos, sty);
                    link::PostNote(L"taskbar %p: watchdog found it shown and hid it again (%ld so far; style 0x%08lX%s; "
                                   L"show refused %s, WS_VISIBLE refused %s)",
                                   hwnd, n, static_cast<unsigned long>(style), cloaked ? L", cloaked" : L"", pos, sty);
                }
            } else if (g_wanted.load()) {
                HideNow(hwnd, bar);
            }
            // The first pass, then the watchdog -- only while winzee keeps
            // the bar hidden (shown, it ran every 2 s for nothing; HideNow
            // sets it again), and not for a cloaked bar: its cloak coming off
            // is an event (WatchShows).
            if (!NeedsWatchdog() || !g_wanted.load())
                KillTimer(hwnd, kTimerId);
            else
                SetTimer(hwnd, kTimerId, kWatchdogMs, nullptr);
            return 0;
        }
        if (wp == kRestoreTimerId) {
            // Did Explorer take the auto-hide state back? Asked again if not,
            // a few times; forgotten only once it has.
            const unsigned tries  = bar.restoreTries;
            const bool     wanted = g_wanted.load();
            const bool     took   = !wanted && wz::TaskbarStateRestored(hwnd);
            if (wanted || took || tries >= kRestoreTries) {
                KillTimer(hwnd, kRestoreTimerId);
                bar.restoreTries = 0;
                Log(L"taskbar %p: auto-hide restore %s", hwnd,
                    wanted ? L"dropped: hidden again" : took ? L"done" : L"gave up (the saved state is kept)");
                // Hidden again while the restore was still on its way: HideNow
                // may have found auto-hide still on, and the restore taken it
                // off after -- its strip reserved under winzee's bar. Looked
                // at now that it has settled (CheckAutoHide).
                if (wanted) {
                    g_autoHideArmed = true;
                    PostAutoHideCheck();
                }
            } else {
                bar.restoreTries = tries + 1;
                wz::RestoreTaskbarState(hwnd, false);
                Log(L"taskbar %p: auto-hide not restored yet, asked again", hwnd);
            }
            return 0;
        }
        break;

    case WM_NCDESTROY: {
        KillTimer(hwnd, kTimerId);
        KillTimer(hwnd, kRestoreTimerId);
        HWND mine = hwnd;
        g_primary.compare_exchange_strong(mine, nullptr);
        RemoveWindowSubclass(hwnd, TraySubclassProc, kSubclassId);
        const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
        ForgetExplorerRgn(bar);   // the window's own region goes with it
        delete &bar;
        return r;
    }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// Every top-level taskbar window of this process (`tid` not 0: of that thread
// only), primary bar first. Not EnumWindows or EnumThreadWindows: while Start
// or a taskbar flyout is open, Windows moves the bar into a z-order band
// those skip, and FindWindowEx walks (Wisp, ..\wisp\src\taskbar.rs
// taskbar_windows) -- a hide or show asked then would miss the bar.
template <typename Fn>
void ForEachBar(DWORD tid, Fn fn)
{
    for (const wchar_t* cls : { L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd" }) {
        HWND after = nullptr;
        while (HWND hwnd = FindWindowExW(nullptr, after, cls, nullptr)) {
            after         = hwnd;
            DWORD       pid   = 0;
            const DWORD owner = GetWindowThreadProcessId(hwnd, &pid);
            if (pid == GetCurrentProcessId() && (!tid || owner == tid))
                fn(hwnd);
        }
    }
}

// On the bar's own thread.
void Adopt(HWND hwnd)
{
    if (GetWindowSubclass(hwnd, TraySubclassProc, kSubclassId, nullptr))
        return;   // already ours
    auto* bar      = new BarState;
    bar->kind      = KindOf(hwnd);
    bar->adoptedAt = GetTickCount();
    if (!SetWindowSubclass(hwnd, TraySubclassProc, kSubclassId, reinterpret_cast<DWORD_PTR>(bar))) {
        Log(L"taskbar %p: SetWindowSubclass failed (%lu)", hwnd, GetLastError());
        delete bar;
        return;
    }
    if (bar->kind == Kind::Primary)
        g_primary.store(hwnd);
    SetTimer(hwnd, kTimerId, kFirstHideMs, nullptr);
    WatchShows();
    Log(L"taskbar %p: adopted (thread %lu)%s", hwnd, GetCurrentThreadId(), Cloaking() ? L", cloaking" : L"");
}

LRESULT CALLBACK AdoptMsgHook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && wp == PM_REMOVE) {
        auto* m = reinterpret_cast<MSG*>(lp);
        if (g_adoptMsg && m->message == g_adoptMsg) {
            m->message = WM_NULL;   // nobody else needs to see it
            // Every bar this thread owns, not only the one the message names:
            // the hook is one per thread and goes now, and the other bars'
            // messages, coming after it, found no hook -- a second monitor's
            // bar on the primary's thread was never adopted.
            ForEachBar(GetCurrentThreadId(), [](HWND bar) { Adopt(bar); });

            // One shot: take this thread's hook down.
            HHOOK mine = nullptr;
            {
                std::lock_guard<std::mutex> lock(g_hooksLock);
                const DWORD tid = GetCurrentThreadId();
                for (auto it = g_hooks.begin(); it != g_hooks.end(); ++it)
                    if (it->first == tid) { mine = it->second; g_hooks.erase(it); break; }
            }
            LRESULT r = CallNextHookEx(nullptr, code, wp, lp);
            if (mine) UnhookWindowsHookEx(mine);
            return r;
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// From any thread: adopt now if it is ours, else have its thread do it.
void AdoptFromAnyThread(HWND hwnd)
{
    const DWORD tid = GetWindowThreadProcessId(hwnd, nullptr);
    if (tid == GetCurrentThreadId()) {
        Adopt(hwnd);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_hooksLock);
        bool hooked = false;
        for (auto& h : g_hooks)
            if (h.first == tid) { hooked = true; break; }
        if (hooked)
            return;   // that thread adopts all its bars on the message already posted
        HHOOK h = SetWindowsHookExW(WH_GETMESSAGE, AdoptMsgHook, g_hModule, tid);
        if (!h) {
            Log(L"taskbar %p: SetWindowsHookEx failed (%lu)", hwnd, GetLastError());
            return;
        }
        g_hooks.emplace_back(tid, h);
    }
    if (!PostMessageW(hwnd, g_adoptMsg, 0, 0)) {
        // The bar went meanwhile: no message will take that hook down, and
        // left in the list it read as "that thread adopts its bars already".
        std::lock_guard<std::mutex> lock(g_hooksLock);
        for (auto it = g_hooks.begin(); it != g_hooks.end(); ++it)
            if (it->first == tid) {
                UnhookWindowsHookEx(it->second);
                g_hooks.erase(it);
                break;
            }
    }
}

void RegisterMessages()
{
    if (!g_adoptMsg)
        g_adoptMsg = RegisterWindowMessageW(L"winzee.AdoptTaskbar");
    if (!g_applyMsg)
        g_applyMsg = RegisterWindowMessageW(L"winzee.ApplyTaskbar");
}

// ---- The Start key, from Explorer's desktop thread (StartFromDesktop = 1)
//
// Windows turns the Win key alone and Ctrl+Esc into a WM_SYSCOMMAND
// SC_TASKLIST posted on the thread of Explorer's desktop window (Progman).
// Taken there (a WH_GETMESSAGE hook on that thread), while winzee's bars
// are up, it opens winzee's apps menu and Windows' Start never sees it --
// with no key held
// back or injected by the keyboard hook (link.cpp), which then leaves both
// keys alone.
//
// Opt-in until it has been tried on this build: the first message taken is
// logged with the window it was posted to.
std::atomic<HHOOK> g_startHook{ nullptr };
std::atomic<DWORD> g_startThread{ 0 };

LRESULT CALLBACK StartMsgHook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && wp == PM_REMOVE) {
        auto* m = reinterpret_cast<MSG*>(lp);
        // Which key it came from, as far as SC_TASKLIST says nothing of it:
        // Ctrl down, Ctrl+Esc; else the Win key -- each switched off in the
        // settings' Shortcuts page is left to Windows' Start.
        // (Read only for that message: this hook sees every one of the thread's.)
        auto ours = [] {
            const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            return link::KeyOn(ctrl ? wz::kIpcKeyCtrlEsc : wz::kIpcKeyWinAlone);
        };
        if (m->message == WM_SYSCOMMAND && (m->wParam & 0xFFF0) == SC_TASKLIST && g_wanted.load() &&
            link::ShellUp() && ours()) {
            static std::atomic<int> told{ 0 };
            if (told.fetch_add(1) < 4) {
                wchar_t cls[64] = {};
                GetClassNameW(m->hwnd, cls, _countof(cls));
                Log(L"start key: SC_TASKLIST for %p [%s], lParam %p: winzee's apps menu", m->hwnd, cls,
                    reinterpret_cast<void*>(m->lParam));
            }
            if (link::PostShowApps())
                m->message = WM_NULL;   // Windows' Start does not open
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// The desktop window's thread hooked, once it is known (and again when a new
// desktop window is on another thread).
void WatchStartKey(HWND desktop)
{
    if (!StartFromDesktop() || !desktop)
        return;
    const DWORD tid = GetWindowThreadProcessId(desktop, nullptr);
    if (!tid || g_startThread.load() == tid)
        return;
    HHOOK h = SetWindowsHookExW(WH_GETMESSAGE, StartMsgHook, g_hModule, tid);
    if (!h) {
        Log(L"start key: no hook on the desktop's thread %lu (%lu): Windows' Start opens", tid, GetLastError());
        return;
    }
    if (HHOOK old = g_startHook.exchange(h))
        UnhookWindowsHookEx(old);
    g_startThread.store(tid);
    Log(L"start key: taken from the desktop's thread %lu (StartFromDesktop)", tid);
}

bool IsDesktop(HWND hwnd)
{
    wchar_t cls[16];
    return GetClassNameW(hwnd, cls, _countof(cls)) && wcscmp(cls, L"Progman") == 0;
}

} // namespace

bool Enabled()
{
    return wz::ReadRegDword(wz::kRegHideTaskbar, 1) != 0;
}

bool StartFromDesktop()
{
    static const bool on = wz::ReadRegDword(wz::kRegStartFromDesktop, 0) != 0;
    return on;
}

void OnWindowCreated(HWND hwnd)
{
    // Called for every top-level window Explorer makes: the class (one
    // GetClassName) before the setting (a registry read).
    if (!hwnd)
        return;
    if (const Kind kind = KindOf(hwnd); kind != Kind::None) {
        if (kind == Kind::Primary)
            link::TrayCreated();   // the link thread waits for it (link.cpp)
        if (Enabled()) {
            RegisterMessages();
            Adopt(hwnd);
        }
    } else if (StartFromDesktop() && IsDesktop(hwnd)) {
        WatchStartKey(hwnd);
    }
}

void AdoptExisting()
{
    if (HWND desktop = GetShellWindow()) {
        DWORD pid = 0;
        GetWindowThreadProcessId(desktop, &pid);
        if (pid == GetCurrentProcessId())
            WatchStartKey(desktop);
    }
    if (!Enabled()) {
        Log(L"taskbar: HideTaskbar=0, leaving the Windows taskbar alone");
        return;
    }
    RegisterMessages();
    ForEachBar(0, [](HWND bar) { AdoptFromAnyThread(bar); });
}

void SetWanted(bool hidden)
{
    g_wanted.store(hidden);
    // To be shown again: on the user's own edge before it is (its hiding is
    // told to location by the link, once the bars applied it).
    if (!hidden)
        location::TaskbarHidden(false);
    // HideTaskbar off: nothing is hidden -- but a bar hidden while it was
    // still on is shown again all the same (the setting switched off since,
    // by a backup read in: the bar stayed hidden until Explorer restarted).
    // ShowAgain does nothing to a bar winzee has not hidden.
    if (hidden && !Enabled())
        return;
    Log(L"taskbar: %s", hidden ? L"hide (winzee's bars are up)" : L"show again");
    RegisterMessages();
    ForEachBar(0, [](HWND bar) { PostMessageW(bar, g_applyMsg, kApplyWanted, 0); });
}

bool Wanted() { return g_wanted.load(); }

void AutoHideCollision()
{
    g_autoHideArmed = true;
    // Looked at once the bars move again (PostAutoHideCheck): not now, in the
    // middle of the layout that collided.
}

bool TrayAdopted()
{
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    return tray && tray == g_primary.load();
}

void SetNotify(HWND wnd, UINT msg)
{
    g_notifyMsg.store(msg);
    g_notifyWnd.store(wnd);
}

} // namespace winzee::taskbar
