// A window and its pin: whether a pin runs as a window, what pinning a window
// saves, a path pinned to a bar.
//
// A part of src/pins.cpp, included there inside namespace wz::pins: not a
// translation unit of its own. It sees what the parts before it declare
// (src/pins.cpp lists them in order).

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

std::string pinned_as(const std::string& screen, const std::string& task_key)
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
                    return c;
        }
        else if (runs_as(t, hwnd))
            return t;
    }
    return {};
}

bool is_pinned(const std::string& screen, const std::string& task_key)
{
    return !pinned_as(screen, task_key).empty();
}

bool starts_as_pin(const std::string& pin, const std::string& task_key)
{
    if (pin.empty() || is_group_token(pin))
        return false;
    const Identity& id = identity_of(pin);
    if (!id.args)
        return true;   // the program itself (with the pin's own Parameters, if any)
    // A shortcut with arguments: only for a window that says it is that
    // shortcut's, by its AppUserModelID (as runs_as compares them).
    const HWND        hwnd = (HWND)(uintptr_t)strtoull(task_key.c_str(), nullptr, 10);
    const std::string app  = tasks::app_id(hwnd);
    return !id.aumid.empty() && app.size() > 6 && app.compare(0, 6, "aumid:") == 0 &&
           ascii_lower(app.substr(6)) == id.aumid;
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
    if (store::same_path(a, b))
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
