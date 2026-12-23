#include "src/link.h"

#include "src/app.h"
#include "src/apps.h"
#include "src/clock.h"
#include "src/engine/window_tracker.h"
#include "src/network.h"
#include "src/settings.h"
#include "src/tasks.h"
#include "src/thumbs.h"
#include "src/tray.h"
#include "src/work.h"

#include "winzee/ipc.h"

#include <shellapi.h>   // ABE_*

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"
#include "dil/support/dil_desktop_win32.h"

namespace wz {
namespace link {

namespace {

HWND     g_wnd       = nullptr;
std::atomic<uint32_t> g_seq{ 0 };   // the frame thread's sends (bye) and the sender's
int      g_bars      = 0;       // docked, as bars_up() said; 0: not yet
bool     g_connected = false;
bool     g_env_fix   = false;   // WINZEE_WORKAREA_FIX=1: the work-area fix by hand (no DLL)

// The Explorer that last said Welcome, watched: when it ends, the link is
// down until a new winzee.dll says DllHello (none comes when the crash guard
// keeps it out), and what that Explorer told goes with it (network.h
// explorer_gone). g_connected stayed true before, and the network icon froze
// at the dead Explorer's last reading. Frame thread; the
// wait's callback only posts.
DWORD  g_explorerPid  = 0;
HANDLE g_explorerProc = nullptr;
HANDLE g_explorerWait = nullptr;

// winzee.dll's link window, looked up again only once the one known is gone
// (a new Explorer): every send (each tray or task place update) looked
// through the message-only windows before (dll_window).
HWND g_dll = nullptr;

void unwatch_explorer()
{
    if (g_explorerWait)
        ::UnregisterWaitEx(g_explorerWait, nullptr);   // not waiting for a callback under way: it only posts
    if (g_explorerProc)
        ::CloseHandle(g_explorerProc);
    g_explorerWait = g_explorerProc = nullptr;
    g_explorerPid  = 0;
}

void taskbar_hidden(bool hidden);   // below

void CALLBACK explorer_ended(void* param, BOOLEAN)
{
    const DWORD pid = (DWORD)(uintptr_t)param;
    dil::post([pid] {
        if (pid != g_explorerPid)
            return;   // another Explorer said Welcome since
        dil::log_info("winzee", "link: Explorer pid %lu ended", pid);
        unwatch_explorer();
        g_connected = false;
        g_dll       = nullptr;   // looked up again: Windows may give its handle to another window
        // Its taskbar's "hidden" went with it, as at a DllHello: the next
        // Explorer shows its own until its winzee.dll says otherwise -- and
        // with none, the work-area fix kept on fought it over the work area.
        taskbar_hidden(false);
        network::explorer_gone();
    });
}

void watch_explorer(DWORD pid)
{
    if (!pid || (pid == g_explorerPid && g_explorerWait))
        return;
    unwatch_explorer();
    g_explorerProc = ::OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!g_explorerProc)
    {
        dil::log_warning("winzee", "link: cannot watch Explorer pid %lu (%lu)", pid, ::GetLastError());
        return;
    }
    g_explorerPid = pid;
    if (!::RegisterWaitForSingleObject(&g_explorerWait, g_explorerProc, &explorer_ended, (void*)(uintptr_t)pid,
                                       INFINITE, WT_EXECUTEONLYONCE))
    {
        dil::log_warning("winzee", "link: cannot wait on Explorer pid %lu (%lu)", pid, ::GetLastError());
        g_explorerWait = nullptr;
        unwatch_explorer();
    }
}

HWND dll_window()
{
    if (!g_dll || !::IsWindow(g_dll))
        g_dll = ::FindWindowExW(HWND_MESSAGE, nullptr, kIpcDllClass, nullptr);
    return g_dll;
}

// One record sent now, on the calling thread, which waits for winzee.dll's
// answer (2 s at most). Only for the shell's last word (bye): everything
// else goes through post_record, below.
bool send_now(HWND to, IpcKind kind, const void* body, uint32_t size)
{
    if (!to)
        return false;
    const bool ok = IpcSend(to, g_wnd, kind, ++g_seq, body, size);
    if (!ok)
    {
        const DWORD err = ::GetLastError();
        dil::log_warning("winzee", "link: send %u failed (%lu%s)", (unsigned)kind, err,
                         err == ERROR_ACCESS_DENIED ? ": refused" : "");
    }
    return ok;
}

// ---- The sender: the shell's records to winzee.dll, off the frame thread
//
// A record is a WM_COPYDATA sent with SendMessageTimeout: the sender waits
// until winzee.dll's link thread has taken it, up to 2 s. Every one of them
// was sent from the frame thread -- each button's and each tray icon's place
// as it moved, the state after a Hello, a folder to open -- so an Explorer
// that was busy (starting, or hung) froze the bars for two seconds a record.
// They go from a thread of their own now, one after the other in the order
// asked; what came of each is told back on the frame thread (`done`), where
// the retries that were written around each send still decide what to do.
// Nothing here is read by the sender but its queue: the window a record goes
// to is looked up on the frame thread, as it is asked.
struct Out
{
    HWND                      to = nullptr;
    IpcKind                   kind{};
    std::vector<BYTE>         body;
    std::function<void(bool)> done;   // on the frame thread; may be empty
};
std::mutex      g_out_lock;
std::deque<Out> g_out;
HANDLE          g_out_wake    = nullptr;   // auto-reset: something was queued
bool            g_sender_up   = false;

void sender()
{
    for (;;)
    {
        ::WaitForSingleObject(g_out_wake, INFINITE);
        for (;;)
        {
            Out o;
            {
                std::lock_guard<std::mutex> lock(g_out_lock);
                if (g_out.empty())
                    break;
                o = std::move(g_out.front());
                g_out.pop_front();
            }
            const bool ok = send_now(o.to, o.kind, o.body.empty() ? nullptr : o.body.data(), (uint32_t)o.body.size());
            if (o.done && !work::ending())
                dil::post([done = std::move(o.done), ok] { done(ok); });
        }
    }
}

// Asks for one record to be sent. `done(ok)` comes later, on the frame
// thread: false when winzee.dll is not there, did not take it, or the sender
// could not be had.
void post_record(IpcKind kind, const void* body, uint32_t size, std::function<void(bool)> done = {})
{
    HWND to = dll_window();
    if (!to || !g_sender_up)
    {
        if (done)
            dil::post([done = std::move(done)] { done(false); });
        return;
    }
    Out o;
    o.to   = to;
    o.kind = kind;
    if (size)
        o.body.assign(static_cast<const BYTE*>(body), static_cast<const BYTE*>(body) + size);
    o.done = std::move(done);
    {
        std::lock_guard<std::mutex> lock(g_out_lock);
        g_out.push_back(std::move(o));
    }
    ::SetEvent(g_out_wake);
}

// The edge Windows' flyouts (Quick Settings, the Notification Center) open
// by: the bars' (position: 0 top, 1 bottom). Left, right and floating:
// Windows' own -- its flyouts have no place by a side bar.
uint32_t flyout_edge()
{
    switch (ui::Cfg::position())
    {
    case ui::BarPosition::Top: return ABE_TOP;
    case ui::BarPosition::Bottom: return ABE_BOTTOM;
    default: return kIpcNoEdge;
    }
}

void post_flyout_edge(std::function<void(bool)> done)
{
    IpcFlyoutEdge fe;
    fe.edge        = flyout_edge();
    fe.ownCalendar = ui::Cfg::useOwnCalendar() ? 1u : 0u;
    post_record(IpcKind::FlyoutEdge, &fe, sizeof fe, std::move(done));
}

// Which of winzee's keyboard shortcuts winzee.dll takes from Windows (the
// settings' Shortcuts page): those off are left to Windows.
void post_shortcuts(std::function<void(bool)> done)
{
    IpcShortcuts s;
    s.on = (ui::Cfg::keyWinOpensAppsMenu() ? kIpcKeyWinAlone : 0u) |
           (ui::Cfg::keyCtrlEscOpensAppsMenu() ? kIpcKeyCtrlEsc : 0u) |
           (ui::Cfg::keyWinDigits() ? kIpcKeyWinDigits : 0u) | (ui::Cfg::keyWinT() ? kIpcKeyWinT : 0u) |
           (ui::Cfg::keyWinB() ? kIpcKeyWinB : 0u);
    post_record(IpcKind::Shortcuts, &s, sizeof s, std::move(done));
}

// The bars docked, as they are now: Windows' taskbar is hidden by it.
void post_bars(std::function<void(bool)> done)
{
    IpcBarsUp up;
    up.bars = (uint32_t)g_bars;
    post_record(IpcKind::BarsUp, &up, sizeof up, std::move(done));
}

// What winzee.dll keeps of the shell's state, each told as it is now. One
// whose send failed (winzee.dll's link thread busy past the send's timeout)
// is owed and told again a while later, a few times: lost before, Windows'
// taskbar stayed in sight beside the bars (BarsUp), or a setting was not
// followed, until the next Hello. Frame thread.
constexpr unsigned kTellEdge      = 1;
constexpr unsigned kTellShortcuts = 2;
constexpr unsigned kTellBars      = 4;
constexpr int      kTellTries     = 10;
constexpr int      kTellRetryMs   = 1000;
unsigned           g_tell_owed    = 0;       // what is still to tell
bool               g_tell_busy    = false;   // one of them is on its way (the sender has it)
int                g_tell_tries   = 0;
bool               g_tell_due     = false;   // a retry is waiting

// The next of what is owed, sent: the edge before the bars (the DLL sets the
// flyouts' edge as it hides Windows' taskbar), one at a time -- each read as
// it is when its turn comes, so a setting changed while an older value was
// on its way is told again after it. One that failed leaves the rest for the
// retry too, not each waiting out its own timeout.
void tell_next()
{
    if (g_tell_busy || !g_tell_owed)
        return;
    if (!dll_window())
    {
        g_tell_owed = 0;   // nobody to tell: a new winzee.dll's Hello tells all of it
        return;
    }
    const unsigned bit = (g_tell_owed & kTellEdge) ? kTellEdge : (g_tell_owed & kTellShortcuts) ? kTellShortcuts : kTellBars;
    g_tell_owed &= ~bit;
    g_tell_busy = true;
    auto done   = [bit](bool ok) {
        g_tell_busy = false;
        if (ok)
        {
            if (!g_tell_owed)
                g_tell_tries = 0;
            tell_next();
            return;
        }
        g_tell_owed |= bit;
        if (g_tell_due)
            return;
        if (++g_tell_tries > kTellTries)
        {
            dil::log_warning("winzee", "link: winzee.dll did not take the shell's state %d times (0x%X owed): told with the "
                                       "next change or Hello", kTellTries, g_tell_owed);
            g_tell_tries = 0;
            return;
        }
        g_tell_due = true;
        dil::after(kTellRetryMs, [] {
            g_tell_due = false;
            tell_next();
        });
    };
    if (bit == kTellEdge)
        post_flyout_edge(done);
    else if (bit == kTellShortcuts)
        post_shortcuts(done);
    else
        post_bars(done);
}

void tell(unsigned what)
{
    g_tell_owed |= what;
    tell_next();
}

// A Hello whose send failed (winzee.dll's link thread busy past the send's
// timeout -- an Explorer still starting): asked again a while later, a few
// times. Lost before, the shell ran unconnected (no places told, the Win
// keys and folder opens not passed) until a new winzee.dll said DllHello,
// which a running one never does. Frame thread.
constexpr int kHelloTries   = 10;
constexpr int kHelloRetryMs = 1000;
int           g_hello_tries = 0;
bool          g_hello_due   = false;
bool          g_hello_busy  = false;   // one is on its way

void hello();

void hello_again()
{
    if (g_hello_due)
        return;
    if (++g_hello_tries > kHelloTries)
    {
        if (g_hello_tries == kHelloTries + 1)
        {
            dil::log_warning("winzee", "link: winzee.dll did not take the Hello %d times: running on our own until "
                                       "it says DllHello", kHelloTries);
            network::own_needed();   // no reading of Explorer's is coming
        }
        return;
    }
    g_hello_due = true;
    dil::after(kHelloRetryMs, [] {
        g_hello_due = false;
        // Connected meanwhile (its DllHello's own Hello got through), or no
        // winzee.dll any more (a new one says DllHello when it comes).
        if (!g_connected && dll_window())
            hello();
    });
}

void hello()
{
    if (g_hello_busy)
        return;   // one is on its way: its answer decides
    IpcHello h;
    h.pid        = ::GetCurrentProcessId();
    g_hello_busy = true;
    post_record(IpcKind::Hello, &h, sizeof h, [](bool ok) {
        g_hello_busy = false;
        if (!ok)
        {
            hello_again();
            return;
        }
        g_hello_tries = 0;
        tell(kTellEdge | kTellShortcuts | (g_bars > 0 ? kTellBars : 0u));
    });
}

// Windows' taskbar hidden or shown again. The work areas are Explorer's either
// way: winzee.dll keeps its hidden bars on auto-hide and has Explorer leave
// their strips out of its own arithmetic even when auto-hide is lost (src/core
// hooks.cpp, SubtractRect), so Explorer works the areas out and broadcasts
// them itself. DIL's work-area fix -- the bars setting their monitors' work
// areas silently, as they dock -- made two owners of them: after a wake
// Explorer's strip came back with no broadcast, nothing docked,
// and it stayed until the shell restarted (tools/workarea_after_wake.md).
// It is kept for WINZEE_WORKAREA_FIX=1 only (no winzee.dll, by hand), set
// once in start(): nothing here follows the taskbar's state any more, which
// is only said in the log.
void taskbar_hidden(bool hidden)
{
    static int said = -1;   // not at every Welcome that says the same
    if (said == (hidden ? 1 : 0))
        return;
    said = hidden ? 1 : 0;
    dil::log_info("winzee", "link: Windows' taskbar %s", hidden ? "hidden" : "shown");
}

// On the frame thread, after the WM_COPYDATA returned (an answer sent from
// inside it would wait on the DLL, which is waiting on us).
void on_record(IpcKind kind, IpcWelcome welcome, IpcTaskbarState state, IpcShowApps show)
{
    switch (kind)
    {
    case IpcKind::DllHello:
        dil::log_info("winzee", "link: a new winzee.dll");
        g_connected = false;
        g_dll       = nullptr;   // its window looked up again
        // A new Explorer: its taskbar is shown until its DLL says hidden. The
        // old one's hidden state kept the work-area fix on, setting the work
        // area against an Explorer that reserves its own bar's strip -- the
        // two set it back and forth (Windows' bar and the work area flipping
        // for seconds after every Explorer restart).
        taskbar_hidden(false);
        // ...and the bars registered with it now: its TaskbarCreated comes
        // over a second later, after it has worked the work area out without
        // them (maximized windows grew over the bars' strips, then shrank).
        dil::desktop::win32::redock_appbars_with_new_shell();
        tray::reset();
        tasks::reset_info();
        // The thumbnail toolbars too: the new winzee.dll knows none of them
        // and never says "none" for a window closed meanwhile -- its buttons
        // stayed for whichever window next had that handle. Apps add theirs again on
        // Explorer's TaskbarButtonCreated.
        thumbs::reset();
        g_hello_tries = 0;   // a new winzee.dll: its own tries
        hello();
        break;
    case IpcKind::Welcome:
        dil::log_info("winzee", "link: connected to Explorer pid %u (taskbar %s, hiding %s)", welcome.pid,
                      welcome.taskbarHidden ? "hidden" : "shown", welcome.hideEnabled ? "on" : "off");
        g_connected = true;
        watch_explorer(welcome.pid);
        taskbar_hidden(welcome.taskbarHidden != 0);   // either way: it may be a new Explorer's
        network::welcome(welcome.networkIcon != 0);   // its reading follows, or ours
        tray::send_places_again();
        tasks::send_places_again();
        break;
    case IpcKind::TaskbarHidden:
        taskbar_hidden(state.hidden != 0);
        break;
    case IpcKind::ShowApps:
        apps::toggle_at(show.x, show.y);
        break;
    case IpcKind::ShowSettings:
        app::open_settings();
        break;
    default:
        break;
    }
}

// Whether a WM_COPYDATA's sender (its wParam: IpcSend's `from`) is
// winzee.dll's link window -- in any Explorer: a new one says DllHello from
// its own. As winzee.dll checks the shell's records (src/core/link.cpp
// SenderOk): not a security boundary, but any window could otherwise post
// the shell Win keys, icons or task records. ShowApps and ShowSettings come
// from anyone: winzee_install --toggle-apps and --settings send them, with no
// window of their own.
bool sender_ok(IpcKind kind, HWND from)
{
    if (kind == IpcKind::ShowApps || kind == IpcKind::ShowSettings)
        return true;
    wchar_t cls[64] = {};
    return from && ::IsWindow(from) && ::GetClassNameW(from, cls, _countof(cls)) && wcscmp(cls, kIpcDllClass) == 0;
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_COPYDATA)
    {
        IpcHeader   h;
        const BYTE* body = nullptr;
        uint32_t    size = 0;
        if (!IpcRead(lp, h, body, size))
            return FALSE;
        if (!sender_ok((IpcKind)h.kind, reinterpret_cast<HWND>(wp)))
        {
            dil::log_warning("winzee", "link: record %u from %p refused: not winzee.dll's link window", (unsigned)h.kind,
                             reinterpret_cast<void*>(wp));
            return FALSE;
        }
        IpcKind kind    = (IpcKind)h.kind;
        if (kind == IpcKind::TaskInfo)
        {
            // Here too: its overlay icon is valid only until we return.
            tasks::on_info(IpcBody<IpcTaskInfo>(body, size));
            return TRUE;
        }
        if (kind == IpcKind::ThumbButtons)
        {
            // Its buttons' icons are winzee.dll's, valid only until we return.
            thumbs::on_buttons(IpcBody<IpcThumbButtons>(body, size));
            return TRUE;
        }
        if (kind == IpcKind::TrayIcon)
        {
            // Here, not posted: the record's icon is valid only until we return.
            tray::on_record(IpcBody<IpcTrayIcon>(body, size));
            return TRUE;
        }
        if (kind == IpcKind::NetworkIcon)
        {
            const auto rec = IpcBody<IpcNetworkIcon>(body, size);
            dil::post([rec] { network::from_explorer(rec); });
            return TRUE;
        }
        if (kind == IpcKind::TaskTab)
        {
            // An app's ITaskbarList::AddTab / DeleteTab (src/core/taskband.cpp).
            const auto tab = IpcBody<IpcTaskTab>(body, size);
            dil::post([tab] {
                engine::WindowTracker::instance().tab_changed(IpcHwnd(tab.hwnd), tab.added != 0);
            });
            return TRUE;
        }
        if (kind == IpcKind::DllNote)
        {
            // winzee.dll's own log is OutputDebugString only: what it wants
            // kept (the taskbar watchdog's catches) is written here.
            auto note = IpcBody<IpcDllNote>(body, size);
            note.text[_countof(note.text) - 1] = L'\0';
            // Room for every UTF-16 unit as three UTF-8 bytes (a surrogate
            // pair's four are two units' six), and the end. 600 bytes were too
            // few for a note of non-ASCII text (a path, a window class): the
            // conversion failed and the line was lost.
            char line[_countof(note.text) * 3 + 1] = {};
            if (!::WideCharToMultiByte(CP_UTF8, 0, note.text, -1, line, (int)sizeof line, nullptr, nullptr))
                line[0] = '\0';
            dil::log_info("winzee", "dll: %s", line);
            return TRUE;
        }
        if (kind == IpcKind::WinKey)
        {
            const auto key  = IpcBody<IpcWinKey>(body, size);
            const int  vk   = (int)key.vk;
            const int  mods = (int)key.mods;
            if (vk == 'N')   // winzee's own calendar has Win+N
                dil::post([] { clock::calendar_key(); });
            else if (vk == 'B')   // the notification area takes the keyboard
                dil::post([] { tray::keyboard_enter(); });
            else
                dil::post([vk, mods] { tasks::win_key(vk, mods); });
            return TRUE;
        }
        auto    welcome = IpcBody<IpcWelcome>(body, size);
        auto    state   = IpcBody<IpcTaskbarState>(body, size);
        auto    show    = IpcBody<IpcShowApps>(body, size);
        dil::post([kind, welcome, state, show] { on_record(kind, welcome, state, show); });
        return TRUE;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

void start()
{
    char   flag[4] = {};
    size_t got     = 0;
    g_env_fix = getenv_s(&got, flag, sizeof flag, "WINZEE_WORKAREA_FIX") == 0 && got > 0 && flag[0] == '1';
    if (g_env_fix)
        dil::desktop::win32::set_appbar_work_area_fix(true);

    WNDCLASSW wc{};
    wc.lpfnWndProc   = &wnd_proc;
    wc.hInstance     = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = kIpcShellClass;
    ::RegisterClassW(&wc);
    g_wnd = ::CreateWindowExW(0, kIpcShellClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    if (!g_wnd)
    {
        dil::log_warning("winzee", "link: no link window (%lu)", ::GetLastError());
        return;
    }
    // The sender (above): for the shell's life. Without it (no event, no
    // thread) every post_record answers "not sent", and the shell runs as it
    // does with no winzee.dll.
    g_out_wake = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_sender_up = g_out_wake && work::run("link: sender", &sender, work::Lasting);
    if (!g_sender_up)
        dil::log_warning("winzee", "link: no sender thread: nothing is told to winzee.dll");
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "position" || key == "useOwnCalendar")
            tell(kTellEdge);
        if (key.empty() || key.compare(0, 3, "key") == 0)   // keyWinOpensAppsMenu, keyWinT...
            tell(kTellShortcuts);
    });
    if (dll_window())
        hello();
    else
    {
        dil::log_info("winzee", "link: no winzee.dll in Explorer: running on our own");
        network::own_needed();   // no reading of Explorer's to wait for
    }
}

void bars_up(int bars)
{
    g_bars = bars;
    tell(kTellBars);
}

bool bye(bool relaunch)
{
    IpcBye b;
    b.relaunch = relaunch ? 1u : 0u;
    // On this thread, waited for: the shell ends right after, and what the
    // answer says decides who starts the next one (app.cpp end).
    return send_now(dll_window(), IpcKind::Bye, &b, sizeof b);
}

bool connected() { return g_connected; }

namespace {

// A table of places (the task buttons', the tray icons'): always the whole of
// it, so only the newest matters. One is on its way at most; a newer one
// that comes meanwhile takes the place of any still waiting and goes after
// it -- a drag that moved the buttons sixty times a second queued sixty
// tables before. One that did not reach winzee.dll is sent again a while
// later, as it is then: it answered minimizes and icon places from stale ones.
struct Table
{
    IpcKind           kind{};
    std::vector<BYTE> latest;          // the newest table asked for
    bool              waiting = false; // `latest` has not gone yet
    bool              busy    = false; // one is with the sender
    bool              due     = false; // a retry is waiting
};
Table g_task_table{ IpcKind::TaskRects };
Table g_tray_table{ IpcKind::TrayRects };

void send_table(Table& t)
{
    if (t.busy || !t.waiting)
        return;
    if (!g_connected || !dll_window())
    {
        t.waiting = false;   // nobody to tell: the next Welcome asks for them
        return;
    }
    t.waiting = false;
    t.busy    = true;
    Table* table = &t;   // one of the two above: it outlives the answer
    post_record(t.kind, t.latest.data(), (uint32_t)t.latest.size(), [table](bool ok) {
        table->busy = false;
        if (ok || table->waiting)
        {
            send_table(*table);   // a newer one came meanwhile (or nothing: done)
            return;
        }
        // Not reached: again a while later, the same table (or a newer one).
        table->waiting = true;
        if (table->due)
            return;
        table->due = true;
        dil::after(1000, [table] {
            table->due = false;
            send_table(*table);
        });
    });
}

void put_table(Table& t, const void* rects, uint32_t size)
{
    t.latest.assign(static_cast<const BYTE*>(rects), static_cast<const BYTE*>(rects) + size);
    t.waiting = true;
    send_table(t);
}

} // namespace

bool send_task_rects(const IpcTaskRects& rects)
{
    // Only the rows in use: the count and that many rects.
    put_table(g_task_table, &rects, (uint32_t)(offsetof(IpcTaskRects, rects) + rects.count * sizeof(IpcTaskRect)));
    return true;
}

bool send_tray_rects(const IpcTrayRects& rects)
{
    put_table(g_tray_table, &rects, (uint32_t)(offsetof(IpcTrayRects, rects) + rects.count * sizeof(IpcTrayRect)));
    return true;
}

void pass_win_key(uint32_t vk, std::function<void()> then)
{
    if (!g_connected)
    {
        if (then)
            then();
        return;
    }
    IpcPassWinKey pass;
    pass.vk = vk;
    // Whether it got there or not, the key follows: as before, when the send
    // was made (and waited for) just ahead of the key.
    post_record(IpcKind::PassWinKey, &pass, sizeof pass, [then = std::move(then)](bool) {
        if (then)
            then();
    });
}

namespace {
// Windows gone that winzee.dll is still to be told of, in order: one at a
// time through the sender; one that did not reach it (Explorer's link thread
// busy or hung) is told again a while later. Lost before, the DLL kept their
// icons and records until the next Welcome.
std::vector<uint32_t> g_gone_owed;
bool                  g_gone_busy      = false;
bool                  g_gone_retry_due = false;

void tell_gone()
{
    if (g_gone_busy || g_gone_owed.empty())
        return;
    if (!g_connected)
    {
        g_gone_owed.clear();   // the next Welcome's snapshot drops the dead itself
        return;
    }
    IpcWindowGone gone;
    gone.hwnd   = g_gone_owed.front();
    g_gone_busy = true;
    post_record(IpcKind::WindowGone, &gone, sizeof gone, [hwnd = gone.hwnd](bool ok) {
        g_gone_busy = false;
        if (ok)
        {
            // (Still the first: only this answer takes one off.)
            if (!g_gone_owed.empty() && g_gone_owed.front() == hwnd)
                g_gone_owed.erase(g_gone_owed.begin());
            tell_gone();
            return;
        }
        if (g_gone_retry_due)
            return;
        g_gone_retry_due = true;
        dil::after(500, [] {
            g_gone_retry_due = false;
            tell_gone();
        });
    });
}
} // namespace

void window_gone(uint32_t hwnd)
{
    if (!g_connected || !hwnd)
        return;
    // Owed already (the pointer resting on a dead icon told it at each hover
    // while winzee.dll was busy): once is enough.
    if (std::find(g_gone_owed.begin(), g_gone_owed.end(), hwnd) != g_gone_owed.end())
        return;
    g_gone_owed.push_back(hwnd);
    tell_gone();   // at once, unless earlier ones wait their turn
}

bool open_folder(const std::wstring& path, HMONITOR on, std::function<void()> not_taken)
{
    IpcOpenFolder rec;
    // The record's own size (ipc.h), not a copy of it here.
    if (!g_connected || !g_sender_up || !dll_window() || path.empty() || path.size() >= _countof(rec.path))
        return false;
    wcsncpy_s(rec.path, path.c_str(), _TRUNCATE);
    // The monitor it should open on: the DLL makes the folder window there.
    MONITORINFO mi{ sizeof mi };
    if (on && ::GetMonitorInfoW(on, &mi))
    {
        rec.place      = 1;
        rec.monitor[0] = mi.rcMonitor.left;
        rec.monitor[1] = mi.rcMonitor.top;
        rec.monitor[2] = mi.rcMonitor.right;
        rec.monitor[3] = mi.rcMonitor.bottom;
        rec.work[0]    = mi.rcWork.left;
        rec.work[1]    = mi.rcWork.top;
        rec.work[2]    = mi.rcWork.right;
        rec.work[3]    = mi.rcWork.bottom;
    }
    // Explorer makes the window: it may take the foreground (the shell had
    // the click). Otherwise it opened behind the window in front. That
    // Explorer alone, known from its Welcome (watch_explorer): ASFW_ANY let
    // any process take the foreground with this click's right.
    ::AllowSetForegroundWindow(g_explorerPid ? g_explorerPid : ASFW_ANY);
    post_record(IpcKind::OpenFolder, &rec, sizeof rec, [not_taken = std::move(not_taken)](bool ok) {
        if (!ok && not_taken)
            not_taken();
    });
    return true;
}

} // namespace link
} // namespace wz
