// Starting a pin: an app, a folder, a shell place.
//
// A part of src/pins.cpp, included there inside namespace wz::pins: not a
// translation unit of its own. It sees what the parts before it declare
// (src/pins.cpp lists them in order).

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
    launch(path, screen, store::pin_open_in(path), store::pin_place(path), store::pin_params(path));
}

void launch(const std::string& path, const std::string& screen, const std::string& open_in_utf8,
            const std::string& place_name, const std::string& params_utf8)
{
    std::wstring file = store::widen(path);
    if (file.empty())
        return;
    const std::wstring open_in = store::widen(open_in_utf8);
    const std::wstring params  = expand(store::widen(params_utf8));   // as a shortcut's own are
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
    // explorer.exe with parameters ("/select,C:\a.txt"): started, as they say
    // what it opens. A folder itself takes none.
    const bool explorer_with = folder != file && !params.empty();
    if (!folder.empty() && !explorer_with &&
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
    work::run("pins: launch", [file, on, ask_folder, started, open_in, params, show, ticket] {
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
        if (shell_execute(file, on, open_in, show, &proc, params))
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
