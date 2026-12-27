// The apps' index: pins healed after an app's update, a scan's result kept, a
// scan started.
//
// A part of src/apps.cpp, included there inside namespace wz::apps: not a
// translation unit of its own. It sees what the parts before it declare
// (src/apps.cpp lists them in order).

// A name with its version numbers left out, lower case: "Qt Creator 19.0.1
// (Community)" and "Qt Creator 20.0.2 (Community)" are the same app.
std::string versionless(const std::string& name)
{
    std::string out;
    for (char c : name)
    {
        if ((c >= '0' && c <= '9') || c == '.')
            continue;
        if (c == ' ' && (out.empty() || out.back() == ' '))
            continue;
        out += (char)tolower((unsigned char)c);
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

std::string parent_dir(const std::string& path)
{
    const size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

// A pinned shortcut that is gone, as an update that renames its shortcut
// leaves it (Qt Creator 19.0.1's became 20.0.2's: the pin drew no icon and
// started nothing): the one app scanned in the same folder whose name is the
// same once versions are left out, "" when there is none (or more than one).
//
// The scan's list first, the disk last: run on the frame thread after every
// scan, for every pin of the bars and the menu, it asked the disk of each --
// a pin on a share that is slow or gone froze every bar. Now only a pin with
// a renamed shortcut beside it in a scanned folder is looked for on the disk,
// and the scanned folders are the Start Menu's own.
std::string renamed_to(const std::string& p)
{
    if (p.empty() || p.rfind("shell:", 0) == 0)
        return {};
    if (app_at(p))
        return {};   // scanned just now: not gone
    auto it = g_renames.find(ascii_lower(parent_dir(p)) + "\n" + versionless(stem(p)));
    if (it == g_renames.end() || it->second.first != 1 ||
        ::GetFileAttributesW(store::widen(p).c_str()) != INVALID_FILE_ATTRIBUTES)
        return {};
    return g_apps[it->second.second].path;
}

// Such pins take the renamed shortcut's place, and are saved so: the apps
// menu's and the bar's (its groups' apps too, pins::heal) -- only the menu's
// were, and a bar pin of the same app stayed broken.
void heal_pins()
{
    std::vector<std::string> lists = store::pin_monitors(store::MenuPins);
    lists.push_back("");
    for (const auto& list : lists)
    {
        auto pins    = store::pins(store::MenuPins, list);
        bool changed = false;
        for (auto& p : pins)
            if (std::string now = renamed_to(p); !now.empty())
            {
                dil::log_info("winzee", "apps: menu pin %s is gone: now %s", p.c_str(), now.c_str());
                p       = now;
                changed = true;
            }
        if (changed)
        {
            // The app it became pinned already (two versions' shortcuts both
            // pinned, one removed): once, not twice.
            std::vector<std::string> once;
            for (auto& p : pins)
                if (std::none_of(once.begin(), once.end(),
                                 [&p](const std::string& have) { return store::same_path(have, p); }))
                    once.push_back(std::move(p));
            store::set_pins(store::MenuPins, list, once);
        }
    }
    pins::heal(&renamed_to);
}

// The app list, and what the search reads of it.
void set_apps(std::vector<wz::db::App> apps)
{
    g_apps = std::move(apps);
    ++g_list_gen;   // a search's kept hits are of the old list
    g_folded.clear();
    g_folded.reserve(g_apps.size());
    g_folded_exe.clear();
    g_folded_exe.reserve(g_apps.size());
    g_path_index.clear();
    g_folder_w.clear();
    g_folder_k.clear();
    g_renames.clear();
    g_folder_w.reserve(g_apps.size());
    g_folder_k.reserve(g_apps.size());
    for (size_t n = 0; n < g_apps.size(); ++n)
    {
        const auto& a = g_apps[n];
        g_folded.push_back(engine::fold_name(store::widen(a.name)));
        // Its program's plain start only: a shortcut with arguments starts
        // it another way (thirteen shortcuts start cmd.exe so).
        g_folded_exe.push_back(a.target.empty() || !a.args.empty() ? engine::FoldedName{}
                                                                    : engine::fold_name(store::widen(stem(a.target))));
        g_path_index.emplace(ascii_lower(a.path), n);   // the first of a path, as the search was
        g_folder_w.push_back(store::widen(a.folder));
        g_folder_k.push_back(folder_key(g_folder_w.back()));
        auto& r = g_renames[ascii_lower(parent_dir(a.path)) + "\n" + versionless(a.name)];
        if (r.first++ == 0)
            r.second = n;
    }
    std::vector<std::wstring> names;
    names.reserve(g_apps.size());
    for (const auto& a : g_apps)
        names.push_back(store::widen(a.name));
    g_by_name.resize(g_apps.size());
    for (size_t n = 0; n < g_by_name.size(); ++n)
        g_by_name[n] = n;
    std::stable_sort(g_by_name.begin(), g_by_name.end(),
                     [&](size_t x, size_t y) { return name_less(names[x], names[y]); });
}

bool same_app(const wz::db::App& a, const wz::db::App& b)
{
    return a.path == b.path && a.name == b.name && a.folder == b.folder && a.target == b.target &&
           a.aumid == b.aumid && a.args == b.args && a.mtime == b.mtime;
}

void rescan();

// Whether a query ran: its result's `success` (a bare bool taken as it is).
template <class R>
bool query_ran(const R& r)
{
    if constexpr (std::is_same_v<R, bool>)
        return r;
    else
        return r.success;
}

// The scan's result: the list, and winzee.db's copy of it -- only what
// changed written (every row was, on every scan).
void scanned(std::vector<wz::db::App> apps, int64_t pass)
{
    (void)pass;
    g_scanning = false;
    // An app installed since: its windows' AppUserModelID may name it now.
    engine::forget_missing_app_ids();
    // The list as it was (a file written under the Start Menu that changed
    // no shortcut starts a scan too): nothing to make again -- the list, what
    // the search reads of it, the rows, and the search's kept hits all stay.
    // Every one of them was made again after every scan.
    if (apps.size() == g_apps.size() &&
        std::equal(apps.begin(), apps.end(), g_apps.begin(),
                   [](const wz::db::App& a, const wz::db::App& b) { return same_app(a, b); }))
    {
        if (g_rescan_again)
        {
            g_rescan_again = false;
            rescan();
        }
        return;
    }
    std::unordered_map<std::string, const wz::db::App*> before;
    std::vector<wz::db::App>                            old = std::move(g_apps);
    for (const auto& a : old)
        before.emplace(a.path, &a);
    set_apps(std::move(apps));
    if (store::is_open())
    {
        dil::sql::Transaction t(store::db());
        // Each row's write looked at: a statement refused inside the
        // transaction does not fail its commit, and the rows not written
        // were counted as written, winzee.db's copy short without a word.
        // Said once, with how many.
        size_t written = 0, dropped = 0, refused = 0;
        for (auto& a : g_apps)
        {
            auto it = before.find(a.path);
            if (it == before.end() || !same_app(*it->second, a))
            {
                if (query_ran(qry::Apps::PutApp().run(store::db(), a)))
                    ++written;
                else
                    ++refused;
            }
            if (it != before.end())
                before.erase(it);
        }
        for (const auto& [path, a] : before)   // gone since the last scan
        {
            if (query_ran(qry::Apps::DropApp().set_path(path).run(store::db())))
                ++dropped;
            else
                ++refused;
        }
        if (refused)
            dil::log_warning("winzee", "apps: %zu app row(s) of the scan not saved: %s", refused,
                             store::db().error().c_str());
        if (!t.commit())
            dil::log_warning("winzee", "apps: saving the scan: %s", store::db().error().c_str());
        if (written || dropped)
            dil::log_info("winzee", "apps: scanned: %zu app(s), %zu new or changed, %zu gone", g_apps.size(), written,
                          dropped);
        heal_pins();   // pins an update renamed, on the apps scanned now
        if (written || dropped)
            pins::names_changed();   // a pin is named after its app here (app_name)
    }
    refresh();
    if (g_rescan_again)
    {
        g_rescan_again = false;
        rescan();
    }
}

// The packaged apps asked of the Apps folder at the next scan: at the first
// (what changed while the shell was not running) and after a package came or
// went (the registry watch); a Start Menu folder's change reads only its
// shortcuts (engine::scan_apps).
bool g_rescan_packages = true;

void rescan()
{
    if (g_scanning.exchange(true))
    {
        g_rescan_again = true;   // a change during this scan: once more after it
        return;
    }
    const int64_t pass     = ++g_pass;
    const bool    packages = g_rescan_packages;
    g_rescan_packages      = false;
    // What the last scan found, for the shortcuts unchanged since.
    const bool ran = work::run("apps: scan", [pass, packages, previous = g_apps] {
        const HRESULT co     = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        bool          missed = false;
        auto          apps   = engine::scan_apps(pass, previous, packages, &missed);
        if (SUCCEEDED(co))
            ::CoUninitialize();
        dil::post([apps = std::move(apps), pass, missed]() mutable {
            // The Apps folder did not answer: the next scan, whatever brings
            // it, asks it again -- only the next package installed did.
            if (missed)
                g_rescan_packages = true;
            scanned(std::move(apps), pass);
        });
    });
    // Not started (no thread to be had): no scan is running, so the next
    // change scans again -- left marked as scanning, every later one only
    // asked for "once more after it", and none ever ran.
    if (!ran)
    {
        g_scanning        = false;
        g_rescan_packages = g_rescan_packages || packages;
    }
}
