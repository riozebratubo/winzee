// See window_tracker.h. The tracking rules are winzoo's (WindowTracker.cpp,
// WinEventNotifier.cpp), kept as they were tuned there.

#include "src/engine/window_tracker.h"

#include "src/engine/path_util.h"   // GetWindowProcessPath, GetProcessImagePath
#include "src/engine/win_icons.h"

#include "dil/runtime/dil_log.h"

#include "winzee/ipc.h"   // kTaskListDeletedProp

#include <dwmapi.h>
#include <shobjidl.h>   // IVirtualDesktopManager
#include <wtsapi32.h>
#include <winver.h>     // GetFileVersionInfo (company_of)

#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

// Window-switch diagnostics to shell.log (front_event below), written while
// fixing the Alt+Tab race and switched off once it was fixed.
// 1 logs them again; the fix itself does not depend on them.
#ifndef WZ_SWITCH_DIAGNOSTICS
#define WZ_SWITCH_DIAGNOSTICS 0
#endif

#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "version.lib")   // GetFileVersionInfo (company_of)

#ifndef HSHELL_MONITORCHANGED
#define HSHELL_MONITORCHANGED 16
#endif
#ifndef HSHELL_WINDOWREPLACED
#define HSHELL_WINDOWREPLACED 13
#endif
#ifndef HSHELL_WINDOWREPLACING
#define HSHELL_WINDOWREPLACING 14
#endif

#ifndef EVENT_OBJECT_CLOAKED
#define EVENT_OBJECT_CLOAKED   0x8017
#define EVENT_OBJECT_UNCLOAKED 0x8018
#endif

namespace wz {
namespace engine {

namespace {

constexpr UINT_PTR kTimerReconcile = 1;
constexpr wchar_t  kSinkClass[]    = L"WinzeeWindowTrackerSink";

// winnt.h's GUID_CONSOLE_DISPLAY_STATE, spelled out (declared there, defined
// in no library this links): the displays on, off or dimmed.
const GUID kDisplayState = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };

std::wstring window_title(HWND hwnd)
{
    int len = ::GetWindowTextLengthW(hwnd);
    if (len <= 0)
        return {};
    std::wstring t((size_t)len + 1, L'\0');
    int got = ::GetWindowTextW(hwnd, t.data(), len + 1);
    t.resize((size_t)(got > 0 ? got : 0));
    return t;
}

// The window's process's program (path_util.h: MAX_PATH first, a longer path
// only when Windows says it is).
std::wstring process_path(HWND hwnd) { return GetWindowProcessPath(hwnd); }

// ---- A helper process's window, and the app it belongs to
//
// An app that draws its window from a helper process (Steam's
// steamwebhelper.exe) gave that window a button of its own with the helper's
// name, a pinned steam.exe never stepped aside for it, and "Pin" pinned the
// helper, which does not start the app. HeMiDock's rule, on facts only: the
// window's process was started by another (its parent, from
// NtQueryInformationProcess), that parent is still the process that started
// it (it began first -- a parent id Windows gave out again began later), its
// program is not one of Windows' own (Explorer starts most apps), the
// window's program lies inside the parent's folder (an app's own helper,
// shipped with it), and both programs name the same publisher (their
// version information's CompanyName). Names are never looked at.
//
// The publisher: the folder alone took every Steam game for
// a window of Steam's -- steam.exe starts them, and its default library is
// inside its own folder (Steam\steamapps\common\<game>) -- so a game's button
// went by Steam's, a pinned Steam stepped aside for it, and "Pin to taskbar"
// pinned Steam (a launcher at a drive's root, PortableApps' Start.exe, took
// every app below it). A helper ships with its app, from the same publisher
// (steamwebhelper.exe and steam.exe: Valve); a game is its studio's. A program
// without a publisher is nobody's helper.

struct ProcessFacts
{
    DWORD        parent  = 0;
    std::wstring image;
    FILETIME     created = {};
    bool         ok      = false;
};

ProcessFacts process_facts(DWORD pid)
{
    ProcessFacts f;
    HANDLE       p = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p)
        return f;
    using QueryInfo = LONG(NTAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
    static const QueryInfo query =
        reinterpret_cast<QueryInfo>(::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    struct Basic   // PROCESS_BASIC_INFORMATION, as ntdll lays it out
    {
        LONG      ExitStatus;
        PVOID     PebBaseAddress;
        ULONG_PTR AffinityMask;
        LONG      BasePriority;
        ULONG_PTR UniqueProcessId;
        ULONG_PTR InheritedFromUniqueProcessId;
    } basic{};
    ULONG got = 0;
    if (query && query(p, 0 /* ProcessBasicInformation */, &basic, sizeof basic, &got) >= 0)
        f.parent = (DWORD)basic.InheritedFromUniqueProcessId;
    FILETIME exit{}, kernel{}, user{};
    const bool times = ::GetProcessTimes(p, &f.created, &exit, &kernel, &user) != FALSE;
    // A longer path than MAX_PATH too (as process_path): a program deep in a
    // long folder had no image here, so it was nobody's helper and was asked
    // again at every window of its.
    f.image = GetProcessImagePath(p);
    ::CloseHandle(p);
    f.ok = times && !f.image.empty();
    return f;
}

std::wstring folder_of(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L'\\');
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1);   // with its '\'
}

bool starts_with_ci(const std::wstring& s, const std::wstring& head)
{
    return !head.empty() && s.size() >= head.size() && _wcsnicmp(s.c_str(), head.c_str(), head.size()) == 0;
}

// A program's publisher: its version information's CompanyName, in the
// first language it lists (else US English, Unicode or Windows-1252), spaces
// trimmed. "" when it has none.
std::wstring company_of(const std::wstring& exe)
{
    DWORD       ignored = 0;
    const DWORD size    = ::GetFileVersionInfoSizeW(exe.c_str(), &ignored);
    if (!size)
        return {};
    std::vector<BYTE> data(size);
    if (!::GetFileVersionInfoW(exe.c_str(), 0, size, data.data()))
        return {};
    struct Lang
    {
        WORD lang, codepage;
    };
    std::vector<std::wstring> keys;
    Lang*                     langs = nullptr;
    UINT                      bytes = 0;
    if (::VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&langs), &bytes) && langs)
        for (UINT i = 0; i < bytes / sizeof(Lang); ++i)
        {
            wchar_t key[64];
            swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\CompanyName", langs[i].lang, langs[i].codepage);
            keys.push_back(key);
        }
    keys.push_back(L"\\StringFileInfo\\040904b0\\CompanyName");
    keys.push_back(L"\\StringFileInfo\\040904e4\\CompanyName");
    for (const auto& key : keys)
    {
        wchar_t* text = nullptr;
        UINT     len  = 0;
        if (!::VerQueryValueW(data.data(), key.c_str(), reinterpret_cast<void**>(&text), &len) || !text || !len)
            continue;
        std::wstring s(text, wcsnlen(text, len));
        const size_t a = s.find_first_not_of(L" \t");
        const size_t b = s.find_last_not_of(L" \t");
        if (a != std::wstring::npos)
            return s.substr(a, b - a + 1);
    }
    return {};
}

// Per process (pid + its start time, so a reused id is another process):
// what helper_parent found. Frame thread.
std::unordered_map<DWORD, std::pair<uint64_t, std::wstring>> g_helpers;

uint64_t ticks(const FILETIME& t) { return ((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime; }

// When the process started (0: not known): all a known answer is checked by.
uint64_t process_started(DWORD pid)
{
    HANDLE p = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p)
        return 0;
    FILETIME   created{}, exit{}, kernel{}, user{};
    const bool ok = ::GetProcessTimes(p, &created, &exit, &kernel, &user) != FALSE;
    ::CloseHandle(p);
    return ok ? ticks(created) : 0;
}

std::wstring helper_parent(HWND hwnd, const std::wstring& exe)
{
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || exe.empty())
        return {};
    // Known for this very process: its start time alone says so. Every
    // window of an app asked its parent and its program again for that
    // -- the program the caller has just read.
    if (auto it = g_helpers.find(pid); it != g_helpers.end())
        if (const uint64_t started = process_started(pid); started && it->second.first == started)
            return it->second.second;
    const ProcessFacts me = process_facts(pid);
    if (!me.ok)
        return {};
    std::wstring app;
    if (me.parent)
    {
        const ProcessFacts dad = process_facts(me.parent);
        static const std::wstring windows = [] {
            wchar_t dir[MAX_PATH] = {};
            const UINT n = ::GetWindowsDirectoryW(dir, MAX_PATH);
            return n && n < MAX_PATH ? std::wstring(dir) + L"\\" : std::wstring();
        }();
        if (dad.ok && ticks(dad.created) <= ticks(me.created) &&      // still the one that started it
            _wcsicmp(dad.image.c_str(), exe.c_str()) != 0 &&           // another program
            !starts_with_ci(dad.image, windows) &&                     // not Windows' own (Explorer, svchost)
            starts_with_ci(exe, folder_of(dad.image)))                 // inside its folder
        {
            // ...and from its publisher (a game Steam started is not).
            const std::wstring mine = company_of(exe), theirs = company_of(dad.image);
            if (!mine.empty() && _wcsicmp(mine.c_str(), theirs.c_str()) == 0)
                app = dad.image;
            else
                dil::log_info("winzee", "tracker: %ls is inside %ls's folder but not its helper (publisher \"%ls\", not \"%ls\")",
                              exe.c_str(), dad.image.c_str(), mine.c_str(), theirs.c_str());
        }
    }
    g_helpers[pid] = { ticks(me.created), app };
    return app;
}

// Where the window is; for a minimized one, where it goes back to.
HMONITOR monitor_of(HWND hwnd)
{
    if (!::IsIconic(hwnd))
        return ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    WINDOWPLACEMENT wp{ sizeof wp };
    if (::GetWindowPlacement(hwnd, &wp))
    {
        // rcNormalPosition is in workspace coordinates for a window that is no
        // tool window: from the primary monitor's work area, not the screen's
        // corner. With winzee's bar at the top or left of the primary it was
        // read one bar's thickness off, and a minimized window near a
        // monitor's edge went to the other monitor's bar.
        RECT        r = wp.rcNormalPosition;
        const POINT o = workspace_origin(hwnd);
        ::OffsetRect(&r, o.x, o.y);
        return ::MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
    }
    return ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
}

// Hidden by the system (DWM): on another virtual desktop, a packaged app
// suspended in the background.
bool is_cloaked(HWND hwnd)
{
    DWORD cloaked = 0;
    return SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked;
}

} // namespace

std::wstring monitor_name(HMONITOR m)
{
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    if (!m || !::GetMonitorInfoW(m, &mi))
        return {};
    return mi.szDevice;
}

namespace {
// monitor_id's answers, by output name (frame thread): the pins ask on every
// refresh, once per task button on a Win+digit. Forgotten as the displays
// change (displays_changed: WM_DISPLAYCHANGE, a wake, an unlock), when
// another monitor may be on that output. A name with no monitor (yet) is
// not kept.
std::unordered_map<std::wstring, std::wstring> g_monitor_ids;
} // namespace

std::wstring monitor_id(const std::wstring& name)
{
    if (auto it = g_monitor_ids.find(name); it != g_monitor_ids.end())
        return it->second;
    // The monitor on that output: its device interface,
    // "\\?\DISPLAY#GSM5C8A#4&1749cc3e&3&UID4167#{e6f07b5f-...}" -- the
    // model and the port it is on, kept as "GSM5C8A#4&1749cc3e&3&UID4167".
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof dd;
    if (name.empty() || !::EnumDisplayDevicesW(name.c_str(), 0, &dd, EDD_GET_DEVICE_INTERFACE_NAME) || !dd.DeviceID[0])
        return {};
    std::wstring id = dd.DeviceID;
    const std::wstring head = L"\\\\?\\DISPLAY#";
    if (id.compare(0, head.size(), head) == 0)
        id.erase(0, head.size());
    const size_t guid = id.rfind(L"#{");
    if (guid != std::wstring::npos)
        id.resize(guid);
    g_monitor_ids.emplace(name, id);
    return id;
}

std::wstring helper_app(HWND hwnd)
{
    return helper_parent(hwnd, process_path(hwnd));
}

bool process_origin(DWORD pid, DWORD& parent, uint64_t& created)
{
    const ProcessFacts f = process_facts(pid);
    if (!f.ok)
        return false;
    parent  = f.parent;
    created = ticks(f.created);
    return true;
}

namespace {
// monitor_by_name's answers (frame thread): every task button's place, every
// send of the places, a launch, each mouse move of a floating bar's drag
// asked, and each answer enumerated every monitor. Forgotten
// as the displays change (displays_changed); each kept one is still checked
// to name that device, at one GetMonitorInfo.
std::unordered_map<std::wstring, HMONITOR> g_monitor_handles;
} // namespace

HMONITOR monitor_by_name(const std::wstring& name)
{
    if (auto it = g_monitor_handles.find(name); it != g_monitor_handles.end())
    {
        if (monitor_name(it->second) == name)
            return it->second;
        g_monitor_handles.erase(it);
    }
    struct Ctx { const std::wstring* want; HMONITOR found; } ctx{ &name, nullptr };
    ::EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (monitor_name(m) == *c->want)
            {
                c->found = m;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    if (ctx.found)   // a name with no monitor (yet) is not kept
        g_monitor_handles[name] = ctx.found;
    return ctx.found;
}

WindowTracker& WindowTracker::instance()
{
    static WindowTracker t;
    return t;
}

bool WindowTracker::start(std::function<void()> changed)
{
    changed_ = std::move(changed);

    WNDCLASSW wc{};
    wc.lpfnWndProc   = &sink_proc;
    wc.hInstance     = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = kSinkClass;
    ::RegisterClassW(&wc);
    // A real top-level window, never shown: a message-only one hears no shell hook.
    sink_ = ::CreateWindowExW(WS_EX_TOOLWINDOW, kSinkClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                              wc.hInstance, nullptr);
    if (!sink_)
        return false;

    shell_msg_ = ::RegisterWindowMessageW(L"SHELLHOOK");
    // Each of these said when Windows refuses it: without one the bars run on,
    // but follow less (no flashing, no hidden windows...), and nothing told why.
    if (!::RegisterShellHookWindow(sink_))
        dil::log_warning("winzee", "tracker: no shell hook (%lu): flashing and redraws are not followed", ::GetLastError());
    // The session's lock and unlock (WM_WTSSESSION_CHANGE): an unlock reads
    // the monitors again (displays_changed).
    if (!::WTSRegisterSessionNotification(sink_, NOTIFY_FOR_THIS_SESSION))
        dil::log_warning("winzee", "tracker: no session notices (%lu): a lock and an unlock are not followed",
                         ::GetLastError());
    // The displays turned off and on (an idle timeout, a laptop lid): the
    // polls pause meanwhile, as for a lock (set_unseen). Sent at once with
    // the state as it is.
    display_note_ = ::RegisterPowerSettingNotification(sink_, &kDisplayState, DEVICE_NOTIFY_WINDOW_HANDLE);
    if (!display_note_)
        dil::log_warning("winzee", "tracker: no display notices (%lu): the displays going off is not followed",
                         ::GetLastError());

    auto add_hook = [this](DWORD lo, DWORD hi) {
        if (HWINEVENTHOOK h = ::SetWinEventHook(lo, hi, nullptr, &win_event, 0, 0,
                                                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS))
            hooks_.push_back(h);
        else
            dil::log_warning("winzee", "tracker: no hook for events 0x%lX-0x%lX (%lu)", lo, hi, ::GetLastError());
    };
    add_hook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND);
    add_hook(EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND);
    add_hook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND);
    add_hook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE);   // DESTROY, SHOW, HIDE
    // WINZEE_NO_NAMECHANGE=1 leaves this one out, to measure what it costs
    // (it fires for every control's text in every app). Not for daily use:
    // a window made with no title gets its button from it.
    char   off[4] = {};
    size_t got    = 0;
    if (!(getenv_s(&got, off, sizeof off, "WINZEE_NO_NAMECHANGE") == 0 && got > 0 && off[0] == '1'))
        add_hook(EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE);
    add_hook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED);

    // Seed.
    ::EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* self = reinterpret_cast<WindowTracker*>(lp);
            if (self->should_track(hwnd))
                self->add_quietly(hwnd);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(this));
    update_states();
    set_active(::GetForegroundWindow());
    notify();
    return true;
}

void WindowTracker::stop()
{
    for (HWINEVENTHOOK h : hooks_)
        ::UnhookWinEvent(h);
    hooks_.clear();
    if (display_note_)
    {
        ::UnregisterPowerSettingNotification(display_note_);
        display_note_ = nullptr;
    }
    if (sink_)
    {
        ::WTSUnRegisterSessionNotification(sink_);
        ::DeregisterShellHookWindow(sink_);
        ::DestroyWindow(sink_);
        sink_ = nullptr;
    }
}

const TrackedWindow* WindowTracker::find(HWND hwnd) const
{
    int i = index_of(hwnd);
    return i >= 0 ? &windows_[(size_t)i] : nullptr;
}

HWND WindowTracker::acting(HWND hwnd) const
{
    auto it = stand_in_.find(hwnd);
    return it != stand_in_.end() && ::IsWindow(it->second) ? it->second : hwnd;
}

bool WindowTracker::should_track(HWND hwnd) const
{
    // A stand-in (a hung app's ghost): the window it stands in for keeps its
    // button, which acts on it (acting). That window keeps it whatever it
    // says of itself meanwhile -- Windows sends its hide as the ghost comes.
    if (stands_for_.count(hwnd))
        return false;
    if (acting(hwnd) != hwnd)
        return true;
    if (!::IsWindowVisible(hwnd))
        return false;
    if (::GetWindowTextLengthW(hwnd) == 0)
        return false;
    if (hwnd == sink_)
        return false;

    // Its app took it off the taskbar (ITaskbarList::DeleteTab leaves this
    // property; AddTab removes it): no button, as on Windows' own taskbar,
    // which reads it the same way (taskbar.dll CTaskBand::_HandleShellHook).
    if (::GetPropW(hwnd, kTaskListDeletedProp))
        return false;

    // The styles that say "no button" -- unless its app asked for one
    // (ITaskbarList::AddTab, tab_changed).
    if (!told_.count(hwnd))
    {
        LONG_PTR ex = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (ex & WS_EX_TOOLWINDOW)
            return false;
        if (!(ex & WS_EX_APPWINDOW) && ::GetWindow(hwnd, GW_OWNER) != nullptr)
            return false;
    }

    RECT rc{};
    ::GetWindowRect(hwnd, &rc);
    if (rc.right <= rc.left || rc.bottom <= rc.top)
        return false;

    wchar_t cls[256] = {};
    ::GetClassNameW(hwnd, cls, 256);
    static constexpr const wchar_t* kBlocked[] = {
        L"Progman",
        L"WorkerW",
        L"Shell_TrayWnd",
        L"Shell_SecondaryTrayWnd",
        L"Windows.UI.Core.CoreWindow",
        L"ForegroundStaging",
        L"Shell_InputSwitchTopLevelWindow",
        L"MSCTFIME UI",
        L"tooltips_class32",
        L"SysShadow",
        L"DWM Thumbnail Placeholder",
        L"EdgeUiInputTopWndClass",
        L"NativeHWNDHost",
        L"Windows.UI.Composition.DesktopWindowContentBridge",
    };
    for (const wchar_t* b : kBlocked)
        if (wcscmp(cls, b) == 0)
            return false;

    // Hidden by the system: another virtual desktop (kept with
    // showAllDesktops), a UWP app in the background. Last: with
    // showAllDesktops a cloaked window costs two calls into Explorer
    // (on_other_desktop), and the checks above turn most of them away
    // first -- the blocked classes are many of the cloaked windows.
    if (is_cloaked(hwnd) && !(all_desktops_ && on_other_desktop(hwnd)))
        return false;
    return true;
}

namespace {

// Windows' documented virtual desktop interface (frame thread's apartment).
// It answers through the Explorer that was running when it was made: that
// Explorer gone (restarted), every call fails disconnected, and was taken
// for "not on another desktop" -- with showAllDesktops, the other desktops'
// windows lost their buttons until the shell restarted. Made again then.
IVirtualDesktopManager* g_vdm        = nullptr;
bool                    g_vdm_warned = false;

IVirtualDesktopManager* desktop_manager()
{
    if (!g_vdm && FAILED(::CoCreateInstance(CLSID_VirtualDesktopManager, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&g_vdm))))
    {
        g_vdm = nullptr;
        if (!g_vdm_warned)
        {
            g_vdm_warned = true;
            dil::log_warning("winzee", "tracker: no IVirtualDesktopManager: other desktops' windows stay out");
        }
    }
    return g_vdm;
}

// The call failed because its Explorer is gone (not because of the window).
bool disconnected(HRESULT hr)
{
    return hr == RPC_E_DISCONNECTED || hr == RPC_E_SERVER_DIED || hr == RPC_E_SERVER_DIED_DNE ||
           hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE) || hr == HRESULT_FROM_WIN32(RPC_S_CALL_FAILED);
}

} // namespace

bool WindowTracker::on_other_desktop(HWND hwnd) const
{
    // A window with a desktop of its own that is not the one in front; a
    // suspended packaged app's frame has none. Asked once more of a new
    // manager when the old one's Explorer has gone.
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        IVirtualDesktopManager* vdm = desktop_manager();
        if (!vdm)
            return false;
        GUID    desktop{};
        HRESULT hr = vdm->GetWindowDesktopId(hwnd, &desktop);
        BOOL    here = TRUE;
        if (SUCCEEDED(hr))
        {
            if (desktop == GUID{})
                return false;
            hr = vdm->IsWindowOnCurrentVirtualDesktop(hwnd, &here);
            if (SUCCEEDED(hr))
                return !here;
        }
        if (!disconnected(hr))
            return false;   // this window's own answer (no desktop of its own)
        g_vdm->Release();
        g_vdm = nullptr;
        if (attempt == 0)
            dil::log_info("winzee", "tracker: the virtual desktop manager's Explorer is gone: made again");
    }
    return false;
}

void WindowTracker::set_all_desktops(bool on)
{
    if (all_desktops_ == on)
        return;
    all_desktops_ = on;
    schedule_full(kDebounceMs);   // the other desktops' windows come, or go after the grace
}

void WindowTracker::tab_changed(HWND hwnd, bool added)
{
    if (defer([this, hwnd, added] { tab_changed(hwnd, added); }))
        return;
    if (!hwnd || !::IsWindow(hwnd))
        return;
    if (added)
    {
        told_.insert(hwnd);
        if (index_of(hwnd) < 0 && should_track(hwnd))
            add(hwnd);
        return;
    }
    told_.erase(hwnd);
    remove(hwnd);   // DeleteTab marked it (should_track): nothing adds it back
}

void WindowTracker::own_window_changed(HWND hwnd)
{
    // What a minimize event does for any other window (on_win_event).
    on_win_event(EVENT_SYSTEM_MINIMIZEEND, hwnd);
}

int WindowTracker::index_of(HWND hwnd) const
{
    auto it = index_.find(hwnd);
    return it == index_.end() ? -1 : (int)it->second;
}

// windows_ erased from: every place after it moved down one.
void WindowTracker::reindex()
{
    index_.clear();
    for (size_t i = 0; i < windows_.size(); ++i)
        index_[windows_[i].hwnd] = i;
}

bool WindowTracker::add_quietly(HWND hwnd)
{
    if (index_of(hwnd) >= 0)
        return false;
    TrackedWindow w;
    w.hwnd      = hwnd;
    w.title     = window_title(hwnd);
    w.exe       = process_path(hwnd);
    w.app_exe   = helper_parent(hwnd, w.exe);
    if (!w.app_exe.empty())
        dil::log_info("winzee", "tracker: %ls is a helper of %ls", w.exe.c_str(), w.app_exe.c_str());
    w.minimized = ::IsIconic(hwnd) != FALSE;
    w.monitor   = monitor_of(hwnd);
    w.iconGen   = ++next_gen_;
    // Already in front when its button comes (it was made with no title, or
    // was cloaked, when Windows said so): in front from the start. It stayed
    // unmarked until it was activated again, the window before it lit.
    if (hwnd == front_)
    {
        for (auto& o : windows_)
            o.active = false;
        w.active = true;
    }
    index_[hwnd] = windows_.size();
    windows_.push_back(std::move(w));
    return true;
}

void WindowTracker::add(HWND hwnd)
{
    if (add_quietly(hwnd))
        notify();
}

void WindowTracker::remove(HWND hwnd)
{
    int i = index_of(hwnd);
    if (i < 0)
        return;
    windows_.erase(windows_.begin() + i);
    reindex();
    stale_since_.erase(hwnd);
    forget_window_icon(hwnd);
    notify();
}

// The window in front, as Windows says it (the shell hook, the foreground
// WinEvent). Its button is the lit one; a window with none of its own lights:
//   - its owner's, when that has one (a dialog);
//   - the one lit already, when it is on that window's thread (a menu or a
//     popup of the same app; a packaged or WinUI 3 app's inner window);
//   - none otherwise: the desktop, a tool window, another app's popup, the
//     task switcher. (The last button stayed lit for those, and a click on
//     it minimized a window that was not in front.
//     The thread, not the process: Explorer's folder windows share
//     their process with the desktop and the task switcher.)
void WindowTracker::set_active(HWND hwnd)
{
    if (!hwnd)
        return;
    // The window that leaves the front, looked at again: one its user snapped
    // or maximized by the keyboard tells no event of that, and its kept place
    // (keep_places) was the one from before -- where it was put back after a
    // monitor went and came. Here, not at the
    // foreground event: the shell hook may have told of the new one first.
    if (keep_places_ && front_ && front_ != hwnd && index_of(front_) >= 0)
        schedule(front_, kDebounceMs);
    front_      = hwnd;
    HWND target = nullptr;
    if (index_of(hwnd) >= 0)
        target = hwnd;
    else if (auto s = stands_for_.find(hwnd); s != stands_for_.end() && index_of(s->second) >= 0)
        target = s->second;   // a hung app's ghost: its window's button
    else
    {
        HWND owner = ::GetAncestor(hwnd, GA_ROOTOWNER);
        if (owner && owner != hwnd && index_of(owner) >= 0)
            target = owner;
        else
        {
            const DWORD tid = ::GetWindowThreadProcessId(hwnd, nullptr);
            for (const auto& w : windows_)
                if (w.active && tid && ::GetWindowThreadProcessId(w.hwnd, nullptr) == tid)
                    return;   // the same app's: its button stays lit
        }
    }
    mark_active(target);
}

// An activation event (the foreground WinEvent, the shell hook's
// HSHELL_WINDOWACTIVATED / RUDEAPPACTIVATED): the window in front *now* is
// the one lit, not the one the event names. The two channels come apart, and
// each names who was in front when it was sent: in an Alt+Tab, an event for
// the switcher (Explorer's, no button, another thread: none lit) could be
// handled after the target's, and no event came after it -- the bar was left
// with no button lit. Read at each event, whatever the order,
// the last one leaves the truth. Between two windows (no foreground yet),
// what the event said.
void WindowTracker::front_event(HWND told, const char* via)
{
    HWND now = ::GetForegroundWindow();
    if (!now)
        now = told;
#if WZ_SWITCH_DIAGNOSTICS
    // Log 1, "tracker: <via> named X (class), but Y (class) is in front: that
    // one lit": the race itself -- the event's window was no longer in front,
    // and the one that is has a button. What confirmed the cause:
    // Alt+Tab regularly gave a late event naming the switcher
    // (XamlExplorerHostIslandWindow) with Windows Terminal or Filo already in
    // front. Before this fix, that event left the bar with no button lit.
    if (told && now != told && index_of(now) >= 0)
    {
        wchar_t was[64] = {}, is[64] = {};
        ::GetClassNameW(told, was, 64);
        ::GetClassNameW(now, is, 64);
        dil::log_info("winzee", "tracker: %s named %p (%ls), but %p (%ls) is in front: that one lit", via,
                      (void*)told, was, (void*)now, is);
    }
#else
    (void)via;
#endif
    set_active(now);

#if WZ_SWITCH_DIAGNOSTICS
    // Log 2, "tracker: <via>: none lit; in front X (class), title, root,
    // owner (tracked), tracked, trackable, cloaked": an activation that left
    // no button lit, and what Windows had in front -- for a switch that
    // leaves the bar unlit. Noisy: every Alt+Tab passes through windows
    // with no button by design (ForegroundStaging, the switcher
    // XamlExplorerHostIslandWindow, cloaked), as do the desktop and Start. A
    // window that should have lit shows as one with a title, its owner, and
    // whether it is tracked or would be (should_track).
    bool lit = false;
    for (const auto& w : windows_)
        lit = lit || w.active;
    if (!lit && now && ::IsWindow(now))
    {
        wchar_t cls[64] = {};
        ::GetClassNameW(now, cls, 64);
        HWND owner = ::GetAncestor(now, GA_ROOTOWNER);
        HWND root  = ::GetAncestor(now, GA_ROOT);
        dil::log_info("winzee",
                      "tracker: %s: none lit; in front %p (%ls), title %d, root %p, owner %p (tracked %d), tracked %d, "
                      "trackable %d, cloaked %d",
                      via, (void*)now, cls, ::GetWindowTextLengthW(now), (void*)root, (void*)owner,
                      owner && index_of(owner) >= 0 ? 1 : 0, index_of(now) >= 0 ? 1 : 0, should_track(now) ? 1 : 0,
                      is_cloaked(now) ? 1 : 0);
    }
#endif
}

// Only the windows whose state changed are told (notify_row): the one that
// left the front and the one that came. Which windows there are, their order
// and their monitors are the same -- every bar's rows, the order, the stacks
// and the screens were made again at each click on a window and each
// Alt+Tab, the tracker's most frequent event.
void WindowTracker::mark_active(HWND hwnd)
{
    std::vector<HWND> changed;
    for (auto& w : windows_)
    {
        const bool was   = w.active;
        w.active         = hwnd && w.hwnd == hwnd;
        bool       moved = w.active != was;
        if (w.active && w.flashing)   // in front: it has the attention it asked for
        {
            w.flashing = false;
            moved      = true;
        }
        if (moved)
            changed.push_back(w.hwnd);
    }
    for (HWND h : changed)
        notify_row(h);
}

void WindowTracker::refresh(HWND hwnd, bool icon)
{
    int i = index_of(hwnd);
    if (i < 0)
        return;
    auto&        w     = windows_[(size_t)i];
    std::wstring title = window_title(hwnd);
    bool         changed = title != w.title;
    w.title = std::move(title);
    // The shell hook's "redraw" comes for a new title as much as for a new
    // icon: the icon is read again only when it is another one. Asked on a
    // worker (WM_GETICON waits on the app); icon_changed() follows if so.
    // Before, every title change drew the icon again -- a terminal or a
    // browser with a busy title, continuously.
    // A packaged app's frame (ApplicationFrameWindow) has no icon handle: its
    // picture comes by its AppUserModelID (win_icons.cpp), which is set as its
    // content comes in -- and that retitles it, which no redraw follows. So
    // its new title asks too; the check redraws only if the ID changed.
    bool frame = false;
    if (!icon && changed)
    {
        wchar_t cls[32] = {};
        frame = ::GetClassNameW(hwnd, cls, _countof(cls)) && wcscmp(cls, L"ApplicationFrameWindow") == 0;
    }
    if (icon || frame)
        check_window_icon(hwnd, [hwnd] { WindowTracker::instance().icon_changed(hwnd); });
    // Its title gone: no longer trackable (should_track), and no other event
    // says so.
    if (w.title.empty())
        schedule(hwnd, kDebounceMs);
    if (changed)
        notify_row(hwnd);
}

void WindowTracker::icon_changed(HWND hwnd)
{
    int i = index_of(hwnd);
    if (i < 0)
        return;
    windows_[(size_t)i].iconGen = ++next_gen_;
    notify_row(hwnd);
}

void WindowTracker::notify_row(HWND hwnd)
{
    if (row_changed_)
        row_changed_(hwnd);
    else
        notify();
}

void WindowTracker::on_shell_message(WPARAM code, HWND hwnd)
{
    if (defer([this, code, hwnd] { on_shell_message(code, hwnd); }))
        return;
    // A window asking for attention: HSHELL_FLASH is HSHELL_REDRAW with the
    // high bit (masked off below, it read as a plain redraw and the button
    // never showed it). Windows sends it while the window flashes and a
    // plain redraw when it stops; coming in front ends it too (mark_active).
    if ((UINT)code == HSHELL_FLASH)
    {
        if (!hwnd)
            return;
        // Added here (no event had brought it yet): its button comes now,
        // whether or not it flashes -- in front, it does not, and no notify
        // came for it until the next change.
        const bool added = index_of(hwnd) < 0 && should_track(hwnd) && add_quietly(hwnd);
        const int  i     = index_of(hwnd);
        bool       flash = false;
        if (i >= 0 && !windows_[(size_t)i].active && !windows_[(size_t)i].flashing)
        {
            windows_[(size_t)i].flashing = true;
            flash                        = true;
            // Said: a button in the attention colour is otherwise the only
            // trace of it, and what flashed (and when) cannot be read back.
            dil::log_info("winzee", "tracker: %p asks for attention (%ls): its button flashes", (void*)hwnd,
                          windows_[(size_t)i].exe.c_str());
        }
        // A new button: every bar's rows. Only its flashing: its row.
        if (added)
            notify();
        else if (flash)
            notify_row(hwnd);
        return;
    }
    switch (code & 0x7FFF)
    {
    case HSHELL_WINDOWCREATED:
        if (hwnd && should_track(hwnd))
            add(hwnd);
        break;
    case HSHELL_WINDOWREPLACING:
        // First of the pair, both ways (the ghost coming, the window coming
        // back): the window coming, kept for the REPLACED that names the one
        // it replaces.
        replacing_ = hwnd;
        break;
    case HSHELL_WINDOWREPLACED:
        replaced(hwnd, replacing_);
        replacing_ = nullptr;
        break;
    case HSHELL_WINDOWDESTROYED:
        // Also sent, spuriously, while a window animates: removed at once only
        // when it is really gone; the rest is Reconcile()'s, with its grace.
        if (!::IsWindow(hwnd))
        {
            forget_replacement(hwnd);
            remove(hwnd);
        }
        else
            schedule(hwnd, kDebounceMs);
        break;
    case HSHELL_WINDOWACTIVATED:   // HSHELL_RUDEAPPACTIVATED too: its high bit is masked off above
        // No window named: one the taskbar has no button for came in front
        // (the shell's own apps menu, whose WinEvents skip this process).
        // The foreground says which.
        front_event(hwnd, "shell hook");
        if (language_)
            language_(true);
        break;
    case HSHELL_LANGUAGE:
        if (language_)
            language_(false);
        break;
    case HSHELL_MONITORCHANGED:
        // The window is on another monitor now, however it got there: what
        // Windows' own taskbar moves its button for. Only a drag's end said
        // so here (EVENT_SYSTEM_MOVESIZEEND): a window moved by
        // Win+Shift+Arrow, by its app, or by the launch's own move to the
        // bar's monitor (pins.cpp move_to) kept its button on the old
        // monitor's bar until some other window's event.
        // Read, not assumed from the event.
        // That window alone (every window was read again before).
        if (hwnd && index_of(hwnd) >= 0 && update_state(hwnd))
            notify();
        break;
    case HSHELL_REDRAW:
        if (hwnd)
        {
            if (index_of(hwnd) < 0)
            {
                if (should_track(hwnd))
                    add(hwnd);
            }
            else
            {
                // A plain redraw of a flashing window: it stopped flashing.
                auto& w = windows_[(size_t)index_of(hwnd)];
                const bool stopped = w.flashing;
                w.flashing         = false;
                refresh(hwnd, true);
                if (stopped)
                    notify_row(hwnd);   // refresh() tells only of a new title
            }
        }
        break;
    default:
        break;
    }
}

void WindowTracker::replaced(HWND old, HWND now)
{
    // The app answering again: its window back in its ghost's place (the
    // ghost, named here, is gone already).
    if (auto s = stands_for_.find(old); s != stands_for_.end())
    {
        forget_replacement(old);
        return;
    }
    if (!old || !now || old == now || index_of(old) < 0)
        return;
    stand_in_[old]   = now;
    stands_for_[now] = old;
    wchar_t cls[64] = {};
    ::GetClassNameW(now, cls, 64);
    dil::log_info("winzee", "tracker: %p '%ls' replaced by %p (%ls) '%ls': its button acts on that one", (void*)old,
                  window_title(old).c_str(), (void*)now, cls, window_title(now).c_str());
    // The stand-in's own button, if it got one first (its show event read
    // before this pair).
    bool changed = false;
    if (const int i = index_of(now); i >= 0)
    {
        windows_.erase(windows_.begin() + i);
        reindex();
        stale_since_.erase(now);
        forget_window_icon(now);
        changed = true;
    }
    stale_since_.erase(old);
    changed |= update_state(old);
    if (::GetForegroundWindow() == now)
        set_active(now);   // its window's button lit
    if (changed)
        notify();
    else
        notify_row(old);
}

void WindowTracker::forget_replacement(HWND hwnd)
{
    HWND window = nullptr;
    if (auto s = stands_for_.find(hwnd); s != stands_for_.end())
    {
        window = s->second;   // the stand-in gone: the window acts for itself again
        stand_in_.erase(window);
        stands_for_.erase(s);
        dil::log_info("winzee", "tracker: %p acts for itself again (its stand-in %p went)", (void*)window, (void*)hwnd);
    }
    else if (auto w = stand_in_.find(hwnd); w != stand_in_.end())
    {
        stands_for_.erase(w->second);   // the window gone; its ghost goes with it
        stand_in_.erase(w);
        return;
    }
    if (!window || index_of(window) < 0)
        return;
    // As it is now: minimized or not (the ghost's state is the window's
    // again, as Windows carries it over), in front or not; and still
    // trackable -- looked at again, its grace and all.
    const bool moved = update_state(window);
    set_active(::GetForegroundWindow());
    schedule(window, kDebounceMs);
    if (moved)
        notify();
    else
        notify_row(window);
}

void WindowTracker::on_win_event(DWORD event, HWND hwnd)
{
    if (defer([this, event, hwnd] { on_win_event(event, hwnd); }))
        return;
    switch (event)
    {
    case EVENT_SYSTEM_FOREGROUND:
        front_event(hwnd, "foreground event");
        if (language_)
            language_(true);   // each window has its own input language
        break;
    case EVENT_OBJECT_DESTROY:
        // Told for every window, tracked or not: a tray icon's owner is a
        // hidden window with no button (tray.cpp).
        if (destroyed_)
            destroyed_(hwnd);
        told_.erase(hwnd);
        forget_replacement(hwnd);
        if (index_of(hwnd) < 0)
            break;
        if (!::IsWindow(hwnd))
            remove(hwnd);
        else
            schedule(hwnd, kDebounceMs);
        break;
    case EVENT_OBJECT_SHOW:
    case EVENT_OBJECT_UNCLOAKED:
        if (index_of(hwnd) < 0)
        {
            if (should_track(hwnd))
                add(hwnd);
        }
        else
            schedule(hwnd, kDebounceMs);
        break;
    case EVENT_OBJECT_NAMECHANGE:
        if (index_of(hwnd) >= 0)
            refresh(hwnd, false);
        else if (should_track(hwnd))   // made with no title, which came now (a new Firefox window)
            add(hwnd);
        break;
    case EVENT_SYSTEM_MINIMIZESTART:
    case EVENT_SYSTEM_MINIMIZEEND:
        // Its button dims (or comes back) as the event arrives, not after the
        // reconcile's debounce: a click's minimize showed 140-170 ms late in
        // shell.log (ClickTrace), a restore's light ~20 ms.
        // Read, not assumed from the event; the reconcile still follows.
        // A hung app's ghost minimized or restored: its window's button.
        if (auto s = stands_for_.find(hwnd); s != stands_for_.end())
            hwnd = s->second;
        if (const int i = index_of(hwnd); i >= 0)
        {
            auto&      w    = windows_[(size_t)i];
            const bool mini = ::IsIconic(acting(hwnd)) != FALSE;
            if (mini != w.minimized)
            {
                w.minimized = mini;
                notify_row(hwnd);   // its button only; a monitor change comes with the reconcile
            }
            schedule(hwnd, kDebounceMs);
        }
        break;
    case EVENT_SYSTEM_MOVESIZEEND:
        // Dragged or sized by its user while the monitors are other ones than
        // the places were kept on (in sight: nobody drags a window behind the
        // lock screen): where it was left now is where it belongs. It was put
        // back with the rest once those monitors returned -- a monitor
        // unplugged for the afternoon, and every window moved since jumped
        // back as it was plugged in again.
        if (places_moved_ && !locked_ && !display_off_ && places_.forget(hwnd))
            dil::log_info("winzee", "places: %p was moved by its user since: not put back", (void*)hwnd);
        if (index_of(hwnd) >= 0)
            schedule(hwnd, kDebounceMs);
        break;
    case EVENT_OBJECT_HIDE:
    case EVENT_OBJECT_CLOAKED:
        if (index_of(hwnd) >= 0)
            schedule(hwnd, kDebounceMs);
        break;
    default:
        break;
    }
}

namespace {

// One window's minimized state and monitor read again; true when either changed.
// `acts`: the window acting for it (WindowTracker::acting), whose state it
// has meanwhile -- a hung app's ghost, minimized.
bool read_state(TrackedWindow& w, HWND acts, bool displays_changed)
{
    if (!::IsWindow(w.hwnd))
        return false;
    bool mini = ::IsIconic(acts) != FALSE;
    // A minimized window keeps the monitor it goes back to -- unless the
    // monitors changed (unplugged, or off and back after a sleep): its
    // HMONITOR may be gone, and a gone one names no bar, so its button
    // showed on none.
    MONITORINFO mi{ sizeof mi };
    const bool  kept = mini && w.monitor && !displays_changed && ::GetMonitorInfoW(w.monitor, &mi);
    HMONITOR    mon  = kept ? w.monitor : monitor_of(w.hwnd);
    if (mini == w.minimized && mon == w.monitor)
        return false;
    w.minimized = mini;
    w.monitor   = mon;
    return true;
}

} // namespace

bool WindowTracker::update_states(bool displays_changed)
{
    bool changed = false;
    for (auto& w : windows_)
        changed |= read_state(w, acting(w.hwnd), displays_changed);
    return changed;
}

bool WindowTracker::update_state(HWND hwnd)
{
    const int i = index_of(hwnd);
    return i >= 0 && read_state(windows_[(size_t)i], acting(hwnd), false);
}

bool WindowTracker::reconcile()
{
    // Asked again while one is under way (its timer, handled inside the
    // call that one waits on): this one is still due -- asked again later.
    if (reconciling_)
        return true;
    reconciling_ = true;
    bool            changed = false;
    bool            pending = false;
    const ULONGLONG now     = ::GetTickCount64();
    // The whole desktop (a display change, an unlock, a setting), or only
    // what events named since the last one -- what comes in while this one
    // runs is the next one's.
    const bool full = full_due_;
    full_due_       = false;
    std::unordered_set<HWND> dirty;
    dirty.swap(dirty_);

    // 1. Trackable windows we have no button for (a missed or early create):
    //    every top-level window, or the ones named.
    struct Ctx { WindowTracker* self; bool* changed; } ctx{ this, &changed };
    if (!full)
    {
        for (HWND h : dirty)
            if (index_of(h) < 0 && ::IsWindow(h) && should_track(h) && add_quietly(h))
                changed = true;
    }
    else
    ::EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (c->self->should_track(hwnd) && c->self->add_quietly(hwnd))
                *c->changed = true;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    // 2. Gone, or untrackable for kStaleGraceMs (hidden to the tray, another
    //    desktop). A minimized window always keeps its button. Every tracked
    //    window, or the ones named and those whose grace is running.
    std::vector<HWND> check;
    if (full)
        for (const auto& w : windows_)
            check.push_back(w.hwnd);
    else
    {
        for (HWND h : dirty)
            if (index_of(h) >= 0)
                check.push_back(h);
        for (auto it = stale_since_.begin(); it != stale_since_.end();)
        {
            if (index_of(it->first) < 0)
            {
                it = stale_since_.erase(it);
                continue;
            }
            if (!dirty.count(it->first))
                check.push_back(it->first);
            ++it;
        }
    }
    for (HWND h : check)
    {
        const int i = index_of(h);
        if (i < 0)
            continue;
        bool drop = false;
        // Asked once (with showAllDesktops each ask of a cloaked window is two
        // calls into Explorer): a minimized window was asked twice. Minimized
        // or not, the same rule -- a minimized window that is hidden (an app's
        // "minimize to tray"), cloaked (another virtual desktop) or no longer
        // trackable (its title cleared, made a tool window, DeleteTab) goes
        // through the grace like any other; each kept its button forever once.
        if (!::IsWindow(h))
            drop = true;
        else if (!should_track(h))
        {
            auto it = stale_since_.find(h);
            if (it == stale_since_.end())
                it = stale_since_.emplace(h, now).first;
            if (now - it->second >= kStaleGraceMs)
                drop = true;
            else
                pending = true;
        }
        else
            stale_since_.erase(h);
        if (drop)
        {
            // Its stand-in (a hung app's ghost) forgotten with it: no destroy
            // event was heard for it, and the pair stayed -- a later window
            // given the ghost's handle was never tracked (should_track).
            if (stand_in_.count(h))
                forget_replacement(h);
            windows_.erase(windows_.begin() + i);
            // At once, not after the walk: find() is asked from outside
            // while a later window's check waits on Explorer (refresh_all's
            // timer), and a place left stale named another window, or none.
            reindex();
            stale_since_.erase(h);
            forget_window_icon(h);
            changed = true;
        }
    }

    // helper_parent's answers for processes with no tracked window left:
    // forgotten at each look through the whole desktop, and once there are
    // many (a look that drops a window), not kept for every process that
    // ever had a window. One that comes back is asked again.
    if ((full || (changed && g_helpers.size() > 64)) && !g_helpers.empty())
    {
        std::unordered_map<DWORD, bool> live;
        for (const auto& w : windows_)
        {
            DWORD pid = 0;
            ::GetWindowThreadProcessId(w.hwnd, &pid);
            live[pid] = true;
        }
        for (auto it = g_helpers.begin(); it != g_helpers.end();)
            it = live.count(it->first) ? std::next(it) : g_helpers.erase(it);
    }

    if (full)
        changed |= update_states();
    else
        for (HWND h : check)
            changed |= update_state(h);
    if (changed)
        notify();
    keep_places(full, check);
    // What came while it ran (defer), in the order it came.
    reconciling_ = false;
    std::vector<std::function<void()>> later;
    later.swap(deferred_);
    for (auto& f : later)
        f();
    return pending;
}

// The monitors changed (WM_DISPLAYCHANGE), the machine woke up, or the
// session was unlocked: every window's monitor read again -- a minimized
// one's too, whose HMONITOR may be gone -- and a reconcile once it settles.
// Logged with what there is, to read after an empty bar (both
// bars empty after a sleep with the monitors off).
void WindowTracker::displays_changed(const char* why)
{
    // `why` is a literal of the caller's: kept as it is.
    if (defer([this, why] { displays_changed(why); }))
        return;
    g_monitor_ids.clear();       // another monitor may be on an output now (monitor_id)
    g_monitor_handles.clear();   // ...and the handles named another way (monitor_by_name)
    struct Mons { std::string text; int n = 0; } mons;
    ::EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
            auto*          c = reinterpret_cast<Mons*>(lp);
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof mi;
            if (::GetMonitorInfoW(m, &mi))
            {
                char line[200];
                _snprintf_s(line, _TRUNCATE, " %ls %p (%ld,%ld)-(%ld,%ld)%s", mi.szDevice, (void*)m, mi.rcMonitor.left,
                            mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom,
                            (mi.dwFlags & MONITORINFOF_PRIMARY) ? " primary" : "");
                c->text += line;
            }
            ++c->n;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&mons));
    const bool changed = update_states(true);
    dil::log_info("winzee", "tracker: %s: %d monitor(s):%s; %zu window(s)%s", why, mons.n, mons.text.c_str(),
                  windows_.size(), changed ? ", monitors read again" : "");
    // The windows may have been moved off their monitors: put back by the
    // reconcile below, if these are the monitors they were kept on.
    places_moved_ = keep_places_ && !places_.empty();
    // Told either way: a monitor back has a bar whose rows were not kept up
    // while it was gone (tasks.cpp refresh_all).
    notify();
    if (displays_)
        displays_();
    schedule_full(kDebounceMs);
}

void WindowTracker::set_unseen(bool locked, bool display_off)
{
    const bool was = locked_ || display_off_;
    const bool now = locked || display_off;
    if (display_off != display_off_)
        dil::log_info("winzee", "tracker: the displays are %s", display_off ? "off" : "on");
    locked_      = locked;
    display_off_ = display_off;
    if (now == was || !sink_)
        return;
    // Out of sight: the windows are where their user left them, and the
    // monitors are still all there (they go later, if they do).
    if (now && keep_places_)
    {
        places_.remember(handles(), true);
        places_moved_ = false;
    }
    if (!now)
        schedule_full(kDebounceMs);   // whatever the events missed meanwhile
    if (lock_)
        lock_(now);
    // The clock read again as the bars come back.
    if (!now && language_)
        language_(false);
}

std::vector<HWND> WindowTracker::handles() const
{
    std::vector<HWND> out;
    out.reserve(windows_.size());
    for (const auto& w : windows_)
        out.push_back(w.hwnd);
    return out;
}

void WindowTracker::set_keep_places(bool on)
{
    keep_places_  = on;
    places_moved_ = false;
    if (on && sink_ && !locked_ && !display_off_)
        places_.remember(handles());
    else
        places_.clear();
}

// After a reconcile (`full`: of every window; else of `read`). Three states:
// - the displays changed since the places were kept: the windows are put back
//   once the monitors are the ones kept again -- also while out of sight, when
//   the monitors usually come and go (and nobody sees the windows move). The
//   reconcile runs a moment after the last display change, and again after
//   the unlock: what an app or Windows moved after the first is caught then;
// - out of sight otherwise: nothing (what was kept as they went stands);
// - in sight: the places follow the windows, all of them on a full reconcile
//   and the ones an event named otherwise. A window snapped or maximized by
//   the keyboard tells no event the tracker listens to: its place is read as
//   it leaves the front (set_active), and as the bars go out of sight.
void WindowTracker::keep_places(bool full, const std::vector<HWND>& read)
{
    if (!keep_places_)
        return;
    if (places_moved_)
    {
        if (full && places_.layout_is_back())
        {
            places_.put_back();
            places_moved_ = false;
        }
        return;
    }
    if (locked_ || display_off_)
        return;
    if (full)
        places_.remember(handles());
    else
        places_.note(read);
}

void WindowTracker::schedule(HWND hwnd, UINT ms)
{
    if (hwnd)
        dirty_.insert(hwnd);
    arm(ms);
}

void WindowTracker::schedule_full(UINT ms)
{
    full_due_ = true;
    arm(ms);
}

void WindowTracker::arm(UINT ms)
{
    if (!sink_)
        return;
    // Set already: only brought forward. A look due after a window's grace
    // (kStaleGraceMs / 2) held back a display change's, or a moved window's.
    const ULONGLONG at = ::GetTickCount64() + ms;
    if (due_ && due_at_ <= at)
        return;
    due_    = true;
    due_at_ = at;
    ::SetTimer(sink_, kTimerReconcile, ms, nullptr);
}

void WindowTracker::notify()
{
    if (changed_)
        changed_();
}

LRESULT CALLBACK WindowTracker::sink_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    WindowTracker& t = instance();
    if (t.shell_msg_ && msg == t.shell_msg_)
    {
        t.on_shell_message(wp, reinterpret_cast<HWND>(lp));
        return 0;
    }
    if (msg == WM_DISPLAYCHANGE)
        t.displays_changed("displays changed");
    else if (msg == WM_POWERBROADCAST && (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND))
    {
        t.displays_changed(wp == PBT_APMRESUMEAUTOMATIC ? "woke up" : "woke up (user)");
        // The clock read again at once: a window switch no longer reads it
        // every time (it did, and so made up for a tick late after a sleep).
        if (t.language_)
            t.language_(false);
    }
    else if (msg == WM_WTSSESSION_CHANGE && wp == WTS_SESSION_LOCK)
        t.set_unseen(true, t.display_off_);
    else if (msg == WM_WTSSESSION_CHANGE && wp == WTS_SESSION_UNLOCK)
    {
        t.displays_changed("session unlocked");   // reconciles once it settles
        t.set_unseen(false, t.display_off_);
        // The window in front read again (OpenTaskbar's ResyncForeground):
        // the secure desktop's LogonUI was the last foreground it heard of,
        // and no foreground event need come for the window that is in front
        // again -- its button was left unlit.
        t.front_event(nullptr, "session unlocked");
    }
    else if (msg == WM_POWERBROADCAST && wp == PBT_POWERSETTINGCHANGE && lp)
    {
        const auto* ps = reinterpret_cast<const POWERBROADCAST_SETTING*>(lp);
        if (ps->PowerSetting == kDisplayState && ps->DataLength >= sizeof(DWORD))
        {
            // 0 off, 1 on, 2 dimmed (still seen).
            const DWORD state = *reinterpret_cast<const DWORD*>(ps->Data);
            t.set_unseen(t.locked_, state == 0);
        }
        return TRUE;
    }
    else if (msg == WM_ENDSESSION && wp && t.ending_)
        t.ending_();   // (wp 0: an app refused, and the session goes on)
    else if (msg == WM_TIMECHANGE && t.language_)
        t.language_(false);   // the system's time was set: the clock is read again with it
    else if (t.colors_ && (msg == WM_DWMCOLORIZATIONCOLORCHANGED ||
                           (msg == WM_SETTINGCHANGE && lp &&
                            wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0)))
        t.colors_();     // Windows' accent colour, or its light or dark mode
    if (msg == WM_TIMER)
    {
        // Fired inside a reconcile's own wait: left for its next firing.
        if (t.reconciling_ && wp == kTimerReconcile)
            return 0;
        if (wp == kTimerReconcile)
        {
            ::KillTimer(hwnd, kTimerReconcile);
            t.due_ = false;
            // Pending: windows in their grace, looked at again then (they
            // are in stale_since_, which every reconcile reads).
            if (t.reconcile())
                t.arm(kStaleGraceMs / 2);   // a grace period to settle
            return 0;
        }
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

void CALLBACK WindowTracker::win_event(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG obj, LONG child, DWORD, DWORD)
{
    // Whole top-level windows only; this runs for every object system-wide.
    if (!hwnd || obj != OBJID_WINDOW || child != CHILDID_SELF)
        return;
    if (event != EVENT_OBJECT_DESTROY && ::GetAncestor(hwnd, GA_ROOT) != hwnd)
        return;
    instance().on_win_event(event, hwnd);
}

} // namespace engine
} // namespace wz
