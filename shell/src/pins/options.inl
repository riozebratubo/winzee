// The Options windows: a pinned group's, and a pinned app's (name, folder,
// window layout).
//
// A part of src/pins.cpp, included there inside namespace wz::pins: not a
// translation unit of its own. It sees what the parts before it declare
// (src/pins.cpp lists them in order).

// ---- A pinned group's Options window (ui/groupoptions.dil)

namespace {

// The group the window is open for, found again by its token as the name
// window's (NameAsk): the list may change while it is up.
struct GroupOptionsAsk
{
    std::string screen;
    int         index = -1;
    std::string token;
    int         ticket = 0;
};
GroupOptionsAsk g_group_options;

} // namespace

void ask_group_options(const std::string& screen, int index, const std::string& token)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    const GroupToken g = parse_group(list[(size_t)index]);
    g_group_options    = GroupOptionsAsk{ screen, index, list[(size_t)index], next_ticket() };
    ui::Pins::groupOptionsAsked(g_group_options.ticket, tr_args("%1 - Options", { g.name }), g.icons_only, g.columns);
}

void group_options_answered(int ticket, bool ok, bool icons_only, int columns)
{
    if (ticket != g_group_options.ticket)
        return;   // an ask no longer open
    const GroupOptionsAsk ask = g_group_options;
    g_group_options           = GroupOptionsAsk{};
    if (!ok || ask.token.empty())
        return;
    auto      list  = store::pins(store::BarPins, list_key(ask.screen));
    const int found = locate_group(list, ask.index, ask.token);
    if (found < 0)
        return;   // gone meanwhile
    const size_t at = (size_t)found;
    GroupToken   g  = parse_group(list[at]);
    g.icons_only = icons_only;
    g.columns    = std::max(1, std::min(kMaxGroupColumns, columns));
    list[at]     = build_group(g);
    dil::log_info("winzee", "pins: group %s: %s, %d columns", g.name.c_str(), icons_only ? "icons only" : "names",
                  g.columns);
    write(ask.screen, list);
}

// ---- A pinned app's Options window (ui/pinoptions.dil)

namespace {

// The path the Options window is open for ("" none) and its ask's ticket,
// frame thread.
std::string g_options_path;
std::string g_options_default_name;   // the name it has without one of the user's, as the ask gave it
int         g_options_ticket = 0;

// (The same question as drive_or_unc, above: one rule for both.)
bool on_disk_path(const std::wstring& f) { return drive_or_unc(f); }

// A packaged app: it starts in no folder of the caller's, but takes parameters.
bool packaged_app(const std::wstring& f) { return _wcsnicmp(f.c_str(), L"shell:AppsFolder\\", 17) == 0; }

// Where a pin starts when no "Open in" is set, and whether one can be set:
// a program's or a document's folder; a shortcut's Start in, else its
// target's folder. Not for a folder, a packaged app or a shell name, which
// start in no folder of theirs. A worker with COM: it reads the disk.
struct OpenInFacts
{
    std::wstring dflt;
    bool         can = false;
};
OpenInFacts open_in_facts(const std::wstring& file)
{
    OpenInFacts f;
    if (!on_disk_path(file))
        return f;
    if (!ends_with_lnk(file))
    {
        if (!is_folder(file))
        {
            f.can  = true;
            f.dflt = folder_of(file);
        }
        return f;
    }
    IShellLinkW* link = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link)
        return f;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&pf))) && pf)
    {
        if (SUCCEEDED(pf->Load(file.c_str(), STGM_READ)))
        {
            wchar_t target[INFOTIPSIZE] = {};
            wchar_t work[INFOTIPSIZE]   = {};
            // A shortcut to a packaged app or a shell place has no file
            // target, and a folder's opens no program there.
            if (SUCCEEDED(link->GetPath(target, INFOTIPSIZE, nullptr, SLGP_RAWPATH)) && target[0])
            {
                // expand(): as written when the expanded text does not fit
                // (the call's result was taken for "done" whatever it said).
                const std::wstring t = expand(target);
                if (!is_folder(t))
                {
                    f.can = true;
                    if (SUCCEEDED(link->GetWorkingDirectory(work, INFOTIPSIZE)) && work[0])
                        f.dflt = expand(work);
                    else
                        f.dflt = folder_of(t);
                }
            }
        }
        pf->Release();
    }
    link->Release();
    return f;
}

// The Options window's "Window" choices, in its drop-down's order
// (ui/pinoptions.dil): "" first, as the app places it.
const char* const kPlaces[] = { "", "max", "left", "right", "top", "bottom", "snap-right", "snap-left" };

int place_index(const std::string& place)
{
    for (int i = 0; i < (int)std::size(kPlaces); ++i)
        if (place == kPlaces[i])
            return i;
    return 0;
}

} // namespace

void ask_options(const std::string& path)
{
    if (path.empty() || is_group_token(path))
        return;
    g_options_path         = path;
    g_options_default_name = default_name_of(path);
    g_options_ticket       = next_ticket();
    // The default folder is learned by the worker below; until then, a file's own folder.
    const std::wstring file = store::widen(path);
    ui::Pins::optionsAsked(g_options_ticket, tr_args("%1 - Options", { name_of(path) }), name_of(path),
                           g_options_default_name, store::pin_params(path), store::pin_open_in(path), place_index(store::pin_place(path)),
                           ends_with_lnk(file) ? std::string() : store::narrow(folder_of(file)), on_disk_path(file),
                           on_disk_path(file) || packaged_app(file));
    work::run("pins: shortcut folder read", [ticket = g_options_ticket, file] {
        const HRESULT     co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const OpenInFacts f  = open_in_facts(file);
        if (SUCCEEDED(co))
            ::CoUninitialize();
        dil::post([ticket, dflt = store::narrow(f.dflt), can = f.can, params = f.can || packaged_app(file)] {
            if (g_options_ticket != ticket)
                return;   // the window was closed or opened for another pin meanwhile
            ui::Pins::optionsFolderLearned(ticket, dflt, can, params);
        });
    });
}

void options_answered(int ticket, bool ok, const std::string& name, const std::string& params,
                      const std::string& open_in, int place)
{
    if (ticket != g_options_ticket)
        return;   // an ask no longer open
    const std::string path = g_options_path;
    g_options_path.clear();
    g_options_ticket = 0;
    if (!ok || path.empty())
        return;
    // Left as the default (or emptied): saved as none, so the pin goes on
    // following the app's own name (a language change, a renamed shortcut).
    // Both cleaned: a default longer than a name may be is no change either.
    std::string own = clean_name(name);
    if (own == clean_name(g_options_default_name))
        own.clear();
    if (own != store::pin_name(path))
    {
        store::set_pin_name(path, own);
        dil::log_info("winzee", "pins: %s is named %s", path.c_str(), own.empty() ? "by default" : own.c_str());
        refresh_all();
        apps::refresh_icons();   // the apps menu's pin of it shows the same name
    }
    // As typed, the blanks around it off. Not written to the log: it may hold
    // a password or a key.
    const size_t      p0   = params.find_first_not_of(" \t\r\n");
    const size_t      p1   = params.find_last_not_of(" \t\r\n");
    const std::string with = p0 == std::string::npos ? std::string() : params.substr(p0, p1 - p0 + 1);
    if (with != store::pin_params(path))
    {
        store::set_pin_params(path, with);
        dil::log_info("winzee", "pins: %s starts with %s", path.c_str(), with.empty() ? "no parameters" : "parameters of its own");
    }
    // Trimmed, without a trailing '\' (but "C:\" kept), quotes dropped (a
    // path pasted from "Copy as path").
    std::string dir = open_in;
    dir.erase(std::remove(dir.begin(), dir.end(), '"'), dir.end());
    const size_t a = dir.find_first_not_of(" \t");
    const size_t b = dir.find_last_not_of(" \t");
    dir = a == std::string::npos ? std::string() : dir.substr(a, b - a + 1);
    while (dir.size() > 3 && (dir.back() == '\\' || dir.back() == '/'))
        dir.pop_back();
    // A drive alone ("C:") is that drive's current folder, not its root.
    if (dir.size() == 2 && dir[1] == ':' && ((dir[0] >= 'A' && dir[0] <= 'Z') || (dir[0] >= 'a' && dir[0] <= 'z')))
        dir += '\\';
    // Written when changed only, as the name and the parameters are: each
    // OK wrote both again, and said so, whatever had been touched.
    if (dir != store::pin_open_in(path))
    {
        store::set_pin_open_in(path, dir);
        dil::log_info("winzee", "pins: %s opens in %s", path.c_str(), dir.empty() ? "its own folder" : dir.c_str());
    }
    const std::string where = place >= 0 && place < (int)std::size(kPlaces) ? kPlaces[place] : "";
    if (where != store::pin_place(path))
    {
        store::set_pin_place(path, where);
        dil::log_info("winzee", "pins: %s window layout: %s", path.c_str(), where.empty() ? "as it opens" : where.c_str());
    }
}

void browse_open_in(int ticket, const std::string& start)
{
    if (ticket != g_options_ticket)
        return;
    // One at a time, as the other pickers: a double click on Browse... opened
    // two (the second click came before the first disabled the Options
    // window), and with no owner any number.
    if (picker_open(g_folder_picker))
        return;
    // Windows' folder picker, on an STA thread of its own (ask_pin_program),
    // owned by the Options window when it is in front.
    HWND  fg  = ::GetForegroundWindow();
    DWORD pid = 0;
    ::GetWindowThreadProcessId(fg, &pid);
    HWND parent = pid == ::GetCurrentProcessId() ? fg : nullptr;
    const std::wstring title = store::widen(tr("Open in"));   // on the frame thread (ask_pin_program)
    const bool ran = work::run("pins: folder picker", [start, parent, ticket, title] {
        picker_running(g_folder_picker);
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::wstring     chosen;
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) && dlg)
        {
            dlg->SetTitle(title.c_str());
            DWORD opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
            IShellItem* at = nullptr;
            if (!start.empty() &&
                SUCCEEDED(::SHCreateItemFromParsingName(store::widen(start).c_str(), nullptr, IID_PPV_ARGS(&at))) && at)
            {
                dlg->SetFolder(at);
                at->Release();
            }
            if (SUCCEEDED(dlg->Show(parent)))
            {
                IShellItem* item = nullptr;
                if (SUCCEEDED(dlg->GetResult(&item)) && item)
                {
                    PWSTR p = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p)
                    {
                        chosen = p;
                        ::CoTaskMemFree(p);
                    }
                    item->Release();
                }
            }
            dlg->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        picker_done(g_folder_picker);
        if (!chosen.empty())
            dil::post([ticket, dir = store::narrow(chosen)] {
                if (g_options_ticket != ticket)
                    return;   // closed meanwhile
                ui::Pins::openInBrowsed(ticket, dir);
            });
    }, work::Lasting);
    // Not started (no thread to be had): free to be asked again.
    if (!ran)
        picker_done(g_folder_picker);
}
