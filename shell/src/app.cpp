#include "src/app.h"

#include "src/api.h"
#include "src/apps.h"
#include "src/bar_window.h"
#include "src/clock.h"
#include "src/engine/path_util.h"   // GetOwnExePath
#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/link.h"
#include "src/log_file.h"
#include "src/pins.h"
#include "src/settings.h"
#include "src/settings_ui.h"

#include "api_host.dil.h"
#include "globals.dil.h"
#include "src/store.h"
#include "src/tasks.h"
#include "src/toasts.h"
#include "src/tr.h"
#include "src/tray.h"
#include "src/winzoo_import.h"
#include "src/work.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"
#include "dil/runtime/dil_app_window.h"
#include "dil/support/dil_desktop.h"   // desktop_factor (dp_px)

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string>

namespace wz {
namespace app {

namespace {

bool g_ending = false;

// A floating bar's rect moved wholly onto the monitor it is most on: floatX
// and floatY were used as saved, so a bar saved on a monitor since unplugged
// (or one whose resolution shrank), or dragged past a screen's edge, opened
// out of sight with nothing left to drag it back by. `mon`: the monitor to
// keep it on, else the one the rect is most on.
POINT on_screen(int x, int y, int w, int h, HMONITOR mon = nullptr)
{
    RECT        r{ x, y, x + w, y + h };
    MONITORINFO mi{ sizeof mi };
    if (!mon)
        mon = ::MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
    if (!::GetMonitorInfoW(mon, &mi))
        return { x, y };
    const RECT& m = mi.rcMonitor;
    auto        fit = [](int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); };
    return { fit(x, (int)m.left, (std::max)((int)m.left, (int)m.right - w)),
             fit(y, (int)m.top, (std::max)((int)m.top, (int)m.bottom - h)) };
}

// Waits for kQuitEventName for the life of the process; quit() runs on the
// frame thread, where the windows are.
DWORD WINAPI quit_watch(void* ev)
{
    if (::WaitForSingleObject((HANDLE)ev, INFINITE) == WAIT_OBJECT_0)
        dil::post([] { quit(); });
    return 0;
}

// The process a shell started by relaunch_self() waits for before it starts
// (its environment, not its command line: DIL reads that one).
constexpr wchar_t kAfterPidVar[] = L"WINZEE_AFTER_PID";

// "Restart Winzee" with no winzee.dll to start the next shell (none in
// Explorer: the crash guard kept it out, a shell run by hand): the shell
// only ended, and the bars were gone for good. It starts its own successor,
// which waits for this one to end (wait_for_predecessor) so the two never
// have their bars up together.
void relaunch_self()
{
    const std::wstring exe = GetOwnExePath();
    if (exe.empty())
        return;
    wchar_t pid[16];
    swprintf_s(pid, L"%lu", ::GetCurrentProcessId());
    ::SetEnvironmentVariableW(kAfterPidVar, pid);   // inherited by the new shell
    std::wstring        cmd = L"\"" + exe + L"\"";
    const std::wstring  dir = exe.substr(0, exe.find_last_of(L'\\'));
    STARTUPINFOW        si{ sizeof si };
    PROCESS_INFORMATION pi{};
    if (::CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi))
    {
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
        dil::log_info("winzee", "restart: no winzee.dll to start the next shell: started it here (pid %lu)",
                      pi.dwProcessId);
    }
    else
        dil::log_warning("winzee", "restart: the next shell could not be started (%lu)", ::GetLastError());
    ::SetEnvironmentVariableW(kAfterPidVar, nullptr);
}

// A shell started by relaunch_self(): the one that started it ends first (up
// to 10 s), its bars undocked and winzee.db let go. True when this shell is
// such a successor.
bool wait_for_predecessor()
{
    wchar_t     text[16] = {};
    const DWORD n        = ::GetEnvironmentVariableW(kAfterPidVar, text, 16);
    ::SetEnvironmentVariableW(kAfterPidVar, nullptr);   // not for what this shell starts
    const DWORD pid = n && n < 16 ? wcstoul(text, nullptr, 10) : 0;
    if (!pid)
        return false;
    if (HANDLE p = ::OpenProcess(SYNCHRONIZE, FALSE, pid))
    {
        if (::WaitForSingleObject(p, 10000) != WAIT_OBJECT_0)
            dil::log_warning("winzee", "restart: the shell before (pid %lu) has not ended: starting beside it", pid);
        ::CloseHandle(p);
    }
    return true;
}

// One shell at a time: a second one (winzee_shell.exe started by hand while
// one runs) put a second set of bars over the first's, both docked. The
// first holds this mutex on the frame thread for its life. A later one
// started by hand asks the running shell for its settings window -- what
// starting an app that is already open is for -- and ends at once; one that
// follows a shell on its way out (`successor`: relaunch_self; or no shell
// answering: an upgrade, a restart) waits a little for the mutex and, the
// first still there, ends. WINZEE_ALLOW_SECOND=1 lets a second run (a build
// tried beside the installed one).
//
// Winzee's own check, not DIL's (Manifest.json's single_instance is off):
// that one runs before dil_main, so a successor never reached its wait -- it
// found the shell it follows still there, showed that shell's empty host
// window and ended, and "Restart Winzee" left no bars.
void only_one_shell(bool successor)
{
    char   flag[4] = {};
    size_t got     = 0;
    if (getenv_s(&got, flag, sizeof flag, "WINZEE_ALLOW_SECOND") == 0 && got > 0 && flag[0] == '1')
        return;
    HANDLE m = ::CreateMutexW(nullptr, FALSE, L"Local\\winzee_shell_instance");
    if (!m)
        return;   // not known: started rather than lost
    // Owned from here on (never released: it goes with the process, and the
    // next shell's wait ends as "abandoned").
    DWORD r = ::WaitForSingleObject(m, 0);
    if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED)
        return;
    if (!successor)
        if (HWND link = ::FindWindowExW(HWND_MESSAGE, nullptr, kIpcShellClass, nullptr))
        {
            DWORD pid = 0;
            ::GetWindowThreadProcessId(link, &pid);
            if (pid)
                ::AllowSetForegroundWindow(pid);   // its settings window may come to the front
            const bool asked = IpcSend(link, nullptr, IpcKind::ShowSettings, 0, nullptr, 0);
            dil::log_info("winzee", "another winzee_shell is running (pid %lu): %s; this one (pid %lu) ends", pid,
                          asked ? "asked for its settings window" : "it did not answer", ::GetCurrentProcessId());
            ::ExitProcess(0);
        }
    r = ::WaitForSingleObject(m, 5000);
    if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED)
        return;
    dil::log_warning("winzee", "another winzee_shell is running: this one (pid %lu) ends", ::GetCurrentProcessId());
    ::ExitProcess(0);
}

// The time each part of start() took, said in one line at its end.
class StartSteps
{
public:
    StartSteps() { ::QueryPerformanceCounter(&last_); }
    void mark(const char* name)
    {
        LARGE_INTEGER now, f;
        ::QueryPerformanceCounter(&now);
        ::QueryPerformanceFrequency(&f);
        const double ms = (double)(now.QuadPart - last_.QuadPart) * 1000.0 / (double)f.QuadPart;
        total_ += ms;
        char part[96];
        _snprintf_s(part, _TRUNCATE, "%s%s %.0f", line_.empty() ? "" : ", ", name, ms);
        line_ += part;
        last_ = now;
    }
    void log() const { dil::log_info("winzee", "start: %.0f ms (%s)", total_, line_.c_str()); }

private:
    LARGE_INTEGER last_{};
    double        total_ = 0;
    std::string   line_;
};

void end(bool relaunch)
{
    if (g_ending)
        return;
    g_ending = true;
    settings::flush();   // a value set a moment ago, written now
    // Before the bars go: winzee.dll shows Windows' taskbar again (Exit) or
    // keeps it hidden for the next shell (Restart).
    const bool told = link::bye(relaunch);
    if (relaunch && !told)
        relaunch_self();
    dil::app_window::quit();
}

// winzee.db not opened, or a damaged one set aside: what it means, told. It
// ran as ever, kept nothing, and only the log said why. Off the frame thread:
// the box waits for its answer.
void tell_store_problem()
{
    const store::OpenProblem p = store::open_problem();
    std::string              text;
    if (p == store::OpenProblem::Replaced)
        text = tr("Winzee's settings file was damaged. It was kept beside the new one, as winzee.db.damaged-..., and "
                  "Winzee started afresh.");
    else if (p == store::OpenProblem::Newer)
        text = tr("Winzee's settings file was written by a newer version of Winzee. This version leaves it alone: it "
                  "runs with its default settings, and nothing you change will be kept. Use the newer Winzee, or "
                  "move the file away.");
    else
        text = tr("Winzee's settings file could not be opened. Winzee runs with its default settings, and nothing you "
                  "change will be kept. The log says why.");
    if (!store::folder().empty())
        text += "\n\n" + store::folder() + "\\winzee.db";
    work::run("app: settings file problem",
              [text = store::widen(text), title = store::widen(tr("Winzee's settings"))] {
                  ::MessageBoxW(nullptr, text.c_str(), title.c_str(), MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
              },
              work::Lasting);
}

} // namespace

void start()
{
    log_file::start();   // first: what follows is kept
    const bool successor = wait_for_predecessor();   // a shell that restarted itself (relaunch_self)
    only_one_shell(successor);                       // ends this process when another shell runs

    // Auto-reset, not signalled: a SetEvent from before this shell started
    // (one that already ended) does not end this one. Opened, not just made,
    // when it exists, so whoever holds it reaches this instance.
    if (HANDLE ev = ::CreateEventW(nullptr, FALSE, FALSE, kQuitEventName))
    {
        ::ResetEvent(ev);
        if (HANDLE t = ::CreateThread(nullptr, 0, &quit_watch, ev, 0, nullptr))
            ::CloseHandle(t);
    }

    // The app's own window is reserved for settings: not shown when
    // the shell starts, and its close button hides it rather than ending the
    // shell -- the bars must stay up.
    dil::app_window::set_start_hidden(true);
    dil::app_window::set_close_hides(true);
    dil::app_window::set_close_hides_guard([] { return true; });

    // Each step's time, in one line: the start before the first frame is the
    // shell's own (some 320 ms between the clock and the
    // network icon, placed by this).
    StartSteps steps;

    // What the shell's windows call (ui/api_*.dil): every controller
    // registered before the first frame (src/api.h).
    api::connect();
    steps.mark("api");

    // winzee.db: the settings over their defaults, and, the
    // first time, what winzoo had. Without the file the shell still runs.
    store::open();
    if (store::open_problem() != store::OpenProblem::None)
        dil::after(1500, [] { tell_store_problem(); });   // once the bars are up
    steps.mark("store");
    settings::load();
    steps.mark("settings");
    winzoo_import::run_once();
    steps.mark("winzoo import");

    // The windows the task buttons show.
    tasks::start();
    steps.mark("tasks");
    clock::start();   // the input language of the window in front, watched
    steps.mark("clock");
    pins::start();
    steps.mark("pins");
    tray::start();   // before the link: its snapshot comes after the Welcome
    steps.mark("tray");
    apps::start();
    steps.mark("apps");
    settings_ui::start();
    steps.mark("settings ui");
    toasts::start();   // banners by a top bar
    steps.mark("toasts");
    // The buttons' and the tray icons' places are kept within the bar and told
    // to winzee.dll in screen pixels: a bar that moved under them -- dragged,
    // put on another edge, another resolution -- changed none of them, and
    // windows went on minimizing to where it had been.
    on_bar_moved([] {
        tasks::send_places_again();
        tray::send_places_again();
    });

    // Windows ends the process with the session, and end() never runs: a
    // setting changed just before, or one winzee.db had refused so far (owed
    // until flush), was lost.
    engine::WindowTracker::instance().on_session_end([] { settings::flush(); });

    // winzee.dll. It hides Windows' taskbar once the bars are up
    // (bars_up, from shell.dil), and then the bars take over the work areas.
    // WINZEE_WORKAREA_FIX=1 still asks for that by hand, without the DLL.
    link::start();
    steps.mark("link");
    steps.log();
}

void bars_up(int bars)
{
    link::bars_up(bars);
}

void quit()
{
    end(false);
}

void restart()
{
    end(true);
}

void open_settings()
{
    ui::Host::settingsAsked();
}

double zoom() { return ui::Cfg::uiScale().value / 100.0; }

double dp_px(HWND h)
{
    const UINT dpi = h ? ::GetDpiForWindow(h) : ::GetDpiForSystem();
    return (dpi ? dpi / 96.0 : 1.0) * dil::desktop::desktop_factor();
}

void place_floating_bar(const std::string& screen)
{
    if (ui::Cfg::position() != ui::BarPosition::Floating)
    {
        stop_waiting_for(kBarTitle);
        return;
    }
    HWND h = bar_window(screen);
    if (!h)
    {
        // Its window not shown yet (show() makes it in a later frame; the
        // bar.dil waited a fixed 500 ms for it): placed once a bar window is
        // shown -- again if that still leaves no one bar to place.
        when_own_window_shown(kBarTitle, [screen](HWND) { place_floating_bar(screen); });
        return;
    }
    stop_waiting_for(kBarTitle);
    // Winzoo's units: floatX and floatY in screen pixels, the width in dp
    // (its Scale()d floatWidth). A Winzoo user's bar opens where it was.
    const double r     = dp_px(h);
    const int    w     = (int)std::lround(ui::Cfg::floatWidth().value * r);
    const int    thick = (int)std::lround(ui::Cfg::thickness().value * r);
    const POINT  at    = on_screen(ui::Cfg::floatX(), ui::Cfg::floatY(), w, thick);
    if (at.x != ui::Cfg::floatX() || at.y != ui::Cfg::floatY())
        dil::log_info("winzee", "floating bar: saved place %d,%d is off screen, put at %d,%d", ui::Cfg::floatX(),
                      ui::Cfg::floatY(), (int)at.x, (int)at.y);
    ::SetWindowPos(h, HWND_TOPMOST, at.x, at.y, w, thick, SWP_NOACTIVATE);
    // Saved on a monitor of another scale than the one it was made on (the
    // primary): `r` was that one's, and the bar came up too short or too
    // long there until it was next dragged. Sized by the scale it has now, as
    // a drag's end does.
    const double now = dp_px(h);
    if (now > 0 && std::fabs(now - r) > 0.001)
    {
        const int   w2     = (int)std::lround(ui::Cfg::floatWidth().value * now);
        const int   thick2 = (int)std::lround(ui::Cfg::thickness().value * now);
        const POINT fit    = on_screen((int)at.x, (int)at.y, w2, thick2);
        ::SetWindowPos(h, nullptr, fit.x, fit.y, w2, thick2, SWP_NOACTIVATE | SWP_NOZORDER);
    }
}

void move_floating_bar(const std::string& screen, double dx, double dy, bool save)
{
    HWND h = bar_window(screen);
    if (!h || ui::Cfg::position() != ui::BarPosition::Floating)
        return;
    const double r = dp_px(h);
    RECT wr{};
    ::GetWindowRect(h, &wr);
    // Kept on the monitor under the pointer: clamped to the one the bar is
    // most on, each small step of a drag was held at that monitor's edge and
    // the bar could never be dragged onto another.
    POINT cur{};
    ::GetCursorPos(&cur);
    const POINT at = on_screen(wr.left + (int)std::lround(dx * r), wr.top + (int)std::lround(dy * r),
                               wr.right - wr.left, wr.bottom - wr.top,
                               ::MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST));
    int         x = at.x, y = at.y;
    ::SetWindowPos(h, nullptr, x, y, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
    if (save)   // in screen pixels, as Winzoo kept them
    {
        // Let go on a monitor of another scale: its size there (its width and
        // thickness are dp), where it was dropped -- it kept the old monitor's
        // pixels, too short or too long, until the next start. As the drag
        // ends, not on its way: each size change under the pointer would move
        // the press point in it.
        const double now   = dp_px(h);
        const int    w     = (int)std::lround(ui::Cfg::floatWidth().value * now);
        const int    thick = (int)std::lround(ui::Cfg::thickness().value * now);
        if (wr.right - wr.left != w || wr.bottom - wr.top != thick)
        {
            const POINT fit = on_screen(x, y, w, thick);
            x               = fit.x;
            y               = fit.y;
            ::SetWindowPos(h, nullptr, x, y, w, thick, SWP_NOACTIVATE | SWP_NOZORDER);
        }
        settings::set_int("floatX", x);
        settings::set_int("floatY", y);
    }
}

void rebuild_icons()
{
    engine::bump_icon_generation();
    pins::refresh_icons();
    apps::refresh_icons();
    tasks::refresh_icons();
    dil::log_info("winzee", "icons: rebuilt (every source changed)");
}

} // namespace app
} // namespace wz
