// End task, close and minimize; what an app told the taskbar of a window
// (progress, overlay).
//
// A part of src/tasks.cpp, included there inside namespace wz::tasks: not a
// translation unit of its own. It sees what the parts before it declare
// (src/tasks.cpp lists them in order).

namespace {

// The last process said in shell.log to be one that cannot be ended: said
// once, not at every right-click of its window.
DWORD g_end_refused_pid = 0;

// When the process started (FILETIME as a number), 0 not known.
ULONGLONG started_at(HANDLE p)
{
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!::GetProcessTimes(p, &created, &exited, &kernel, &user))
        return 0;
    return ((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime;
}

// Windows' End task setting is on, wherever this Windows keeps it (read each
// time a menu opens: the user may switch it with winzee running).
bool end_task_enabled() { return end_task_setting::on(); }

std::wstring image_of(DWORD pid)
{
    std::wstring exe;
    if (HANDLE p = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid))
    {
        // A longer path than MAX_PATH too (path_util.h, as the tracker's
        // process_path): a program deep in a long folder had no image here,
        // and so no End task.
        exe = GetProcessImagePath(p);
        ::CloseHandle(p);
    }
    return exe;
}

// The file name of an image path: "C:\...\Code.exe" -> "Code.exe".
const wchar_t* file_of(const std::wstring& exe)
{
    const size_t slash = exe.find_last_of(L"\\/");
    return exe.c_str() + (slash == std::wstring::npos ? 0 : slash + 1);
}

bool is_class(HWND hwnd, const wchar_t* cls)
{
    wchar_t name[64] = {};
    return ::GetClassNameW(hwnd, name, _countof(name)) && wcscmp(name, cls) == 0;
}

// A packaged app's AppUserModelID, from its process; "" for an unpackaged one.
std::wstring process_aumid(DWORD pid) { return GetProcessAumid(pid); }   // path_util.h

// The process that draws the window: its own, except for a packaged app's
// frame, which is ApplicationFrameHost's (every such app's -- never what to
// end). The app's process owns the frame's Windows.UI.Core.CoreWindow: a
// child of the frame while the app shows, a top-level window of its own while
// it is minimized, found then by the frame's AppUserModelID (Wisp's way,
// ..\wisp\src\commands\open_windows.rs owner). 0: not known.
DWORD content_pid(HWND hwnd)
{
    DWORD frame = 0;
    ::GetWindowThreadProcessId(hwnd, &frame);
    if (!frame || _wcsicmp(file_of(image_of(frame)), L"ApplicationFrameHost.exe") != 0)
        return frame;
    struct Find { DWORD frame; DWORD pid; } in{ frame, 0 };
    ::EnumChildWindows(hwnd, [](HWND child, LPARAM lp) -> BOOL {
        auto* f = reinterpret_cast<Find*>(lp);
        if (!is_class(child, L"Windows.UI.Core.CoreWindow"))
            return TRUE;
        DWORD pid = 0;
        ::GetWindowThreadProcessId(child, &pid);
        if (pid && pid != f->frame)
            f->pid = pid;
        return f->pid ? FALSE : TRUE;
    }, reinterpret_cast<LPARAM>(&in));
    if (in.pid)
        return in.pid;
    const std::string app = app_of(hwnd);
    if (app.compare(0, 6, "aumid:") != 0)
        return 0;
    const std::wstring aumid = store::widen(app.substr(6));
    HWND after = nullptr;
    while (HWND core = ::FindWindowExW(nullptr, after, L"Windows.UI.Core.CoreWindow", nullptr))
    {
        after     = core;
        DWORD pid = 0;
        ::GetWindowThreadProcessId(core, &pid);
        if (pid && pid != frame && _wcsicmp(process_aumid(pid).c_str(), aumid.c_str()) == 0)
            return pid;
    }
    return 0;
}

} // namespace

std::string end_task_target(const std::string& key)
{
    if (!end_task_enabled())
        return {};
    HWND hwnd = hwnd_of(key);
    if (!::IsWindow(hwnd))
        return {};
    const DWORD pid = content_pid(hwnd);
    if (!pid || pid == ::GetCurrentProcessId())
        return {};
    // Asked whether it could be ended -- and when it started, and its image
    // -- through one handle, then let go. (Its image was read through a
    // handle of its own first, the process opened twice at every right-click.)
    HANDLE p = ::OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!p)
    {
        const DWORD        err = ::GetLastError();
        const std::wstring exe = image_of(pid);   // for the line below only
        // Most often another integrity level (an elevated app): no item, as
        // the pick could only fail. Said once per process. (Explorer's is
        // never offered, below: not said either.)
        if (pid != g_end_refused_pid && !exe.empty() && _wcsicmp(file_of(exe), L"explorer.exe") != 0)
        {
            g_end_refused_pid = pid;
            dil::log_info("winzee", "tasks: End task: %s (pid %lu) cannot be opened (%lu): not offered",
                          store::narrow(file_of(exe)).c_str(), pid, err);
        }
        return {};
    }
    const std::wstring exe = GetProcessImagePath(p);
    // Explorer's windows (a folder window): ending it takes the desktop -- and
    // winzee.dll -- with it. Windows' own taskbar does not offer it either.
    if (exe.empty() || _wcsicmp(file_of(exe), L"explorer.exe") == 0)
    {
        ::CloseHandle(p);
        return {};
    }
    const bool      running = ::WaitForSingleObject(p, 0) != WAIT_OBJECT_0;
    const ULONGLONG started = started_at(p);
    ::CloseHandle(p);
    if (!running || !started)
        return {};
    return std::to_string(pid) + "/" + std::to_string(started);
}

void end_task(const std::string& target)
{
    // "<pid>/<start>", as end_task_target named it.
    const size_t slash = target.find('/');
    if (slash == std::string::npos)
        return;
    const DWORD     pid     = (DWORD)strtoul(target.c_str(), nullptr, 10);
    const ULONGLONG started = strtoull(target.c_str() + slash + 1, nullptr, 10);
    if (!pid || !started)
        return;
    HANDLE p = ::OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!p)
    {
        // ERROR_INVALID_PARAMETER: no such process any more. Anything else is a
        // refusal, which was said to be "gone" too.
        if (const DWORD err = ::GetLastError(); err == ERROR_INVALID_PARAMETER)
            dil::log_info("winzee", "tasks: End task: pid %lu is gone already", pid);
        else
            dil::log_warning("winzee", "tasks: End task: pid %lu cannot be opened (%lu): not ended", pid, err);
        return;
    }
    const std::string name = store::narrow(file_of(GetProcessImagePath(p)));   // through the handle held
    if (started_at(p) != started)
    {
        // The menu's process exited meanwhile and Windows gave its ID to another.
        dil::log_info("winzee", "tasks: End task: pid %lu exited meanwhile (now %s): nothing ended", pid,
                      name.c_str());
        ::CloseHandle(p);
        return;
    }
    // TerminateProcess's own error, read before the wait below: the message
    // gave whatever that wait left.
    const bool  ended = ::TerminateProcess(p, 1) != FALSE;
    const DWORD err   = ended ? 0 : ::GetLastError();
    if (ended || ::WaitForSingleObject(p, 0) == WAIT_OBJECT_0)
        dil::log_info("winzee", "tasks: End task: %s (pid %lu) ended", name.c_str(), pid);
    else
        dil::log_warning("winzee", "tasks: End task: %s (pid %lu) not ended (%lu)", name.c_str(), pid, err);
    ::CloseHandle(p);
}

void close(const std::string& key)
{
    HWND hwnd = acting_of(hwnd_of(key));
    if (::IsWindow(hwnd))
        ::PostMessageW(hwnd, WM_SYSCOMMAND, SC_CLOSE, 0);
}

void on_info(const IpcTaskInfo& rec)
{
    // The overlay's HICON is the DLL's, valid only until this WM_COPYDATA returns.
    // Drawn only when it changed: a progress step carries the same overlay.
    std::shared_ptr<Pixels> px;
    auto                    known = g_info.find(rec.hwnd);
    const bool same_overlay = known != g_info.end() && known->second.overlay && known->second.gen == rec.overlayGen;
    if (!rec.gone && rec.overlay && !same_overlay)
    {
        px = std::make_shared<Pixels>();
        if (!engine::icon_to_rgba((HICON)(uintptr_t)rec.overlay, 32, px->rgba, px->w, px->h))
            px.reset();
    }
    // A new overlay that could not be drawn: none is shown. The one before
    // stayed under the new one's number -- an old badge for a new count.
    const bool has_overlay = rec.overlay != 0 && (px || same_overlay);
    dil::post([rec, px, has_overlay] {
        {
            std::lock_guard<std::mutex> lock(g_overlays_lock);
            if (rec.gone || !has_overlay)
                g_overlays.erase(rec.hwnd);
            else if (px)
                g_overlays[rec.hwnd] = std::move(*px);
        }
        if (rec.gone)
            g_info.erase(rec.hwnd);
        else
        {
            Info&      i      = g_info[rec.hwnd];
            const bool ending = rec.progressState == 0 && i.state != 0;
            i.gen     = rec.overlayGen;
            i.overlay = has_overlay;
            if (ending)
            {
                // Shown as it was until the end holds (or new progress came).
                // Held once: every later record that still says "none" (an
                // overlay changed meanwhile) started the hold again, and an
                // app changing its overlay more often than the hold lasts
                // kept its bar for good.
                if (!i.ending)
                {
                    i.ending            = true;
                    const uint32_t hold = i.hold = ++g_hold_seq;
                    const uint32_t hwnd = rec.hwnd;
                    dil::after(kProgressHoldMs, [hwnd, hold] {
                        auto it = g_info.find(hwnd);
                        if (it == g_info.end() || it->second.hold != hold)
                            return;
                        it->second.state  = 0;
                        it->second.value  = 0;
                        it->second.ending = false;
                        if (!it->second.overlay)
                            g_info.erase(it);   // nothing left of it to show
                        patch_soon(IpcHwnd(hwnd));   // its button only
                    });
                }
            }
            else
            {
                // New progress (or none where none shows): a held end is off.
                i.hold = ++g_hold_seq;
                i.ending = false;
                i.state  = rec.progressState;
                i.value  = rec.progressValue;
                // No progress and no overlay: nothing to keep (winzee.dll
                // forgets it too).
                if (i.state == 0 && i.value == 0 && !i.overlay)
                    g_info.erase(rec.hwnd);
            }
        }
        patch_soon(IpcHwnd(rec.hwnd));   // its button only
    });
}

void reset_info()
{
    g_info.clear();
    {
        std::lock_guard<std::mutex> lock(g_overlays_lock);
        g_overlays.clear();
    }
    refresh_all();
}

bool is_primary(const std::string& screen)
{
    return screen == primary_screen();
}

void minimize(const std::string& key)
{
    HWND hwnd = acting_of(hwnd_of(key));
    if (::IsWindow(hwnd) && !::IsIconic(hwnd))
        ::PostMessageW(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
}
