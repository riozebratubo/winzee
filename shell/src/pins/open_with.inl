// Files dropped on a pinned app: opened with it.
//
// A part of src/pins.cpp, included there inside namespace wz::pins: not a
// translation unit of its own. It sees what the parts before it declare
// (src/pins.cpp lists them in order).

// ---- Files dropped on a pinned app: opened with it (Windows' taskbar's way)

namespace {

std::vector<std::wstring> split_lines(const std::string& s)
{
    std::vector<std::wstring> out;
    size_t                    at = 0;
    while (at < s.size())
    {
        size_t end = s.find('\n', at);
        if (end == std::string::npos)
            end = s.size();
        std::string line = s.substr(at, end - at);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty())
            out.push_back(store::widen(line));
        at = end + 1;
    }
    return out;
}

// One argument as CommandLineToArgvW reads it back: in quotes, a quote
// escaped, the backslashes before a quote (or the closing one) doubled --
// "C:\" would otherwise end in \", an escaped quote.
std::wstring quote_arg(const std::wstring& a)
{
    std::wstring out = L"\"";
    size_t       backslashes = 0;
    for (wchar_t c : a)
    {
        if (c == L'\\')
        {
            ++backslashes;
            continue;
        }
        if (c == L'"')
        {
            out.append(backslashes * 2 + 1, L'\\');
            out += L'"';
        }
        else
        {
            out.append(backslashes, L'\\');
            out += c;
        }
        backslashes = 0;
    }
    out.append(backslashes * 2, L'\\');
    out += L'"';
    return out;
}

// What a pin starts, read for an open-with: a program (or a script) with its
// own arguments, folder and verb; or a packaged app's AppUserModelID.
struct OpenWith
{
    std::wstring program;
    std::wstring args;     // a shortcut's own, before the files
    std::wstring dir;
    std::wstring aumid;    // a packaged app (no program)
    bool         runas = false;   // a shortcut's "Run as administrator"
    int          show  = SW_SHOWNORMAL;
};

// COM up (a worker). False when the pin starts nothing a file can be handed
// to: a folder, a shell place.
bool read_open_with(const std::wstring& pin, OpenWith& o)
{
    static const std::wstring kApps = L"shell:appsfolder\\";
    if (pin.size() > kApps.size() && _wcsnicmp(pin.c_str(), kApps.c_str(), kApps.size()) == 0)
    {
        o.aumid = pin.substr(kApps.size());
        return true;
    }
    if (ends_with_lnk(pin))
    {
        IShellLinkW* link = nullptr;
        if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link)
            return false;
        bool          ok = false;
        IPersistFile* pf = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&pf))) && pf)
        {
            if (SUCCEEDED(pf->Load(pin.c_str(), STGM_READ)))
            {
                // The whole buffer offered for each: a path or folder past
                // MAX_PATH (a long-path program) was cut there.
                wchar_t buf[INFOTIPSIZE] = {};
                if (SUCCEEDED(link->GetPath(buf, INFOTIPSIZE, nullptr, SLGP_RAWPATH)) && buf[0])
                    o.program = expand(buf);
                buf[0] = 0;
                if (SUCCEEDED(link->GetArguments(buf, INFOTIPSIZE)))
                    o.args = buf;
                buf[0] = 0;
                if (SUCCEEDED(link->GetWorkingDirectory(buf, INFOTIPSIZE)) && buf[0])
                    o.dir = expand(buf);
                // Only what a shortcut may say (normal, maximized, minimized),
                // as jump_list.cpp reads it: 0 -- a link written without one
                // -- is SW_HIDE, and the app opened the files in a window it
                // never showed.
                int show = 0;
                if (SUCCEEDED(link->GetShowCmd(&show)) &&
                    (show == SW_SHOWNORMAL || show == SW_SHOWMAXIMIZED || show == SW_SHOWMINNOACTIVE))
                    o.show = show;
                IShellLinkDataList* data = nullptr;
                DWORD               flags = 0;
                if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&data))) && data)
                {
                    if (SUCCEEDED(data->GetFlags(&flags)))
                        o.runas = (flags & SLDF_RUNAS_USER) != 0;
                    data->Release();
                }
                // An MSI-advertised shortcut: its GetPath is its icon's file
                // under C:\Windows\Installer, which the dropped files were
                // handed to. Its real program, as the pin's identity reads it
                // (engine::shortcut_program); none found: it takes no files.
                if (flags & SLDF_HAS_DARWINID)
                    o.program = engine::shortcut_program(link, pin);
                // No file target: a packaged app's shortcut, by its ID.
                if (o.program.empty())
                {
                    IPropertyStore* props = nullptr;
                    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&props))) && props)
                    {
                        PROPVARIANT pv;
                        PropVariantInit(&pv);
                        if (SUCCEEDED(props->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
                            o.aumid = pv.pwszVal;
                        PropVariantClear(&pv);
                        props->Release();
                    }
                }
                ok = (!o.program.empty() && !is_folder(o.program)) || !o.aumid.empty();
            }
            pf->Release();
        }
        link->Release();
        return ok;
    }
    if (!drive_or_unc(pin) || is_folder(pin))
        return false;
    o.program = pin;
    // Either separator (folder_of): a "C:/..." pin had no folder here, and
    // the files opened in the shell's own.
    o.dir = folder_of(pin);
    return true;
}

// A packaged app activated for the files, as Explorer's "Open with" does.
bool activate_for_files(const std::wstring& aumid, const std::vector<std::wstring>& files)
{
    std::vector<PIDLIST_ABSOLUTE> ids;
    for (const auto& f : files)
    {
        PIDLIST_ABSOLUTE id = nullptr;
        if (SUCCEEDED(::SHParseDisplayName(f.c_str(), nullptr, &id, 0, nullptr)) && id)
            ids.push_back(id);
    }
    bool             ok  = false;
    IShellItemArray* arr = nullptr;
    if (!ids.empty() &&
        SUCCEEDED(::SHCreateShellItemArrayFromIDLists((UINT)ids.size(), (PCIDLIST_ABSOLUTE_ARRAY)ids.data(), &arr)) &&
        arr)
    {
        IApplicationActivationManager* aam = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER,
                                         IID_PPV_ARGS(&aam))) &&
            aam)
        {
            DWORD         pid = 0;
            const HRESULT hr  = aam->ActivateForFile(aumid.c_str(), arr, L"open", &pid);
            ok                = SUCCEEDED(hr);
            if (!ok)
                dil::log_warning("winzee", "pins: activating %s for the files failed (0x%08lx)",
                                 store::narrow(aumid).c_str(), (unsigned long)hr);
            aam->Release();
        }
        arr->Release();
    }
    for (auto id : ids)
        ::CoTaskMemFree(id);
    return ok;
}

} // namespace

bool open_with(const std::string& path, const std::string& files_utf8, const std::string& screen)
{
    std::vector<std::wstring> files = split_lines(files_utf8);
    if (path.empty() || is_group_token(path) || files.empty())
        return false;
    // Dropped on the Recycle Bin's pin: into the bin.
    if (is_bin(path))
    {
        recycle(std::move(files));
        return true;
    }
    const std::wstring pin = store::widen(path);
    // A program dropped onto its own pin is not handed to itself (it would
    // start a second copy with its own path as a file).
    const Identity& id = identity_of(path);
    if (!id.exe.empty())
        files.erase(std::remove_if(files.begin(), files.end(),
                                   [&](const std::wstring& f) { return _wcsicmp(f.c_str(), id.exe.c_str()) == 0; }),
                    files.end());
    if (files.empty())
        return true;   // taken: nothing left to open
    // Only what can start: a folder or a shell place takes no files -- the
    // bar pins them where they were let go instead (false).
    {
        const bool apps = _wcsnicmp(pin.c_str(), L"shell:AppsFolder\\", 17) == 0;
        if (!apps && !ends_with_lnk(pin) && (!drive_or_unc(pin) || (IsQuickLocalPath(pin) && is_folder(pin))))
            return false;
        // A shortcut to a folder (its target, read with the pin: identity_of)
        // takes none either. It was taken all the same, then turned down on
        // the worker: the files were neither opened nor pinned. A remote shortcut not
        // read yet is told apart there.
        if (ends_with_lnk(pin) && !id.exe.empty() && IsQuickLocalPath(id.exe) && is_folder(id.exe))
            return false;
    }
    ::AllowSetForegroundWindow(ASFW_ANY);
    HMONITOR on = nullptr;
    if (!screen.empty() && ui::Cfg::openAppsOnSameMonitor())
        on = bar_monitor(screen);
    const Place place = parse_place(store::pin_place(path));
    start_placing(moving_off() ? nullptr : on, true, launch_owner(path), place, path);
    const int          ticket  = g_placing.ticket;
    const std::wstring open_in = store::widen(store::pin_open_in(path));
    const std::wstring own     = expand(store::widen(store::pin_params(path)));   // the pin's "Parameters"
    // Laid out maximized: asked to open so, as launch() does -- with the
    // shortcut's own show command, it showed at its size a moment before the
    // hold maximized it.
    const bool maximized = place == Place::Max;
    work::run("pins: open files with", [path, pin, files, on, open_in, own, maximized, ticket] {
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        OpenWith o;
        bool     ok = false;
        if (!read_open_with(pin, o))
            dil::log_warning("winzee", "pins: %s takes no files", store::narrow(pin).c_str());
        else if (o.program.empty())
        {
            // A packaged app is activated for the files, and that takes no
            // command line: the pin's "Parameters" cannot go with them (its
            // Options say so). Said here too -- they were left out without a
            // word. (Not the parameters themselves: they may hold a key.)
            if (!own.empty())
                dil::log_info("winzee", "pins: %s is a packaged app: the files open without the pin's parameters",
                              path.c_str());
            ok = activate_for_files(o.aumid, files);
        }
        else
        {
            // The shortcut's own, the pin's, then the files.
            std::wstring params = o.args;
            if (!own.empty())
                params += (params.empty() ? L"" : L" ") + own;
            for (const auto& f : files)
            {
                if (!params.empty())
                    params += L' ';
                params += quote_arg(f);
            }
            std::wstring dir = open_in.empty() ? o.dir : expand(open_in);
            if (!dir.empty() && !is_folder(dir))
                dir = o.dir;
            SHELLEXECUTEINFOW sei{ sizeof sei };
            LaunchSite*       site = on ? new LaunchSite(on) : nullptr;
            // The site only, no SEE_MASK_HMONITOR (as shell_execute: the
            // STARTUPINFO monitor would take every popup the app makes).
            sei.fMask        = SEE_MASK_NOASYNC | SEE_MASK_FLAG_LOG_USAGE | (on ? SEE_MASK_FLAG_HINST_IS_SITE : 0) |
                        SEE_MASK_NOCLOSEPROCESS;
            sei.hInstApp     = reinterpret_cast<HINSTANCE>(static_cast<IServiceProvider*>(site));
            sei.lpVerb       = o.runas ? L"runas" : nullptr;
            sei.lpFile       = o.program.c_str();
            sei.lpParameters = params.c_str();
            sei.lpDirectory  = dir.empty() ? nullptr : dir.c_str();
            sei.nShow        = maximized ? SW_SHOWMAXIMIZED : o.show;
            ok               = ::ShellExecuteExW(&sei) != FALSE;
            // The error read first: the message's own calls may set it again.
            if (!ok)
                if (const DWORD err = ::GetLastError(); err != ERROR_CANCELLED)
                    dil::log_warning("winzee", "pins: opening the files with %s failed (%lu)",
                                     store::narrow(o.program).c_str(), err);
            const Started proc = started_of(ok ? sei.hProcess : nullptr);
            if (proc.pid)
                dil::post([ticket, proc] { launch_started(ticket, proc.pid, proc.created); });
            if (site)
                site->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        dil::log_info("winzee", "pins: %zu file(s) dropped on %s: %s", files.size(), path.c_str(),
                      ok ? "opened" : "not opened");
        if (ok)
            dil::post([path] { store::note_launch(path); });
        else   // nothing started: its window is not waited for (launch_failed)
            dil::post([ticket] { launch_failed(ticket); });
    });
    return true;
}
