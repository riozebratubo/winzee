// Where a started app's window goes: onto the bar's monitor, and into its
// pin's layout.
//
// A part of src/pins.cpp, included there inside namespace wz::pins: not a
// translation unit of its own. It sees what the parts before it declare
// (src/pins.cpp lists them in order).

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
// Win+Left typed for the window (a real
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
// One restore only: a second one takes a window that came back maximized
// down to its normal size. The one asked again when the first was ignored
// says the state to come back to, so it changes nothing of a window that is
// back by the time it is read.
void bring_to_front(HWND hwnd)
{
    // A hung app's window: its ghost, which answers (WindowTracker::acting).
    hwnd = engine::WindowTracker::instance().acting(hwnd);
    if (!::IsWindow(hwnd))
        return;
    bool ignored = false;
    if (::IsIconic(hwnd))
    {
        DWORD_PTR r = 0;
        ::SetLastError(0);
        if (::SendMessageTimeoutW(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0, SMTO_ABORTIFHUNG, 200, &r))
            // Answered, and still down: Windows ignores the command while the
            // window's thread holds the mouse -- a drag out of another window
            // of the same app (Filo's). (Not answered in time, it may still
            // be on its way: not asked twice.)
            ignored = ::IsIconic(hwnd) != FALSE;
        else if (::GetLastError() == ERROR_ACCESS_DENIED)
        {
            // An elevated app's: only this reaches it.
            ::SwitchToThisWindow(hwnd, TRUE);
            return;
        }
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
    if (ignored)
    {
        // Maximized or at its own size, as it was before it went down -- not
        // SW_RESTORE: should the app have restored itself meanwhile (late,
        // after answering the command), that one took a maximized window
        // down to its normal size. Either of these leaves a window already
        // so as it is.
        WINDOWPLACEMENT wp{ sizeof wp };
        const bool      maximized = ::GetWindowPlacement(hwnd, &wp) && (wp.flags & WPF_RESTORETOMAXIMIZED);
        ::ShowWindowAsync(hwnd, maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
    }
}
