// The bars' rows: a pin's name and icon, what app it stands for (its
// identity), which pins step aside for running apps, and the module's start.
//
// A part of src/pins.cpp, included there inside namespace wz::pins: not a
// translation unit of its own. It sees what the parts before it declare
// (src/pins.cpp lists them in order).

std::string stem(const std::string& path)
{
    size_t slash = path.find_last_of("\\/");
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0)
        name.resize(dot);
    return name;
}

// The name Winzee gives a pinned app, the user's own aside (name_of): as the
// apps menu lists it, else the file's name. A
// packaged app's path says only its ID -- the file's name of
// "shell:AppsFolder\Microsoft.WindowsCalculator_8wekyb3d8bbwe!App" was
// "Microsoft".
std::string default_name_of(const std::string& path)
{
    if (is_bin(path))
        return bin_name();
    const std::string listed = apps::app_name(path);
    if (!listed.empty())
        return listed;
    // A folder's is its whole last part: "my.project" was "my", as if the rest
    // were a file's type, and a drive ("D:\") had no name at all. Asked of a
    // local disk only (the frame thread); elsewhere as a file's.
    std::string dir = path;
    while (dir.size() > 3 && (dir.back() == '\\' || dir.back() == '/'))
        dir.pop_back();
    const std::wstring wide = store::widen(dir);
    if (IsQuickLocalPath(wide) && is_folder(wide))
        return dir.size() <= 3 ? dir : dir.substr(dir.find_last_of("\\/") + 1);
    const std::string name = stem(dir);
    return name.empty() ? dir : name;
}

// A pinned app's name, shown in a group's popup, its Options window's title
// and its tooltip: the user's own (its Options' "Name"), else the default.
std::string name_of(const std::string& path)
{
    const std::string own = store::pin_name(path);
    return own.empty() ? default_name_of(path) : own;
}

// A pinned path's picture. The Recycle Bin's: its icon as it is now -- another
// source as it fills or empties, so the picture is read again (the provider
// reads only the number in front) -- and its state followed from the first
// time a bar shows it. On the bar, in a group and as a group's cover alike:
// only a pin of the bar's own had it, and a bin in a group kept its first
// picture.
std::string icon_of(const std::string& path)
{
    std::string icon = engine::file_icon_source(path);
    if (is_bin(path))
    {
        watch_bin();
        icon += g_bin_full ? "/full" : "/empty";
    }
    return icon;
}

ui::PinRow row_of(const std::string& token)
{
    ui::PinRow r;
    r.token = token;
    if (token.size() >= 2 && token[0] == kSep && token[1] == kMarker)
    {
        const GroupToken g = parse_group(token);
        r.group            = true;
        r.name             = g.name;
        r.iconsOnly        = g.icons_only;
        r.columns          = g.columns;
        for (const auto& child : g.children)
        {
            r.childPaths.push_back(child);
            r.childNames.push_back(name_of(child));
            r.childIcons.push_back(icon_of(child));
        }
        r.icon = g.cover.empty() ? std::string() : icon_of(g.cover);
        return r;
    }
    r.path = token;
    r.name = name_of(token);
    r.icon = icon_of(token);
    return r;
}

bool is_group_token(const std::string& t) { return t.size() >= 2 && t[0] == kSep && t[1] == kMarker; }

// ---- What a pin stands for, to know its app's windows
//
// A pin is a program's path, a shortcut (winzoo's pins, the apps menu's) or
// a packaged app ("shell:AppsFolder\<aumid>"). Compared with a window's exe
// alone, a shortcut or a packaged app never matched: "Pin to taskbar" was
// offered again, the pin never stepped aside and Win+digit started a second
// copy.
struct Identity
{
    std::wstring exe;     // the program it starts ("" none known)
    std::string  aumid;   // its AppUserModelID, lower case ("" none)
    bool         args = false;   // a shortcut with arguments of its own: a command, not the program alone
};
std::unordered_map<std::string, Identity> g_identities;   // frame thread

// A shortcut's program and AppUserModelID, read from the file. Any thread
// with COM (IShellLink); it may wait on the disk -- or on a network share
// that is slow or gone, which is why it is not done on the frame thread.
Identity read_shortcut(const std::string& path)
{
    Identity     id;
    IShellLinkW* link = nullptr;
    if (SUCCEEDED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
    {
        IPersistFile* file = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))))
        {
            if (SUCCEEDED(file->Load(store::widen(path).c_str(), STGM_READ)))
            {
                // An MSI-advertised shortcut's real program, not its icon's
                // file under C:\Windows\Installer: its pin stepped aside for
                // no window, and "Pin" never found it.
                id.exe = engine::shortcut_program(link, store::widen(path));
                wchar_t args[INFOTIPSIZE] = {};
                id.args = SUCCEEDED(link->GetArguments(args, INFOTIPSIZE)) && wcsspn(args, L" \t") < wcslen(args);
                IPropertyStore* props = nullptr;
                if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&props))))
                {
                    PROPVARIANT pv;
                    PropVariantInit(&pv);
                    if (SUCCEEDED(props->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
                        id.aumid = ascii_lower(store::narrow(pv.pwszVal));
                    PropVariantClear(&pv);
                    props->Release();
                }
            }
            file->Release();
        }
        link->Release();
    }
    return id;
}

bool is_shortcut(const std::string& low) { return low.size() > 4 && low.compare(low.size() - 4, 4, ".lnk") == 0; }

// Shortcuts being read on a worker (read_later), frame thread: each once at a time.
std::unordered_set<std::string> g_reading;
bool                            g_reads_landed = false;   // a refresh for them is on its way

// A shortcut on a share or a removable drive, read on a thread of its own:
// read on the frame thread, one on a share that was slow or gone froze every
// bar. Until it is read it matches nothing (or what it matched before, when
// it is read again); then it is kept and the pins worked out again -- once
// for however many land together, not once each.
void read_later(const std::string& path)
{
    if (!g_reading.insert(path).second)
        return;   // being read already
    const bool ran = work::run("pins: shortcut read", [path] {
        // Let go only if taken (as shell_execute): an init that failed has
        // nothing to undo.
        const HRESULT co   = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        Identity      read = read_shortcut(path);
        if (SUCCEEDED(co))
            ::CoUninitialize();
        dil::post([path, read = std::move(read)]() mutable {
            g_reading.erase(path);
            g_identities[path] = std::move(read);
            if (g_reads_landed)
                return;
            g_reads_landed = true;
            dil::after(16, [] {
                g_reads_landed = false;
                refresh_all();
            });
        });
    });
    // Not started (no thread to be had): free to be asked again.
    if (!ran)
        g_reading.erase(path);
}

const Identity& identity_of(const std::string& path)
{
    auto it = g_identities.find(path);
    if (it != g_identities.end())
        return it->second;
    Identity id;
    static const std::string kApps = "shell:appsfolder\\";
    const std::string        low   = ascii_lower(path);
    if (low.compare(0, kApps.size(), kApps) == 0)
        id.aumid = low.substr(kApps.size());
    else if (is_shortcut(low))
    {
        // On this machine's own disk (the Start Menu's, the desktop's): read
        // now, a small file -- its target is not looked at. Read later, every
        // first look at such a shortcut answered "not that app": the apps
        // menu's first right-click offered "Pin to taskbar" for an app pinned
        // by its program, and pins stepped aside a moment late.
        if (IsQuickLocalPath(store::widen(path)))
            id = read_shortcut(path);
        else
        {
            static const Identity kUnread;
            read_later(path);
            return kUnread;
        }
    }
    else
        id.exe = native_path(store::widen(path));
    return g_identities.emplace(path, std::move(id)).first->second;
}

// Explorer's program, whose process makes every folder window.
std::wstring explorer_program()
{
    wchar_t     dir[MAX_PATH] = {};
    const UINT  n             = ::GetWindowsDirectoryW(dir, MAX_PATH);
    return n && n < MAX_PATH ? std::wstring(dir) + L"\\explorer.exe" : std::wstring();
}

bool ends_with_exe(const std::wstring& f)
{
    return f.size() > 4 && _wcsicmp(f.c_str() + f.size() - 4, L".exe") == 0;
}

// An unpackaged app's ID as the Apps folder makes it -- its program under a
// known folder, "{6D809377-6AF0-444B-8957-A3773F02200E}\Notepad++\notepad++.exe"
// -- as that program's path; "" for any other ID.
std::wstring program_of_app_id(const std::string& id)
{
    const size_t close = id.find('}');
    if (id.empty() || id[0] != '{' || close == std::string::npos || close + 1 >= id.size() || id[close + 1] != '\\')
        return {};
    KNOWNFOLDERID folder{};
    if (FAILED(::CLSIDFromString(store::widen(id.substr(0, close + 1)).c_str(), &folder)))
        return {};
    PWSTR root = nullptr;
    std::wstring out;
    if (SUCCEEDED(::SHGetKnownFolderPath(folder, 0, nullptr, &root)) && root)
        out = std::wstring(root) + store::widen(id.substr(close + 1));
    ::CoTaskMemFree(root);
    return ends_with_exe(out) ? out : std::wstring();
}

// Whose window a launch of `path` brings (LaunchOwner): a program's, a
// shortcut's program, a packaged app's ID; Explorer's for a folder. A shell
// name, a document or a script names no program here: anyone's.
LaunchOwner launch_owner(const std::string& path)
{
    LaunchOwner            o;
    static const std::string kApps = "shell:appsfolder\\";
    const std::string        low   = ascii_lower(path);
    if (low.compare(0, kApps.size(), kApps) == 0)
    {
        const std::string id = path.substr(kApps.size());
        o.exe                = program_of_app_id(id);
        if (o.exe.empty())
            o.aumid = ascii_lower(id);
        return o;
    }
    if (low.compare(0, 6, "shell:") == 0 || low.compare(0, 2, "::") == 0)
        return o;
    std::wstring program = native_path(store::widen(path));
    if (is_shortcut(low))
    {
        const Identity& id = identity_of(path);   // a remote one not read yet: anyone's
        // Its ID either way: a packaged app's shortcut has only that, and a
        // launcher's (a web app's chrome_proxy.exe, Update.exe) names the
        // window by it, not by its program (of_launch).
        o.aumid = id.aumid;
        if (id.exe.empty())
            return o;
        program = id.exe;
    }
    // A program by its full path only: a bare name ("cmd.exe", a system tool
    // of the apps menu's search) is found by Windows, wherever it is.
    if (!drive_or_unc(program))
        return o;
    if (ends_with_exe(program))
    {
        o.exe     = program;
        o.console = console_program(program);
    }
    else if (IsQuickLocalPath(program) && is_folder(program))
        o.exe = explorer_program();
    return o;
}

// The shortcuts read again (icons rebuilt, pins healed): a local one is
// forgotten and read again as it is next asked for; a remote one keeps what
// it said until its new reading lands -- forgotten, every pin stepping aside
// for a running app came back for that while.
void reread_shortcuts()
{
    for (auto it = g_identities.begin(); it != g_identities.end();)
    {
        const std::string low = ascii_lower(it->first);
        if (!is_shortcut(low))
            ++it;   // a program or a packaged app: its path says it all
        else if (IsQuickLocalPath(store::widen(it->first)))
            it = g_identities.erase(it);
        else
        {
            read_later(it->first);
            ++it;
        }
    }
}

// The running apps as last seen (windows_changed): what decides whether the
// rows need making again.
std::vector<std::string> g_running;

// Each bar shows only its own monitor's windows (tasks.cpp's refresh_bar:
// showCurrentMonitorAppsOnly, with a bar on every monitor).
bool per_monitor_buttons()
{
    return ui::Cfg::showCurrentMonitorAppsOnly() && ui::Cfg::taskbarMonitorMode() == ui::MonitorMode::EveryMonitor;
}

// Whether the bar on `screen` has a button for `w`: a pin steps aside only
// for a window its own bar shows -- for one on another monitor, this bar
// showed neither the pin nor a button. (refresh_bar asks
// the same of each monitor once, for all its windows.)
bool bar_shows(const std::string& screen, const engine::TrackedWindow& w)
{
    return !per_monitor_buttons() || engine::monitor_name(w.monitor) == store::widen(screen);
}

// What runs on a bar, as runs_as() compares a pin with a window -- gathered
// once per refresh, so each pin is a look-up or two: runs_as() for every pin
// and every window did a tracker look-up and copied and lower-cased the
// window's app each time.
struct Running
{
    bool                            any = false;
    std::unordered_set<std::string> aumids;         // windows' own IDs, lower case
    std::unordered_set<std::wstring> programs;      // every window's program and its app's (folded)
    std::unordered_set<std::wstring> programs_bare; // ...of the windows with no ID of their own
};

std::wstring fold_path(std::wstring s)
{
    if (!s.empty())
        ::CharUpperBuffW(s.data(), (DWORD)s.size());
    return s;
}

bool runs_in(const Running& r, const std::string& path)
{
    const Identity& id = identity_of(path);
    // Both with an ID: it alone says (runs_as); the program only for a window
    // that has none.
    if (!id.aumid.empty() && r.aumids.count(id.aumid))
        return true;
    if (id.exe.empty())
        return false;
    const auto& programs = id.aumid.empty() ? r.programs : r.programs_bare;
    return programs.count(fold_path(id.exe)) != 0;
}

void refresh_bar(Bar& bar)
{
    // Winzoo's pinnedAppsAsButtonsWhenOpen off: an app's pin steps aside
    // while it has a window on this bar (its task button stands for it).
    Running running;
    const std::wstring wscreen = store::widen(bar.screen);
    // Whether each monitor is this bar's, asked once per monitor (bar_shows'
    // rule): GetMonitorInfo was called for every window at every refresh.
    const bool                         per_monitor = per_monitor_buttons();
    std::unordered_map<HMONITOR, bool> mine;
    auto shows = [&](const engine::TrackedWindow& w) {
        if (!per_monitor)
            return true;
        auto [it, fresh] = mine.try_emplace(w.monitor, false);
        if (fresh)
            it->second = engine::monitor_name(w.monitor) == wscreen;
        return it->second;
    };
    if (!ui::Cfg::pinnedAppsAsButtonsWhenOpen())
        for (const auto& w : engine::WindowTracker::instance().windows())
            if (shows(w))
            {
                running.any           = true;
                const std::string app = tasks::app_id(w.hwnd);
                const bool        own = app.size() > 6 && app.compare(0, 6, "aumid:") == 0;
                if (own)
                    running.aumids.insert(ascii_lower(app.substr(6)));
                for (const std::wstring* p : { &w.exe, &w.app_exe })
                    if (!p->empty())
                    {
                        const std::wstring f = fold_path(*p);
                        running.programs.insert(f);
                        if (!own)
                            running.programs_bare.insert(f);
                    }
            }
    std::vector<ui::PinRow> want;
    int                     at = 0;
    for (const auto& t : store::pins(store::BarPins, list_key(bar.screen)))
    {
        const int here = at++;
        // Its shortcut read now (identity_of; a remote one on a worker):
        // known by the time a click or a Win+digit asks what it runs as.
        if (!is_group_token(t))
            (void)identity_of(t);
        if (running.any && !is_group_token(t) && runs_in(running, t))
            continue;
        ui::PinRow r = row_of(t);
        r.at         = here;
        want.push_back(std::move(r));
    }
    if (want == bar.rows->rows())
        return;
    // Row by row, each pin by its token: a pin stepping aside for its running
    // app (or coming back) leaves the others' buttons as they are -- the
    // whole list was assigned, every pin made again at each launch and close.
    // A token twice in a list (two empty groups of one name) is told by which
    // of that token's pins it is (from Maczee): such a list was assigned.
    auto ids = [](const std::vector<ui::PinRow>& rows) {
        std::vector<std::string>             out;
        std::unordered_map<std::string, int> seen;
        out.reserve(rows.size());
        for (const auto& r : rows)
            out.push_back(r.token + '\x04' + std::to_string(seen[r.token]++));
        return out;
    };
    sync_rows_as(*bar.rows, want, ids(bar.rows->rows()), ids(want));
}

void refresh_all()
{
    for (auto& [name, bar] : g_bars)
        refresh_bar(bar);
}

// A name as a group may carry: no marker characters, trimmed, at most 64
// bytes of UTF-8 -- cut before a character, not inside one: cut at byte 64
// alone, a long name in another script (Portuguese, CJK, an emoji) could end
// in half a character, shown as a replacement mark.
std::string clean_name(std::string s)
{
    s.erase(std::remove_if(s.begin(), s.end(),
                           [](char c) { return c == kSep || c == kCover || c == kOpts || c == '\r' || c == '\n'; }),
            s.end());
    auto trim = [](std::string& t) {
        const size_t a = t.find_first_not_of(" \t");
        const size_t b = t.find_last_not_of(" \t");
        t = a == std::string::npos ? std::string() : t.substr(a, b - a + 1);
    };
    trim(s);
    if (s.size() > 64)
    {
        size_t n = 64;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)   // s[n] a continuation byte: inside a character
            --n;
        s.resize(n);
        trim(s);   // the cut may leave a space at the end
    }
    return s;
}

// The dialogs' asks (api_pins.dil): each has a ticket of its own, and an
// answer is taken only with the ticket of the ask open now.
int g_tickets = 0;
int next_ticket() { return ++g_tickets; }

// What the name window was opened for.
struct NameAsk
{
    enum Kind { None, NewGroup, RenameGroup } kind = None;
    std::string screen;
    int         index = -1;   // the group, for RenameGroup
    std::string token;        // ...and what it was then: found again by it, as the list may change meanwhile
    int         ticket = 0;
};
NameAsk g_ask;

// A pinned app's options (its Options window: "Name", "Parameters", ...)
// are kept by the pin's path, and stayed when the pin went: an app pinned
// again months later came back under the name, in the folder and with the
// layout its old pin had, with nothing to say why. Dropped here, after a
// list was written, for every path pinned nowhere any more -- on no bar's
// list (the shared one, each monitor's), in no group, and not in an apps
// menu's pins (which show the same name). Nothing is dropped when a list
// could not be read: an empty answer then is not "pinned nowhere".
void drop_orphan_options()
{
    const auto open_in = store::pin_open_ins();
    const auto place   = store::pin_places();
    const auto name    = store::pin_names();
    const auto params  = store::all_pin_params();
    if (open_in.empty() && place.empty() && name.empty() && params.empty())
        return;
    const unsigned                  failures = store::read_failures();
    std::unordered_set<std::string> pinned;
    for (const store::PinList which : { store::BarPins, store::MenuPins })
    {
        std::vector<std::string> monitors = store::pin_monitors(which);
        monitors.push_back("");   // the shared list (pin_monitors leaves it out)
        for (const auto& m : monitors)
            for (const auto& t : store::pins(which, m))
            {
                if (!is_group_token(t))
                {
                    pinned.insert(t);
                    continue;
                }
                for (const auto& child : parse_group(t).children)
                    pinned.insert(child);
            }
    }
    if (store::read_failures() != failures)
        return;
    int dropped = 0;
    for (const auto& [path, v] : open_in)
        if (!pinned.count(path))
            store::set_pin_open_in(path, {}), ++dropped;
    for (const auto& [path, v] : place)
        if (!pinned.count(path))
            store::set_pin_place(path, {}), ++dropped;
    for (const auto& [path, v] : name)
        if (!pinned.count(path))
            store::set_pin_name(path, {}), ++dropped;
    for (const auto& [path, v] : params)
        if (!pinned.count(path))
            store::set_pin_params(path, {}), ++dropped;
    if (dropped)
        dil::log_info("winzee", "pins: %d option(s) of apps no longer pinned dropped", dropped);
}

void write(const std::string& screen, const std::vector<std::string>& list)
{
    store::set_pins(store::BarPins, list_key(screen), list);
    drop_orphan_options();
    // Bars sharing the list (all of them, without per-monitor pins) follow.
    refresh_all();
}

} // namespace

namespace {
void sweep_pinned_shortcuts();   // below, with the relaunch shortcuts
} // namespace

void start()
{
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "pinnedAppsPerMonitor" || key == "pinnedAppsAsButtonsWhenOpen" ||
            key == "showCurrentMonitorAppsOnly" || key == "taskbarMonitorMode")
            refresh_all();
    });
    // winzee.db is open by now (app.cpp opens it before the modules start).
    sweep_pinned_shortcuts();
}

dil::Model<ui::PinRow>* rows_for(const std::string& screen)
{
    WZ_FRAME_THREAD();
    auto it = g_bars.find(screen);
    if (it == g_bars.end())
    {
        Bar bar;
        bar.screen = screen;
        bar.rows   = std::make_unique<dil::VecModel<ui::PinRow>>();
        it         = g_bars.emplace(screen, std::move(bar)).first;
        refresh_bar(it->second);
    }
    return it->second.rows.get();
}

void names_changed() { refresh_all(); }

void displays_changed()
{
    // monitor_id's answers were forgotten by the tracker first, so each
    // bar's list_key is the monitor on its output now.
    refresh_all();
}
