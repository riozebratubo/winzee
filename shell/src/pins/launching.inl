// A pin's snap layout, a launch watched until its window comes, and the
// shell's own ShellExecute.
//
// A part of src/pins.cpp, included there inside namespace wz::pins: not a
// translation unit of its own. It sees what the parts before it declare
// (src/pins.cpp lists them in order).

namespace {

// ---- A pin's snap layout: Windows' own snap, Win+Right or Win+Left typed for
// its window (win_keys). What it does, as probed:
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
// is up on the calling thread. `params` go after its arguments, as
// ShellExecuteEx hands them on. False when it could not be opened so.
bool open_link_in(const std::wstring& lnk, const std::wstring& dir, IUnknown* site, int show, const std::wstring& params)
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
                ici.lpParametersW = params.empty() ? nullptr : params.c_str();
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
// window is maximized after it shows either way). `params`: what it is
// started with; a shortcut's handler puts them after the shortcut's own.
bool shell_execute(const std::wstring& file, HMONITOR on, const std::wstring& open_in = {},
                   int show = SW_SHOWNORMAL, Started* started = nullptr, const std::wstring& params = {})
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
            const bool  ok    = open_link_in(file, open_dir, lsite ? static_cast<IServiceProvider*>(lsite) : nullptr, show,
                                             params);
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
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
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
