// What the menu's window calls: open and close, the search, a pick, the pins.
//
// A part of src/apps.cpp, included there inside namespace wz::apps: not a
// translation unit of its own. It sees what the parts before it declare
// (src/apps.cpp lists them in order).

bool updates_pending()
{
    // Windows Update's own marks, what its power menu goes by: the servicing
    // stack's RebootPending is also set by maintenance Windows offers no
    // update for (HeMiDock found), so it is not read.
    DWORD options = 0, size = sizeof options;
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, kOrchestrator, L"ShutdownFlyoutOptions", RRF_RT_REG_DWORD, nullptr, &options,
                       &size) == ERROR_SUCCESS &&
        options != 0)
        return true;
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\WindowsUpdate\\Auto Update\\RebootRequired", 0,
                        KEY_READ, &key) == ERROR_SUCCESS)
    {
        ::RegCloseKey(key);
        return true;
    }
    return false;
}

void refresh_icons() { refresh(); }

bool shell_item_idlist(const std::wstring& parsing, std::vector<unsigned char>& out)
{
    std::lock_guard<std::mutex> lock(g_idlists_lock);
    auto                        it = g_idlists.find(parsing);
    if (it == g_idlists.end())
        return false;
    out = it->second;
    return true;
}

void start()
{
    g_rows = std::make_unique<dil::VecModel<ui::AppRow>>();
    // The "g:" rows' icons: their parsing names do not parse back, their ID
    // lists do (engine::set_idlist_finder).
    engine::set_idlist_finder(&shell_item_idlist);

    // What winzee.db had, at once; the scan after.
    if (store::is_open())
    {
        auto r = qry::Apps::AllApps().run(store::db());
        if (r.success)
        {
            for (const auto& a : r.rows)
                g_pass = std::max<int64_t>(g_pass, a.scan);
            set_apps(std::move(r.rows));
        }
    }
    store::drop_old_launches();   // what was last started years ago
    load_launches();
    refresh();
    rescan();               // what changed while the shell was not running
    watch_app_sources();    // and from now on, as it changes
    // Every setting refresh() reads: the search's limits and sources and the
    // classic column's most used were left out -- an open
    // menu kept the old rows until the next key typed.
    settings::on_change([](const std::string& key) {
        static const char* const kKeys[] = { "appMenuFlattenMode",     "appMenuLayout",
                                             "appMenuPinnedPerMonitor", "appMenuSearchFuzzy",
                                             "appMenuSearchSystem",    "appMenuSearchSystemDynamic",
                                             "appMenuSearchMaxApps",   "appMenuSearchMaxTools",
                                             "appMenuClassicMostUsed" };
        if (key.empty() || std::any_of(std::begin(kKeys), std::end(kKeys), [&](const char* k) { return key == k; }))
            refresh();
    });
}

dil::Model<ui::AppRow>* rows() { return g_rows.get(); }

void toggle(const std::string& screen)
{
    if (g_open)
    {
        close();
        return;
    }
    g_screen    = screen;
    g_query.clear();
    g_grid_folder.clear();   // the grid opens at its top
    g_classic_all = false;   // classic: the pins and the most used
    g_was_front   = false;
    load_launches();   // the counts as they are now (launches since the last opening)
    refresh();
    tell_room();   // before it opens: its size is worked out as it does (appsmenu.dil fitSize)
    set_open(true);
    dil::post([] { place(); });
}

void toggle_at(int x, int y)
{
    // The point is the window in front's monitor (winzee.dll's choice, as
    // Windows' Start); appMenuOpenOn 1 takes the mouse's instead.
    POINT pt{ x, y };
    if (ui::Cfg::appMenuOpenOn().value == 1)
        ::GetCursorPos(&pt);
    toggle(store::narrow(engine::monitor_name(::MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY))));
}

void close()
{
    if (!g_open)
        return;
    set_open(false);
}

void set_query(const std::string& text)
{
    if (text == g_query)
        return;
    g_query = text;
    refresh();
}

void activate(const std::string& key)
{
    if (key.size() < 2)
        return;
    std::string rest = key.substr(2);
    if (key[0] == 'A' || key[0] == 'B')   // classic: All programs, and back
    {
        g_classic_all = key[0] == 'A';
        refresh();
        return;
    }
    if (key[0] == 'b')   // the grid's Back: one folder up
    {
        const size_t slash = g_grid_folder.find_last_of('\\');
        g_grid_folder      = slash == std::string::npos ? std::string() : g_grid_folder.substr(0, slash);
        refresh();
        return;
    }
    if (key[0] == 'f' && grid_layout())   // the grid: the folder opens in place
    {
        g_grid_folder = rest;
        refresh();
        return;
    }
    if (key[0] == 'f')
    {
        if (!g_expanded.erase(rest))
            g_expanded.insert(rest);
        refresh();
        return;
    }
    // Picked from a search: kept for the next time this is typed (an app's
    // row only; the query as the search folds it, the spaces around it off).
    if (key[0] == 'a')
    {
        std::string query = g_query;
        const size_t a = query.find_first_not_of(" \t");
        const size_t b = query.find_last_not_of(" \t");
        query = a == std::string::npos ? std::string() : query.substr(a, b - a + 1);
        if (!query.empty())
            store::note_pick(store::narrow(engine::fold(store::widen(query))), rest);
    }
    // A pin of the menu's own ("p:"): started as the pin is, with the options
    // a bar's pin of the same path has -- its row shows that pin's name
    // (rows.inl menu_pin_name), and started it without its parameters.
    if (key[0] == 'p')
        pins::launch_pin(rest, g_screen);
    else
        pins::launch(rest, g_screen);
    close();
}

std::string first_key()
{
    // Asked before the list is made (the .dil's Enter before start()): none.
    // It was read through the null model (refresh() checks it; this did not).
    if (!g_rows)
        return {};
    for (const auto& r : g_rows->rows())
        if (!r.folder)
            return r.key;
    return {};
}

namespace {

// What a row's key pins to the menu: the path after its prefix -- for one of
// the search's system tools ("s:devmgmt.msc"), its file found
// (system_tool_path), so the pin draws the tool's own icon; the bare command
// drew the generic one.
std::string menu_pin_path(const std::string& key)
{
    std::string rest = key.substr(2);
    if (key[0] == 's')
    {
        const std::string found = system_tool_path(rest);
        if (::GetFileAttributesW(store::widen(found).c_str()) != INVALID_FILE_ATTRIBUTES)
            return found;
    }
    return rest;
}

} // namespace

bool is_pinned(const std::string& key)
{
    if (key.size() < 2)
        return false;
    std::string path = menu_pin_path(key);
    for (const auto& p : store::pins(store::MenuPins, menu_list_key()))
        if (store::same_path(p, path))
            return true;
    return false;
}

void pin(const std::string& key)
{
    // Not a folder nor one of the list's own rows (the grid's and the classic
    // menu's Back, All programs: "b:", "B:", "A:"), which name no path: only
    // 'f' was refused, and the others pinned an empty entry, a blank pin that
    // started nothing.
    if (key.size() < 3 || key[0] == 'f' || key[0] == 'b' || key[0] == 'A' || key[0] == 'B' || is_pinned(key))
        return;
    const std::string path = menu_pin_path(key);
    if (path.empty())
        return;
    auto list = store::pins(store::MenuPins, menu_list_key());
    list.push_back(path);
    store::set_pins(store::MenuPins, menu_list_key(), list);
    refresh();
}

void unpin(const std::string& key)
{
    if (key.size() < 2)
        return;
    std::string path = menu_pin_path(key);
    auto        list = store::pins(store::MenuPins, menu_list_key());
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const std::string& p) { return store::same_path(p, path); }),
               list.end());
    store::set_pins(store::MenuPins, menu_list_key(), list);
    refresh();
}

namespace {

// The apps-menu list a bar on `screen` adds to: that monitor's own with
// appMenuPinnedPerMonitor, else the shared one.
std::string menu_list_for(const std::string& screen)
{
    return ui::Cfg::appMenuPinnedPerMonitor() ? pins::monitor_list(store::MenuPins, screen) : std::string();
}

HWND task_hwnd(const std::string& task_key)
{
    return (HWND)(uintptr_t)strtoull(task_key.c_str(), nullptr, 10);
}

} // namespace

bool window_pinned(const std::string& screen, const std::string& task_key)
{
    const HWND hwnd = task_hwnd(task_key);
    for (const auto& p : store::pins(store::MenuPins, menu_list_for(screen)))
        if (pins::runs_as(p, hwnd))
            return true;
    return false;
}

namespace {

// The path an app row's key stands for, when it can be a bar pin: an app
// ("a:") or a menu pin ("p:"); not a folder, a system tool or a task.
std::string bar_path_of(const std::string& key)
{
    if (key.size() < 3 || key[1] != ':' || (key[0] != 'a' && key[0] != 'p'))
        return {};
    return key.substr(2);
}

} // namespace

bool can_pin_to_bar(const std::string& key) { return !bar_path_of(key).empty(); }

bool bar_pinned(const std::string& key)
{
    const std::string path = bar_path_of(key);
    return !path.empty() && pins::path_pinned(g_screen, path);
}

void pin_to_bar(const std::string& key)
{
    const std::string path = bar_path_of(key);
    if (!path.empty())
        pins::pin_path(g_screen, path);
}

void unpin_from_bar(const std::string& key)
{
    const std::string path = bar_path_of(key);
    if (!path.empty())
        pins::unpin_path(g_screen, path);
}
