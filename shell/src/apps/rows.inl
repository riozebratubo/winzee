// The menu's rows: names in order, an app's row, the folders' tree, and the
// list made again (layouts, the search).
//
// A part of src/apps.cpp, included there inside namespace wz::apps: not a
// translation unit of its own. It sees what the parts before it declare
// (src/apps.cpp lists them in order).

// Names in the user's own order (their language's, accents where it puts
// them, "App 2" before "App 10"), not by their bytes: "Écran" came after "Z".
bool name_less(const std::wstring& a, const std::wstring& b)
{
    return ::CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, a.c_str(),
                             (int)a.size(), b.c_str(), (int)b.size(), nullptr, nullptr, 0) == CSTR_LESS_THAN;
}
// While it is open: the foreground followed (EVENT_SYSTEM_FOREGROUND), not
// looked at every 100 ms -- it closes once something else comes in front.
HWINEVENTHOOK                              g_front_hook = nullptr;
// A change came in while a scan ran: scanned again once it is done.
bool                                       g_rescan_again = false;

std::string stem(const std::string& path)
{
    size_t      slash = path.find_last_of("\\/");
    std::string name  = slash == std::string::npos ? path : path.substr(slash + 1);
    size_t      dot   = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0)
        name.resize(dot);
    return name;
}

std::string menu_list_key()
{
    if (!ui::Cfg::appMenuPinnedPerMonitor())
        return {};
    return pins::monitor_list(store::MenuPins, g_screen);
}

// What a row is, from its key -- the one place that reads a key's prefix for
// the windows (api_apps.dil AppRowKind): "a:<path>" an app, "p:<path>" a pin,
// "f:<folder>" a folder, "s:<command>" one of Windows' tools, "g:<parsing
// name>" a shell item the search found, "b:" the grid's Back, "A:" classic's
// All programs and "B:" its Back.
ui::AppRowKind row_kind(const std::string& key)
{
    switch (key.empty() ? '\0' : key[0])
    {
    case 'p': return ui::AppRowKind::Pin;
    case 'f': return ui::AppRowKind::Folder;
    case 's': return ui::AppRowKind::Tool;
    case 'g': return ui::AppRowKind::Place;
    case 'b': return ui::AppRowKind::GridBack;
    case 'A': return ui::AppRowKind::AllPrograms;
    case 'B': return ui::AppRowKind::ClassicBack;
    default: return ui::AppRowKind::App;
    }
}

// ASCII lower case: what _stricmp compares by.
std::string ascii_lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

// What look-ups read of each app, made once per list (set_apps): each was
// worked out again for every app at every look-up -- a linear search with a
// string compare per app for each pin's name, its folder widened and
// upper-cased per app for each folder of the tree, a versionless copy of
// every name for each pin after a scan.
std::unordered_map<std::string, size_t> g_path_index;   // ascii_lower(path) -> its place in g_apps
std::vector<std::wstring>               g_folder_w;     // parallel to g_apps: its folder, wide
std::vector<std::wstring>               g_folder_k;     // ...and as folder_key() has it
// ascii_lower(its shortcut's folder) + '\n' + versionless(its name) -> how
// many apps have that, and the first one's place (renamed_to).
std::unordered_map<std::string, std::pair<int, size_t>> g_renames;
// The apps by name, in the user's order (name_less): places in g_apps. The
// flat list sorted every app with CompareStringEx at each refresh.
std::vector<size_t>                     g_by_name;

const wz::db::App* app_at(const std::string& path)
{
    auto it = g_path_index.find(ascii_lower(path));
    return it == g_path_index.end() ? nullptr : &g_apps[it->second];
}

ui::AppRow app_row(const wz::db::App& a, int depth, const char* prefix)
{
    ui::AppRow r;
    r.key   = std::string(prefix) + a.path;
    r.name  = a.name;
    r.icon  = engine::file_icon_source(a.path);
    r.depth = depth;
    r.path  = a.path;
    return r;
}

std::string pin_name(const std::string& p);   // below

// A menu pin's name as its row shows it: the user's own, when the same path
// is pinned on a bar and named there (its Options' "Name") -- the bar showed
// that name and the menu's pin of the same app the default one -- else the
// app's as the list has it (`listed`, null: no app of the list), else
// pin_name's.
std::string menu_pin_name(const std::string& p, const wz::db::App* listed)
{
    const std::string own = store::pin_name(p);
    if (!own.empty())
        return own;
    return listed ? listed->name : pin_name(p);
}

// A menu pin's name when it is no app of the list: a task of Windows' All
// Tasks folder by its own name (read in, if need be), else the file's stem.
std::string pin_name(const std::string& p)
{
    if (p.compare(0, 2, "::") == 0)
    {
        for (const auto& t : g_shell_tools)
            if (t.parsing == p)
                return t.name;
        load_shell_tools();   // named once it is read (it refreshes the open menu)
    }
    // One of the search's system tools, pinned from its row (pin): by its
    // name there ("Device Manager"), not its file's ("devmgmt").
    const std::string s = stem(p);
    for (const auto& t : kSystemTools)
        if (_stricmp(stem(t.command).c_str(), s.c_str()) == 0)
            return tr(t.name);
    return s;
}

// A Start Menu folder's path as the file system tells folders apart: case
// aside. The user's Programs and all users' may spell one folder two ways
// ("Accessories", "accessories"); the scan merges them (app_scanner.cpp),
// but each app keeps its own spelling -- matched by it exactly, a folder
// opened showed only the apps of the spelling it was listed under.
// Upper-cased in place: the same length, character for
// character, so a place in it is a place in the path.
std::wstring folder_key(const std::wstring& folder)
{
    std::wstring k = folder;
    if (!k.empty())
        ::CharUpperBuffW(k.data(), (DWORD)k.size());
    return k;
}

// The folders directly inside `parent` ("" the root), and its apps, by name;
// with `nest`, an open folder's own rows under it (the list's tree).
void tree(const std::string& parent, int depth, std::vector<ui::AppRow>& out, bool nest = true)
{
    std::map<std::wstring, std::string> folders;   // folder_key(name) -> name, as first listed
    std::vector<const wz::db::App*>     here;
    const std::string                   pre  = parent.empty() ? "" : parent + "\\";
    const std::wstring                  pkey = folder_key(store::widen(parent));
    const std::wstring                  prek = folder_key(store::widen(pre));
    for (size_t n = 0; n < g_apps.size() && n < g_folder_k.size(); ++n)
    {
        const auto&         a  = g_apps[n];
        const std::wstring& wf = g_folder_w[n];
        const std::wstring& k  = g_folder_k[n];
        if (k == pkey)
            here.push_back(&a);
        else if (k.size() > prek.size() && k.compare(0, prek.size(), prek) == 0)
        {
            const std::wstring rest = wf.substr(prek.size());
            const std::wstring name = rest.substr(0, rest.find(L'\\'));
            folders.emplace(folder_key(name), store::narrow(name));
        }
    }
    struct Entry { std::wstring sort; bool folder; std::string name; const wz::db::App* app; };
    std::vector<Entry> all;
    for (const auto& [k, name] : folders)
        all.push_back({ store::widen(name), true, name, nullptr });
    for (const auto* a : here)
        all.push_back({ store::widen(a->name), false, a->name, a });
    std::stable_sort(all.begin(), all.end(), [](const Entry& x, const Entry& y) { return name_less(x.sort, y.sort); });

    for (const auto& e : all)
    {
        if (!e.folder)
        {
            out.push_back(app_row(*e.app, depth, "a:"));
            continue;
        }
        std::string path = pre + e.name;
        ui::AppRow  r;
        r.key      = "f:" + path;
        r.name     = e.name;
        r.folder   = true;
        r.expanded = g_expanded.count(path) != 0;
        r.depth    = depth;
        out.push_back(r);
        if (nest && r.expanded)
            tree(path, depth + 1, out);
    }
}

void refresh()
{
    if (!g_rows)
        return;
    std::vector<ui::AppRow> want;
    // The query without the spaces around it: a space typed after a word
    // ranked "studio " under "studio" (held only as "its words in any order"),
    // and a lone space searched for nothing and found nothing -- it shows the
    // menu as it is, as no query does.
    std::string query = g_query;
    {
        const size_t a = query.find_first_not_of(" \t");
        const size_t b = query.find_last_not_of(" \t");
        query = a == std::string::npos ? std::string() : query.substr(a, b - a + 1);
    }
    if (!query.empty())
    {
        // Every app that matches, best first. How it matched comes first --
        // the whole name, its start, a word's start, anywhere, its letters in
        // order (engine::match_kind) -- and among apps that matched the same
        // way, how well and how much each is used count together: the score
        // there only tells a shorter name or an earlier place apart (at most
        // a few hundred), and an app used often and lately is worth as much
        // (kUsage). Before, the starts only broke exact ties, which hardly
        // ever happen: "te" always put the shortest name first, whatever was
        // started every day. For letters in order the
        // score's own differences are small, and so is what usage adds.
        const std::wstring needle  = engine::fold(store::widen(query));
        const bool         partial = ui::Cfg::appMenuSearchFuzzy();
        const int64_t      now     = unix_now();
        constexpr double   kUsage      = 300.0;
        constexpr double   kUsageLoose = 40.0;
        // `pick`: its score as this query's usual pick (picks_for), 0 none.
        struct Hit { int kind; double rank; const wz::db::App* app; double pick; };
        const std::unordered_map<std::string, double> picked = picks_for(needle);
        std::vector<Hit>    hits;
        std::vector<size_t> matched;   // every app that matched, for the next key typed
        auto consider = [&](size_t k) {
            int sc   = engine::match_score(g_folded[k], needle, partial);
            int kind = sc ? engine::match_kind(sc) : 0;
            // Not by its name: by its program's file name, as written only
            // (no letters in order), a kind lower.
            if (!sc && k < g_folded_exe.size() && !g_folded_exe[k].text.empty())
            {
                sc   = engine::match_score(g_folded_exe[k], needle, false);
                kind = sc ? std::max(0, engine::match_kind(sc) - 1) : 0;
            }
            if (sc)
            {
                const auto& a = g_apps[k];
                const auto  pk = picked.find(a.path);
                hits.push_back({ kind, sc + usage_of(a.path, now) * (kind ? kUsage : kUsageLoose), &a,
                                 pk == picked.end() ? 0.0 : pk->second });
                matched.push_back(k);
            }
        };
        // The query typed on (the last one with more letters after it): only
        // the apps the last one matched can match it -- a name holds the
        // longer query, as written or its letters in order, only where it held
        // the shorter. Not across the short queries' own rules (one or two
        // letters must start a word) nor with words in any order (a word of
        // one letter must start a word): every app is scored then.
        const bool narrower = g_last_search.valid && g_last_search.gen == g_list_gen &&
                              g_last_search.partial == partial && g_last_search.needle.size() >= 3 &&
                              needle.size() > g_last_search.needle.size() &&
                              needle.compare(0, g_last_search.needle.size(), g_last_search.needle) == 0 &&
                              needle.find(L' ') == std::wstring::npos;
        if (narrower)
        {
            for (size_t k : g_last_search.hits)
                if (k < g_apps.size() && k < g_folded.size())
                    consider(k);
        }
        else
            for (size_t k = 0; k < g_apps.size() && k < g_folded.size(); ++k)
                consider(k);
        g_last_search = LastSearch{ needle, partial, g_list_gen, std::move(matched), true };
        std::stable_sort(hits.begin(), hits.end(), [](const Hit& x, const Hit& y) {
            // What the user usually picks for this query first, the most
            // picked before the less; then as before.
            if (x.pick != y.pick)
                return x.pick > y.pick;
            return x.kind != y.kind ? x.kind > y.kind : x.rank > y.rank;
        });
        const size_t max_apps  = (size_t)ui::Cfg::appMenuSearchMaxApps().value;
        const size_t max_tools = (size_t)ui::Cfg::appMenuSearchMaxTools().value;
        for (size_t i = 0; i < hits.size() && i < max_apps; ++i)
            want.push_back(app_row(*hits[i].app, 0, "a:"));

        // Windows' own tools too (Winzoo's appMenuSearchSystem): with
        // appMenuSearchSystemDynamic, every task of Windows' "All Tasks"
        // folder (read once, on a worker: load_shell_tools); else, or while
        // it is being read, the curated table, by name or the words they are
        // known by. After the apps, at most appMenuSearchMaxTools (10 by default).
        const bool dynamic = ui::Cfg::appMenuSearchSystemDynamic();
        // Two letters typed, not two bytes: one accented letter ("é") is two
        // in UTF-8, and alone already searched Windows' tools.
        const bool two = needle.size() >= 2;
        if (ui::Cfg::appMenuSearchSystem() && two && dynamic)
            load_shell_tools();
        if (ui::Cfg::appMenuSearchSystem() && two && dynamic && g_tools_state == 2 &&
            !g_shell_tools.empty())
        {
            struct Hit { int score; const ShellTool* tool; };
            std::vector<Hit> found;
            for (const auto& t : g_shell_tools)
                if (int sc = engine::match_score(t.folded, needle, partial))
                    found.push_back({ sc, &t });
            std::stable_sort(found.begin(), found.end(), [](const Hit& x, const Hit& y) {
                return x.score != y.score ? x.score > y.score : x.tool->name.size() < y.tool->name.size();
            });
            // The folder lists some tasks twice: once by name, and once by
            // item -- its parsing name is the row's key, which must be one
            // row's alone (sync_rows).
            std::set<std::string> seen, items;
            for (size_t i = 0; i < found.size() && seen.size() < max_tools; ++i)
            {
                if (items.count(found[i].tool->parsing) || !seen.insert(found[i].tool->name).second)
                    continue;
                items.insert(found[i].tool->parsing);
                ui::AppRow r;
                r.key  = "g:" + found[i].tool->parsing;
                r.name = found[i].tool->name;
                r.icon = engine::file_icon_source(found[i].tool->parsing);
                want.push_back(r);
            }
        }
        else if (ui::Cfg::appMenuSearchSystem() && two)
        {
            struct Tool { int score; const SystemTool* tool; };
            // `there`: this Windows has it. Home has no Group Policy, Local
            // Security Policy or Local Users and Groups console: each was found
            // all the same, and picked, nothing opened.
            // The consoles and applets only, which are System32's own; a
            // program may be an alias elsewhere (Snipping Tool's).
            struct FoldedTool { engine::FoldedName name; std::wstring keywords; bool there; };
            static const std::vector<FoldedTool> folded_tools = [] {
                std::vector<FoldedTool> v;
                for (const auto& t : kSystemTools)
                {
                    const std::string cmd   = t.command;
                    const bool        ours  = cmd.size() > 4 && (cmd.compare(cmd.size() - 4, 4, ".msc") == 0 ||
                                                         cmd.compare(cmd.size() - 4, 4, ".cpl") == 0);
                    const bool        there = !ours || ::GetFileAttributesW(store::widen(system_dir_path(t.command)).c_str()) !=
                                                           INVALID_FILE_ATTRIBUTES;
                    v.push_back({ engine::fold_name(store::widen(t.name)), engine::fold(store::widen(t.keywords)), there });
                }
                return v;
            }();
            std::vector<Tool> tools;
            size_t            k = 0;
            for (const auto& t : kSystemTools)
            {
                const FoldedTool& f  = folded_tools[k++];
                if (!f.there)
                    continue;
                int               sc = engine::match_score(f.name, needle, partial);
                if (!sc && f.keywords.find(needle) != std::wstring::npos)
                    sc = 1;   // one of its words
                if (sc)
                    tools.push_back({ sc, &t });
            }
            std::stable_sort(tools.begin(), tools.end(), [](const Tool& x, const Tool& y) { return x.score > y.score; });
            for (size_t i = 0; i < tools.size() && i < max_tools; ++i)
            {
                ui::AppRow r;
                r.key  = std::string("s:") + tools[i].tool->command;
                r.name = tr(tools[i].tool->name);
                r.icon = engine::file_icon_source(system_tool_path(tools[i].tool->command));
                want.push_back(r);
            }
        }
    }
    else if (grid_layout() && !g_grid_folder.empty())
    {
        // A folder open in the grid: Back, then what it holds.
        ui::AppRow back;
        back.key    = "b:";
        back.name   = tr("Back");
        back.folder = true;
        want.push_back(back);
        tree(g_grid_folder, 0, want, false);
    }
    else if (classic_layout() && !g_classic_all)
    {
        // Windows 7's left column: the pins, the most used apps, All programs.
        std::vector<std::string> pinned = store::pins(store::MenuPins, menu_list_key());
        for (const auto& p : pinned)
        {
            ui::AppRow r;
            const wz::db::App* a = app_at(p);
            r.key    = "p:" + p;
            r.name   = menu_pin_name(p, a);
            r.icon   = engine::file_icon_source(p);
            r.path   = p;
            r.pinned = true;
            want.push_back(r);
        }
        if (!want.empty())
            want.back().lastPinned = true;
        {
            // By how much each is used (usage_of: how often, by how lately),
            // as the search ranks them, the count breaking ties. By the count
            // alone, an app started often long ago kept the top for good.
            const auto&   counts = g_launches;
            const int64_t now    = unix_now();
            struct Used { double usage; int64_t count; const wz::db::App* app; };
            std::vector<Used> used;
            // The pins by path, case aside (as app_at looks paths up): one
            // look-up per app, not a compare with every pin.
            std::unordered_set<std::string> pinned_keys;
            for (const auto& p : pinned)
                pinned_keys.insert(ascii_lower(p));
            for (const auto& a : g_apps)
            {
                // Its count first: most apps were never started from here, and
                // each was looked for among the pins before that was asked.
                auto c = counts.find(a.path);
                if (c == counts.end() || c->second <= 0)
                    continue;
                if (!pinned_keys.count(ascii_lower(a.path)))
                    used.push_back({ usage_of(a.path, now), (int64_t)c->second, &a });
            }
            std::stable_sort(used.begin(), used.end(), [](const Used& x, const Used& y) {
                return x.usage != y.usage ? x.usage > y.usage : x.count > y.count;
            });
            const size_t most = (size_t)ui::Cfg::appMenuClassicMostUsed().value;
            for (size_t i = 0; i < used.size() && i < most; ++i)
                want.push_back(app_row(*used[i].app, 0, "a:"));
            if (!used.empty() && most > 0)
                want.back().lastPinned = true;   // the line before All programs
        }
        ui::AppRow all;
        all.key    = "A:";
        all.name   = tr("All programs");
        all.folder = true;
        want.push_back(all);
    }
    else if (classic_layout())
    {
        // All programs: Back, then the whole tree.
        ui::AppRow back;
        back.key        = "B:";
        back.name       = tr("Back");
        back.folder     = true;
        back.lastPinned = true;
        want.push_back(back);
        tree("", 0, want);
    }
    else
    {
        // The pins first, then everything (winzoo's flatten "All": one list).
        for (const auto& p : store::pins(store::MenuPins, menu_list_key()))
        {
            ui::AppRow r;
            const wz::db::App* a = app_at(p);
            r.key    = "p:" + p;
            r.name   = menu_pin_name(p, a);
            r.icon   = engine::file_icon_source(p);
            r.path   = p;
            r.pinned = true;
            want.push_back(r);
        }
        if (!want.empty())
            want.back().lastPinned = true;
        if (ui::Cfg::appMenuFlattenMode().value == 2)
        {
            for (size_t n : g_by_name)   // sorted once per list (set_apps)
                if (n < g_apps.size())
                    want.push_back(app_row(g_apps[n], 0, "a:"));
        }
        else
            tree("", 0, want, !grid_layout());   // the grid: one level at a time
    }
    // Row by row: a folder opened or closed inserts or removes its rows and the
    // list keeps its scroll position (assign() made it again, at the top).
    for (auto& r : want)
        r.kind = row_kind(r.key);
    sync_rows(*g_rows, want);
}
