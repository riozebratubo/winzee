// The DLL's half of the link with winzee_shell.exe. See link.h.
//
// Everything below runs on the link thread, except Start().

#include "link.h"
#include "hooks.h"
#include "location.h"
#include "network_icon.h"
#include "notification_center.h"
#include "taskbar.h"
#include "taskband.h"
#include "tray.h"
#include "winzee/ipc.h"

#include <objbase.h>
#include <shellapi.h>
#include <shlobj_core.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

extern HMODULE g_hModule;

namespace winzee::link {
namespace {

constexpr UINT kMsgSendWelcome     = WM_APP + 1;   // answer a Hello, after its WM_COPYDATA returned
constexpr UINT kMsgTaskbarApplied  = WM_APP + 2;   // from the primary bar: wParam 1 hidden, 0 shown
constexpr UINT kMsgTray            = WM_APP + 3;   // from the tray window: lParam a tray::Posted
constexpr UINT kMsgShowApps        = WM_APP + 4;   // from the keyboard hook: the Win key alone
constexpr UINT kMsgTaskband        = WM_APP + 5;   // from the task band: lParam a taskband::Posted
constexpr UINT kMsgWinKey          = WM_APP + 6;   // from the tray's WM_HOTKEY: Win+digit, Win+T or Win+N, wParam the key;
                                                   // from the keyboard hook: VK_LWIN, Win let go after a Win+T
constexpr UINT kMsgNetworkIcon     = WM_APP + 7;   // Windows' network icon changed (network_icon.cpp)
constexpr UINT kMsgWindowGone      = WM_APP + 8;   // the shell saw a window destroyed: wParam the window
constexpr UINT kMsgTaskTab         = WM_APP + 9;   // from the task band: wParam the window, lParam 1 AddTab, 0 DeleteTab
constexpr UINT kMsgTrayMade        = WM_APP + 10;  // from the CreateWindowExW hook: Shell_TrayWnd was made (wakes the wait)
constexpr UINT kMsgNote            = WM_APP + 11;  // from any thread (PostNote): lParam an IpcDllNote for shell.log
constexpr UINT_PTR kTimerTaskbandFlush = 1;      // progress steps held back (taskband::Flush)
constexpr UINT_PTR kTimerTrayFlush     = 2;      // tray icon changes held back (tray::Flush)
constexpr UINT_PTR kTimerResend        = 3;      // the link's own records whose send failed (Resend)
constexpr UINT     kResendMs           = 500;
constexpr ULONG_PTR kInjected      = wz::kIpcInjectedInput;   // input winzee injected, let through
constexpr ULONGLONG kTrayRebroadcastMs = 2'000;    // a late winzee: TaskbarCreated this long after the tray

constexpr ULONGLONG kTrayWaitMs      = 60'000;   // how long to wait for Shell_TrayWnd before starting anyway
constexpr ULONGLONG kRelaunchDelayMs = 1'000;    // after a death, before the next start
constexpr ULONGLONG kRestartDelayMs  = 300;      // after a "Restart winzee" (Bye relaunch=1)
constexpr ULONGLONG kBarsUpWithinMs  = 20'000;   // a restarted shell that hid nothing by then: show Windows' bar
constexpr ULONGLONG kDeathWindowMs   = 60'000;
constexpr size_t    kDeathLimit      = 3;

std::atomic<HWND> g_wnd{ nullptr };   // ours (PostTray reads it from the tray's thread)
ULONGLONG g_broadcastAt = 0;     // GetTickCount64 to broadcast TaskbarCreated at, 0: none due
HHOOK     g_keys        = nullptr;   // the Win key hook
bool      g_winDown     = false;     // a Win key is held
bool      g_winUsed     = false;     // ...and something was pressed with it (Win+E): not the menu
// Win+T pressed while this Win is held: its release is told to the shell.
// Set on the link thread, taken on the key thread (whoever takes it posts).
std::atomic<bool> g_winT{ false };
// Keys whose press the hook took (Ctrl+Esc's Esc): their release is taken
// too. It reached the app in front alone -- a key-up with no key-down, which
// some apps (games, remote desktops) act on.
bool  g_tookPress[256] = {};
DWORD g_tookEscAt      = 0;   // the last Esc press taken (KBDLLHOOKSTRUCT::time)
// A key held repeats within this of the press before it (Windows' longest
// first delay is 1 s).
constexpr DWORD kKeyRepeatMs = 1'200;

// Which of winzee's shortcuts are on (IpcShortcuts, from the shell's
// settings): written on the link thread, read on the tray's and the
// desktop's too. All on until the shell says.
std::atomic<uint32_t> g_keysOn{ wz::kIpcKeysAll };

// A Win+T walk whose Win release this hook never saw (KeyHook): over, and
// the shell told so -- its outline goes, no window is switched to.
void DropStaleWinT()
{
    if (g_winT.exchange(false))
        PostMessageW(g_wnd, kMsgWinKey, VK_LWIN, static_cast<LPARAM>(wz::kIpcWinKeyCancel));
}
// A Win shortcut the shell said it is about to send for Windows itself
// (IpcPassWinKey): the key, and when it said so. The next such WM_HOTKEY,
// if it comes within kPassWinKeyMs, is Explorer's. Written on the link
// thread, taken on the tray window's.
std::atomic<UINT>      g_passVk{ 0 };
std::atomic<ULONGLONG> g_passAt{ 0 };
constexpr ULONGLONG    kPassWinKeyMs = 2'000;
// The shell's link window, from its last record. Written on the link thread;
// read from Explorer's desktop thread too (ShellUp).
std::atomic<HWND> g_shell{ nullptr };
HANDLE    g_proc    = nullptr;   // the shell's process, watched
DWORD     g_pid     = 0;
uint32_t  g_seq     = 0;
bool      g_off     = false;     // given up, or the shell ended on purpose: no relaunch until a Hello
bool      g_restart = false;     // the shell said Bye relaunch=1: its exit is not a death
bool      g_showOnExit = false;  // the shell said Bye relaunch=0: Windows' bar back when it has gone
ULONGLONG g_launchAt     = 0;    // GetTickCount64 to start the shell at, 0: none due
ULONGLONG g_barsDeadline = 0;    // GetTickCount64 by which a BarsUp is due, 0: none
std::deque<ULONGLONG> g_deaths;

void Log(const wchar_t* fmt, ...)
{
    // One line in one call: a listener sees each call as a line of its own,
    // and a split one lost its text to a "[winzee]" filter.
    static constexpr wchar_t kPrefix[] = L"[winzee] link: ";
    constexpr size_t         kPre      = _countof(kPrefix) - 1;
    wchar_t buf[384];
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

bool LaunchEnabled() { return wz::ReadRegDword(wz::kRegLaunchShell, 1) != 0; }

// Its size asked first: a path longer than a fixed buffer (520 characters
// before) failed the read, and was logged as "no ShellPath" -- no shell, and
// the wrong reason.
std::wstring ShellPath()
{
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, wz::kRegRoot, wz::kRegShellPath, RRF_RT_REG_SZ, nullptr, nullptr, &size)
            != ERROR_SUCCESS ||
        size < sizeof(wchar_t))
        return {};
    std::wstring buf(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, wz::kRegRoot, wz::kRegShellPath, RRF_RT_REG_SZ, nullptr, buf.data(), &size)
        != ERROR_SUCCESS)
        return {};
    buf.resize(wcsnlen(buf.c_str(), buf.size()));
    return buf;
}

bool TrayExists()
{
    HWND  tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    DWORD pid  = 0;
    if (tray)
        GetWindowThreadProcessId(tray, &pid);
    return pid == GetCurrentProcessId();
}

// False when the shell is there and the record did not reach it.
bool Send(wz::IpcKind kind, const void* body, uint32_t size)
{
    HWND shell = g_shell.load();
    if (!shell || !IsWindow(shell)) {
        shell = FindWindowExW(HWND_MESSAGE, nullptr, wz::kIpcShellClass, nullptr);
        g_shell.store(shell);
    }
    if (!shell)
        return true;   // no shell yet: it asks for everything with its Hello
    if (wz::IpcSend(shell, g_wnd, kind, ++g_seq, body, size))
        return true;
    Log(L"send %u failed (%lu)", static_cast<unsigned>(kind), GetLastError());
    return false;
}

// The link's own records whose send failed (the shell busy past the send's
// timeout, or hung): an app's AddTab or DeleteTab, Windows' network icon.
// Sent again on kTimerResend; lost before until the next Hello.
std::vector<wz::IpcTaskTab> g_tabsOwed;
bool                        g_networkOwed = false;
// The answer to a Hello, when its send failed: the whole of it (the Welcome
// and the snapshot after it) goes again. Lost, the shell stayed unconnected
// -- no button or icon places told, Win keys passed on to nobody -- until a
// new Hello, which only a new winzee.dll or shell asks for.
bool                        g_welcomeOwed = false;
// DllHello to a shell from before this Explorer, when its send failed (the
// shell busy past the timeout, or hung): the shell says Hello only when asked
// or as it starts, so one lost left the two unconnected until either ended --
// no icons, no places, and Windows' own taskbar back beside the bars.
// Until its Hello comes.
bool                        g_dllHelloOwed = false;
// Resends in a row with something still owed: each waits longer than the one
// before (RetryGap, as the tray's and the task band's). Every 500 ms, each
// waiting out its send's 2 s, a shell that hung kept this thread -- the Win
// key's menu, the taskbar's news -- busy most of the time.
int                         g_resends     = 0;

UINT ResendMs()
{
    const ULONGLONG gap = RetryGap(g_resends);
    return gap > kResendMs ? static_cast<UINT>(gap) : kResendMs;
}

void Resend(HWND hwnd)
{
    ++g_resends;   // none once a Welcome, or everything owed, got through
    if (g_dllHelloOwed) {
        // First: nothing else owed is of use to a shell that does not know
        // this DLL yet (its Hello is answered with all of it).
        g_dllHelloOwed = !Send(wz::IpcKind::DllHello, nullptr, 0);
        if (g_dllHelloOwed) {
            SetTimer(hwnd, kTimerResend, ResendMs(), nullptr);
            return;
        }
    }
    if (g_welcomeOwed) {
        // Tried again whole, with what else is owed behind it; owed again if
        // it fails.
        g_welcomeOwed = false;
        KillTimer(hwnd, kTimerResend);
        if (!g_tabsOwed.empty() || g_networkOwed)
            SetTimer(hwnd, kTimerResend, ResendMs(), nullptr);
        PostMessageW(hwnd, kMsgSendWelcome, 0, 0);
        return;
    }
    for (auto it = g_tabsOwed.begin(); it != g_tabsOwed.end();)
        it = Send(wz::IpcKind::TaskTab, &*it, sizeof *it) ? g_tabsOwed.erase(it) : g_tabsOwed.end();
    if (g_networkOwed && g_tabsOwed.empty())   // (one refused: not each waiting out its own timeout)
        g_networkOwed = !network_icon::Send();
    if (!g_tabsOwed.empty() || g_networkOwed) {
        SetTimer(hwnd, kTimerResend, ResendMs(), nullptr);
    } else {
        g_resends = 0;
        KillTimer(hwnd, kTimerResend);
    }
}

// The tray's and the task band's records not sent yet (held back, or a send
// that failed): their flush timers set, so they go.
void ArmFlushes(HWND hwnd)
{
    if (tray::Pending())
        SetTimer(hwnd, kTimerTrayFlush, tray::kFlushMs, nullptr);
    if (taskband::Pending())
        SetTimer(hwnd, kTimerTaskbandFlush, taskband::kFlushMs, nullptr);
}

void Unwatch()
{
    if (g_proc)
        CloseHandle(g_proc);
    g_proc = nullptr;
    g_pid  = 0;
}

void Watch(DWORD pid)
{
    if (pid == g_pid && g_proc)
        return;
    Unwatch();
    g_proc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (g_proc)
        g_pid = pid;
    else
        Log(L"cannot watch shell pid %lu (%lu)", pid, GetLastError());
}

void Launch()
{
    std::wstring path = ShellPath();
    if (path.empty()) {
        Log(L"no ShellPath in HKCU\\Software\\Winzee: not starting the shell (winzee_install --install writes it)");
        // Nobody brings the bars back: Windows' own in sight again, as after a
        // start that failed (below). It stayed hidden, with no bar at all.
        if (taskbar::Wanted())
            taskbar::SetWanted(false);
        return;
    }
    std::wstring dir = path.substr(0, path.find_last_of(L'\\'));
    std::wstring cmd = L"\"" + path + L"\"";

    STARTUPINFOW        si{ sizeof si };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(path.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
        Log(L"starting %s failed (%lu)", path.c_str(), GetLastError());
        if (taskbar::Wanted())
            taskbar::SetWanted(false);
        return;
    }
    CloseHandle(pi.hThread);
    Unwatch();
    g_proc = pi.hProcess;
    g_pid  = pi.dwProcessId;
    Log(L"started the shell, pid %lu", g_pid);
    // Windows' bar is still hidden from the shell before: the new one has
    // this long to bring its own up.
    if (taskbar::Wanted())
        g_barsDeadline = GetTickCount64() + kBarsUpWithinMs;
}

void OnShellExit()
{
    DWORD code = 0;
    GetExitCodeProcess(g_proc, &code);
    Log(L"shell pid %lu ended (code %lu)", g_pid, code);
    Unwatch();
    g_shell = nullptr;

    if (g_restart) {
        g_restart  = false;
        g_launchAt = GetTickCount64() + kRestartDelayMs;
        return;
    }
    if (g_showOnExit) {
        g_showOnExit = false;
        taskbar::SetWanted(false);
        return;
    }
    if (g_off)
        return;

    const ULONGLONG now = GetTickCount64();
    g_deaths.push_back(now);
    while (!g_deaths.empty() && now - g_deaths.front() > kDeathWindowMs)
        g_deaths.pop_front();

    if (g_deaths.size() >= kDeathLimit) {
        Log(L"the shell died %zu times within a minute: giving up until Explorer restarts", g_deaths.size());
        g_off = true;
        taskbar::SetWanted(false);
        return;
    }
    if (!LaunchEnabled()) {
        taskbar::SetWanted(false);   // a shell started by hand: nobody brings it back
        return;
    }
    g_launchAt = now + kRelaunchDelayMs;
}

// The crash guard: Explorer has lived kStableAfterMs with winzee in it
// (counted from the link thread's main loop). 0: reset already, or not due yet.
ULONGLONG g_stableAt = 0;

void Tick()
{
    const ULONGLONG now = GetTickCount64();
    if (g_stableAt && now >= g_stableAt) {
        g_stableAt = 0;
        wz::WriteRegDword(wz::kRegBootCount, 0);
        Log(L"crash guard reset: stable");
    }

    if (g_launchAt && now >= g_launchAt) {
        g_launchAt = 0;
        if (!g_proc)
            Launch();
    }
    if (g_broadcastAt && now >= g_broadcastAt) {
        g_broadcastAt = 0;
        // The tray was there before winzee: apps that added their icons then
        // add them again, and the tray window's subclass sees them this time.
        Log(L"broadcasting TaskbarCreated (winzee came after the tray)");
        SendNotifyMessageW(HWND_BROADCAST, RegisterWindowMessageW(L"TaskbarCreated"), 0, 0);
    }
    if (g_barsDeadline && now >= g_barsDeadline) {
        g_barsDeadline = 0;
        if (taskbar::Wanted()) {
            Log(L"the shell brought no bars up in time: showing Windows' taskbar");
            taskbar::SetWanted(false);
        }
    }
}

// Whether `from` is a shell's link window, in process `pid` (0: any).
bool IsShellLink(HWND from, DWORD pid)
{
    wchar_t cls[64] = {};
    DWORD   owner   = 0;
    return from && IsWindow(from) && GetClassNameW(from, cls, _countof(cls)) &&
           wcscmp(cls, wz::kIpcShellClass) == 0 && GetWindowThreadProcessId(from, &owner) &&
           (!pid || owner == pid);
}

// Who may send: a Hello from a shell's link window in the process it names
// (the shell then is that window), every other record from the shell's
// window alone. It took any sender's word before -- any window could become
// "the shell" (its records went there) and have any process watched as it.
// Not a security boundary (a WM_COPYDATA says nothing of who sent it, and
// only this user's processes at this level can send one): garbled or stray
// records are kept out.
bool SenderOk(HWND from, const wz::IpcHeader& h, const BYTE* body, uint32_t size)
{
    if (static_cast<wz::IpcKind>(h.kind) == wz::IpcKind::Hello)
        return IsShellLink(from, wz::IpcBody<wz::IpcHello>(body, size).pid);
    HWND shell = g_shell.load();
    if (!shell || !IsWindow(shell)) {
        // No Hello since this DLL started (Send looks the shell up the same way).
        shell = FindWindowExW(HWND_MESSAGE, nullptr, wz::kIpcShellClass, nullptr);
        g_shell.store(shell);
    }
    return from && from == shell;
}

// False for a record refused (WM_COPYDATA's answer: the sender's IpcSend says
// it was not taken, as the shell's own link answers).
bool OnRecord(HWND from, const wz::IpcHeader& h, const BYTE* body, uint32_t size)
{
    if (!SenderOk(from, h, body, size)) {
        Log(L"record %u from %p refused: not the shell's link window", h.kind, from);
        return false;
    }
    g_shell = from;
    switch (static_cast<wz::IpcKind>(h.kind)) {
    case wz::IpcKind::Hello: {
        auto hello = wz::IpcBody<wz::IpcHello>(body, size);
        Log(L"Hello from pid %lu", hello.pid);
        g_off          = false;   // a shell started after a give-up or an Exit: winzee is on again
        g_showOnExit   = false;
        g_dllHelloOwed = false;   // what it asks for is here
        // Another shell than the one that said "restart" (started by hand
        // before that one had gone): its own end is no restart. Left set, an
        // Exit of this one started it again instead.
        if (hello.pid != g_pid)
            g_restart = false;
        Watch(hello.pid);
        tray::SetRects({});   // a new shell's bar: its places come from it
        taskband::SetRects({});
        PostMessageW(g_wnd, kMsgSendWelcome, 0, 0);
        break;
    }
    case wz::IpcKind::BarsUp: {
        auto up = wz::IpcBody<wz::IpcBarsUp>(body, size);
        Log(L"BarsUp: %u bar(s)", up.bars);
        g_barsDeadline = 0;
        if (taskbar::Enabled() && !g_off)
            taskbar::SetWanted(true);   // the primary bar posts kMsgTaskbarApplied when done
        else
            PostMessageW(g_wnd, kMsgTaskbarApplied, 0, 0);
        break;
    }
    case wz::IpcKind::Bye: {
        auto bye = wz::IpcBody<wz::IpcBye>(body, size);
        Log(L"Bye (%s)", bye.relaunch ? L"restart" : L"winzee off");
        if (bye.relaunch) {
            g_restart = true;   // Windows' bar stays hidden for the next one
        } else {
            // Windows' bar comes back once the shell has gone (OnShellExit):
            // restored while winzee's bars were still undocking, Explorer kept
            // its auto-hide on (found: Exit left no taskbar).
            g_off     = true;
            g_showOnExit = true;
        }
        break;
    }
    case wz::IpcKind::FlyoutEdge: {
        auto fe = wz::IpcBody<wz::IpcFlyoutEdge>(body, size);
        notification_center::SetWindowsCalendar(fe.ownCalendar == 0);
        location::SetEdge(fe.edge == wz::kIpcNoEdge ? location::kNoEdge : fe.edge);
        break;
    }
    case wz::IpcKind::TaskRects: {
        auto rects = wz::IpcBody<wz::IpcTaskRects>(body, size);
        taskband::SetRects(rects);
        break;
    }
    case wz::IpcKind::TrayRects: {
        auto rects = wz::IpcBody<wz::IpcTrayRects>(body, size);
        tray::SetRects(rects);
        break;
    }
    case wz::IpcKind::OpenFolder: {
        // On a thread of its own (ShellExecute wants an STA and may take a
        // while), here in the shell's Explorer: no explorer.exe is started.
        struct Open {
            wz::IpcOpenFolder rec;
            uint64_t          placeStamp;   // its placement request (RequestFolderPlace), 0 none
        };
        auto* open = new Open{ wz::IpcBody<wz::IpcOpenFolder>(body, size), 0 };
        open->rec.path[_countof(open->rec.path) - 1] = L'\0';
        Log(L"OpenFolder %s%s", open->rec.path, open->rec.place ? L" (placed)" : L"");
        // The monitor the shell asked for: the folder window this open makes
        // is made there (hooks.cpp), in this same Explorer.
        if (open->rec.place) {
            const auto& r = open->rec;
            open->placeStamp = RequestFolderPlace(RECT{ r.monitor[0], r.monitor[1], r.monitor[2], r.monitor[3] },
                                                  RECT{ r.work[0], r.work[1], r.work[2], r.work[3] });
        }
        HANDLE t = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
            auto* o = static_cast<Open*>(p);
            const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            // A new window each time: "open" on a folder some window already
            // shows only brings that window forward (the second click on a
            // pinned Explorer opened nothing). Folder's own
            // "opennewwindow" verb -- Explorer's "Open in new window" -- makes
            // one, on the asked monitor too (the placement request above). By
            // the item's ID list, so a shell name ("shell:::{...}" Home, "This
            // PC") finds the Folder verbs as a path does.
            bool             opened = false;
            PIDLIST_ABSOLUTE pidl   = nullptr;
            if (SUCCEEDED(SHParseDisplayName(o->rec.path, nullptr, &pidl, 0, nullptr)) && pidl) {
                SHELLEXECUTEINFOW sei{ sizeof sei };
                sei.fMask    = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | SEE_MASK_IDLIST | SEE_MASK_INVOKEIDLIST;
                sei.lpVerb   = L"opennewwindow";
                sei.lpIDList = pidl;
                sei.nShow    = SW_SHOWNORMAL;
                opened       = ShellExecuteExW(&sei) != FALSE;
                if (!opened)
                    Log(L"OpenFolder: opennewwindow failed (%lu), opening it plainly", GetLastError());
                CoTaskMemFree(pidl);
            }
            // Not parsed, or no such verb there: the plain open, as before.
            if (!opened) {
                SHELLEXECUTEINFOW sei{ sizeof sei };
                sei.fMask  = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
                sei.lpVerb = L"open";
                sei.lpFile = o->rec.path;
                sei.nShow  = SW_SHOWNORMAL;
                if (!ShellExecuteExW(&sei))
                    Log(L"OpenFolder failed (%lu)", GetLastError());
            }
            if (SUCCEEDED(co))
                CoUninitialize();
            // The open has returned: its window takes the placement request
            // shortly, or the request runs out by itself (hooks.cpp) -- no
            // thread kept asleep here to take it back.
            FolderOpenReturned(o->placeStamp);
            delete o;
            return 0;
        }, open, 0, nullptr);
        if (t)
            CloseHandle(t);
        else
            delete open;
        break;
    }
    case wz::IpcKind::PassWinKey: {
        auto pass = wz::IpcBody<wz::IpcPassWinKey>(body, size);
        g_passAt.store(GetTickCount64());
        g_passVk.store(pass.vk);
        break;
    }
    case wz::IpcKind::Shortcuts: {
        const auto keys = wz::IpcBody<wz::IpcShortcuts>(body, size);
        if (keys.on != g_keysOn.load())
            Log(L"shortcuts on: 0x%02X", keys.on);
        g_keysOn.store(keys.on & wz::kIpcKeysAll);
        break;
    }
    case wz::IpcKind::WindowGone: {
        // The shell saw the window destroyed: what it left here goes now,
        // instead of being looked for on a timer.
        // Forgetting it tells the shell (the "gone" records): after this
        // WM_COPYDATA has returned, as every answer is.
        auto gone = wz::IpcBody<wz::IpcWindowGone>(body, size);
        PostMessageW(g_wnd, kMsgWindowGone, gone.hwnd, 0);
        break;
    }
    default:
        Log(L"unknown record %u", h.kind);   // a later shell's: taken, and passed over
        break;
    }
    return true;
}

// A hidden top-level window of the link thread's, for broadcasts (a
// message-only window gets none): Explorer's own TaskbarCreated. Seen while
// the tray's subclass is in place, every app's icons came to winzee with it,
// and the second broadcast g_broadcastAt holds is not needed -- it had every
// app add its icons again, a second load seconds long, during which apps
// talking to Explorer waited.
UINT g_taskbarCreated = 0;

LRESULT CALLBACK BroadcastProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == g_taskbarCreated && g_taskbarCreated) {
        if (g_broadcastAt) {
            if (taskbar::TrayAdopted()) {
                g_broadcastAt = 0;
                Log(L"Explorer broadcast TaskbarCreated with the tray adopted: no second broadcast");
            } else {
                Log(L"Explorer broadcast TaskbarCreated before the tray was adopted: winzee's follows");
            }
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void ListenForBroadcasts()
{
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW wc{};
    wc.lpfnWndProc   = &BroadcastProc;
    wc.hInstance     = g_hModule;
    wc.lpszClassName = L"winzee.broadcasts";
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                             g_hModule, nullptr);
    if (!w)
        Log(L"no broadcast window (%lu): TaskbarCreated is always sent again", GetLastError());
    else   // let through by UIPI from any sender's integrity level
        ChangeWindowMessageFilterEx(w, g_taskbarCreated, MSGFLT_ALLOW, nullptr);
}

// The keyboard hook (KeyHook, below), there or not: always while the hook
// has the Start key (StartFromDesktop off), else only from a Win+T to Win's
// release. Link thread.
void EnsureKeyHook();
void DropKeyHook();

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_COPYDATA: {
        wz::IpcHeader h;
        const BYTE*   body = nullptr;
        uint32_t      size = 0;
        if (!wz::IpcRead(lp, h, body, size))
            return FALSE;
        return OnRecord(reinterpret_cast<HWND>(wp), h, body, size) ? TRUE : FALSE;
    }
    case kMsgTrayMade:
        return 0;   // only wakes the wait for the tray (ThreadProc)
    case kMsgNote: {
        auto* note = reinterpret_cast<wz::IpcDllNote*>(lp);
        Send(wz::IpcKind::DllNote, note, sizeof *note);   // no shell yet: only the debug output had it
        delete note;
        return 0;
    }
    case kMsgSendWelcome: {
        wz::IpcWelcome w;
        w.pid           = GetCurrentProcessId();
        w.taskbarHidden = taskbar::Wanted() ? 1u : 0u;
        w.hideEnabled   = taskbar::Enabled() ? 1u : 0u;
        w.networkIcon   = network_icon::Available() ? 1u : 0u;
        if (!Send(wz::IpcKind::Welcome, &w, sizeof w)) {
            // Not reached (the shell busy past the send's timeout): the
            // Welcome and its snapshot together, again on kTimerResend --
            // not the snapshot now as well, which the retry sends whole
            // (each record a send that would likely wait out its timeout too).
            g_welcomeOwed = true;
            SetTimer(hwnd, kTimerResend, ResendMs(), nullptr);
            return 0;
        }
        g_welcomeOwed = false;
        g_resends     = 0;   // it answers: what is owed next starts over
        // The hooks' state, in each shell's log (hooks.h HooksNote).
        if (const wchar_t* hooks = HooksNote(); hooks[0]) {
            wz::IpcDllNote note;
            wcsncpy_s(note.text, hooks, _TRUNCATE);
            Send(wz::IpcKind::DllNote, &note, sizeof note);
        }
        // The snapshot, without what windows that died while no shell was
        // there to say so left behind (with a shell, it says: WindowGone).
        tray::DropDead();
        taskband::DropDead();
        tray::SendAll();
        taskband::SendAll();
        if (!network_icon::Send()) {
            g_networkOwed = true;
            SetTimer(hwnd, kTimerResend, ResendMs(), nullptr);
        }
        ArmFlushes(hwnd);   // what did not get through goes again
        return 0;
    }
    case kMsgNetworkIcon:
        if (!network_icon::OnChanged()) {
            g_networkOwed = true;
            SetTimer(hwnd, kTimerResend, ResendMs(), nullptr);
        }
        return 0;
    case kMsgWindowGone:
        tray::DropWindow(static_cast<DWORD>(wp));
        taskband::DropWindow(static_cast<DWORD>(wp));
        ArmFlushes(hwnd);
        return 0;
    case kMsgTray:
        if (tray::Apply(lp))
            SetTimer(hwnd, kTimerTrayFlush, tray::kFlushMs, nullptr);
        return 0;
    case kMsgTaskband:
        if (taskband::Apply(lp))
            SetTimer(hwnd, kTimerTaskbandFlush, taskband::kFlushMs, nullptr);
        return 0;
    case WM_TIMER:
        if (wp == kTimerTaskbandFlush) {
            KillTimer(hwnd, kTimerTaskbandFlush);
            if (taskband::Flush())
                SetTimer(hwnd, kTimerTaskbandFlush, taskband::kFlushMs, nullptr);
            return 0;
        }
        if (wp == kTimerTrayFlush) {
            KillTimer(hwnd, kTimerTrayFlush);
            if (tray::Flush())
                SetTimer(hwnd, kTimerTrayFlush, tray::kFlushMs, nullptr);
            return 0;
        }
        if (wp == kTimerResend) {
            Resend(hwnd);
            return 0;
        }
        break;
    case kMsgTaskTab: {
        wz::IpcTaskTab tab;
        tab.hwnd  = static_cast<uint32_t>(wp);
        tab.added = lp ? 1u : 0u;
        // In order: one owed already goes first (Resend, its timer set), this
        // one after it -- the timer not set again, which put the resend off.
        const bool waiting = !g_tabsOwed.empty();
        if (waiting || !Send(wz::IpcKind::TaskTab, &tab, sizeof tab)) {
            g_tabsOwed.push_back(tab);
            if (!waiting)
                SetTimer(hwnd, kTimerResend, ResendMs(), nullptr);
        }
        return 0;
    }
    case kMsgWinKey: {
        // Win+B: the shell's bar takes the keyboard, which needs the
        // foreground -- Explorer had the key, and can give it.
        if (wp == 'B' && g_pid)
            AllowSetForegroundWindow(g_pid);
        wz::IpcWinKey key;
        key.vk   = static_cast<uint32_t>(wp);
        key.mods = static_cast<uint32_t>(lp);
        Send(wz::IpcKind::WinKey, &key, sizeof key);
        if (wp == 'T') {
            // Win+T: the shell is told when Win is let go (it then switches
            // to the button the outline is on). The keyboard hook sees the
            // release; with StartFromDesktop it is there only from here to
            // that release. Let go already, before this was handled: told now.
            // (The key thread looks again once its hook is in: a release
            // between this look and then is caught there.)
            g_winT = true;
            EnsureKeyHook();
            if (!(GetAsyncKeyState(VK_LWIN) & 0x8000) && !(GetAsyncKeyState(VK_RWIN) & 0x8000) && g_winT.exchange(false))
                PostMessageW(hwnd, kMsgWinKey, VK_LWIN, 0);
        } else if (wp == VK_LWIN && taskbar::StartFromDesktop()) {
            DropKeyHook();   // the gesture is over: no hook until the next Win+T
        }
        return 0;
    }
    case kMsgShowApps: {
        // On the monitor of the window in front, as Windows' Start opens;
        // the shell may take the foreground (Explorer can give it).
        if (g_pid)
            AllowSetForegroundWindow(g_pid);
        HWND        fg  = GetForegroundWindow();
        HMONITOR    mon = MonitorFromWindow(fg ? fg : GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{ sizeof mi };
        GetMonitorInfoW(mon, &mi);
        wz::IpcShowApps s;
        s.x = (mi.rcWork.left + mi.rcWork.right) / 2;
        s.y = (mi.rcWork.top + mi.rcWork.bottom) / 2;
        Send(wz::IpcKind::ShowApps, &s, sizeof s);
        return 0;
    }
    case kMsgTaskbarApplied: {
        // Hidden and auto-hidden now: Explorer's taskbar can move to winzee's
        // edge without taking a strip of the screen (location.h).
        if (wp)
            location::TaskbarHidden(true);
        wz::IpcTaskbarState s;
        s.hidden = wp ? 1u : 0u;
        Send(wz::IpcKind::TaskbarHidden, &s, sizeof s);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// The Win key alone opens winzee's apps menu instead of Windows' Start, while
// winzee's bars are up (else Windows' own Start is all there is). Pressed and
// let go with nothing between: the release is held back and sent again behind
// an unassigned key (vkE8), so Windows sees Win used as a modifier and opens
// nothing -- AutoHotkey's "mask key". Win+anything else is left alone.
//
// Win+digit, Win+T and Win+N are not taken here any more: they
// are hot keys Explorer registers on its tray window, and winzee takes them
// there, as the WM_HOTKEY they arrive as (TakeWinKey, taskbar.cpp) -- no key
// held back and none injected in their place. All this hook still does for
// them is tell the shell when Win is let go after a Win+T.
LRESULT CALLBACK KeyHook(int code, WPARAM wp, LPARAM lp)
{
    if (code != HC_ACTION)
        return CallNextHookEx(g_keys, code, wp, lp);
    const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
    if (k->dwExtraInfo == kInjected)
        return CallNextHookEx(g_keys, code, wp, lp);

    const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    const bool win  = k->vkCode == VK_LWIN || k->vkCode == VK_RWIN;
    if (!down && k->vkCode < 256 && g_tookPress[k->vkCode]) {
        g_tookPress[k->vkCode] = false;   // whether Win is still held or not
        return 1;
    }
    // Ctrl+Esc's Esc still held with Ctrl let go: its repeats are no Ctrl+Esc
    // any more, and went to the menu just opened, which an Esc closes -- their
    // release taken all the same. Taken too, for as long as they follow one
    // another; later than that it is a new press (the release went where this
    // hook could not see it: the lock screen).
    if (down && k->vkCode == VK_ESCAPE && g_tookPress[VK_ESCAPE]) {
        if (k->time - g_tookEscAt <= kKeyRepeatMs) {
            g_tookEscAt = k->time;
            return 1;
        }
        g_tookPress[VK_ESCAPE] = false;
    }
    // Ctrl+Esc opens winzee's apps menu, as it opens Windows' Start: the Esc
    // is taken (Windows never sees the pair), its release with it.
    // With StartFromDesktop neither key is touched here: Windows handles both
    // and its "open Start" is taken on the desktop's thread (taskbar.cpp).
    const bool startHere = !taskbar::StartFromDesktop();
    if (startHere && down && k->vkCode == VK_ESCAPE && !g_winDown && KeyOn(wz::kIpcKeyCtrlEsc) && taskbar::Wanted() &&
        ShellUp() &&
        (GetAsyncKeyState(VK_CONTROL) & 0x8000) && !(GetAsyncKeyState(VK_MENU) & 0x8000) &&
        !(GetAsyncKeyState(VK_SHIFT) & 0x8000)) {
        PostMessageW(g_wnd, kMsgShowApps, 0, 0);   // (the key's auto-repeat is taken above)
        g_tookPress[VK_ESCAPE] = true;
        g_tookEscAt            = k->time;
        return 1;
    }
    if (win && down) {
        // A new press: none before, or the one before was let go where this
        // hook could not see it. Win+L locks the session with Win still
        // down, and its release goes to the lock screen: g_winDown and
        // g_winUsed stayed set, so the first Win alone after unlocking was
        // not "alone" -- Windows' own Start opened, not winzee's menu -- and a
        // Win+T walk under way switched to its old button on that release.
        // Held already (an auto-repeat, the other Win
        // key) as Windows' key state has it before this press: the same one.
        const bool held = (GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000);
        if (!g_winDown || !held) {
            if (g_winDown)
                DropStaleWinT();
            g_winDown = true;
            g_winUsed = false;
        }
    } else if (win && !down) {
        const bool alone = g_winDown && !g_winUsed;
        g_winDown = false;
        // Win let go after Win+T: the shell switches to the button it is on.
        if (g_winT.exchange(false))
            PostMessageW(g_wnd, kMsgWinKey, VK_LWIN, 0);
        if (startHere && alone && KeyOn(wz::kIpcKeyWinAlone) && taskbar::Wanted() && ShellUp()) {
            INPUT in[3] = {};
            for (auto& i : in) {
                i.type           = INPUT_KEYBOARD;
                i.ki.dwExtraInfo = kInjected;
            }
            in[0].ki.wVk     = 0xE8;
            in[1].ki.wVk     = 0xE8;
            in[1].ki.dwFlags = KEYEVENTF_KEYUP;
            in[2].ki.wVk     = static_cast<WORD>(k->vkCode);
            in[2].ki.dwFlags = KEYEVENTF_KEYUP | KEYEVENTF_EXTENDEDKEY;
            // Not all of it taken (input blocked): the release that came goes
            // on as it is. Held back with none sent in its place, Win stayed
            // down for every app, and each key typed was a shortcut.
            if (SendInput(_countof(in), in, sizeof(INPUT)) == _countof(in)) {
                PostMessageW(g_wnd, kMsgShowApps, 0, 0);
                return 1;   // this release: sent again above, behind the mask key
            }
        }
    } else if (down && g_winDown && !(GetAsyncKeyState(VK_LWIN) & 0x8000) && !(GetAsyncKeyState(VK_RWIN) & 0x8000)) {
        // Win's release never came here (Win+L locks the desktop before it,
        // a UAC prompt or another hook can take it, Windows skips a hook it
        // thought slow): Win is not held, whatever g_winDown says. Without
        // this a plain T (or digit) typed later was taken as Win+T and never
        // reached the app. A Win+T walk under way ends without a switch.
        DropStaleWinT();
        g_winDown = false;
    } else if (down && g_winDown) {
        // Win+something: not the Start key alone. (Win+digit, Win+T and
        // Win+N reach winzee as Explorer's own hot keys: TakeWinKey.)
        g_winUsed = true;
    }
    return CallNextHookEx(g_keys, code, wp, lp);
}

// ---- The key thread: the keyboard hook's own
//
// A low-level hook is called on the thread that set it, and Windows drops
// (and in the end unhooks) one that keeps it waiting past
// LowLevelHooksTimeout. It was the link thread's, which also sends every
// record to the shell synchronously (up to 2 s each): a thread waiting in a
// send still takes the hook's calls, so it worked -- but nothing else may
// ever stall that thread now. Here the hook has a thread that does nothing
// else: it is set and taken down there (asked by these two messages), and
// what it finds is posted to the link window, as before.
constexpr UINT     kKeyEnsure = WM_APP + 1;
constexpr UINT     kKeyDrop   = WM_APP + 2;
std::atomic<DWORD> g_keyThread{ 0 };

DWORD WINAPI KeyThreadProc(void* ready)
{
    MSG m;
    PeekMessageW(&m, nullptr, WM_USER, WM_USER, PM_NOREMOVE);   // the thread's queue, before it says ready
    g_keyThread = GetCurrentThreadId();
    SetEvent(static_cast<HANDLE>(ready));
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (m.hwnd == nullptr && m.message == kKeyEnsure) {
            if (!g_keys) {
                g_keys = SetWindowsHookExW(WH_KEYBOARD_LL, &KeyHook, g_hModule, 0);
                if (!g_keys)
                    Log(L"no keyboard hook (%lu): the Win key opens Windows' Start", GetLastError());
            }
            // A Win+T whose Win was let go before the hook was in: told now.
            if (!(GetAsyncKeyState(VK_LWIN) & 0x8000) && !(GetAsyncKeyState(VK_RWIN) & 0x8000) && g_winT.exchange(false))
                PostMessageW(g_wnd, kMsgWinKey, VK_LWIN, 0);
            continue;
        }
        if (m.hwnd == nullptr && m.message == kKeyDrop) {
            if (g_keys) {
                UnhookWindowsHookEx(g_keys);
                g_keys    = nullptr;
                g_winDown = false;
                g_winUsed = false;
            }
            continue;
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

// The key thread, started once (link thread).
bool StartKeyThread()
{
    if (g_keyThread.load())
        return true;
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ready)
        return false;
    HANDLE t = CreateThread(nullptr, 0, &KeyThreadProc, ready, 0, nullptr);
    if (t) {
        WaitForSingleObject(ready, 5000);
        CloseHandle(t);
    } else {
        Log(L"no key thread (%lu)", GetLastError());
    }
    CloseHandle(ready);
    return g_keyThread.load() != 0;
}

void EnsureKeyHook()
{
    if (StartKeyThread())
        PostThreadMessageW(g_keyThread.load(), kKeyEnsure, 0, 0);
}

void DropKeyHook()
{
    if (const DWORD tid = g_keyThread.load())
        PostThreadMessageW(tid, kKeyDrop, 0, 0);
}

// How long the link thread may sleep: until the nearest deadline Tick
// keeps (a launch, the TaskbarCreated broadcast, the bars' time limit, the
// crash guard's reset), `also` (another deadline of the caller's, 0: none),
// or INFINITE when none is due. Messages, the keyboard hook's calls and the
// shell's process ending wake it before that.
DWORD WaitMs(ULONGLONG also = 0)
{
    ULONGLONG next = 0;
    for (ULONGLONG d : { g_launchAt, g_broadcastAt, g_barsDeadline, g_stableAt, also })
        if (d && (!next || d < next))
            next = d;
    if (!next)
        return INFINITE;
    const ULONGLONG now = GetTickCount64();
    if (next <= now)
        return 0;
    const ULONGLONG left = next - now;
    return left >= INFINITE ? INFINITE - 1 : static_cast<DWORD>(left);
}

// Waits up to `waitMs` for a message or the shell's process to end, then
// handles both.
void Pump(DWORD waitMs)
{
    const DWORD n = g_proc ? 1 : 0;
    // MWMO_INPUTAVAILABLE: also for a message that was in the queue already,
    // seen and left there by some call's own look at it (COM's and WinRT's
    // waits peek): without it only a newer one ends the wait, and with no
    // deadline due that is as long as it takes.
    DWORD r = MsgWaitForMultipleObjectsEx(n, n ? &g_proc : nullptr, waitMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    if (n && r == WAIT_OBJECT_0)
        OnShellExit();
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

DWORD WINAPI ThreadProc(void*)
{
    WNDCLASSW wc{};
    wc.lpfnWndProc   = &WndProc;
    wc.hInstance     = g_hModule;
    wc.lpszClassName = wz::kIpcDllClass;
    RegisterClassW(&wc);
    g_wnd = CreateWindowExW(0, wz::kIpcDllClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_hModule, nullptr);
    if (!g_wnd) {
        Log(L"no link window (%lu): the shell cannot connect", GetLastError());
        return 1;
    }
    taskbar::SetNotify(g_wnd, kMsgTaskbarApplied);
    // Windows' own network icon, read here in Explorer (network_icon.h).
    network_icon::Start(kMsgNetworkIcon);

    // The Win key alone and Ctrl+Esc (KeyHook) -- unless Windows' own "open
    // Start" is taken on the desktop's thread instead (StartFromDesktop):
    // then there is no keyboard hook at all, but from a Win+T to Win's release.
    if (!taskbar::StartFromDesktop())
        EnsureKeyHook();   // set on the key thread, which logs a failure

    // A tray that is there already may have icons winzee never saw added --
    // unless Explorer's own TaskbarCreated comes after its subclass is in
    // place (BroadcastProc), as it does when winzee loads with Explorer.
    ListenForBroadcasts();
    if (TrayExists())
        g_broadcastAt = GetTickCount64() + kTrayRebroadcastMs;

    // The shell starts once Explorer's tray is there (its bars dock beside
    // Windows' work area as Explorer has set it up).
    // The CreateWindowExW hook says when it is made (TrayCreated): no looking
    // for it on a timer, only the limit.
    const ULONGLONG giveUp = GetTickCount64() + kTrayWaitMs;
    while (!TrayExists() && GetTickCount64() < giveUp)
        Pump(WaitMs(giveUp));

    // A shell from before this Explorer (it outlives an Explorer restart):
    // watch it and have it say Hello again. Else start one.
    if (HWND shell = FindWindowExW(HWND_MESSAGE, nullptr, wz::kIpcShellClass, nullptr)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(shell, &pid);
        Log(L"found a running shell, pid %lu", pid);
        g_shell = shell;
        Watch(pid);
        if (!Send(wz::IpcKind::DllHello, nullptr, 0)) {
            g_dllHelloOwed = true;
            SetTimer(g_wnd, kTimerResend, ResendMs(), nullptr);
        }
    } else if (LaunchEnabled()) {
        Launch();
    } else {
        Log(L"LaunchShell=0: waiting for a shell started by hand");
    }

    // Asleep until something happens or a deadline is due: it woke twice a
    // second before, to find them all at zero almost every time.
    g_stableAt = GetTickCount64() + wz::kStableAfterMs;
    for (;;) {
        Pump(WaitMs());
        Tick();
    }
}

} // namespace

void TrayCreated()
{
    if (HWND w = g_wnd.load())
        PostMessageW(w, kMsgTrayMade, 0, 0);
}

void PostNote(const wchar_t* fmt, ...)
{
    HWND w = g_wnd.load();
    if (!w)
        return;
    auto*   note = new wz::IpcDllNote;
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(note->text, _countof(note->text), _TRUNCATE, fmt, ap);
    va_end(ap);
    if (!PostMessageW(w, kMsgNote, 0, reinterpret_cast<LPARAM>(note)))
        delete note;
}

bool PostTray(LPARAM posted)
{
    HWND w = g_wnd.load();
    return w && PostMessageW(w, kMsgTray, 0, posted);
}

bool PostTaskband(LPARAM posted)
{
    HWND w = g_wnd.load();
    return w && PostMessageW(w, kMsgTaskband, 0, posted);
}

void PostTaskTab(DWORD hwnd, bool added)
{
    if (HWND w = g_wnd.load())
        PostMessageW(w, kMsgTaskTab, hwnd, added ? 1 : 0);
}

bool TakeWinKey(UINT vk, UINT mods)
{
    if (!(mods & MOD_WIN))
        return false;
    const UINT others = mods & (MOD_SHIFT | MOD_CONTROL | MOD_ALT);
    const bool digit  = vk >= '0' && vk <= '9';
    // Win+T and Win+Shift+T (backwards); Explorer's other T hot keys (the
    // Office key's) are its own.
    const bool walk   = vk == 'T' && (others == 0 || others == MOD_SHIFT);
    // Win+N while the user chose winzee's own calendar (useOwnCalendar).
    const bool ownCal = vk == 'N' && others == 0 && !notification_center::WindowsCalendar();
    // Win+B: the notification area takes the keyboard -- winzee's, as
    // Windows' own taskbar takes it into its (hidden) tray otherwise.
    const bool tray   = vk == 'B' && others == 0;
    if (!digit && !walk && !ownCal && !tray)
        return false;
    // Switched off in the settings' Shortcuts page: Windows' own.
    if ((digit && !KeyOn(wz::kIpcKeyWinDigits)) || (walk && !KeyOn(wz::kIpcKeyWinT)) ||
        (tray && !KeyOn(wz::kIpcKeyWinB)))
        return false;
    HWND w = g_wnd.load();
    if (!w || !taskbar::Wanted() || !ShellUp())
        return false;   // no winzee bar to take it: Explorer's own taskbar's
    // One the shell sent for Windows itself (IpcPassWinKey): Explorer's.
    if (g_passVk.load() == vk) {
        g_passVk.store(0);
        if (GetTickCount64() - g_passAt.load() < kPassWinKeyMs)
            return false;
    }
    uint32_t held = 0;
    if (mods & MOD_SHIFT)
        held |= wz::kIpcModShift;
    if (mods & MOD_CONTROL)
        held |= wz::kIpcModCtrl;
    if (mods & MOD_ALT)
        held |= wz::kIpcModAlt;
    return PostMessageW(w, kMsgWinKey, vk, static_cast<LPARAM>(held)) != FALSE;
}

bool SendToShell(wz::IpcKind kind, const void* body, uint32_t size)
{
    return Send(kind, body, size);
}

bool KeyOn(uint32_t key)
{
    return (g_keysOn.load() & key) != 0;
}

bool ShellUp()
{
    HWND shell = g_shell.load();
    return shell && IsWindow(shell);
}

bool PostShowApps()
{
    HWND w = g_wnd.load();
    return w && PostMessageW(w, kMsgShowApps, 0, 0);
}

HWND Window()
{
    return g_wnd;
}

void Start()
{
    if (HANDLE t = CreateThread(nullptr, 0, &ThreadProc, nullptr, 0, nullptr))
        CloseHandle(t);
    else
        Log(L"no link thread (%lu)", GetLastError());
}

} // namespace winzee::link
