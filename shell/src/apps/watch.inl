// New and removed apps, as they happen.
//
// A part of src/apps.cpp, included there inside namespace wz::apps: not a
// translation unit of its own. It sees what the parts before it declare
// (src/apps.cpp lists them in order).

// ---- New and removed apps, as they happen
//
// The menu scanned every app on every opening (the Start Menu's folders and
// shell:AppsFolder, through COM, and wrote each row back). Now a worker waits
// on what changes the list: the user's and the machine's Start Menu folders
// (a shortcut added, removed or renamed) and the user's package registrations
// (a packaged app installed or removed: HKCU's AppModel Repository\Packages
// gains or loses a key). Each change scans once, after the burst an install
// makes has settled.
//
// Settled: 2 s with no change (each change sets the wait again) -- counted
// from the first change, an install writing shortcuts for 10 s scanned five
// times. At most 15 s from the first, so a folder that keeps changing is
// still scanned.
constexpr ULONGLONG kRescanQuietMs = 2000;
constexpr ULONGLONG kRescanMaxMs   = 15000;
ULONGLONG           g_rescan_first = 0;   // GetTickCount64 of the burst's first change, 0: none
ULONGLONG           g_rescan_last  = 0;   // ...and its latest
int                 g_rescan_gen   = 0;

void rescan_soon()
{
    const ULONGLONG now = ::GetTickCount64();
    if (!g_rescan_first)
        g_rescan_first = now;
    g_rescan_last = now;
    const ULONGLONG due  = std::min(g_rescan_last + kRescanQuietMs, g_rescan_first + kRescanMaxMs);
    const int       gen  = ++g_rescan_gen;
    dil::after((int)(due > now ? due - now : 0), [gen] {
        if (gen != g_rescan_gen)
            return;   // a later change set its own wait
        g_rescan_first = 0;
        rescan();
    });
}

void watch_app_sources()
{
    work::run("apps: watch for installed apps", [] {
        std::vector<HANDLE> waits;
        for (const KNOWNFOLDERID* id : { &FOLDERID_Programs, &FOLDERID_CommonPrograms })
        {
            PWSTR dir = nullptr;
            if (SUCCEEDED(::SHGetKnownFolderPath(*id, 0, nullptr, &dir)) && dir)
            {
                HANDLE h = ::FindFirstChangeNotificationW(
                    dir, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
                if (h != INVALID_HANDLE_VALUE)
                    waits.push_back(h);
            }
            ::CoTaskMemFree(dir);
        }
        HKEY   packages = nullptr;
        HANDLE regEvent = nullptr;
        if (::RegOpenKeyExW(HKEY_CURRENT_USER,
                            L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\"
                            L"Repository\\Packages",
                            0, KEY_NOTIFY, &packages) == ERROR_SUCCESS &&
            (regEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr)) != nullptr &&
            ::RegNotifyChangeKeyValue(packages, FALSE, REG_NOTIFY_CHANGE_NAME, regEvent, TRUE) == ERROR_SUCCESS)
            waits.push_back(regEvent);
        // What the watch holds, let go as it ends (the key and its event were
        // left open when the notice could not be asked for, and all of it when
        // the wait failed).
        const bool regWatched = regEvent && !waits.empty() && waits.back() == regEvent;
        auto       let_go     = [&] {
            for (HANDLE h : waits)
                if (h != regEvent)
                    ::FindCloseChangeNotification(h);
            if (regEvent)
                ::CloseHandle(regEvent);
            if (packages)
                ::RegCloseKey(packages);
        };
        if (!regWatched)
            dil::log_info("winzee", "apps: packaged apps' registrations are not watched: one installed shows after a "
                                    "Start Menu change or a restart");
        if (waits.empty())
        {
            dil::log_warning("winzee", "apps: nothing to watch: new apps show after a restart");
            let_go();
            return;
        }
        for (;;)
        {
            const DWORD r = ::WaitForMultipleObjects((DWORD)waits.size(), waits.data(), FALSE, INFINITE);
            if (r >= WAIT_OBJECT_0 + waits.size())
            {
                // The watch is over: said so, else new apps silently showed
                // only after a restart.
                dil::log_warning("winzee", "apps: the watch for new apps stopped (wait %lu, error %lu): new apps show "
                                           "after a restart", r, ::GetLastError());
                break;
            }
            HANDLE     h       = waits[r - WAIT_OBJECT_0];
            const bool package = h == regEvent;
            if (package)
            {
                // Asked for again: the notice is for one change. Refused (the
                // key deleted), its event never fires again -- said, not silent.
                const LSTATUS again = ::RegNotifyChangeKeyValue(packages, FALSE, REG_NOTIFY_CHANGE_NAME, regEvent, TRUE);
                if (again != ERROR_SUCCESS)
                    dil::log_warning("winzee", "apps: packaged apps' registrations are no longer watched (%ld)",
                                     (long)again);
                dil::post([] { g_rescan_packages = true; });
            }
            else if (!::FindNextChangeNotification(h))
            {
                // The folder cannot be watched any more (deleted, its drive
                // gone): its handle stays signalled, and the wait came back
                // at once, again and again -- a busy thread posting scans.
                // Left out; the other sources are still watched.
                dil::log_warning("winzee", "apps: a Start Menu folder is no longer watched (%lu)", ::GetLastError());
                ::FindCloseChangeNotification(h);
                waits.erase(waits.begin() + (r - WAIT_OBJECT_0));
                if (waits.empty())
                    break;
            }
            dil::post([] { rescan_soon(); });
        }
        let_go();
    }, work::Lasting);
}
