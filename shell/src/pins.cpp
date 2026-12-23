#include "src/pins.h"
#include "src/work.h"
#include "src/tr.h"

#include "src/apps.h"
#include "src/bar_window.h"   // bar_monitor
#include "src/link.h"
#include "src/tasks.h"
#include "src/win_keys.h"

#include "src/engine/app_scanner.h"   // shortcut_program
#include "src/engine/path_util.h"
#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/model_sync.h"
#include "src/settings.h"
#include "src/store.h"

#include "winzee/ipc.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <shellapi.h>
#include <shlobj.h>   // SHParseDisplayName, ILGetSize
#include <shobjidl.h>
#include <objbase.h>
#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>   // InitPropVariantFromString
#include <shlwapi.h>       // SHLoadIndirectString

#include <dwmapi.h>        // DWMWA_EXTENDED_FRAME_BOUNDS (a half's visible edges)
#include <appmodel.h>      // GetApplicationUserModelId (of_launch)

#pragma comment(lib, "propsys.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "dwmapi.lib")

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iterator>   // std::size
#include <map>
#include <memory>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace wz {
namespace pins {

namespace {

struct Bar
{
    std::string                                screen;
    std::unique_ptr<dil::VecModel<ui::PinRow>> rows;
};

// ---- openAppsOnSameMonitor's second half: Windows' monitor hint is ignored
// by what another process opens (explorer.exe asks the Explorer already
// running for a window) and by apps that put themselves back where they were
// (Settings, packaged apps). So, for a few seconds after a launch, the first
// window that comes to the front -- a new one; for a shell name
// ("ms-settings:") any, since a single-instance app reuses its window -- is
// moved to the monitor, as Winzoo's LaunchHelper did.
//
// A pin with a window layout (its Options' "Window", store::pin_place) has
// that window put there too: maximized, or one half of the monitor's work
// area. Windows has no way to start an app snapped, nor one most apps follow
// to start at a place (STARTUPINFO's position only reaches a program that
// lets Windows place its first window, and ShellExecuteEx has none): the
// window is moved once it shows, as for the monitor. Without a layout,
// nothing of this runs.
//
// The snaps ("snap-right", "snap-left") are Windows' own: Win+Right or
// Win+Left typed for the window (tools/snap-probe.py: a real
// snap, IsWindowArranged, and next to a window snapped on the other side it
// joins it in a snap group). The first window of the pin takes the first
// half, a second one the other (snap_half).
//
// Only the launched program's window counts: any new window for
// 6 s did, and when the app was slow, or showed none, another app's window
// coming meanwhile was moved, maximized or snapped in its place. Told apart
// by its process's program, its full path (LaunchOwner): a single-instance
// app handing the launch to its running copy (Filo) is still that program,
// and a folder's window is Explorer's. A packaged app, which has no program
// of its own to name, by its AppUserModelID. Only what names neither (a
// shell name such as "ms-settings:", a script) takes any new window, as before.
enum class Place { None, Max, Left, Right, Top, Bottom, SnapRight, SnapLeft };

// Whose window a launch brings: the program's full path, else (a packaged
// app) its AppUserModelID in lower case; both empty: anyone's.
//
// And two hand-offs neither names (shell.log had 7 of 7
// "Windows PowerShell" launches left unplaced):
// - the process the launch started, once known (`pid`, `created`): a window
//   of a process it started counts -- a stub launcher (rustyfiles.exe starting
//   current\rustyfiles.exe, Velopack and Squirrel apps) that has exited by
//   then, which the helper rule cannot link (it needs the parent running);
// - a console program (`console`): Windows' default terminal (Windows
//   Terminal) shows it in a window of its own process -- a new one of those
//   counts. A new tab in a Terminal window already open is no new window, and
//   is left alone.
struct LaunchOwner
{
    std::wstring exe;
    std::string  aumid;
    bool         console = false;
    DWORD        pid     = 0;
    uint64_t     created = 0;   // the started process's start (FILETIME ticks)
};

// Whether `exe` is a console program (its PE header's subsystem, as
// SHGetFileInfo reads it: "PE" with no Windows version). Asked of a local
// disk only (it reads the file).
bool console_program(const std::wstring& exe)
{
    if (!IsQuickLocalPath(exe))
        return false;
    const DWORD_PTR t = ::SHGetFileInfoW(exe.c_str(), 0, nullptr, 0, SHGFI_EXETYPE);
    return LOWORD(t) == 0x4550 /* "PE" */ && HIWORD(t) == 0;
}

Place parse_place(const std::string& s)
{
    if (s == "max")
        return Place::Max;
    if (s == "left")
        return Place::Left;
    if (s == "right")
        return Place::Right;
    if (s == "top")
        return Place::Top;
    if (s == "bottom")
        return Place::Bottom;
    if (s == "snap-right")
        return Place::SnapRight;
    if (s == "snap-left")
        return Place::SnapLeft;
    return Place::None;
}

struct Placing
{
    Place             place = Place::None;
    std::string       path;            // the pin launched (a snap looks for its other windows)
    HMONITOR          mon   = nullptr;
    ULONGLONG         until = 0;
    bool              any   = false;   // an existing packaged app's frame counts too
    HWND              prior = nullptr; // the window in front before: it comes back as the menu closes
    std::vector<HWND> before;          // the visible top-level windows at the launch
    HWINEVENTHOOK     hook  = nullptr; // foreground changes
    HWINEVENTHOOK     shown = nullptr; // windows shown (Explorer's comes to the front before it is visible)
    LaunchOwner       owner;           // whose window it waits for
    bool              told  = false;   // another program's window passed over: logged once
    int               ticket = 0;      // this launch's own number (launch_started)
};
Placing g_placing;   // frame thread

// The launch's site (SEE_MASK_FLAG_HINST_IS_SITE): how Windows' own taskbar
// says which monitor an app is started from. ShellExecute, the handler and
// an app's activation ask it for services; ILaunchTargetMonitor answers the
// monitor (packaged apps such as Settings place their window by it).
class LaunchSite final : public IServiceProvider, public ILaunchTargetMonitor
{
public:
    explicit LaunchSite(HMONITOR mon) : mon_(mon) {}

    IFACEMETHODIMP QueryInterface(REFIID riid, void** out) override
    {
        if (!out)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IServiceProvider)
            *out = static_cast<IServiceProvider*>(this);
        else if (riid == IID_ILaunchTargetMonitor)
            *out = static_cast<ILaunchTargetMonitor*>(this);
        else
        {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ::InterlockedIncrement(&refs_); }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        const ULONG n = ::InterlockedDecrement(&refs_);
        if (!n)
            delete this;
        return n;
    }
    IFACEMETHODIMP QueryService(REFGUID service, REFIID riid, void** out) override
    {
        // Asked by service (SID_LaunchTargetMonitor, for IUnknown) or by the interface.
        const bool ours = service == SID_LaunchTargetMonitor || riid == IID_ILaunchTargetMonitor;
        return ours ? QueryInterface(riid, out) : (out ? (*out = nullptr, E_NOINTERFACE) : E_POINTER);
    }
    IFACEMETHODIMP GetMonitor(HMONITOR* mon) override
    {
        if (!mon)
            return E_POINTER;
        *mon = mon_;
        return S_OK;
    }

private:
    HMONITOR      mon_;
    volatile LONG refs_ = 1;
};

bool is_folder(const std::wstring& path)
{
    const DWORD a = ::GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// A path on a drive ("C:\", "C:/") or a share ("\\server\share"), not a
// shell name ("shell:...", "ms-settings:") nor a "\\?\" one. One rule for
// every caller: launch(), shell_execute, launch_owner and the drops each
// wrote it out, and launch_owner's own copy knew no "C:/" (a program pinned
// so named no owner, and any window came for its launch).
bool drive_or_unc(const std::wstring& f)
{
    const bool drive = f.size() > 2 && f[1] == L':' && (f[2] == L'\\' || f[2] == L'/');
    const bool unc   = f.size() > 2 && f[0] == L'\\' && f[1] == L'\\' && f[2] != L'?';
    return drive || unc;
}

// A path as Windows names a running process's program: '\' throughout. A pin
// written with '/' ("C:/Tools/app.exe") starts its app all the same, but its
// program, compared as it was with a window's, was never the same one: the pin
// never stepped aside, Win+digit started another copy, and the window a
// launch brought was another program's.
std::wstring native_path(std::wstring f)
{
    if (drive_or_unc(f))
        std::replace(f.begin(), f.end(), L'/', L'\\');
    return f;
}

// The folder of a file's path, either separator; a drive's root kept as
// "C:\" ("C:" alone is that drive's current folder). "" with none.
std::wstring folder_of(const std::wstring& file)
{
    const size_t slash = file.find_last_of(L"\\/");
    std::wstring dir   = slash == std::wstring::npos ? std::wstring() : file.substr(0, slash);
    if (dir.size() == 2 && dir[1] == L':')
        dir += L'\\';
    return dir;
}

// `s` with its environment strings ("%USERPROFILE%\...") expanded, at any
// length: the call says how much room it needs. As it was when it cannot be
// expanded. One for every caller -- two fixed buffers (MAX_PATH, twice that)
// gave the text unexpanded when it came out longer.
std::wstring expand(const std::wstring& s)
{
    if (s.find(L'%') == std::wstring::npos)
        return s;
    std::wstring out(MAX_PATH, L'\0');
    for (int tries = 0; tries < 3; ++tries)
    {
        const DWORD n = ::ExpandEnvironmentStringsW(s.c_str(), out.data(), (DWORD)out.size());
        if (!n)
            return s;
        if (n <= out.size())
        {
            out.resize(n - 1);   // n counts the terminating null
            return out;
        }
        out.assign(n, L'\0');   // an environment variable may grow between the two calls: asked again
    }
    return s;
}

// The folder a launch opens in Explorer: a folder's own path; for explorer.exe
// itself, where File Explorer opens (Folder Options' "Open File Explorer to",
// Advanced\LaunchTo: 1 This PC, 3 Downloads, otherwise Home). "" for
// anything else.
std::wstring folder_to_open(const std::wstring& file)
{
    // explorer.exe by name: the whole string, or after a '\' or '/' --
    // C:\Tools\ProcessExplorer.exe and iexplorer.exe are programs of their own.
    const size_t base = file.find_last_of(L"\\/");
    const wchar_t* name = file.c_str() + (base == std::wstring::npos ? 0 : base + 1);
    if (_wcsicmp(name, L"explorer.exe") == 0)
    {
        DWORD v = 0, sz = sizeof v;
        const LSTATUS r = ::RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                                         L"LaunchTo", RRF_RT_REG_DWORD, nullptr, &v, &sz);
        if (r == ERROR_SUCCESS && v == 1)
            return L"shell:MyComputerFolder";
        if (r == ERROR_SUCCESS && v == 3)
            return L"shell:Downloads";
        return L"shell:::{F874310E-B6B7-47DC-BC84-B9E6B38F5903}";   // Home
    }
    // A shell place ("shell:Personal", the classic menu's): a folder window
    // too -- but not a packaged app (shell:AppsFolder\<aumid>).
    if (_wcsnicmp(file.c_str(), L"shell:", 6) == 0 && _wcsnicmp(file.c_str(), L"shell:AppsFolder", 16) != 0)
        return file;
    // Is it a folder? Asked of the disk only where that is quick: a share
    // or a removable drive could wait a network timeout, on the frame
    // thread, at a click (launch() asks again on its worker).
    if (!IsQuickLocalPath(file))
        return std::wstring();
    return is_folder(file) ? file : std::wstring();
}

// WINZEE_NO_MOVE=1: no moving after the launch (to see what the site alone does).
bool moving_off()
{
    static const bool off = [] {
        char   v[4] = {};
        size_t got  = 0;
        return getenv_s(&got, v, sizeof v, "WINZEE_NO_MOVE") == 0 && got > 0 && v[0] == '1';
    }();
    return off;
}

void stop_placing()
{
    if (g_placing.hook)
        ::UnhookWinEvent(g_placing.hook);
    if (g_placing.shown)
        ::UnhookWinEvent(g_placing.shown);
    g_placing = Placing{};
}

// A window a person works in: top-level, unowned, with a title bar or
// asking for a taskbar button; not a tool window.
bool app_window(HWND hwnd)
{
    if (::GetAncestor(hwnd, GA_ROOT) != hwnd || ::GetWindow(hwnd, GW_OWNER))
        return false;
    const LONG_PTR st = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR ex = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW)
        return false;
    return (st & WS_CAPTION) == WS_CAPTION || (ex & WS_EX_APPWINDOW);
}

// Centred in the monitor's work area, at its size (kept within it); a
// maximized window is maximized there. `wait`: the caller goes on from where
// the window is then (a layout, a snap). Without it the move is asked, not
// waited for: it is answered by the window's own thread, and a program still
// starting -- its window shown, its thread loading -- held this one, and
// every bar with it, until it was done.
void move_to(HWND hwnd, HMONITOR mon, bool wait = true)
{
    if (::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) == mon)
        return;
    MONITORINFO mi{ sizeof mi };
    if (!::GetMonitorInfoW(mon, &mi))
        return;
    const bool maxed = ::IsZoomed(hwnd) != FALSE;
    if (maxed)
        ::ShowWindow(hwnd, SW_RESTORE);
    RECT wr{};
    ::GetWindowRect(hwnd, &wr);
    const RECT& wa = mi.rcWork;
    int         w  = std::min<int>(wr.right - wr.left, wa.right - wa.left);
    int         h  = std::min<int>(wr.bottom - wr.top, wa.bottom - wa.top);
    int         x  = wa.left + ((wa.right - wa.left) - w) / 2;
    int         y  = wa.top + ((wa.bottom - wa.top) - h) / 2;
    // (A maximized one is restored, moved and maximized in turn: waited for.)
    const UINT async = wait || maxed ? 0u : (UINT)SWP_ASYNCWINDOWPOS;
    ::SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | async);
    if (maxed)
        ::ShowWindow(hwnd, SW_MAXIMIZE);
    dil::log_info("winzee", "pins: moved a launched window to the bar's monitor");
}

// `hwnd` put in its layout on `mon`: maximized there, or set to that half of
// its work area. A half is measured by the window's visible edges (DWM's
// frame bounds): Windows 10/11 windows have invisible resize borders, which a
// rect set as it is would leave as gaps. The window is taken onto the
// monitor first (move_to), so a change of DPI on the way has resized it
// before the half is measured. The rect Windows gave it is returned (an app
// may keep a minimum size), {} for maximized.
RECT place_window(HWND hwnd, HMONITOR mon, Place place)
{
    RECT got{};
    MONITORINFO mi{ sizeof mi };
    if (place == Place::None || place == Place::SnapRight || place == Place::SnapLeft || !::GetMonitorInfoW(mon, &mi))
        return got;
    if (place == Place::Max)
    {
        if (::IsZoomed(hwnd) && ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) == mon)
            return got;
        move_to(hwnd, mon);
        ::ShowWindow(hwnd, SW_MAXIMIZE);
        dil::log_info("winzee", "pins: maximized a launched window (its layout)");
        return got;
    }
    if (::IsZoomed(hwnd))
        ::ShowWindow(hwnd, SW_RESTORE);
    move_to(hwnd, mon);
    const RECT& wa = mi.rcWork;
    RECT        r  = wa;
    const int   cx = wa.left + (wa.right - wa.left) / 2;
    const int   cy = wa.top + (wa.bottom - wa.top) / 2;
    switch (place)
    {
    case Place::Left: r.right = cx; break;
    case Place::Right: r.left = cx; break;
    case Place::Top: r.bottom = cy; break;
    case Place::Bottom: r.top = cy; break;
    default: break;
    }
    RECT wr{}, fr{};
    ::GetWindowRect(hwnd, &wr);
    if (FAILED(::DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof fr)) || fr.right <= fr.left)
        fr = wr;
    r.left   -= fr.left - wr.left;
    r.top    -= fr.top - wr.top;
    r.right  += wr.right - fr.right;
    r.bottom += wr.bottom - fr.bottom;
    ::SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    ::GetWindowRect(hwnd, &got);
    dil::log_info("winzee", "pins: put a launched window in its layout");
    return got;
}

// Moved, then held there a moment: an app may still place its own window
// just after showing it (Winzoo moved it again at fixed times). Its moves,
// as Windows reports them (EVENT_OBJECT_LOCATIONCHANGE, hooked on that
// window's thread alone), bring it back -- until the user drags it
// (EVENT_SYSTEM_MOVESIZESTART) or kHoldMs have passed. With a layout, it is
// put back in it: maximized again, or its half again when its rect is not
// the one placing it last left (that rect, not the half's, so an app that
// keeps a minimum size is not set again and again).
struct Hold
{
    HWND          hwnd  = nullptr;
    HMONITOR      mon   = nullptr;
    Place         place = Place::None;
    RECT          got{};
    HWINEVENTHOOK loc   = nullptr;
    HWINEVENTHOOK drag  = nullptr;
    int           gen   = 0;
};
Hold          g_hold;   // frame thread
constexpr int kHoldMs = 2000;

void end_hold()
{
    if (g_hold.loc)
        ::UnhookWinEvent(g_hold.loc);
    if (g_hold.drag)
        ::UnhookWinEvent(g_hold.drag);
    g_hold.loc  = nullptr;
    g_hold.drag = nullptr;
    g_hold.hwnd  = nullptr;
    g_hold.mon   = nullptr;
    g_hold.place = Place::None;
    g_hold.got   = RECT{};
}

void CALLBACK on_hold_event(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG obj, LONG child, DWORD, DWORD)
{
    if (!g_hold.hwnd || !hwnd)
        return;
    // A press of the mouse in the window -- its title bar (a double-click
    // there restores a maximized window, with no MOVESIZESTART), its restore
    // button, or its content: the user is at it, and a change that follows
    // is theirs. Undone by the hold, a double-click restore within the 2 s
    // was maximized again. Capture may go to a child.
    if (event == EVENT_SYSTEM_CAPTURESTART)
    {
        if (::GetAncestor(hwnd, GA_ROOT) == g_hold.hwnd)
            end_hold();
        return;
    }
    if (hwnd != g_hold.hwnd || obj != OBJID_WINDOW || child != CHILDID_SELF)
        return;
    if (event == EVENT_SYSTEM_MOVESIZESTART)
    {
        end_hold();   // the user moves it: theirs from now on
        return;
    }
    if (event != EVENT_OBJECT_LOCATIONCHANGE)
        return;   // CAPTUREEND, between the two in the hooked range
    // Moved with Win held: the user's own Win+Shift+Arrow (another monitor)
    // or Win+Arrow (a snap), which no MOVESIZESTART comes before -- it was
    // moved back. The key is read as the event arrives; the shortcut's Win
    // is still down then (the arrow is pressed with it held).
    if ((::GetAsyncKeyState(VK_LWIN) & 0x8000) || (::GetAsyncKeyState(VK_RWIN) & 0x8000))
    {
        end_hold();
        return;
    }
    // Out of context: delivered from this thread's message loop, not inside
    // the app's own SetWindowPos. move_to does nothing on the right monitor
    // (its own move's event comes back here too).
    if (!::IsWindow(hwnd) || !::IsWindowVisible(hwnd) || ::IsIconic(hwnd))
        return;
    if (g_hold.place == Place::None)
    {
        move_to(hwnd, g_hold.mon, false);
        return;
    }
    if (g_hold.place != Place::Max)
    {
        RECT now{};
        ::GetWindowRect(hwnd, &now);
        if (::EqualRect(&now, &g_hold.got))
            return;   // where placing left it (its own move's event comes back too)
    }
    g_hold.got = place_window(hwnd, g_hold.mon, g_hold.place);
}

// `place`: the pin's layout; Place::None moves it to `mon` alone, as always.
void move_and_hold(HWND hwnd, HMONITOR mon, Place place = Place::None)
{
    end_hold();
    RECT got{};
    if (place == Place::None)
        move_to(hwnd, mon, false);
    else
        got = place_window(hwnd, mon, place);
    DWORD       pid = 0;
    const DWORD tid = ::GetWindowThreadProcessId(hwnd, &pid);
    if (!tid)
        return;
    g_hold.hwnd  = hwnd;
    g_hold.mon   = mon;
    g_hold.place = place;
    g_hold.got   = got;
    g_hold.loc  = ::SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, &on_hold_event,
                                    pid, tid, WINEVENT_OUTOFCONTEXT);
    // CAPTURESTART (a mouse press in it) through MOVESIZESTART (a drag).
    g_hold.drag = ::SetWinEventHook(EVENT_SYSTEM_CAPTURESTART, EVENT_SYSTEM_MOVESIZESTART, nullptr, &on_hold_event,
                                    pid, tid, WINEVENT_OUTOFCONTEXT);
    const int gen = ++g_hold.gen;
    dil::after(kHoldMs, [gen] {
        if (gen == g_hold.gen)
            end_hold();
    });
}

} // namespace

// `hwnd` (or the popup it has up) put in front from the shell. Windows lets a
// process do that only if it made the last input, and a click on a bar that
// never takes activation does not always count: SwitchToThisWindow did nothing
// for Filo's new windows, every time (traced). So, as RetroBar
// does, an unassigned key (0xE8, marked as winzee's own: winzee.dll's Win key
// hook lets it through) is pressed first -- the shell then made the last
// input -- and SetForegroundWindow does it.
//
// Called for several windows in a row ("Open all", tasks.cpp), the key alone
// was not enough: once the first was in front, its app had the next key, and
// the next window stayed behind -- 2 of 3 came forward. So the switch is made
// with the shell's input joined to the thread in front's (AttachThreadInput),
// what lets a shell move the foreground on: each window in turn, at once.
// A minimized one is restored through its own window procedure, waited for
// (as ManagedShell's Restore): ShowWindow(SW_RESTORE) from here left windows
// down after "Hide all" -- its activation refused, nothing came back.
void bring_to_front(HWND hwnd)
{
    // A hung app's window: its ghost, which answers (WindowTracker::acting).
    hwnd = engine::WindowTracker::instance().acting(hwnd);
    if (!::IsWindow(hwnd))
        return;
    if (::IsIconic(hwnd))
    {
        DWORD_PTR r = 0;
        ::SendMessageTimeoutW(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0, SMTO_ABORTIFHUNG, 200, &r);
    }
    INPUT in[2] = {};
    for (auto& i : in)
    {
        i.type           = INPUT_KEYBOARD;
        i.ki.wVk         = 0xE8;
        i.ki.dwExtraInfo = kIpcInjectedInput;
    }
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    ::SendInput(2, in, sizeof(INPUT));

    const HWND  target = ::GetLastActivePopup(hwnd);
    const HWND  fg     = ::GetForegroundWindow();
    const DWORD me     = ::GetCurrentThreadId();
    const DWORD them   = fg ? ::GetWindowThreadProcessId(fg, nullptr) : 0;
    // Not joined to a hung app's input: the calls below would then wait on
    // it, and the shell's frame thread with them (the key alone is tried).
    const bool  joined = them && them != me && !::IsHungAppWindow(fg) && ::AttachThreadInput(me, them, TRUE);
    // (BringWindowToTop is a SetWindowPos, which a window that does not answer
    // would hold this thread in: the foreground alone is asked for it.)
    if (!::IsHungAppWindow(target))
        ::BringWindowToTop(target);
    ::SetForegroundWindow(target);
    if (joined)
        ::AttachThreadInput(me, them, FALSE);
}

namespace {

// ---- A pin's snap layout: Windows' own snap, Win+Right or Win+Left typed for
// its window (win_keys). Facts from tools/snap-probe.py:
// - the keys snap for real (IsWindowArranged), and next to a window snapped
//   on the other side Windows fits it there and makes them a snap group;
// - they act from where the window is: Win+Right on a window snapped on the
//   right already takes it to the next monitor. From a maximized window
//   they snap it on its own monitor -- so a window already arranged is
//   maximized first;
// - moving a snapped window (SetWindowPos) leaves it "arranged": which half
//   a window holds is read from its edges, not from that alone.

bool arranged(HWND hwnd)
{
    using Fn     = BOOL(WINAPI*)(HWND);
    static Fn fn = reinterpret_cast<Fn>(::GetProcAddress(::GetModuleHandleW(L"user32.dll"), "IsWindowArranged"));
    return fn && fn(hwnd);
}

// Which half of `wa` a snapped window holds: 1 the right, -1 the left, 0
// neither. Its visible edges (DWM's frame bounds) on the work area's top,
// bottom and that side; a snap in a group may be narrower than half (it
// fits beside the other), so the width is not asked.
int half_held(HWND hwnd, const RECT& wa)
{
    if (!arranged(hwnd) || ::IsIconic(hwnd) || ::IsZoomed(hwnd))
        return 0;
    RECT fr{};
    if (FAILED(::DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof fr)))
        ::GetWindowRect(hwnd, &fr);
    constexpr int kSlack = 4;
    if (std::abs(fr.top - wa.top) > kSlack || std::abs(fr.bottom - wa.bottom) > kSlack)
        return 0;
    if (std::abs(fr.right - wa.right) <= kSlack && fr.left > wa.left + kSlack)
        return 1;
    if (std::abs(fr.left - wa.left) <= kSlack && fr.right < wa.right - kSlack)
        return -1;
    return 0;
}

// `hwnd`, a window of the pin at `path`, snapped: to its first half (the
// right with `right_first`), or to the other when another window of the pin
// on that monitor holds the first and none holds the other. Both held: the
// first again. Only while it is the window in front -- the keys go to
// whichever is.
void snap_half(HWND hwnd, const std::string& path, bool right_first)
{
    const HMONITOR mon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO    mi{ sizeof mi };
    if (!::GetMonitorInfoW(mon, &mi))
        return;
    struct Seen
    {
        HWND               self;
        HMONITOR           mon;
        RECT               wa;
        const std::string* path;
        bool               right = false, left = false;
    } seen{ hwnd, mon, mi.rcWork, &path };
    ::EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* s = reinterpret_cast<Seen*>(lp);
            if (h == s->self || !::IsWindowVisible(h) || !app_window(h) ||
                ::MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST) != s->mon)
                return TRUE;
            const int half = half_held(h, s->wa);
            if (half != 0 && runs_as(*s->path, h))
                (half > 0 ? s->right : s->left) = true;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&seen));
    const bool first_taken = right_first ? seen.right : seen.left;
    const bool other_taken = right_first ? seen.left : seen.right;
    const bool right       = first_taken && !other_taken ? !right_first : right_first;
    if (half_held(hwnd, mi.rcWork) == (right ? 1 : -1))
        return;   // there already
    if (::GetForegroundWindow() != hwnd)
    {
        dil::log_warning("winzee", "pins: a launched window was not in front; not snapped");
        return;
    }
    if (arranged(hwnd))
        ::ShowWindow(hwnd, SW_MAXIMIZE);   // from a snap, the keys would move it on
    win_keys::win_plus(right ? VK_RIGHT : VK_LEFT);
    dil::log_info("winzee", "pins: snapping a launched window to the %s half", right ? "right" : "left");
}

std::string ascii_lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

// A window's own AppUserModelID (its property store), lower case; "" none.
std::string window_aumid(HWND hwnd)
{
    std::string     id;
    IPropertyStore* ps = nullptr;
    if (SUCCEEDED(::SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&ps))) && ps)
    {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(ps->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
            id = ascii_lower(store::narrow(pv.pwszVal));
        PropVariantClear(&pv);
        ps->Release();
    }
    return id;
}

// A packaged app's AppUserModelID from its process, lower case; "" for an
// unpackaged one.
std::string process_aumid(HWND hwnd)
{
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    return ascii_lower(store::narrow(GetProcessAumid(pid)));   // path_util.h
}

// Whether `hwnd` is a window of what the launch started (LaunchOwner).
bool of_launch(HWND hwnd, const LaunchOwner& o)
{
    if (o.exe.empty() && o.aumid.empty())
        return true;   // nothing to tell it by: anyone's, as before
    // The process the launch started, or one it started (a stub launcher's
    // real program), begun after it: a parent id given out again began
    // before the window's process did not.
    if (o.pid)
    {
        DWORD pid = 0;
        ::GetWindowThreadProcessId(hwnd, &pid);
        DWORD    parent  = 0;
        uint64_t created = 0;
        if (pid == o.pid ||
            (engine::process_origin(pid, parent, created) && parent == o.pid && created >= o.created))
            return true;
    }
    // A console program's window in the default terminal's (or conhost's)
    // window: on_event takes only a new one.
    if (o.console)
    {
        wchar_t cls[64] = {};
        ::GetClassNameW(hwnd, cls, 64);
        if (wcscmp(cls, L"CASCADIA_HOSTING_WINDOW_CLASS") == 0 || wcscmp(cls, L"ConsoleWindowClass") == 0)
            return true;
    }
    // The program -- or a helper of it, by the tracker's rule: Steam's own
    // window is drawn by its steamwebhelper.exe.
    if (!o.exe.empty() && (_wcsicmp(GetWindowProcessPath(hwnd).c_str(), o.exe.c_str()) == 0 ||
                           _wcsicmp(engine::helper_app(hwnd).c_str(), o.exe.c_str()) == 0))
        return true;
    if (o.aumid.empty())
        return false;
    // The shortcut's own ID on the window, whatever program draws it: a
    // shortcut may start another program than the window's -- a web app's
    // chrome_proxy.exe / msedge_proxy.exe (the window is chrome.exe's), a
    // Squirrel app's Update.exe (Discord, Slack) -- and both carry the app's
    // ID (by the program alone, those were never placed).
    const std::string own = window_aumid(hwnd);
    if (!own.empty() && own == o.aumid)
        return true;
    if (!o.exe.empty())
        return false;   // its program named, and not this window's
    // A packaged app: its window's ID, else its process's (a WinUI 3 app's
    // own window). Its frame (ApplicationFrameHost's) is shown before its
    // content, and its ID, come in: a frame with no ID yet counts.
    if (!own.empty())
        return false;
    wchar_t cls[64] = {};
    ::GetClassNameW(hwnd, cls, 64);
    if (wcscmp(cls, L"ApplicationFrameWindow") == 0)
        return true;
    return process_aumid(hwnd) == o.aumid;
}

void consider_launched(HWND hwnd);   // below

void CALLBACK on_event(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG obj, LONG child, DWORD, DWORD)
{
    if (!g_placing.hook)
        return;
    if (::GetTickCount64() > g_placing.until)
    {
        stop_placing();
        return;
    }
    if (obj != OBJID_WINDOW || child != CHILDID_SELF || !hwnd)
        return;
    (void)event;
    consider_launched(hwnd);
}

// `hwnd`, come in front or shown while a launch's window is awaited: placed
// when it is that window (of_launch).
void consider_launched(HWND hwnd)
{
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    if (pid == ::GetCurrentProcessId() || !app_window(hwnd))
        return;
    if (!::IsWindowVisible(hwnd))
        return;
    // (`before` is sorted: start_placing.)
    const bool fresh = !std::binary_search(g_placing.before.begin(), g_placing.before.end(), hwnd);
    if (!fresh)
    {
        // A single-instance packaged app (Settings) brings its window back:
        // its frame, and never the window that was in front before.
        wchar_t cls[64] = {};
        ::GetClassNameW(hwnd, cls, 64);
        if (!g_placing.any || hwnd == g_placing.prior || wcscmp(cls, L"ApplicationFrameWindow") != 0)
            return;
    }
    // Another program's window, come while this launch's was awaited: left
    // where it is (it was taken for the launch's).
    if (!of_launch(hwnd, g_placing.owner))
    {
        if (!g_placing.told)
        {
            g_placing.told = true;
            dil::log_info("winzee", "pins: a window of %ls came during the launch of %s: not the launch's, left alone",
                          GetWindowProcessPath(hwnd).c_str(), g_placing.path.c_str());
        }
        return;
    }
    const HMONITOR    mon   = g_placing.mon;
    const Place       place = g_placing.place;
    const std::string path  = g_placing.path;
    stop_placing();
    // Shown minimized: so its shortcut starts it (its "Run: Minimized"). It
    // was moved -- a minimized window's little title bar out onto the desktop
    // -- and brought up by the call below. Left as it opened, unless the pin
    // has a layout of its own.
    if (fresh && place == Place::None && ::IsIconic(hwnd))
    {
        dil::log_info("winzee", "pins: a launched window opened minimized: left so");
        return;
    }
    // A snap: on the bar's monitor (Win+Arrow snaps on the window's own),
    // in front (the keys go to the window in front), then the keys. Not held
    // as a move is: the snap is Windows' own state from then on.
    if (place == Place::SnapRight || place == Place::SnapLeft)
    {
        if (mon)
            move_to(hwnd, mon);
        if (::GetForegroundWindow() != hwnd)
            bring_to_front(hwnd);
        snap_half(hwnd, path, place == Place::SnapRight);
        return;
    }
    // A layout is kept on the bar's monitor (`mon`), else on the one the
    // window opened on.
    if (place != Place::None)
        move_and_hold(hwnd, mon ? mon : ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), place);
    else if (mon)
        move_and_hold(hwnd, mon);
    // In front, as a click on the bar promised: a window made by a process
    // other than the one started -- a single-instance app's running one
    // (Filo), Explorer's -- was kept behind the window in front, the
    // foreground right lost on the way. SwitchToThisWindow, as
    // a click on a task button activates (tasks::activate).
    if (::GetForegroundWindow() != hwnd)
        bring_to_front(hwnd);
}

void start_placing(HMONITOR mon, bool any, const LaunchOwner& owner, Place place = Place::None,
                   const std::string& path = {})
{
    stop_placing();
    g_placing.place = moving_off() ? Place::None : place;
    g_placing.path  = path;
    g_placing.owner = owner;
    g_placing.mon   = mon;
    g_placing.any   = any;
    g_placing.until = ::GetTickCount64() + 6000;
    ::EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            if (::IsWindowVisible(h))
                reinterpret_cast<std::vector<HWND>*>(lp)->push_back(h);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&g_placing.before));
    // The window in front before (z-order's first visible one not ours).
    for (HWND h : g_placing.before)
    {
        DWORD pid = 0;
        ::GetWindowThreadProcessId(h, &pid);
        LONG_PTR ex = ::GetWindowLongPtrW(h, GWL_EXSTYLE);
        if (pid != ::GetCurrentProcessId() && !(ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_TOPMOST))
        {
            g_placing.prior = h;
            break;
        }
    }
    // Sorted from here on (the z-order was needed above only): every window
    // shown anywhere for 6 s -- each child window's EVENT_OBJECT_SHOW too --
    // was looked for along the whole list.
    std::sort(g_placing.before.begin(), g_placing.before.end());
    g_placing.hook  = ::SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, &on_event, 0, 0,
                                        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_placing.shown = ::SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, &on_event, 0, 0,
                                        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    static int tickets = 0;
    g_placing.ticket   = ++tickets;
    dil::after(6500, [] {
        if (g_placing.hook && ::GetTickCount64() > g_placing.until)
        {
            dil::log_info("winzee", "pins: no window came from the launch in 6 s");
            stop_placing();
        }
    });
}

// The process the launch with `ticket` started (its worker read it as
// ShellExecuteEx returned): a window of it, or of a process it started,
// counts from now on (LaunchOwner). A window shown before this landed -- and
// passed over then -- is looked at again.
void launch_started(int ticket, DWORD pid, uint64_t created)
{
    if (!pid || !g_placing.hook || g_placing.ticket != ticket)
        return;
    g_placing.owner.pid     = pid;
    g_placing.owner.created = created;
    std::vector<HWND> shown;
    ::EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            if (::IsWindowVisible(h))
                reinterpret_cast<std::vector<HWND>*>(lp)->push_back(h);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&shown));
    for (HWND h : shown)
    {
        if (!g_placing.hook || g_placing.ticket != ticket)
            return;   // placed (or given up) on the way
        if (!std::binary_search(g_placing.before.begin(), g_placing.before.end(), h))   // sorted (start_placing)
            consider_launched(h);
    }
}

// The launch with `ticket` started nothing (refused at the UAC prompt, its
// file gone, no such app): its window is no longer waited for. Left to run
// out, the watch took the next window that fitted -- for a shell name, any new
// one -- for 6 s, moved it and put it in front.
void launch_failed(int ticket)
{
    if (g_placing.hook && g_placing.ticket == ticket)
        stop_placing();
}

// What a launch's worker reads of the process ShellExecuteEx started
// (SEE_MASK_NOCLOSEPROCESS): its id and start, the handle closed. 0 none (a
// document opened in a running app, a packaged app, DDE).
struct Started
{
    DWORD    pid     = 0;
    uint64_t created = 0;
};
Started started_of(HANDLE process)
{
    Started s;
    if (!process)
        return s;
    const DWORD pid    = ::GetProcessId(process);
    DWORD       parent = 0;
    if (pid && engine::process_origin(pid, parent, s.created))
        s.pid = pid;
    ::CloseHandle(process);
    return s;
}

bool ends_with_lnk(const std::wstring& file)
{
    return file.size() > 4 && _wcsicmp(file.c_str() + file.size() - 4, L".lnk") == 0;
}

// A shortcut started in another folder than its own Start in (a pin's "Open
// in"): loaded, its working folder changed in memory only -- the file is
// left as it is -- and opened through its own default command, so its
// arguments, AppUserModelID and "run as administrator" stay its own. COM
// is up on the calling thread. False when it could not be opened so.
bool open_link_in(const std::wstring& lnk, const std::wstring& dir, IUnknown* site, int show)
{
    IShellLinkW* link = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link)
        return false;
    bool          ok   = false;
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))) && file)
    {
        IContextMenu* cm = nullptr;
        if (SUCCEEDED(file->Load(lnk.c_str(), STGM_READ)) && SUCCEEDED(link->SetWorkingDirectory(dir.c_str())) &&
            SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&cm))) && cm)
        {
            // The launch's site (the monitor it is started for), as
            // ShellExecuteEx hands it on.
            IObjectWithSite* ows = nullptr;
            if (site && SUCCEEDED(cm->QueryInterface(IID_PPV_ARGS(&ows))) && ows)
                ows->SetSite(site);
            // Its default command, as a double click picks it.
            HMENU menu = ::CreatePopupMenu();
            if (menu && SUCCEEDED(cm->QueryContextMenu(menu, 0, 1, 0x7FFF, CMF_DEFAULTONLY)))
            {
                const UINT id = ::GetMenuDefaultItem(menu, FALSE, 0);
                CMINVOKECOMMANDINFOEX ici{ sizeof ici };
                ici.fMask        = CMIC_MASK_UNICODE | CMIC_MASK_FLAG_LOG_USAGE | CMIC_MASK_NOASYNC;
                ici.lpVerb       = id != (UINT)-1 ? MAKEINTRESOURCEA(id - 1) : "open";
                ici.lpVerbW      = id != (UINT)-1 ? MAKEINTRESOURCEW(id - 1) : L"open";
                ici.lpDirectoryW = dir.c_str();
                ici.nShow        = show;
                ok               = SUCCEEDED(cm->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO*>(&ici)));
            }
            if (menu)
                ::DestroyMenu(menu);
            if (ows)
            {
                ows->SetSite(nullptr);
                ows->Release();
            }
            cm->Release();
        }
        file->Release();
    }
    link->Release();
    return ok;
}

// Starts `file` (a program, a document, a shell name), on a worker thread of
// its own: ShellExecuteEx may wait long. `on`: the monitor it is asked to
// open on (the launch's site), or null. `open_in`: the folder it starts in
// (a pin's option), "" for its own. `show`: SW_SHOWMAXIMIZED for a pin laid
// out maximized (an app that takes Windows' hint opens so at once; the
// window is maximized after it shows either way).
bool shell_execute(const std::wstring& file, HMONITOR on, const std::wstring& open_in = {},
                   int show = SW_SHOWNORMAL, Started* started = nullptr)
{
    // Let go only if taken here: a caller with COM of its own keeps it.
    const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    // A file's folder is where it starts; a shell name ("ms-settings:",
    // "shell:AppsFolder\<aumid>") has none. A program on a share too
    // ("\\server\share\app.exe"): it started in the shell's own folder
    // (the files dropped on a pin had it right).
    // "C:/..." too, as launch() tells a file on a disk: it had no folder of
    // its own here, and started in the shell's.
    // A program at a drive's root ("C:\tool.exe"): its root (folder_of).
    const bool   on_disk = drive_or_unc(file);
    std::wstring dir     = on_disk ? folder_of(file) : std::wstring();
    // A pin's "Open in": a shortcut's Start in replaced (its own folder is
    // never where it starts: its Start in is), anything else's folder.
    // "%USERPROFILE%\..." as a shortcut's Start in takes it; a folder that is
    // not there (any more) is not used -- the app starts as it would without.
    std::wstring open_dir;
    if (!open_in.empty())
    {
        open_dir = expand(open_in);
        if (!is_folder(open_dir))
        {
            dil::log_warning("winzee", "pins: the Open in folder %s is not there; started in its own",
                             store::narrow(open_dir).c_str());
            open_dir.clear();
        }
    }
    if (!open_dir.empty())
    {
        if (ends_with_lnk(file))
        {
            LaunchSite* lsite = on ? new LaunchSite(on) : nullptr;
            const bool  ok    = open_link_in(file, open_dir, lsite ? static_cast<IServiceProvider*>(lsite) : nullptr, show);
            if (lsite)
                lsite->Release();
            if (ok)
            {
                if (SUCCEEDED(co))
                    ::CoUninitialize();
                return true;
            }
            dil::log_warning("winzee", "pins: opening the shortcut in its Open in folder failed; started as it is");
        }
        dir = open_dir;
    }
    const bool use_dir = on_disk || !open_dir.empty();
    SHELLEXECUTEINFOW  sei{ sizeof sei };
    LaunchSite*        site = on ? new LaunchSite(on) : nullptr;
    // The site only, no SEE_MASK_HMONITOR: that one rides into the new
    // process' STARTUPINFO, and Windows then puts every window the app
    // creates without a place of its own on that monitor -- not only its
    // first. An app whose menus are top-level popups (rustyfiles, GPUI) had
    // them open on the bar's monitor while its window was on another. The
    // window is moved to the bar's monitor once it shows (start_placing).
    // The process it starts kept (NOCLOSEPROCESS) when asked for: its window
    // is known by it (LaunchOwner::pid).
    sei.fMask        = SEE_MASK_NOASYNC | SEE_MASK_FLAG_LOG_USAGE | (on ? SEE_MASK_FLAG_HINST_IS_SITE : 0) |
                (started ? SEE_MASK_NOCLOSEPROCESS : 0);
    sei.hInstApp     = reinterpret_cast<HINSTANCE>(static_cast<IServiceProvider*>(site));
    sei.lpVerb       = nullptr;
    sei.lpFile       = file.c_str();
    sei.lpDirectory  = use_dir ? dir.c_str() : nullptr;
    sei.nShow        = show;
    // A shell item by its parsing name ("::{26EE0668-...}\..."; Windows'
    // All Tasks, apps.cpp): opened by its ID list -- the one read this
    // run, else the name parsed again (a pin of one, from an earlier run).
    std::vector<unsigned char> idlist;
    PIDLIST_ABSOLUTE           parsed = nullptr;
    if (file.compare(0, 2, L"::") == 0)
    {
        if (!apps::shell_item_idlist(file, idlist) &&
            SUCCEEDED(::SHParseDisplayName(file.c_str(), nullptr, &parsed, 0, nullptr)) && parsed)
        {
            const unsigned char* b = reinterpret_cast<const unsigned char*>(parsed);
            idlist.assign(b, b + ::ILGetSize(parsed));
        }
        if (!idlist.empty())
        {
            sei.fMask   |= SEE_MASK_IDLIST | SEE_MASK_INVOKEIDLIST;
            sei.lpIDList = idlist.data();
            sei.lpFile   = nullptr;
        }
    }
    const bool ok = ::ShellExecuteExW(&sei) != FALSE;
    // (A consent prompt answered No is no failure, as apps.cpp and jumps.cpp
    // have it.)
    if (!ok)
        if (const DWORD err = ::GetLastError(); err != ERROR_CANCELLED)
            dil::log_warning("winzee", "pins: launching failed (%lu)", err);
    if (started)
        *started = started_of(ok ? sei.hProcess : nullptr);
    else if (ok && sei.hProcess)
        ::CloseHandle(sei.hProcess);
    ::CoTaskMemFree(parsed);
    if (site)
        site->Release();
    if (SUCCEEDED(co))
        ::CoUninitialize();
    return ok;
}

std::map<std::string, Bar> g_bars;

// winzoo's PinnedFolder.h markers.
constexpr char kSep    = '\x01';
constexpr char kMarker = 'F';
constexpr char kCover  = '\x02';
// A cover that is not one of the group's apps but an icon of its own, picked
// in Windows' Change Icon dialog (ask_group_icon): "<icon file>|<index>" --
// no path has a '|', so it is never taken for an app's. The file kept as the
// dialog gives it ("%SystemRoot%\System32\imageres.dll"); engine's wzfile
// provider reads such a source with SHDefExtractIcon.
constexpr char kIconAt = '|';

bool own_icon_cover(const std::string& cover) { return cover.find(kIconAt) != std::string::npos; }
// A group's own options (its menu's "Options...", ask_group_options), after
// its name and before its cover: "i" its popup shows the apps' icons only, in
// a grid; "c<n>" that grid's columns. Winzee's own (winzoo has neither): a
// token without it is a group with the default options.
constexpr char kOpts = '\x03';
constexpr int  kDefaultGroupColumns = 4;
constexpr int  kMaxGroupColumns     = 12;

// A group's token taken apart and put back together (winzoo's PinnedFolder:
// \x01F<name>[\x03<options>][\x02<cover>]\x01<child>\x01<child>...).
struct GroupToken
{
    std::string              name;
    std::string              cover;
    std::vector<std::string> children;
    bool                     icons_only = false;
    int                      columns    = kDefaultGroupColumns;
};

GroupToken parse_group(const std::string& token)
{
    GroupToken  g;
    size_t      end  = token.find(kSep, 2);
    std::string head = token.substr(2, end == std::string::npos ? std::string::npos : end - 2);
    size_t      cov  = head.find(kCover);
    g.cover          = cov == std::string::npos ? std::string() : head.substr(cov + 1);
    head             = cov == std::string::npos ? head : head.substr(0, cov);
    size_t opt       = head.find(kOpts);
    g.name           = opt == std::string::npos ? head : head.substr(0, opt);
    if (opt != std::string::npos)
    {
        const std::string o = head.substr(opt + 1);
        g.icons_only        = o.find('i') != std::string::npos;
        const size_t c      = o.find('c');
        if (c != std::string::npos)
        {
            const int n = std::atoi(o.c_str() + c + 1);
            if (n >= 1 && n <= kMaxGroupColumns)
                g.columns = n;
        }
    }
    while (end != std::string::npos)
    {
        size_t      next  = token.find(kSep, end + 1);
        std::string child = token.substr(end + 1, next == std::string::npos ? std::string::npos : next - end - 1);
        if (!child.empty())
            g.children.push_back(child);
        end = next;
    }
    return g;
}

std::string build_group(const GroupToken& g)
{
    std::string t;
    t += kSep;
    t += kMarker;
    t += g.name;
    // Written only when not the defaults: a plain group's token stays winzoo's.
    if (g.icons_only || g.columns != kDefaultGroupColumns)
    {
        t += kOpts;
        if (g.icons_only)
            t += 'i';
        t += 'c';
        t += std::to_string(g.columns);
    }
    if (!g.cover.empty())
    {
        t += kCover;
        t += g.cover;
    }
    for (const auto& c : g.children)
    {
        t += kSep;
        t += c;
    }
    return t;
}

// ---- What a menu (or a drag) named, found again
//
// The bar's menus say which pin they are for by its place in the saved list
// -- the place it had when the menu opened. While a menu is up the list may
// change (another bar sharing it, a pin stepping aside does not, but an edit
// on another monitor's bar does), and the place alone then unpinned, moved
// or ungrouped whatever had come there. So each also says
// what it saw there (the pin's token; a group's app by its path): the place
// counts while it still holds that, else wherever that is now; gone, or
// changed meanwhile, nothing is done. An empty token: the place as it is.

int locate(const std::vector<std::string>& list, int index, const std::string& token)
{
    const bool in = index >= 0 && (size_t)index < list.size();
    if (token.empty())
        return in ? index : -1;
    if (in && list[(size_t)index] == token)
        return index;
    const auto it = std::find(list.begin(), list.end(), token);
    return it == list.end() ? -1 : (int)(it - list.begin());
}

// The group `token` named at `index` -- found as locate() finds a pin, and a
// group -- and its app `path` named at `child`.
int locate_group(const std::vector<std::string>& list, int index, const std::string& token)
{
    const int at = locate(list, index, token);
    return at >= 0 && list[(size_t)at].size() >= 2 && list[(size_t)at][0] == kSep && list[(size_t)at][1] == kMarker
               ? at
               : -1;
}

int locate_child(const GroupToken& g, int child, const std::string& path)
{
    return locate(g.children, child, path);
}

// The list a bar's pins are kept under, or "" when every monitor shares one.
std::string list_key(const std::string& screen)
{
    if (!ui::Cfg::pinnedAppsPerMonitor())
        return {};
    return monitor_list(store::BarPins, screen);
}

} // namespace

std::string monitor_list(store::PinList list, const std::string& screen)
{
    const std::string prefix = "\\\\.\\";
    const std::string gdi    = screen.compare(0, prefix.size(), prefix) == 0 ? screen.substr(prefix.size()) : screen;
    std::string       id     = store::narrow(engine::monitor_id(store::widen(screen)));
    // The monitor's own name could not be read. An output that never had one
    // this run (a remote session's, a virtual display's) keeps its list under
    // the DISPLAYn name, as always. One that had: Windows could not say for
    // the moment (the monitors changing) -- the name it last had, not the
    // DISPLAYn list, which that monitor never reads again: a pin made then
    // was lost to it. Read again as the displays change
    // (displays_changed).
    static std::map<std::string, std::string> last_id;   // frame thread
    static std::unordered_set<std::string>    told;
    if (id.empty())
    {
        auto known = last_id.find(screen);
        if (known == last_id.end())
            return gdi;
        // Once a run for each output: it happens after most wakes (78 lines
        // of shell.log in 10 days, none of them a pin lost), and it was said
        // again after each one.
        if (told.insert(screen).second)
            dil::log_info("winzee", "pins: the monitor on %s could not be named: its list still %s (said once a run)",
                          gdi.c_str(), known->second.c_str());
        return known->second;
    }
    last_id[screen] = id;
    // A list still under the DISPLAYn name (winzoo's, and an early
    // winzee's): moved to the monitor's own name, once.
    const auto mons = store::pin_monitors(list);
    if (std::find(mons.begin(), mons.end(), gdi) != mons.end() &&
        std::find(mons.begin(), mons.end(), id) == mons.end())
    {
        // The old list goes only once the new one is there, read back: refused
        // (winzee.db busy for a moment) with the clear getting through, the
        // monitor's pins were gone. Kept under the old name until then, and
        // moved at a later ask.
        const std::vector<std::string> moved = store::pins(list, gdi);
        store::set_pins(list, id, moved);
        if (moved.empty())
            return gdi;
        if (store::pins(list, id) != moved)
        {
            // Only part of it written (a full disk): taken back. Left there,
            // the monitor had a list of its own by the next ask, the short
            // one, and the whole one was never read again (h).
            store::set_pins(list, id, {});
            return gdi;
        }
        store::set_pins(list, gdi, {});
        dil::log_info("winzee", "pins: list %d of %s now kept under %s", (int)list, gdi.c_str(), id.c_str());
    }
    return id;
}

namespace {

// ---- The Recycle Bin as a pin
//
// Pinned as the shell's own name for it, as any shell place can be: a click
// opens it (launch: a folder window). What is its own: its icon follows
// whether it holds anything, files dropped on it go into it, and its menu
// empties it.
//
// Whether it holds anything is asked of the shell -- its folder's first item,
// on a worker: the folder is every drive's bin -- when a bin pin is first
// shown, after what Winzee itself puts in or empties, and when the shell says
// something changed there (SHChangeNotifyRegister on the bin; and
// SHCNE_UPDATEIMAGE, which Explorer sends as it swaps the bin's own icon).
// Which of those events come for a delete made elsewhere has not been seen
// live yet: the first few are logged.
constexpr char kBinPath[] = "shell:RecycleBinFolder";

// The bin by any of the names it is pinned under: the one "Pin the Recycle
// Bin" saves, or its folder's own (the desktop's icon dropped on the bar, a
// pin made elsewhere) -- that one was a plain shell place, with no drop and no
// Empty.
bool is_bin(const std::string& path)
{
    static const char* const kNames[] = { kBinPath, "::{645FF040-5081-101B-9F08-00AA002F954E}",
                                          "shell:::{645FF040-5081-101B-9F08-00AA002F954E}" };
    for (const char* n : kNames)
        if (_stricmp(path.c_str(), n) == 0)
            return true;
    return false;
}

void refresh_all();   // below

bool g_bin_full    = false;   // frame thread, as the rest
bool g_bin_asking  = false;   // a worker is asking
bool g_bin_again   = false;   // ...and something changed meanwhile: asked once more after
bool g_bin_watched = false;
HWND g_bin_wnd     = nullptr;

constexpr UINT kBinChanged = WM_APP + 71;

void ask_bin()
{
    if (g_bin_asking)
    {
        g_bin_again = true;
        return;
    }
    g_bin_asking = true;
    work::run("pins: Recycle Bin state", [] {
        const HRESULT co  = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        bool          any   = false;
        bool          known = false;   // the bin answered: empty or not is what it said
        IShellItem*   bin   = nullptr;
        if (SUCCEEDED(::SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&bin))) && bin)
        {
            IEnumShellItems* items = nullptr;
            if (SUCCEEDED(bin->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items))) && items)
            {
                IShellItem* first = nullptr;
                const HRESULT hr  = items->Next(1, &first, nullptr);
                known             = SUCCEEDED(hr);
                any               = hr == S_OK && first;
                if (first)
                    first->Release();
                items->Release();
            }
            bin->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        dil::post([any, known] {
            g_bin_asking = false;
            // Not answered: as it was last known (it was taken for empty).
            if (known && any != g_bin_full)
            {
                g_bin_full = any;
                dil::log_info("winzee", "pins: the Recycle Bin is %s", any ? "not empty" : "empty");
                refresh_all();   // its pin's icon
            }
            if (g_bin_again)
            {
                g_bin_again = false;
                ask_bin();
            }
        });
    });
}

LRESULT CALLBACK bin_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == kBinChanged)
    {
        PIDLIST_ABSOLUTE* ids   = nullptr;
        LONG              event = 0;
        if (HANDLE lock = ::SHChangeNotification_Lock((HANDLE)wp, (DWORD)lp, &ids, &event))
            ::SHChangeNotification_Unlock(lock);
        static int logged = 0;
        if (logged < 8)
        {
            ++logged;
            dil::log_info("winzee", "pins: the shell says the Recycle Bin changed (event 0x%lX)", (unsigned long)event);
        }
        ask_bin();
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

// Once, when a bar first shows a bin pin: its state asked, and followed.
void watch_bin()
{
    if (g_bin_watched)
        return;
    g_bin_watched = true;
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // the frame thread's, if not yet
    WNDCLASSW wc{};
    wc.lpfnWndProc   = &bin_proc;
    wc.hInstance     = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = L"winzee.bin";
    ::RegisterClassW(&wc);
    g_bin_wnd = ::CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    PIDLIST_ABSOLUTE bin = nullptr;
    ULONG            id  = 0;
    if (g_bin_wnd && SUCCEEDED(::SHGetKnownFolderIDList(FOLDERID_RecycleBinFolder, 0, nullptr, &bin)) && bin)
    {
        SHChangeNotifyEntry entry{ bin, TRUE };
        id = ::SHChangeNotifyRegister(g_bin_wnd, SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery,
                                      SHCNE_CREATE | SHCNE_DELETE | SHCNE_MKDIR | SHCNE_RMDIR | SHCNE_RENAMEITEM |
                                          SHCNE_RENAMEFOLDER | SHCNE_UPDATEDIR | SHCNE_UPDATEITEM | SHCNE_UPDATEIMAGE,
                                      kBinChanged, 1, &entry);
        ::CoTaskMemFree(bin);
    }
    if (!id)
        dil::log_warning("winzee", "pins: the Recycle Bin's changes are not followed (no shell notification)");
    ask_bin();
}

// Its name as the shell shows it (in the user's language).
const std::string& bin_name()
{
    static std::string name;
    if (!name.empty())
        return name;
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // the frame thread's, if not yet
    IShellItem* bin = nullptr;
    if (SUCCEEDED(::SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&bin))) && bin)
    {
        PWSTR text = nullptr;
        if (SUCCEEDED(bin->GetDisplayName(SIGDN_NORMALDISPLAY, &text)) && text)
        {
            name = store::narrow(text);
            ::CoTaskMemFree(text);
        }
        bin->Release();
    }
    if (name.empty())
        name = tr("Recycle Bin");
    return name;
}

// Files dropped on the bin's pin: into the Recycle Bin, as dropped on
// Windows' own -- no question asked for what can be put back, Windows' own
// warning for what is too big for the bin and would be deleted for good.
void recycle(std::vector<std::wstring> files)
{
    work::run("pins: to the Recycle Bin", [files = std::move(files)] {
        const HRESULT   co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        IFileOperation* op = nullptr;
        int             n  = 0;
        HRESULT         hr = E_FAIL;
        if (SUCCEEDED(::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) && op)
        {
            op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOFX_RECYCLEONDELETE |
                                  FOFX_ADDUNDORECORD);
            for (const std::wstring& f : files)
            {
                IShellItem* item = nullptr;
                if (SUCCEEDED(::SHCreateItemFromParsingName(f.c_str(), nullptr, IID_PPV_ARGS(&item))) && item)
                {
                    if (SUCCEEDED(op->DeleteItem(item, nullptr)))
                        ++n;
                    item->Release();
                }
            }
            hr = n ? op->PerformOperations() : S_FALSE;
            op->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        const size_t asked = files.size();
        dil::post([n, hr, asked] {
            dil::log_info("winzee", "pins: %d of %zu dropped item(s) to the Recycle Bin (0x%08lX)", n, asked,
                          (unsigned long)hr);
            ask_bin();
        });
    }, work::Lasting);
}

std::string stem(const std::string& path)
{
    size_t slash = path.find_last_of("\\/");
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0)
        name.resize(dot);
    return name;
}

// The name Winzee gives a pinned app, the user's own aside (name_of): as the
// apps menu lists it, else the file's name. A
// packaged app's path says only its ID -- the file's name of
// "shell:AppsFolder\Microsoft.WindowsCalculator_8wekyb3d8bbwe!App" was
// "Microsoft".
std::string default_name_of(const std::string& path)
{
    if (is_bin(path))
        return bin_name();
    const std::string listed = apps::app_name(path);
    if (!listed.empty())
        return listed;
    // A folder's is its whole last part: "my.project" was "my", as if the rest
    // were a file's type, and a drive ("D:\") had no name at all. Asked of a
    // local disk only (the frame thread); elsewhere as a file's.
    std::string dir = path;
    while (dir.size() > 3 && (dir.back() == '\\' || dir.back() == '/'))
        dir.pop_back();
    const std::wstring wide = store::widen(dir);
    if (IsQuickLocalPath(wide) && is_folder(wide))
        return dir.size() <= 3 ? dir : dir.substr(dir.find_last_of("\\/") + 1);
    const std::string name = stem(dir);
    return name.empty() ? dir : name;
}

// A pinned app's name, shown in a group's popup, its Options window's title
// and its tooltip: the user's own (its Options' "Name"), else the default.
std::string name_of(const std::string& path)
{
    const std::string own = store::pin_name(path);
    return own.empty() ? default_name_of(path) : own;
}

// A pinned path's picture. The Recycle Bin's: its icon as it is now -- another
// source as it fills or empties, so the picture is read again (the provider
// reads only the number in front) -- and its state followed from the first
// time a bar shows it. On the bar, in a group and as a group's cover alike:
// only a pin of the bar's own had it, and a bin in a group kept its first
// picture.
std::string icon_of(const std::string& path)
{
    std::string icon = engine::file_icon_source(path);
    if (is_bin(path))
    {
        watch_bin();
        icon += g_bin_full ? "/full" : "/empty";
    }
    return icon;
}

ui::PinRow row_of(const std::string& token)
{
    ui::PinRow r;
    r.token = token;
    if (token.size() >= 2 && token[0] == kSep && token[1] == kMarker)
    {
        const GroupToken g = parse_group(token);
        r.group            = true;
        r.name             = g.name;
        r.iconsOnly        = g.icons_only;
        r.columns          = g.columns;
        for (const auto& child : g.children)
        {
            r.childPaths.push_back(child);
            r.childNames.push_back(name_of(child));
            r.childIcons.push_back(icon_of(child));
        }
        r.icon = g.cover.empty() ? std::string() : icon_of(g.cover);
        return r;
    }
    r.path = token;
    r.name = name_of(token);
    r.icon = icon_of(token);
    return r;
}

bool is_group_token(const std::string& t) { return t.size() >= 2 && t[0] == kSep && t[1] == kMarker; }

// ---- What a pin stands for, to know its app's windows
//
// A pin is a program's path, a shortcut (winzoo's pins, the apps menu's) or
// a packaged app ("shell:AppsFolder\<aumid>"). Compared with a window's exe
// alone, a shortcut or a packaged app never matched: "Pin to taskbar" was
// offered again, the pin never stepped aside and Win+digit started a second
// copy.
struct Identity
{
    std::wstring exe;     // the program it starts ("" none known)
    std::string  aumid;   // its AppUserModelID, lower case ("" none)
};
std::unordered_map<std::string, Identity> g_identities;   // frame thread

// A shortcut's program and AppUserModelID, read from the file. Any thread
// with COM (IShellLink); it may wait on the disk -- or on a network share
// that is slow or gone, which is why it is not done on the frame thread.
Identity read_shortcut(const std::string& path)
{
    Identity     id;
    IShellLinkW* link = nullptr;
    if (SUCCEEDED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
    {
        IPersistFile* file = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))))
        {
            if (SUCCEEDED(file->Load(store::widen(path).c_str(), STGM_READ)))
            {
                // An MSI-advertised shortcut's real program, not its icon's
                // file under C:\Windows\Installer: its pin stepped aside for
                // no window, and "Pin" never found it.
                id.exe = engine::shortcut_program(link, store::widen(path));
                IPropertyStore* props = nullptr;
                if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&props))))
                {
                    PROPVARIANT pv;
                    PropVariantInit(&pv);
                    if (SUCCEEDED(props->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
                        id.aumid = ascii_lower(store::narrow(pv.pwszVal));
                    PropVariantClear(&pv);
                    props->Release();
                }
            }
            file->Release();
        }
        link->Release();
    }
    return id;
}

bool is_shortcut(const std::string& low) { return low.size() > 4 && low.compare(low.size() - 4, 4, ".lnk") == 0; }

// Shortcuts being read on a worker (read_later), frame thread: each once at a time.
std::unordered_set<std::string> g_reading;
bool                            g_reads_landed = false;   // a refresh for them is on its way

// A shortcut on a share or a removable drive, read on a thread of its own:
// read on the frame thread, one on a share that was slow or gone froze every
// bar. Until it is read it matches nothing (or what it matched before, when
// it is read again); then it is kept and the pins worked out again -- once
// for however many land together, not once each.
void read_later(const std::string& path)
{
    if (!g_reading.insert(path).second)
        return;   // being read already
    work::run("pins: shortcut read", [path] {
        // Let go only if taken (as shell_execute): an init that failed has
        // nothing to undo.
        const HRESULT co   = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        Identity      read = read_shortcut(path);
        if (SUCCEEDED(co))
            ::CoUninitialize();
        dil::post([path, read = std::move(read)]() mutable {
            g_reading.erase(path);
            g_identities[path] = std::move(read);
            if (g_reads_landed)
                return;
            g_reads_landed = true;
            dil::after(16, [] {
                g_reads_landed = false;
                refresh_all();
            });
        });
    });
}

const Identity& identity_of(const std::string& path)
{
    auto it = g_identities.find(path);
    if (it != g_identities.end())
        return it->second;
    Identity id;
    static const std::string kApps = "shell:appsfolder\\";
    const std::string        low   = ascii_lower(path);
    if (low.compare(0, kApps.size(), kApps) == 0)
        id.aumid = low.substr(kApps.size());
    else if (is_shortcut(low))
    {
        // On this machine's own disk (the Start Menu's, the desktop's): read
        // now, a small file -- its target is not looked at. Read later, every
        // first look at such a shortcut answered "not that app": the apps
        // menu's first right-click offered "Pin to taskbar" for an app pinned
        // by its program, and pins stepped aside a moment late.
        if (IsQuickLocalPath(store::widen(path)))
            id = read_shortcut(path);
        else
        {
            static const Identity kUnread;
            read_later(path);
            return kUnread;
        }
    }
    else
        id.exe = native_path(store::widen(path));
    return g_identities.emplace(path, std::move(id)).first->second;
}

// Explorer's program, whose process makes every folder window.
std::wstring explorer_program()
{
    wchar_t     dir[MAX_PATH] = {};
    const UINT  n             = ::GetWindowsDirectoryW(dir, MAX_PATH);
    return n && n < MAX_PATH ? std::wstring(dir) + L"\\explorer.exe" : std::wstring();
}

bool ends_with_exe(const std::wstring& f)
{
    return f.size() > 4 && _wcsicmp(f.c_str() + f.size() - 4, L".exe") == 0;
}

// An unpackaged app's ID as the Apps folder makes it -- its program under a
// known folder, "{6D809377-6AF0-444B-8957-A3773F02200E}\Notepad++\notepad++.exe"
// -- as that program's path; "" for any other ID.
std::wstring program_of_app_id(const std::string& id)
{
    const size_t close = id.find('}');
    if (id.empty() || id[0] != '{' || close == std::string::npos || close + 1 >= id.size() || id[close + 1] != '\\')
        return {};
    KNOWNFOLDERID folder{};
    if (FAILED(::CLSIDFromString(store::widen(id.substr(0, close + 1)).c_str(), &folder)))
        return {};
    PWSTR root = nullptr;
    std::wstring out;
    if (SUCCEEDED(::SHGetKnownFolderPath(folder, 0, nullptr, &root)) && root)
        out = std::wstring(root) + store::widen(id.substr(close + 1));
    ::CoTaskMemFree(root);
    return ends_with_exe(out) ? out : std::wstring();
}

// Whose window a launch of `path` brings (LaunchOwner): a program's, a
// shortcut's program, a packaged app's ID; Explorer's for a folder. A shell
// name, a document or a script names no program here: anyone's.
LaunchOwner launch_owner(const std::string& path)
{
    LaunchOwner            o;
    static const std::string kApps = "shell:appsfolder\\";
    const std::string        low   = ascii_lower(path);
    if (low.compare(0, kApps.size(), kApps) == 0)
    {
        const std::string id = path.substr(kApps.size());
        o.exe                = program_of_app_id(id);
        if (o.exe.empty())
            o.aumid = ascii_lower(id);
        return o;
    }
    if (low.compare(0, 6, "shell:") == 0 || low.compare(0, 2, "::") == 0)
        return o;
    std::wstring program = native_path(store::widen(path));
    if (is_shortcut(low))
    {
        const Identity& id = identity_of(path);   // a remote one not read yet: anyone's
        // Its ID either way: a packaged app's shortcut has only that, and a
        // launcher's (a web app's chrome_proxy.exe, Update.exe) names the
        // window by it, not by its program (of_launch).
        o.aumid = id.aumid;
        if (id.exe.empty())
            return o;
        program = id.exe;
    }
    // A program by its full path only: a bare name ("cmd.exe", a system tool
    // of the apps menu's search) is found by Windows, wherever it is.
    if (!drive_or_unc(program))
        return o;
    if (ends_with_exe(program))
    {
        o.exe     = program;
        o.console = console_program(program);
    }
    else if (IsQuickLocalPath(program) && is_folder(program))
        o.exe = explorer_program();
    return o;
}

// The shortcuts read again (icons rebuilt, pins healed): a local one is
// forgotten and read again as it is next asked for; a remote one keeps what
// it said until its new reading lands -- forgotten, every pin stepping aside
// for a running app came back for that while.
void reread_shortcuts()
{
    for (auto it = g_identities.begin(); it != g_identities.end();)
    {
        const std::string low = ascii_lower(it->first);
        if (!is_shortcut(low))
            ++it;   // a program or a packaged app: its path says it all
        else if (IsQuickLocalPath(store::widen(it->first)))
            it = g_identities.erase(it);
        else
        {
            read_later(it->first);
            ++it;
        }
    }
}

// The running apps as last seen (windows_changed): what decides whether the
// rows need making again.
std::vector<std::string> g_running;

// Each bar shows only its own monitor's windows (tasks.cpp's refresh_bar:
// showCurrentMonitorAppsOnly, with a bar on every monitor).
bool per_monitor_buttons()
{
    return ui::Cfg::showCurrentMonitorAppsOnly() && ui::Cfg::taskbarMonitorMode() == ui::MonitorMode::EveryMonitor;
}

// Whether the bar on `screen` has a button for `w`: a pin steps aside only
// for a window its own bar shows -- for one on another monitor, this bar
// showed neither the pin nor a button. (refresh_bar asks
// the same of each monitor once, for all its windows.)
bool bar_shows(const std::string& screen, const engine::TrackedWindow& w)
{
    return !per_monitor_buttons() || engine::monitor_name(w.monitor) == store::widen(screen);
}

// What runs on a bar, as runs_as() compares a pin with a window -- gathered
// once per refresh, so each pin is a look-up or two: runs_as() for every pin
// and every window did a tracker look-up and copied and lower-cased the
// window's app each time.
struct Running
{
    bool                            any = false;
    std::unordered_set<std::string> aumids;         // windows' own IDs, lower case
    std::unordered_set<std::wstring> programs;      // every window's program and its app's (folded)
    std::unordered_set<std::wstring> programs_bare; // ...of the windows with no ID of their own
};

std::wstring fold_path(std::wstring s)
{
    if (!s.empty())
        ::CharUpperBuffW(s.data(), (DWORD)s.size());
    return s;
}

bool runs_in(const Running& r, const std::string& path)
{
    const Identity& id = identity_of(path);
    // Both with an ID: it alone says (runs_as); the program only for a window
    // that has none.
    if (!id.aumid.empty() && r.aumids.count(id.aumid))
        return true;
    if (id.exe.empty())
        return false;
    const auto& programs = id.aumid.empty() ? r.programs : r.programs_bare;
    return programs.count(fold_path(id.exe)) != 0;
}

void refresh_bar(Bar& bar)
{
    // Winzoo's pinnedAppsAsButtonsWhenOpen off: an app's pin steps aside
    // while it has a window on this bar (its task button stands for it).
    Running running;
    const std::wstring wscreen = store::widen(bar.screen);
    // Whether each monitor is this bar's, asked once per monitor (bar_shows'
    // rule): GetMonitorInfo was called for every window at every refresh.
    const bool                         per_monitor = per_monitor_buttons();
    std::unordered_map<HMONITOR, bool> mine;
    auto shows = [&](const engine::TrackedWindow& w) {
        if (!per_monitor)
            return true;
        auto [it, fresh] = mine.try_emplace(w.monitor, false);
        if (fresh)
            it->second = engine::monitor_name(w.monitor) == wscreen;
        return it->second;
    };
    if (!ui::Cfg::pinnedAppsAsButtonsWhenOpen())
        for (const auto& w : engine::WindowTracker::instance().windows())
            if (shows(w))
            {
                running.any           = true;
                const std::string app = tasks::app_id(w.hwnd);
                const bool        own = app.size() > 6 && app.compare(0, 6, "aumid:") == 0;
                if (own)
                    running.aumids.insert(ascii_lower(app.substr(6)));
                for (const std::wstring* p : { &w.exe, &w.app_exe })
                    if (!p->empty())
                    {
                        const std::wstring f = fold_path(*p);
                        running.programs.insert(f);
                        if (!own)
                            running.programs_bare.insert(f);
                    }
            }
    std::vector<ui::PinRow> want;
    int                     at = 0;
    for (const auto& t : store::pins(store::BarPins, list_key(bar.screen)))
    {
        const int here = at++;
        // Its shortcut read now (identity_of; a remote one on a worker):
        // known by the time a click or a Win+digit asks what it runs as.
        if (!is_group_token(t))
            (void)identity_of(t);
        if (running.any && !is_group_token(t) && runs_in(running, t))
            continue;
        ui::PinRow r = row_of(t);
        r.at         = here;
        want.push_back(std::move(r));
    }
    if (want == bar.rows->rows())
        return;
    // Row by row, each pin by its token: a pin stepping aside for its running
    // app (or coming back) leaves the others' buttons as they are -- the
    // whole list was assigned, every pin made again at each launch and close.
    // A token twice in a list (two empty groups of one name) is
    // no identity: assigned then, as before.
    auto repeats = [](const std::vector<ui::PinRow>& rows) {
        std::unordered_set<std::string> seen;
        for (const auto& r : rows)
            if (!seen.insert(r.token).second)
                return true;
        return false;
    };
    if (repeats(want) || repeats(bar.rows->rows()))
        bar.rows->assign(std::move(want));
    else
        sync_rows(*bar.rows, want, [](const ui::PinRow& r) -> const std::string& { return r.token; });
}

void refresh_all()
{
    for (auto& [name, bar] : g_bars)
        refresh_bar(bar);
}

// A name as a group may carry: no marker characters, trimmed, at most 64
// bytes of UTF-8 -- cut before a character, not inside one: cut at byte 64
// alone, a long name in another script (Portuguese, CJK, an emoji) could end
// in half a character, shown as a replacement mark.
std::string clean_name(std::string s)
{
    s.erase(std::remove_if(s.begin(), s.end(),
                           [](char c) { return c == kSep || c == kCover || c == kOpts || c == '\r' || c == '\n'; }),
            s.end());
    auto trim = [](std::string& t) {
        const size_t a = t.find_first_not_of(" \t");
        const size_t b = t.find_last_not_of(" \t");
        t = a == std::string::npos ? std::string() : t.substr(a, b - a + 1);
    };
    trim(s);
    if (s.size() > 64)
    {
        size_t n = 64;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)   // s[n] a continuation byte: inside a character
            --n;
        s.resize(n);
        trim(s);   // the cut may leave a space at the end
    }
    return s;
}

// The dialogs' asks (api_pins.dil): each has a ticket of its own, and an
// answer is taken only with the ticket of the ask open now.
int g_tickets = 0;
int next_ticket() { return ++g_tickets; }

// What the name window was opened for.
struct NameAsk
{
    enum Kind { None, NewGroup, RenameGroup } kind = None;
    std::string screen;
    int         index = -1;   // the group, for RenameGroup
    std::string token;        // ...and what it was then: found again by it, as the list may change meanwhile
    int         ticket = 0;
};
NameAsk g_ask;

// A pinned app's options (its Options window: "Name", "Open in", "Window")
// are kept by the pin's path, and stayed when the pin went: an app pinned
// again months later came back under the name, in the folder and with the
// layout its old pin had, with nothing to say why. Dropped here, after a
// list was written, for every path pinned nowhere any more -- on no bar's
// list (the shared one, each monitor's), in no group, and not in an apps
// menu's pins (which show the same name). Nothing is dropped when a list
// could not be read: an empty answer then is not "pinned nowhere".
void drop_orphan_options()
{
    const auto open_in = store::pin_open_ins();
    const auto place   = store::pin_places();
    const auto name    = store::pin_names();
    if (open_in.empty() && place.empty() && name.empty())
        return;
    const unsigned                  failures = store::read_failures();
    std::unordered_set<std::string> pinned;
    for (const store::PinList which : { store::BarPins, store::MenuPins })
    {
        std::vector<std::string> monitors = store::pin_monitors(which);
        monitors.push_back("");   // the shared list (pin_monitors leaves it out)
        for (const auto& m : monitors)
            for (const auto& t : store::pins(which, m))
            {
                if (!is_group_token(t))
                {
                    pinned.insert(t);
                    continue;
                }
                for (const auto& child : parse_group(t).children)
                    pinned.insert(child);
            }
    }
    if (store::read_failures() != failures)
        return;
    int dropped = 0;
    for (const auto& [path, v] : open_in)
        if (!pinned.count(path))
            store::set_pin_open_in(path, {}), ++dropped;
    for (const auto& [path, v] : place)
        if (!pinned.count(path))
            store::set_pin_place(path, {}), ++dropped;
    for (const auto& [path, v] : name)
        if (!pinned.count(path))
            store::set_pin_name(path, {}), ++dropped;
    if (dropped)
        dil::log_info("winzee", "pins: %d option(s) of apps no longer pinned dropped", dropped);
}

void write(const std::string& screen, const std::vector<std::string>& list)
{
    store::set_pins(store::BarPins, list_key(screen), list);
    drop_orphan_options();
    // Bars sharing the list (all of them, without per-monitor pins) follow.
    refresh_all();
}

} // namespace

namespace {
void sweep_pinned_shortcuts();   // below, with the relaunch shortcuts
} // namespace

void start()
{
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "pinnedAppsPerMonitor" || key == "pinnedAppsAsButtonsWhenOpen" ||
            key == "showCurrentMonitorAppsOnly" || key == "taskbarMonitorMode")
            refresh_all();
    });
    // winzee.db is open by now (app.cpp opens it before the modules start).
    sweep_pinned_shortcuts();
}

dil::Model<ui::PinRow>* rows_for(const std::string& screen)
{
    auto it = g_bars.find(screen);
    if (it == g_bars.end())
    {
        Bar bar;
        bar.screen = screen;
        bar.rows   = std::make_unique<dil::VecModel<ui::PinRow>>();
        it         = g_bars.emplace(screen, std::move(bar)).first;
        refresh_bar(it->second);
    }
    return it->second.rows.get();
}

void names_changed() { refresh_all(); }

void displays_changed()
{
    // monitor_id's answers were forgotten by the tracker first, so each
    // bar's list_key is the monitor on its output now.
    refresh_all();
}

namespace {
// A folder opened Windows' own way, off the frame thread: when there is no
// winzee.dll to ask (link::open_folder says so at once), or when it was asked
// and the record did not reach it (said later, on the frame thread).
void open_folder_ourselves(const std::wstring& folder, HMONITOR on, int ticket)
{
    work::run("pins: launch a folder", [folder, on, ticket] {
        if (!shell_execute(folder, on))
            dil::post([ticket] { launch_failed(ticket); });
    });
}
} // namespace

void launch_pin(const std::string& path, const std::string& screen)
{
    launch(path, screen, store::pin_open_in(path), store::pin_place(path));
}

void launch(const std::string& path, const std::string& screen, const std::string& open_in_utf8,
            const std::string& place_name)
{
    std::wstring file = store::widen(path);
    if (file.empty())
        return;
    const std::wstring open_in = store::widen(open_in_utf8);
    const Place        place   = parse_place(place_name);
    const int          show    = place == Place::Max ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
    // Whatever shows the window may take the foreground: the shell had the
    // click, but the window may come from another process -- an app already
    // running that opens a window of its own (Filo), or Explorer's folder
    // windows (opened inside Explorer, below) -- which Windows keeps behind
    // the window in front unless the one with the input lets it.
    ::AllowSetForegroundWindow(ASFW_ANY);
    // The bar's monitor, handed to the launch's site (ILaunchTargetMonitor,
    // which packaged apps follow) and to the move once the window shows --
    // not as STARTUPINFO's monitor (shell_execute says why).
    HMONITOR on = nullptr;
    if (!screen.empty() && ui::Cfg::openAppsOnSameMonitor())
        on = bar_monitor(screen);
    // The window it brings watched for: moved to the bar's monitor (with
    // `on`), and put in front either way. A shell name ("ms-settings:"):
    // maybe a single-instance app whose window is already open. Explorer
    // opens a new window each time.
    // Only a window of what it starts (launch_owner): a folder's is Explorer's.
    const std::wstring folder = folder_to_open(file);
    {
        // A file on a drive or a share; anything else (a shell name) may be a
        // single-instance app bringing back a window it has. A program on a
        // share counted as a shell name, and any packaged app's frame that
        // came forward meanwhile could be taken for its window.
        const bool  on_disk = drive_or_unc(file);
        LaunchOwner owner   = launch_owner(path);
        if (!folder.empty())
            owner = LaunchOwner{ explorer_program(), {} };
        start_placing(moving_off() ? nullptr : on, !on_disk, owner, place, path);
    }
    const int ticket = g_placing.ticket;
    // Explorer or a folder: opened by winzee.dll inside the shell's Explorer
    // -- no explorer.exe started, which would hand the window over and quit --
    // and made by it on the bar's monitor (the record says which; the move
    // after the launch then finds it in place).
    if (!folder.empty() &&
        link::open_folder(folder, on, [folder, on, ticket] { open_folder_ourselves(folder, on, ticket); }))
    {
        store::note_launch(path);
        return;
    }
    // ShellExecuteEx can wait on a cold shell for a long while: not on the
    // frame thread. Explorer started the shell, so what it starts runs at
    // the user's own level (winzoo's de-elevation is not needed here).
    // A folder on a share or a removable drive is told apart there too
    // (folder_to_open does not ask such a disk on the frame thread): opened
    // by winzee.dll as a local one is.
    const bool ask_folder = drive_or_unc(file) && !IsQuickLocalPath(file);
    // The launch counted (the apps menu's most used) only once it started:
    // a failed one counted too. On the frame thread, as winzee.db is used.
    auto started = [path] { dil::post([path] { store::note_launch(path); }); };
    work::run("pins: launch", [file, on, ask_folder, started, open_in, show, ticket] {
        if (ask_folder && is_folder(file))
        {
            dil::post([file, on, started, ticket] {
                // Known for a folder only now: Explorer's window is awaited,
                // not the next one of any program.
                if (g_placing.hook && g_placing.ticket == ticket)
                    g_placing.owner = LaunchOwner{ explorer_program(), {} };
                // (Asked and not delivered: opened here after all -- its
                // launch is counted already.)
                if (link::open_folder(file, on, [file, on, ticket] { open_folder_ourselves(file, on, ticket); }))
                    started();
                else
                    work::run("pins: launch a folder", [file, on, started, ticket] {
                        if (shell_execute(file, on))
                            started();
                        else
                            dil::post([ticket] { launch_failed(ticket); });
                    });
            });
            return;
        }
        Started proc;
        if (shell_execute(file, on, open_in, show, &proc))
        {
            started();
            if (proc.pid)
                dil::post([ticket, proc] { launch_started(ticket, proc.pid, proc.created); });
        }
        else
            dil::post([ticket] { launch_failed(ticket); });
    });
}

void launch_folder(const std::string& path, const std::string& screen)
{
    const std::wstring folder = store::widen(path);
    if (folder.empty())
        return;
    ::AllowSetForegroundWindow(ASFW_ANY);
    HMONITOR on = nullptr;
    if (!screen.empty() && ui::Cfg::openAppsOnSameMonitor())
        on = bar_monitor(screen);
    // As a pinned folder opens (launch): a new window of the shell's
    // Explorer, on the bar's monitor, put in front as it comes.
    start_placing(moving_off() ? nullptr : on, false, LaunchOwner{ explorer_program(), {} });
    const int ticket = g_placing.ticket;
    if (link::open_folder(folder, on, [folder, on, ticket] { open_folder_ourselves(folder, on, ticket); }))
        return;
    // No winzee.dll to ask: Windows' own way, off the frame thread.
    open_folder_ourselves(folder, on, ticket);
}

// ---- Files dropped on a pinned app: opened with it (Windows' taskbar's way)

namespace {

std::vector<std::wstring> split_lines(const std::string& s)
{
    std::vector<std::wstring> out;
    size_t                    at = 0;
    while (at < s.size())
    {
        size_t end = s.find('\n', at);
        if (end == std::string::npos)
            end = s.size();
        std::string line = s.substr(at, end - at);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty())
            out.push_back(store::widen(line));
        at = end + 1;
    }
    return out;
}

// One argument as CommandLineToArgvW reads it back: in quotes, a quote
// escaped, the backslashes before a quote (or the closing one) doubled --
// "C:\" would otherwise end in \", an escaped quote.
std::wstring quote_arg(const std::wstring& a)
{
    std::wstring out = L"\"";
    size_t       backslashes = 0;
    for (wchar_t c : a)
    {
        if (c == L'\\')
        {
            ++backslashes;
            continue;
        }
        if (c == L'"')
        {
            out.append(backslashes * 2 + 1, L'\\');
            out += L'"';
        }
        else
        {
            out.append(backslashes, L'\\');
            out += c;
        }
        backslashes = 0;
    }
    out.append(backslashes * 2, L'\\');
    out += L'"';
    return out;
}

// What a pin starts, read for an open-with: a program (or a script) with its
// own arguments, folder and verb; or a packaged app's AppUserModelID.
struct OpenWith
{
    std::wstring program;
    std::wstring args;     // a shortcut's own, before the files
    std::wstring dir;
    std::wstring aumid;    // a packaged app (no program)
    bool         runas = false;   // a shortcut's "Run as administrator"
    int          show  = SW_SHOWNORMAL;
};

// COM up (a worker). False when the pin starts nothing a file can be handed
// to: a folder, a shell place.
bool read_open_with(const std::wstring& pin, OpenWith& o)
{
    static const std::wstring kApps = L"shell:appsfolder\\";
    if (pin.size() > kApps.size() && _wcsnicmp(pin.c_str(), kApps.c_str(), kApps.size()) == 0)
    {
        o.aumid = pin.substr(kApps.size());
        return true;
    }
    if (ends_with_lnk(pin))
    {
        IShellLinkW* link = nullptr;
        if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link)
            return false;
        bool          ok = false;
        IPersistFile* pf = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&pf))) && pf)
        {
            if (SUCCEEDED(pf->Load(pin.c_str(), STGM_READ)))
            {
                // The whole buffer offered for each: a path or folder past
                // MAX_PATH (a long-path program) was cut there.
                wchar_t buf[INFOTIPSIZE] = {};
                if (SUCCEEDED(link->GetPath(buf, INFOTIPSIZE, nullptr, SLGP_RAWPATH)) && buf[0])
                    o.program = expand(buf);
                buf[0] = 0;
                if (SUCCEEDED(link->GetArguments(buf, INFOTIPSIZE)))
                    o.args = buf;
                buf[0] = 0;
                if (SUCCEEDED(link->GetWorkingDirectory(buf, INFOTIPSIZE)) && buf[0])
                    o.dir = expand(buf);
                // Only what a shortcut may say (normal, maximized, minimized),
                // as jump_list.cpp reads it: 0 -- a link written without one
                // -- is SW_HIDE, and the app opened the files in a window it
                // never showed.
                int show = 0;
                if (SUCCEEDED(link->GetShowCmd(&show)) &&
                    (show == SW_SHOWNORMAL || show == SW_SHOWMAXIMIZED || show == SW_SHOWMINNOACTIVE))
                    o.show = show;
                IShellLinkDataList* data = nullptr;
                DWORD               flags = 0;
                if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&data))) && data)
                {
                    if (SUCCEEDED(data->GetFlags(&flags)))
                        o.runas = (flags & SLDF_RUNAS_USER) != 0;
                    data->Release();
                }
                // An MSI-advertised shortcut: its GetPath is its icon's file
                // under C:\Windows\Installer, which the dropped files were
                // handed to. Its real program, as the pin's identity reads it
                // (engine::shortcut_program); none found: it takes no files.
                if (flags & SLDF_HAS_DARWINID)
                    o.program = engine::shortcut_program(link, pin);
                // No file target: a packaged app's shortcut, by its ID.
                if (o.program.empty())
                {
                    IPropertyStore* props = nullptr;
                    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&props))) && props)
                    {
                        PROPVARIANT pv;
                        PropVariantInit(&pv);
                        if (SUCCEEDED(props->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
                            o.aumid = pv.pwszVal;
                        PropVariantClear(&pv);
                        props->Release();
                    }
                }
                ok = (!o.program.empty() && !is_folder(o.program)) || !o.aumid.empty();
            }
            pf->Release();
        }
        link->Release();
        return ok;
    }
    if (!drive_or_unc(pin) || is_folder(pin))
        return false;
    o.program = pin;
    // Either separator (folder_of): a "C:/..." pin had no folder here, and
    // the files opened in the shell's own.
    o.dir = folder_of(pin);
    return true;
}

// A packaged app activated for the files, as Explorer's "Open with" does.
bool activate_for_files(const std::wstring& aumid, const std::vector<std::wstring>& files)
{
    std::vector<PIDLIST_ABSOLUTE> ids;
    for (const auto& f : files)
    {
        PIDLIST_ABSOLUTE id = nullptr;
        if (SUCCEEDED(::SHParseDisplayName(f.c_str(), nullptr, &id, 0, nullptr)) && id)
            ids.push_back(id);
    }
    bool             ok  = false;
    IShellItemArray* arr = nullptr;
    if (!ids.empty() &&
        SUCCEEDED(::SHCreateShellItemArrayFromIDLists((UINT)ids.size(), (PCIDLIST_ABSOLUTE_ARRAY)ids.data(), &arr)) &&
        arr)
    {
        IApplicationActivationManager* aam = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER,
                                         IID_PPV_ARGS(&aam))) &&
            aam)
        {
            DWORD         pid = 0;
            const HRESULT hr  = aam->ActivateForFile(aumid.c_str(), arr, L"open", &pid);
            ok                = SUCCEEDED(hr);
            if (!ok)
                dil::log_warning("winzee", "pins: activating %s for the files failed (0x%08lx)",
                                 store::narrow(aumid).c_str(), (unsigned long)hr);
            aam->Release();
        }
        arr->Release();
    }
    for (auto id : ids)
        ::CoTaskMemFree(id);
    return ok;
}

} // namespace

bool open_with(const std::string& path, const std::string& files_utf8, const std::string& screen)
{
    std::vector<std::wstring> files = split_lines(files_utf8);
    if (path.empty() || is_group_token(path) || files.empty())
        return false;
    // Dropped on the Recycle Bin's pin: into the bin.
    if (is_bin(path))
    {
        recycle(std::move(files));
        return true;
    }
    const std::wstring pin = store::widen(path);
    // A program dropped onto its own pin is not handed to itself (it would
    // start a second copy with its own path as a file).
    const Identity& id = identity_of(path);
    if (!id.exe.empty())
        files.erase(std::remove_if(files.begin(), files.end(),
                                   [&](const std::wstring& f) { return _wcsicmp(f.c_str(), id.exe.c_str()) == 0; }),
                    files.end());
    if (files.empty())
        return true;   // taken: nothing left to open
    // Only what can start: a folder or a shell place takes no files -- the
    // bar pins them where they were let go instead (false).
    {
        const bool apps = _wcsnicmp(pin.c_str(), L"shell:AppsFolder\\", 17) == 0;
        if (!apps && !ends_with_lnk(pin) && (!drive_or_unc(pin) || (IsQuickLocalPath(pin) && is_folder(pin))))
            return false;
        // A shortcut to a folder (its target, read with the pin: identity_of)
        // takes none either. It was taken all the same, then turned down on
        // the worker: the files were neither opened nor pinned. A remote shortcut not
        // read yet is told apart there.
        if (ends_with_lnk(pin) && !id.exe.empty() && IsQuickLocalPath(id.exe) && is_folder(id.exe))
            return false;
    }
    ::AllowSetForegroundWindow(ASFW_ANY);
    HMONITOR on = nullptr;
    if (!screen.empty() && ui::Cfg::openAppsOnSameMonitor())
        on = bar_monitor(screen);
    const Place place = parse_place(store::pin_place(path));
    start_placing(moving_off() ? nullptr : on, true, launch_owner(path), place, path);
    const int          ticket  = g_placing.ticket;
    const std::wstring open_in = store::widen(store::pin_open_in(path));
    // Laid out maximized: asked to open so, as launch() does -- with the
    // shortcut's own show command, it showed at its size a moment before the
    // hold maximized it.
    const bool maximized = place == Place::Max;
    work::run("pins: open files with", [path, pin, files, on, open_in, maximized, ticket] {
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        OpenWith o;
        bool     ok = false;
        if (!read_open_with(pin, o))
            dil::log_warning("winzee", "pins: %s takes no files", store::narrow(pin).c_str());
        else if (o.program.empty())
            ok = activate_for_files(o.aumid, files);
        else
        {
            std::wstring params = o.args;
            for (const auto& f : files)
            {
                if (!params.empty())
                    params += L' ';
                params += quote_arg(f);
            }
            std::wstring dir = open_in.empty() ? o.dir : expand(open_in);
            if (!dir.empty() && !is_folder(dir))
                dir = o.dir;
            SHELLEXECUTEINFOW sei{ sizeof sei };
            LaunchSite*       site = on ? new LaunchSite(on) : nullptr;
            // The site only, no SEE_MASK_HMONITOR (as shell_execute: the
            // STARTUPINFO monitor would take every popup the app makes).
            sei.fMask        = SEE_MASK_NOASYNC | SEE_MASK_FLAG_LOG_USAGE | (on ? SEE_MASK_FLAG_HINST_IS_SITE : 0) |
                        SEE_MASK_NOCLOSEPROCESS;
            sei.hInstApp     = reinterpret_cast<HINSTANCE>(static_cast<IServiceProvider*>(site));
            sei.lpVerb       = o.runas ? L"runas" : nullptr;
            sei.lpFile       = o.program.c_str();
            sei.lpParameters = params.c_str();
            sei.lpDirectory  = dir.empty() ? nullptr : dir.c_str();
            sei.nShow        = maximized ? SW_SHOWMAXIMIZED : o.show;
            ok               = ::ShellExecuteExW(&sei) != FALSE;
            // The error read first: the message's own calls may set it again.
            if (!ok)
                if (const DWORD err = ::GetLastError(); err != ERROR_CANCELLED)
                    dil::log_warning("winzee", "pins: opening the files with %s failed (%lu)",
                                     store::narrow(o.program).c_str(), err);
            const Started proc = started_of(ok ? sei.hProcess : nullptr);
            if (proc.pid)
                dil::post([ticket, proc] { launch_started(ticket, proc.pid, proc.created); });
            if (site)
                site->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        dil::log_info("winzee", "pins: %zu file(s) dropped on %s: %s", files.size(), path.c_str(),
                      ok ? "opened" : "not opened");
        if (ok)
            dil::post([path] { store::note_launch(path); });
        else   // nothing started: its window is not waited for (launch_failed)
            dil::post([ticket] { launch_failed(ticket); });
    });
    return true;
}

bool runs_as(const std::string& path, HWND hwnd)
{
    const engine::TrackedWindow* w = engine::WindowTracker::instance().find(hwnd);
    if (!w || path.empty() || is_group_token(path))
        return false;
    const Identity& id = identity_of(path);
    if (!id.aumid.empty())
    {
        // Both have an AppUserModelID: it alone says (two Chrome or Edge
        // profiles share their exe, not their ID -- the "Work" pin stepped
        // aside for a "Personal" window, and Win+digit went to it). The exe
        // only when the window has none of its own: an app that sets its ID
        // for the process alone shows none on its windows.
        const std::string app = tasks::app_id(hwnd);
        if (app.size() > 6 && app.compare(0, 6, "aumid:") == 0)
            return ascii_lower(app.substr(6)) == id.aumid;
    }
    // Its program, or (a helper's window) the program of the app that
    // started it: a pinned steam.exe steps aside for Steam's window.
    return !id.exe.empty() && (_wcsicmp(id.exe.c_str(), w->exe.c_str()) == 0 ||
                               (!w->app_exe.empty() && _wcsicmp(id.exe.c_str(), w->app_exe.c_str()) == 0));
}

void windows_changed()
{
    // The running apps: each window's program and AppUserModelID -- and, with
    // per-monitor buttons, its monitor (a window moved to another monitor
    // moves which bar's pin steps aside).
    // Pins never step aside (pinnedAppsAsButtonsWhenOpen): nothing here moves
    // a row -- every window's line was made and sorted all the same, at each
    // change of any window. Forgotten, so the setting turned off compares
    // afresh (its change refreshes the bars itself).
    if (ui::Cfg::pinnedAppsAsButtonsWhenOpen())
    {
        g_running.clear();
        return;
    }
    const bool               mons = per_monitor_buttons();
    std::vector<std::string> now;
    for (const auto& w : engine::WindowTracker::instance().windows())
        now.push_back(store::narrow(w.exe) + "|" + store::narrow(w.app_exe) + "|" + tasks::app_id(w.hwnd) +
                      (mons ? "|" + store::narrow(engine::monitor_name(w.monitor)) : std::string()));
    std::sort(now.begin(), now.end());
    now.erase(std::unique(now.begin(), now.end()), now.end());
    if (now == g_running)
        return;
    g_running = std::move(now);
    refresh_all();
}

bool is_pinned(const std::string& screen, const std::string& task_key)
{
    const HWND hwnd = (HWND)(uintptr_t)strtoull(task_key.c_str(), nullptr, 10);
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
    {
        // An app in a pinned group is pinned too: "Pin to taskbar" pinned a
        // second copy of it.
        if (is_group_token(t))
        {
            for (const auto& c : parse_group(t).children)
                if (runs_as(c, hwnd))
                    return true;
        }
        else if (runs_as(t, hwnd))
            return true;
    }
    return false;
}

// ---- What pinning a window saves (the bar's "Pin to taskbar", the apps
// menu's "Pin to apps menu"; OpenTaskbar issue #128: Steam's window pinned
// steamwebhelper.exe, which does not start Steam).

namespace {

// The window's own say, as Windows' taskbar reads it (documented,
// propkey.h): PreventPinning, and the relaunch command an app sets for the
// taskbar to pin in place of its process (with the name and icon to show).
struct WindowPinProps
{
    bool         prevent = false;
    std::wstring aumid;
    std::wstring command;   // PKEY_AppUserModel_RelaunchCommand
    std::wstring name;      // ...RelaunchDisplayNameResource ("@dll,-id" or text)
    std::wstring icon;      // ...RelaunchIconResource ("file,index")
};

WindowPinProps window_pin_props(HWND hwnd)
{
    WindowPinProps  p;
    IPropertyStore* ps = nullptr;
    if (FAILED(::SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&ps))) || !ps)
        return p;
    auto text = [&](const PROPERTYKEY& k) {
        std::wstring out;
        PROPVARIANT  pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(ps->GetValue(k, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
            out = pv.pwszVal;
        PropVariantClear(&pv);
        return out;
    };
    PROPVARIANT pv;
    PropVariantInit(&pv);
    if (SUCCEEDED(ps->GetValue(PKEY_AppUserModel_PreventPinning, &pv)) && pv.vt == VT_BOOL)
        p.prevent = pv.boolVal != VARIANT_FALSE;
    PropVariantClear(&pv);
    p.aumid   = text(PKEY_AppUserModel_ID);
    p.command = text(PKEY_AppUserModel_RelaunchCommand);
    p.name    = text(PKEY_AppUserModel_RelaunchDisplayNameResource);
    p.icon    = text(PKEY_AppUserModel_RelaunchIconResource);
    ps->Release();
    return p;
}

// A file name made from an app's name: no characters a file name may not
// hold, not empty, at most 80.
std::wstring file_name_of(std::wstring s)
{
    for (auto& c : s)
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c))
            c = L'_';
    // At most 80, not inside a surrogate pair: half of one narrowed to UTF-8
    // as U+FFFD, and the pin's saved path named no file on disk.
    if (s.size() > 80)
        s.resize(IS_HIGH_SURROGATE(s[79]) ? 79 : 80);
    // Trimmed after the cut too: Windows drops a name's trailing spaces and dots.
    while (!s.empty() && (s.back() == L' ' || s.back() == L'.'))
        s.pop_back();
    return s.empty() ? std::wstring(L"App") : s;
}

// Whether the shortcut at `lnk` starts `program` with `args`.
bool link_runs(const std::wstring& lnk, const std::wstring& program, const std::wstring& args)
{
    IShellLinkW* link = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link)
        return false;
    bool          same = false;
    IPersistFile* pf   = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&pf))) && pf)
    {
        wchar_t path[INFOTIPSIZE] = {}, have[INFOTIPSIZE] = {};
        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ)) && SUCCEEDED(link->GetPath(path, INFOTIPSIZE, nullptr, 0)) &&
            SUCCEEDED(link->GetArguments(have, INFOTIPSIZE)))
            same = _wcsicmp(path, program.c_str()) == 0 && args == have;
        pf->Release();
    }
    link->Release();
    return same;
}

// Where the relaunch shortcuts are kept: %LOCALAPPDATA%\winzee\Pinned, made
// when missing with `create`. "" when there is no such folder to be had.
std::wstring pinned_dir(bool create)
{
    wchar_t* local = nullptr;
    if (FAILED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, create ? KF_FLAG_CREATE : 0, nullptr, &local)) || !local)
        return {};
    std::wstring dir = std::wstring(local) + L"\\winzee";
    ::CoTaskMemFree(local);
    if (create)
        ::CreateDirectoryW(dir.c_str(), nullptr);
    dir += L"\\Pinned";
    if (create)
        ::CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

// The relaunch command's name, as the app set it: an indirect string
// ("@C:\app.dll,-101") read from its file. "" none, or not readable.
std::wstring relaunch_name(const WindowPinProps& p)
{
    std::wstring name = p.name;
    if (!name.empty() && name[0] == L'@')
    {
        wchar_t buf[512] = {};
        if (SUCCEEDED(::SHLoadIndirectString(name.c_str(), buf, 512, nullptr)) && buf[0])
            name = buf;
        else
            name.clear();
    }
    return name;
}

// The relaunch command as a shortcut of Winzee's own, as Windows' taskbar
// saves such a pin (a shortcut in its User Pinned folder): in
// %LOCALAPPDATA%\winzee\Pinned, named and drawn as the app says, carrying its
// AppUserModelID (so its windows are known as its). "" when it could not be
// made. A shell name ("shell:AppsFolder\...", "::{...}") is pinned as it is.
std::string relaunch_pin(const WindowPinProps& p)
{
    if (p.command.empty() || p.name.empty())
        return {};   // Windows uses the command only with a name to show
    if (_wcsnicmp(p.command.c_str(), L"shell:", 6) == 0 || p.command.compare(0, 2, L"::") == 0)
        return store::narrow(p.command);
    // The program, and what follows it (its arguments).
    std::wstring       program, args;
    const std::wstring& c = p.command;
    size_t             at = c.find_first_not_of(L' ');
    if (at == std::wstring::npos)
        return {};
    if (c[at] == L'"')
    {
        const size_t end = c.find(L'"', at + 1);
        program          = c.substr(at + 1, end == std::wstring::npos ? std::wstring::npos : end - at - 1);
        at               = end == std::wstring::npos ? c.size() : end + 1;
    }
    else
    {
        // Not quoted: up to the first space -- or, for a program in a folder
        // with spaces ("C:\Program Files\App\app.exe --x"), the first space
        // that ends the name of a file that is there, as CreateProcess reads
        // such a command. Cut at the first space, the pin started "C:\Program".
        const size_t from = at;
        size_t       end  = c.find(L' ', from);
        for (size_t to = end;; to = c.find(L' ', to + 1))
        {
            const std::wstring file = expand(c.substr(from, to == std::wstring::npos ? to : to - from));
            const DWORD        a    = IsQuickLocalPath(file) ? ::GetFileAttributesW(file.c_str()) : INVALID_FILE_ATTRIBUTES;
            if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY))
            {
                end = to;
                break;
            }
            if (to == std::wstring::npos)
                break;   // none is: the first space, as before
        }
        program = c.substr(from, end == std::wstring::npos ? end : end - from);
        at      = end == std::wstring::npos ? c.size() : end;
    }
    const size_t a = c.find_first_not_of(L' ', at);
    args           = a == std::wstring::npos ? std::wstring() : c.substr(a);
    program        = expand(program);
    if (program.empty())
        return {};
    const std::wstring name = relaunch_name(p);
    if (name.empty())
        return {};
    const std::wstring dir = pinned_dir(true);
    if (dir.empty())
        return {};
    // Named after the app; a name another app's shortcut has already
    // ("Name (2)" then): two apps that call themselves the same shared one
    // file, and pinning the second repointed the first's pin. The same
    // command's own shortcut is made again in place.
    const std::wstring base = dir + L"\\" + file_name_of(name);
    std::wstring       lnk;
    for (int n = 1; n <= 20 && lnk.empty(); ++n)
    {
        const std::wstring named = n == 1 ? base + L".lnk" : base + L" (" + std::to_wstring(n) + L").lnk";
        if (::GetFileAttributesW(named.c_str()) == INVALID_FILE_ATTRIBUTES || link_runs(named, program, args))
            lnk = named;
    }
    if (lnk.empty())
    {
        dil::log_warning("winzee", "pins: no free name for the relaunch shortcut %s", store::narrow(base).c_str());
        return {};
    }

    IShellLinkW* link = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link)
        return {};
    bool ok = SUCCEEDED(link->SetPath(program.c_str())) && SUCCEEDED(link->SetArguments(args.c_str()));
    // Its program's folder, either separator (a drive's root as "C:\").
    if (const std::wstring dir = folder_of(program); !dir.empty())
        link->SetWorkingDirectory(dir.c_str());
    if (!p.icon.empty())
    {
        // "file,index" (the index may be negative: a resource id; none: 0, and
        // no comma in a name taken for one).
        std::wstring file  = p.icon;
        int          index = 0;
        const size_t comma = file.rfind(L',');
        if (comma != std::wstring::npos && file.find_first_not_of(L" -0123456789", comma + 1) == std::wstring::npos)
        {
            index = _wtoi(file.c_str() + comma + 1);
            file.resize(comma);
        }
        // The file in quotes, as some apps write one with spaces: kept, they
        // were looked for as part of its name, and the pin had no icon (h).
        file.erase(std::remove(file.begin(), file.end(), L'"'), file.end());
        link->SetIconLocation(expand(file).c_str(), index);
    }
    if (!p.aumid.empty())
    {
        IPropertyStore* ps = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&ps))) && ps)
        {
            PROPVARIANT pv;
            if (SUCCEEDED(::InitPropVariantFromString(p.aumid.c_str(), &pv)))
            {
                ps->SetValue(PKEY_AppUserModel_ID, pv);
                ps->Commit();
                PropVariantClear(&pv);
            }
            ps->Release();
        }
    }
    IPersistFile* pf = nullptr;
    ok = ok && SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&pf))) && pf && SUCCEEDED(pf->Save(lnk.c_str(), TRUE));
    if (pf)
        pf->Release();
    link->Release();
    if (!ok)
    {
        dil::log_warning("winzee", "pins: the relaunch shortcut %s could not be saved", store::narrow(lnk).c_str());
        return {};
    }
    g_identities.erase(store::narrow(lnk));   // a shortcut made again: read anew
    return store::narrow(lnk);
}

// The relaunch shortcuts no pin refers to any more, deleted. A window's
// "New window" and Shift+click make one each time (launch_target), and an
// unpin left its own: nothing ever took them away. As
// the shell starts: the lists are read here, on the frame thread (winzee.db
// is its), and the folder is gone through on a thread of its own.
void sweep_pinned_shortcuts()
{
    // Without winzee.db no list says what is pinned: none is known unused.
    if (!store::is_open())
        return;
    const std::wstring dir = pinned_dir(false);
    if (dir.empty() || !is_folder(dir))
        return;
    // When the lists were read: a shortcut written after it (a pin made, or
    // an unused one reused by relaunch_pin, while the thread runs) is not in
    // them, yet may be pinned now -- left alone.
    FILETIME read_at{};
    ::GetSystemTimeAsFileTime(&read_at);
    // Every path a list names, upper-cased (as the file system compares):
    // the bar's and the apps menu's lists, each monitor's and the shared
    // one, a group's apps and its cover too.
    std::unordered_set<std::wstring> used;
    auto keep = [&used](const std::string& path) {
        std::wstring w = store::widen(path);
        if (w.empty())
            return;
        ::CharUpperBuffW(w.data(), (DWORD)w.size());
        used.insert(std::move(w));
    };
    const unsigned failures = store::read_failures();
    for (const store::PinList list : { store::BarPins, store::MenuPins })
    {
        std::vector<std::string> monitors = store::pin_monitors(list);
        monitors.push_back("");   // the shared list (pin_monitors leaves it out)
        for (const auto& m : monitors)
            for (const auto& t : store::pins(list, m))
            {
                if (!is_group_token(t))
                {
                    keep(t);
                    continue;
                }
                const GroupToken g = parse_group(t);
                keep(g.cover);
                for (const auto& c : g.children)
                    keep(c);
            }
    }
    // A list that could not be read names nothing: its pins' shortcuts would
    // be taken for unused and deleted, the pins left starting nothing. Swept
    // at a later start.
    if (store::read_failures() != failures)
    {
        dil::log_warning("winzee", "pins: a pin list could not be read: no relaunch shortcut is deleted this time");
        return;
    }
    work::run("pins: sweep shortcuts", [dir, read_at, used = std::move(used)] {
        WIN32_FIND_DATAW fd{};
        HANDLE           find = ::FindFirstFileW((dir + L"\\*.lnk").c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE)
            return;
        int removed = 0, failed = 0;
        do
        {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                continue;
            const std::wstring path = dir + L"\\" + fd.cFileName;
            std::wstring       key  = path;
            ::CharUpperBuffW(key.data(), (DWORD)key.size());
            if (used.count(key))
                continue;
            // Its write time as it is now, not as the search found it.
            WIN32_FILE_ATTRIBUTE_DATA now{};
            if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &now) ||
                ::CompareFileTime(&now.ftLastWriteTime, &read_at) >= 0)
                continue;
            if (::DeleteFileW(path.c_str()))
                ++removed;
            else
                ++failed;
        } while (::FindNextFileW(find, &fd));
        ::FindClose(find);
        if (removed || failed)
            dil::log_info("winzee", "pins: %d relaunch shortcut(s) no pin refers to deleted%s", removed,
                          failed ? " (some could not be)" : "");
    });
}

} // namespace

bool can_pin_window(const std::string& task_key)
{
    const HWND hwnd = (HWND)(uintptr_t)strtoull(task_key.c_str(), nullptr, 10);
    const engine::TrackedWindow* w = engine::WindowTracker::instance().find(hwnd);
    return w && !window_pin_props(hwnd).prevent;
}

namespace {

// pin_target's steps 3 to 5, for a window whose relaunch command did not
// answer: its Start Menu shortcut, shell:AppsFolder\<aumid>, its program.
std::string app_target(HWND hwnd, const engine::TrackedWindow& w)
{
    // 3. Its app's Start Menu shortcut: by its AppUserModelID, then by its
    // program -- a helper's window by the program of the app that started it.
    const std::string  app     = tasks::app_id(hwnd);
    const std::string  aumid   = app.compare(0, 6, "aumid:") == 0 ? app.substr(6) : std::string();
    const std::wstring program = w.app_exe.empty() ? w.exe : w.app_exe;
    if (std::string entry = apps::start_menu_entry(aumid, program); !entry.empty())
        return entry;
    // 4. A packaged app (its window ApplicationFrameHost's, or its exe under
    // WindowsApps) by its AppUserModelID: its exe alone does not start it.
    std::string       exe = store::narrow(program);
    const std::string low = ascii_lower(exe);
    const bool        packaged = low.find("\\windowsapps\\") != std::string::npos ||
                          (low.size() >= 24 && low.compare(low.size() - 24, 24, "applicationframehost.exe") == 0);
    if (packaged && !aumid.empty())
        return "shell:AppsFolder\\" + aumid;
    // 5. Its program.
    return exe;
}

const engine::TrackedWindow* tracked(const std::string& task_key, HWND& hwnd)
{
    hwnd                          = (HWND)(uintptr_t)strtoull(task_key.c_str(), nullptr, 10);
    const engine::TrackedWindow* w = engine::WindowTracker::instance().find(hwnd);
    return w && !w->exe.empty() ? w : nullptr;
}

} // namespace

std::string pin_target(const std::string& task_key)
{
    HWND                         hwnd = nullptr;
    const engine::TrackedWindow* w    = tracked(task_key, hwnd);
    if (!w)
        return {};
    // 1. The window asked not to be pinned.
    const WindowPinProps props = window_pin_props(hwnd);
    if (props.prevent)
        return {};
    // 2. The command the app gave the taskbar to pin for this window.
    if (std::string r = relaunch_pin(props); !r.empty())
        return r;
    return app_target(hwnd, *w);
}

std::string launch_target(const std::string& task_key)
{
    HWND                         hwnd = nullptr;
    const engine::TrackedWindow* w    = tracked(task_key, hwnd);
    if (!w)
        return {};
    // As pin_target, but a window that may not be pinned still starts its
    // app: Windows' own menu offers the app's name for it too.
    if (std::string r = relaunch_pin(window_pin_props(hwnd)); !r.empty())
        return r;
    return app_target(hwnd, *w);
}

void pin_window(const std::string& screen, const std::string& task_key)
{
    if (is_pinned(screen, task_key))
        return;
    const std::string path = pin_target(task_key);
    if (path.empty())
        return;
    auto list = store::pins(store::BarPins, list_key(screen));
    list.push_back(path);
    write(screen, list);
}

namespace {

// Whether two pinned paths start the same app: the same path, or the same
// AppUserModelID or program (a shortcut and its exe, a packaged app's
// shortcut and its shell:AppsFolder pin).
bool same_app(const std::string& a, const std::string& b)
{
    if (_stricmp(a.c_str(), b.c_str()) == 0)
        return true;
    if (is_group_token(a) || is_group_token(b))
        return false;
    const Identity& x = identity_of(a);
    const Identity& y = identity_of(b);
    if (!x.aumid.empty() && !y.aumid.empty())
        return x.aumid == y.aumid;   // two profiles' shortcuts: one exe, two apps (runs_as)
    return !x.exe.empty() && _wcsicmp(x.exe.c_str(), y.exe.c_str()) == 0;
}

} // namespace

bool path_pinned(const std::string& screen, const std::string& path)
{
    if (path.empty())
        return false;
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
    {
        if (is_group_token(t))   // an app in a group is pinned too (is_pinned)
        {
            for (const auto& c : parse_group(t).children)
                if (same_app(c, path))
                    return true;
        }
        else if (same_app(t, path))
            return true;
    }
    return false;
}

void pin_path(const std::string& screen, const std::string& path) { pin_path_at(screen, path, -1); }

// ---- The Recycle Bin's pin (its own part is above, with the pins' rows)

bool is_recycle_bin(const std::string& path) { return is_bin(path); }

// On the bar or in one of its groups, under any of its names (is_bin).
bool recycle_bin_pinned(const std::string& screen)
{
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
    {
        if (!is_group_token(t))
        {
            if (is_bin(t))
                return true;
            continue;
        }
        for (const auto& c : parse_group(t).children)
            if (is_bin(c))
                return true;
    }
    return false;
}

void pin_recycle_bin(const std::string& screen) { pin_path(screen, kBinPath); }

bool recycle_bin_full() { return g_bin_full; }

void empty_recycle_bin()
{
    // Windows' own question, progress and sound; on a thread of its own, as
    // the pickers (its dialog has no owner: the bar keeps taking clicks).
    ::AllowSetForegroundWindow(ASFW_ANY);
    work::run("pins: empty the Recycle Bin", [] {
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const HRESULT hr = ::SHEmptyRecycleBinW(nullptr, nullptr, 0);
        if (SUCCEEDED(co))
            ::CoUninitialize();
        dil::post([hr] {
            dil::log_info("winzee", "pins: Empty Recycle Bin (0x%08lX)", (unsigned long)hr);
            ask_bin();
        });
    }, work::Lasting);
}

bool pin_path_at(const std::string& screen, const std::string& path, int at)
{
    if (path.empty() || path_pinned(screen, path))
        return false;
    auto list = store::pins(store::BarPins, list_key(screen));
    if (at < 0 || (size_t)at > list.size())
        list.push_back(path);
    else
        list.insert(list.begin() + at, path);
    write(screen, list);
    return true;
}

namespace {

// Windows' pickers the bar opens ("Pin a program...", a group's "Change
// icon..."), each on a thread of its own. Without an owner on purpose: a
// modal dialog disables its owner, and the bar would take no clicks while one
// is up. One of each at a time: asked again, the one open comes to the front
// -- a second copy opened before, and several could pile up. Frame thread asks; the
// picker's thread lets it go.
struct Picker
{
    std::atomic<bool>  busy{ false };
    std::atomic<DWORD> thread{ 0 };   // the picker's thread, once it runs
};
Picker g_pin_picker, g_icon_picker, g_folder_picker;

// True when `p` is up already (brought to the front: the shell has the
// click, so it may); else it is taken for the caller, who starts it.
bool picker_open(Picker& p)
{
    if (!p.busy.exchange(true))
        return false;
    if (const DWORD tid = p.thread.load())
        ::EnumThreadWindows(
            tid,
            [](HWND w, LPARAM) -> BOOL {
                if (!::IsWindowVisible(w) || ::GetWindow(w, GW_OWNER))
                    return TRUE;
                if (::IsIconic(w))
                    ::ShowWindow(w, SW_RESTORE);
                ::SetForegroundWindow(w);
                return FALSE;
            },
            0);
    return true;
}

// On the picker's thread, as it starts and as it ends.
void picker_running(Picker& p) { p.thread = ::GetCurrentThreadId(); }
void picker_done(Picker& p)
{
    p.thread = 0;
    p.busy   = false;
}

} // namespace

void ask_pin_program(const std::string& screen)
{
    // Windows' Open dialog on an STA thread of its own (its modal loop never
    // runs inside DIL's frame), as the Backup page's; the file chosen is
    // pinned from the frame thread. A shortcut is pinned as itself
    // (FOS_NODEREFERENCELINKS), so it keeps its name, icon and arguments.
    if (picker_open(g_pin_picker))
        return;
    // Translated here, on the frame thread, as the rest of the shell's text
    // (src/tr.h): read on the picker's thread before, which a catalog being
    // loaded need not allow.
    const std::wstring programs = store::widen(tr("Programs and shortcuts (*.exe; *.lnk; *.bat; *.cmd)"));
    const std::wstring every    = store::widen(tr("Every file"));
    const std::wstring title    = store::widen(tr("Pin to the taskbar"));
    const std::wstring ok       = store::widen(tr("Pin"));
    work::run("pins: program picker", [screen, programs, every, title, ok] {
        picker_running(g_pin_picker);
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::wstring     chosen;
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) && dlg)
        {
            // The texts (the thread's own copies) stay alive while the dialog is up.
            const COMDLG_FILTERSPEC types[] = { { programs.c_str(), L"*.exe;*.lnk;*.bat;*.cmd" },
                                                { every.c_str(), L"*.*" } };
            dlg->SetFileTypes(2, types);
            dlg->SetTitle(title.c_str());
            dlg->SetOkButtonLabel(ok.c_str());
            DWORD opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_NODEREFERENCELINKS);
            if (SUCCEEDED(dlg->Show(nullptr)))
            {
                IShellItem* item = nullptr;
                if (SUCCEEDED(dlg->GetResult(&item)) && item)
                {
                    PWSTR p = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p)
                    {
                        chosen = p;
                        ::CoTaskMemFree(p);
                    }
                    item->Release();
                }
            }
            dlg->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        picker_done(g_pin_picker);
        if (!chosen.empty())
            dil::post([screen, path = store::narrow(chosen)] {
                if (!pin_path_at(screen, path, -1))
                    dil::log_info("winzee", "pins: %s is pinned already", path.c_str());
            });
    }, work::Lasting);
}

namespace {

// Every pinned app of the bar on `screen` that `gone` says: off the bar, and
// out of its groups too (an app in a group counts as pinned: path_pinned,
// is_pinned) -- a group's cover with the app it was. One rule for unpin_path
// and unpin_window, which each wrote it out with their own test.
template <class Gone>
void unpin_where(const std::string& screen, Gone gone)
{
    auto list    = store::pins(store::BarPins, list_key(screen));
    bool changed = false;
    for (auto& t : list)
    {
        if (!is_group_token(t))
            continue;
        GroupToken g    = parse_group(t);
        const auto gend = std::remove_if(g.children.begin(), g.children.end(), gone);
        if (gend == g.children.end())
            continue;
        g.children.erase(gend, g.children.end());
        // (An icon of its own is no app's: own_icon_cover.)
        if (!g.cover.empty() && !own_icon_cover(g.cover) && gone(g.cover))
            g.cover.clear();   // its cover went with it
        t       = build_group(g);
        changed = true;
    }
    const auto end = std::remove_if(list.begin(), list.end(),
                                    [&](const std::string& t) { return !is_group_token(t) && gone(t); });
    if (end != list.end())
    {
        list.erase(end, list.end());
        changed = true;
    }
    if (changed)
        write(screen, list);
}

} // namespace

// The apps menu's "Unpin from taskbar": the pins that start the same app as
// `path` (path_pinned's rule).
void unpin_path(const std::string& screen, const std::string& path)
{
    unpin_where(screen, [&](const std::string& pin) { return same_app(pin, path); });
}

// A window's menu's "Unpin from taskbar": every pin it runs as (is_pinned's
// rule). The menu offered only "Pin", and nothing once pinned.
void unpin_window(const std::string& screen, const std::string& task_key)
{
    const HWND hwnd = (HWND)(uintptr_t)strtoull(task_key.c_str(), nullptr, 10);
    unpin_where(screen, [&](const std::string& pin) { return runs_as(pin, hwnd); });
}

void unpin(const std::string& screen, int index, const std::string& token)
{
    auto      list = store::pins(store::BarPins, list_key(screen));
    const int at   = locate(list, index, token);
    if (at < 0)
        return;   // gone or changed while the menu was up
    list.erase(list.begin() + at);
    write(screen, list);
}

void refresh_icons()
{
    reread_shortcuts();   // shortcuts read again too
    refresh_all();
}

namespace {

// A healed pin's options go with it: they are kept by the pin's path, and
// the renamed shortcut's had none -- its options were lost
// without a word. Not over options the new path has.
void carry_options(const std::string& was, const std::string& now)
{
    if (const std::string dir = store::pin_open_in(was); !dir.empty())
    {
        if (store::pin_open_in(now).empty())
            store::set_pin_open_in(now, dir);
        store::set_pin_open_in(was, {});
    }
    if (const std::string place = store::pin_place(was); !place.empty())
    {
        if (store::pin_place(now).empty())
            store::set_pin_place(now, place);
        store::set_pin_place(was, {});
    }
    if (const std::string name = store::pin_name(was); !name.empty())
    {
        if (store::pin_name(now).empty())
            store::set_pin_name(now, name);
        store::set_pin_name(was, {});
    }
}

} // namespace

void heal(std::string (*renamed)(const std::string&))
{
    std::vector<std::string> lists = store::pin_monitors(store::BarPins);
    lists.push_back("");
    bool any = false;
    for (const auto& list : lists)
    {
        auto pins    = store::pins(store::BarPins, list);
        bool changed = false;
        for (auto& t : pins)
        {
            if (is_group_token(t))
            {
                GroupToken g       = parse_group(t);
                bool       touched = false;
                for (auto& c : g.children)
                    if (std::string now = renamed(c); !now.empty())
                    {
                        dil::log_info("winzee", "pins: group app %s is gone: now %s", c.c_str(), now.c_str());
                        carry_options(c, now);
                        c       = now;
                        touched = true;
                    }
                // An icon of its own is no app's shortcut: nothing to heal.
                // Nor is no cover at all.
                if (std::string now = g.cover.empty() || own_icon_cover(g.cover) ? std::string() : renamed(g.cover);
                    !now.empty())
                {
                    g.cover = now;
                    touched = true;
                }
                if (touched)
                {
                    t       = build_group(g);
                    changed = true;
                }
            }
            else if (std::string now = renamed(t); !now.empty())
            {
                dil::log_info("winzee", "pins: bar pin %s is gone: now %s", t.c_str(), now.c_str());
                carry_options(t, now);
                t       = now;
                changed = true;
            }
        }
        if (changed)
        {
            store::set_pins(store::BarPins, list, pins);
            any = true;
        }
    }
    if (any)
    {
        reread_shortcuts();
        refresh_all();
    }
}

std::vector<ui::PinRow> numbered_rows(const std::string& screen)
{
    std::vector<ui::PinRow> out;
    int                     at = 0;
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
    {
        ui::PinRow r = row_of(t);
        r.at         = at++;
        out.push_back(std::move(r));
    }
    return out;
}

bool steps_aside_for(const std::string& screen, HWND hwnd)
{
    if (ui::Cfg::pinnedAppsAsButtonsWhenOpen())
        return false;
    const engine::TrackedWindow* w = engine::WindowTracker::instance().find(hwnd);
    if (!w || !bar_shows(screen, *w))
        return false;
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
        if (!is_group_token(t) && runs_as(t, hwnd))
            return true;
    return false;
}

void ask_new_group(const std::string& screen)
{
    g_ask = NameAsk{ NameAsk::NewGroup, screen, -1, {}, next_ticket() };
    ui::Pins::nameAsked(g_ask.ticket, tr("New pinned group"), tr("New group"));
}

void ask_rename_group(const std::string& screen, int index, const std::string& token)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    g_ask = NameAsk{ NameAsk::RenameGroup, screen, index, list[(size_t)index], next_ticket() };
    ui::Pins::nameAsked(g_ask.ticket, tr("Rename group"), parse_group(list[(size_t)index]).name);
}

void name_answered(int ticket, const std::string& text)
{
    if (ticket != g_ask.ticket)
        return;   // an ask no longer open
    const NameAsk ask = g_ask;
    g_ask             = NameAsk{};
    const std::string name = clean_name(text);
    if (ask.kind == NameAsk::None || name.empty())
        return;
    auto list = store::pins(store::BarPins, list_key(ask.screen));
    if (ask.kind == NameAsk::NewGroup)
        list.push_back(build_group(GroupToken{ name, {}, {} }));
    else
    {
        // The group asked about, wherever it is now: another bar's edit
        // (a shared list) or a drag meanwhile moved it, and the index alone
        // renamed whatever had come to that place. (locate_group: the one
        // rule the menus' picks go by; it was written out again here.)
        const int found = locate_group(list, ask.index, ask.token);
        if (found < 0)
            return;   // gone meanwhile
        const size_t at = (size_t)found;
        GroupToken   g  = parse_group(list[at]);
        g.name       = name;
        list[at]     = build_group(g);
    }
    write(ask.screen, list);
}

// ---- A pinned group's Options window (ui/groupoptions.dil)

namespace {

// The group the window is open for, found again by its token as the name
// window's (NameAsk): the list may change while it is up.
struct GroupOptionsAsk
{
    std::string screen;
    int         index = -1;
    std::string token;
    int         ticket = 0;
};
GroupOptionsAsk g_group_options;

} // namespace

void ask_group_options(const std::string& screen, int index, const std::string& token)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    const GroupToken g = parse_group(list[(size_t)index]);
    g_group_options    = GroupOptionsAsk{ screen, index, list[(size_t)index], next_ticket() };
    ui::Pins::groupOptionsAsked(g_group_options.ticket, tr_args("%1 - Options", { g.name }), g.icons_only, g.columns);
}

void group_options_answered(int ticket, bool ok, bool icons_only, int columns)
{
    if (ticket != g_group_options.ticket)
        return;   // an ask no longer open
    const GroupOptionsAsk ask = g_group_options;
    g_group_options           = GroupOptionsAsk{};
    if (!ok || ask.token.empty())
        return;
    auto      list  = store::pins(store::BarPins, list_key(ask.screen));
    const int found = locate_group(list, ask.index, ask.token);
    if (found < 0)
        return;   // gone meanwhile
    const size_t at = (size_t)found;
    GroupToken   g  = parse_group(list[at]);
    g.icons_only = icons_only;
    g.columns    = std::max(1, std::min(kMaxGroupColumns, columns));
    list[at]     = build_group(g);
    dil::log_info("winzee", "pins: group %s: %s, %d columns", g.name.c_str(), icons_only ? "icons only" : "names",
                  g.columns);
    write(ask.screen, list);
}

// ---- A pinned app's Options window (ui/pinoptions.dil)

namespace {

// The path the Options window is open for ("" none) and its ask's ticket,
// frame thread.
std::string g_options_path;
std::string g_options_default_name;   // the name it has without one of the user's, as the ask gave it
int         g_options_ticket = 0;

// (The same question as drive_or_unc, above: one rule for both.)
bool on_disk_path(const std::wstring& f) { return drive_or_unc(f); }

// Where a pin starts when no "Open in" is set, and whether one can be set:
// a program's or a document's folder; a shortcut's Start in, else its
// target's folder. Not for a folder, a packaged app or a shell name, which
// start in no folder of theirs. A worker with COM: it reads the disk.
struct OpenInFacts
{
    std::wstring dflt;
    bool         can = false;
};
OpenInFacts open_in_facts(const std::wstring& file)
{
    OpenInFacts f;
    if (!on_disk_path(file))
        return f;
    if (!ends_with_lnk(file))
    {
        if (!is_folder(file))
        {
            f.can  = true;
            f.dflt = folder_of(file);
        }
        return f;
    }
    IShellLinkW* link = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link)
        return f;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&pf))) && pf)
    {
        if (SUCCEEDED(pf->Load(file.c_str(), STGM_READ)))
        {
            wchar_t target[INFOTIPSIZE] = {};
            wchar_t work[INFOTIPSIZE]   = {};
            // A shortcut to a packaged app or a shell place has no file
            // target, and a folder's opens no program there.
            if (SUCCEEDED(link->GetPath(target, INFOTIPSIZE, nullptr, SLGP_RAWPATH)) && target[0])
            {
                // expand(): as written when the expanded text does not fit
                // (the call's result was taken for "done" whatever it said).
                const std::wstring t = expand(target);
                if (!is_folder(t))
                {
                    f.can = true;
                    if (SUCCEEDED(link->GetWorkingDirectory(work, INFOTIPSIZE)) && work[0])
                        f.dflt = expand(work);
                    else
                        f.dflt = folder_of(t);
                }
            }
        }
        pf->Release();
    }
    link->Release();
    return f;
}

// The Options window's "Window" choices, in its drop-down's order
// (ui/pinoptions.dil): "" first, as the app places it.
const char* const kPlaces[] = { "", "max", "left", "right", "top", "bottom", "snap-right", "snap-left" };

int place_index(const std::string& place)
{
    for (int i = 0; i < (int)std::size(kPlaces); ++i)
        if (place == kPlaces[i])
            return i;
    return 0;
}

} // namespace

void ask_options(const std::string& path)
{
    if (path.empty() || is_group_token(path))
        return;
    g_options_path         = path;
    g_options_default_name = default_name_of(path);
    g_options_ticket       = next_ticket();
    // The default folder is learned by the worker below; until then, a file's own folder.
    const std::wstring file = store::widen(path);
    ui::Pins::optionsAsked(g_options_ticket, tr_args("%1 - Options", { name_of(path) }), name_of(path),
                           g_options_default_name, store::pin_open_in(path), place_index(store::pin_place(path)),
                           ends_with_lnk(file) ? std::string() : store::narrow(folder_of(file)), on_disk_path(file));
    work::run("pins: shortcut folder read", [ticket = g_options_ticket, file] {
        const HRESULT     co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const OpenInFacts f  = open_in_facts(file);
        if (SUCCEEDED(co))
            ::CoUninitialize();
        dil::post([ticket, dflt = store::narrow(f.dflt), can = f.can] {
            if (g_options_ticket != ticket)
                return;   // the window was closed or opened for another pin meanwhile
            ui::Pins::optionsFolderLearned(ticket, dflt, can);
        });
    });
}

void options_answered(int ticket, bool ok, const std::string& name, const std::string& open_in, int place)
{
    if (ticket != g_options_ticket)
        return;   // an ask no longer open
    const std::string path = g_options_path;
    g_options_path.clear();
    g_options_ticket = 0;
    if (!ok || path.empty())
        return;
    // Left as the default (or emptied): saved as none, so the pin goes on
    // following the app's own name (a language change, a renamed shortcut).
    // Both cleaned: a default longer than a name may be is no change either.
    std::string own = clean_name(name);
    if (own == clean_name(g_options_default_name))
        own.clear();
    if (own != store::pin_name(path))
    {
        store::set_pin_name(path, own);
        dil::log_info("winzee", "pins: %s is named %s", path.c_str(), own.empty() ? "by default" : own.c_str());
        refresh_all();
        apps::refresh_icons();   // the apps menu's pin of it shows the same name
    }
    // Trimmed, without a trailing '\' (but "C:\" kept), quotes dropped (a
    // path pasted from "Copy as path").
    std::string dir = open_in;
    dir.erase(std::remove(dir.begin(), dir.end(), '"'), dir.end());
    const size_t a = dir.find_first_not_of(" \t");
    const size_t b = dir.find_last_not_of(" \t");
    dir = a == std::string::npos ? std::string() : dir.substr(a, b - a + 1);
    while (dir.size() > 3 && (dir.back() == '\\' || dir.back() == '/'))
        dir.pop_back();
    // A drive alone ("C:") is that drive's current folder, not its root.
    if (dir.size() == 2 && dir[1] == ':' && ((dir[0] >= 'A' && dir[0] <= 'Z') || (dir[0] >= 'a' && dir[0] <= 'z')))
        dir += '\\';
    store::set_pin_open_in(path, dir);
    dil::log_info("winzee", "pins: %s opens in %s", path.c_str(), dir.empty() ? "its own folder" : dir.c_str());
    const std::string where = place >= 0 && place < (int)std::size(kPlaces) ? kPlaces[place] : "";
    store::set_pin_place(path, where);
    dil::log_info("winzee", "pins: %s window layout: %s", path.c_str(), where.empty() ? "as it opens" : where.c_str());
}

void browse_open_in(int ticket, const std::string& start)
{
    if (ticket != g_options_ticket)
        return;
    // One at a time, as the other pickers: a double click on Browse... opened
    // two (the second click came before the first disabled the Options
    // window), and with no owner any number.
    if (picker_open(g_folder_picker))
        return;
    // Windows' folder picker, on an STA thread of its own (ask_pin_program),
    // owned by the Options window when it is in front.
    HWND  fg  = ::GetForegroundWindow();
    DWORD pid = 0;
    ::GetWindowThreadProcessId(fg, &pid);
    HWND parent = pid == ::GetCurrentProcessId() ? fg : nullptr;
    const std::wstring title = store::widen(tr("Open in"));   // on the frame thread (ask_pin_program)
    work::run("pins: folder picker", [start, parent, ticket, title] {
        picker_running(g_folder_picker);
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::wstring     chosen;
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) && dlg)
        {
            dlg->SetTitle(title.c_str());
            DWORD opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
            IShellItem* at = nullptr;
            if (!start.empty() &&
                SUCCEEDED(::SHCreateItemFromParsingName(store::widen(start).c_str(), nullptr, IID_PPV_ARGS(&at))) && at)
            {
                dlg->SetFolder(at);
                at->Release();
            }
            if (SUCCEEDED(dlg->Show(parent)))
            {
                IShellItem* item = nullptr;
                if (SUCCEEDED(dlg->GetResult(&item)) && item)
                {
                    PWSTR p = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p)
                    {
                        chosen = p;
                        ::CoTaskMemFree(p);
                    }
                    item->Release();
                }
            }
            dlg->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        picker_done(g_folder_picker);
        if (!chosen.empty())
            dil::post([ticket, dir = store::narrow(chosen)] {
                if (g_options_ticket != ticket)
                    return;   // closed meanwhile
                ui::Pins::openInBrowsed(ticket, dir);
            });
    }, work::Lasting);
}

void remove_from_group(const std::string& screen, int group_index, const std::string& group_token, int child,
                       const std::string& child_path)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    child        = locate_child(g, child, child_path);
    if (child < 0)
        return;
    if (g.cover == g.children[(size_t)child])
        g.cover.clear();
    g.children.erase(g.children.begin() + child);
    list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

std::vector<std::string> group_names(const std::string& screen)
{
    std::vector<std::string> out;
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
        if (is_group_token(t))
            out.push_back(parse_group(t).name);
    return out;
}

void move_into_group(const std::string& screen, int app_index, const std::string& app_token, int group_ordinal,
                     const std::string& group_name)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    app_index = locate(list, app_index, app_token);
    if (app_index < 0 || is_group_token(list[(size_t)app_index]))
        return;
    // The group the menu listed at `group_ordinal`, by its name: that place
    // while it still holds a group so named, else the first so named.
    std::vector<size_t> groups;
    for (size_t i = 0; i < list.size(); ++i)
        if (is_group_token(list[i]))
            groups.push_back(i);
    auto named = [&](size_t i) { return group_name.empty() || parse_group(list[i]).name == group_name; };
    size_t target = list.size();
    if (group_ordinal >= 0 && (size_t)group_ordinal < groups.size() && named(groups[(size_t)group_ordinal]))
        target = groups[(size_t)group_ordinal];
    else if (!group_name.empty())
        for (size_t i : groups)
            if (named(i))
            {
                target = i;
                break;
            }
    if (target >= list.size())
        return;   // no such group any more
    GroupToken g = parse_group(list[target]);
    g.children.push_back(list[(size_t)app_index]);
    list[target] = build_group(g);
    list.erase(list.begin() + app_index);
    write(screen, list);
}

void drop_into_group(const std::string& screen, int app_index, const std::string& app_token, int group_index,
                     const std::string& group_token)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    app_index   = locate(list, app_index, app_token);
    group_index = locate_group(list, group_index, group_token);
    if (app_index < 0 || group_index < 0 || app_index == group_index || is_group_token(list[(size_t)app_index]))
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    g.children.push_back(list[(size_t)app_index]);
    list[(size_t)group_index] = build_group(g);
    list.erase(list.begin() + app_index);
    write(screen, list);
}

void add_files_to_group(const std::string& screen, int group_index, const std::string& group_token,
                        const std::string& files)
{
    // The group by what it was where the files were let go, as the menus'
    // picks name theirs (locate): the place alone took whatever was there.
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g     = parse_group(list[(size_t)group_index]);
    bool       added = false;
    for (const auto& f : split_lines(files))
    {
        // As a drop between pins: an app pinned on this bar already (on the
        // bar or in a group) is not pinned twice.
        const std::string p = store::narrow(f);
        if (path_pinned(screen, p) ||
            std::any_of(g.children.begin(), g.children.end(), [&](const std::string& c) { return same_app(c, p); }))
            continue;
        g.children.push_back(p);
        added = true;
    }
    if (!added)
        return;
    list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

void move_in_group(const std::string& screen, int group_index, const std::string& group_token, int from,
                   const std::string& from_path, int to)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    from         = locate_child(g, from, from_path);   // the app dragged, wherever it is now
    if (from < 0 || to < 0 || from == to)
        return;
    to = std::min(to, (int)g.children.size() - 1);
    std::string c = g.children[(size_t)from];
    g.children.erase(g.children.begin() + from);
    g.children.insert(g.children.begin() + to, c);
    list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

void take_out_of_group(const std::string& screen, int group_index, const std::string& group_token, int child,
                       const std::string& child_path)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    child        = locate_child(g, child, child_path);
    if (child < 0)
        return;
    const std::string app = g.children[(size_t)child];
    g.children.erase(g.children.begin() + child);
    if (g.cover == app)
        g.cover.clear();   // its cover went with it
    list[(size_t)group_index] = build_group(g);
    list.insert(list.begin() + group_index + 1, app);   // right after the group
    write(screen, list);
}

void set_group_cover(const std::string& screen, int group_index, const std::string& group_token, int child,
                     const std::string& child_path)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    child        = locate_child(g, child, child_path);
    if (child < 0)
        return;
    g.cover = g.children[(size_t)child];
    list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

void ask_group_icon(const std::string& screen, int index, const std::string& asked)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, asked);
    if (index < 0)
        return;
    const std::string token = list[(size_t)index];
    const GroupToken  g     = parse_group(token);
    // Opened on the icon it has, else on Windows' own icon library.
    std::wstring file = L"%SystemRoot%\\System32\\imageres.dll";
    int          at   = 0;
    if (own_icon_cover(g.cover))
    {
        const size_t bar = g.cover.rfind(kIconAt);
        file             = store::widen(g.cover.substr(0, bar));
        at               = atoi(g.cover.c_str() + bar + 1);
    }
    // Windows' Change Icon dialog on a thread of its own (ask_pin_program):
    // its modal loop never runs inside DIL's frame. One at a time (Picker).
    if (picker_open(g_icon_picker))
        return;
    work::run("pins: icon picker", [screen, index, token, file, at] {
        picker_running(g_icon_picker);
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        wchar_t buf[MAX_PATH] = {};
        wcsncpy_s(buf, file.c_str(), _TRUNCATE);
        int        i  = at;
        const bool ok = ::PickIconDlg(nullptr, buf, MAX_PATH, &i) != 0 && buf[0];
        if (SUCCEEDED(co))
            ::CoUninitialize();
        picker_done(g_icon_picker);
        if (!ok)
            return;
        std::string cover = store::narrow(buf);
        cover += kIconAt;
        cover += std::to_string(i);
        dil::post([screen, index, token, cover] {
            // The group asked about, wherever it is now (name_answered).
            auto      list  = store::pins(store::BarPins, list_key(screen));
            const int found = locate_group(list, index, token);
            if (found < 0)
                return;   // gone or changed meanwhile
            const size_t pos = (size_t)found;
            GroupToken   g   = parse_group(list[pos]);
            g.cover      = cover;
            list[pos]    = build_group(g);
            dil::log_info("winzee", "pins: group %s has its own icon %s", g.name.c_str(), cover.c_str());
            write(screen, list);
        });
    }, work::Lasting);
}

void reset_group_icon(const std::string& screen, int index, const std::string& token)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)index]);
    if (g.cover.empty())
        return;
    g.cover.clear();
    list[(size_t)index] = build_group(g);
    write(screen, list);
}

void ungroup(const std::string& screen, int index, const std::string& token)
{
    dil::log_info("winzee", "pins: ungroup %d on %s", index, screen.c_str());
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    const GroupToken g = parse_group(list[(size_t)index]);
    list.erase(list.begin() + index);
    list.insert(list.begin() + index, g.children.begin(), g.children.end());   // its apps where it was
    write(screen, list);
}

void move(const std::string& screen, int from, const std::string& from_token, int to, const std::string& to_token)
{
    // Both by what they were as the drag ended (locate): the pin dragged, and
    // the one whose place it takes.
    auto list = store::pins(store::BarPins, list_key(screen));
    from      = locate(list, from, from_token);
    to        = locate(list, to, to_token);
    if (from < 0 || to < 0 || from == to)
        return;
    to = std::min(to, (int)list.size() - 1);
    std::string t = list[(size_t)from];
    list.erase(list.begin() + from);
    list.insert(list.begin() + to, t);
    write(screen, list);
}

} // namespace pins
} // namespace wz
