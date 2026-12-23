// The order kept across the shell's restarts, and the apps' order saved.
//
// A part of src/tasks.cpp, included there inside namespace wz::tasks: not a
// translation unit of its own. It sees what the parts before it declare
// (src/tasks.cpp lists them in order).

// ---- The order kept across the shell's restarts
//
// The windows outlive the shell (a rebuild, "Restart Winzee", an Explorer
// restart): its order and stacks did not -- three Terminal windows came back
// in Windows' order. Saved in winzee.db's meta, one window a
// line, "<hwnd>\t<app>\t<stack id>", whenever it changes; read back once, at
// the first refresh with windows. A line counts only if that window is open
// and still its app's: a handle Windows gave out again (after a reboot) is
// another window.
constexpr const char* kOrderMeta = "tasks.order";
bool        g_seeded = false;
std::string g_savedOrder;

void seed_order()
{
    g_seeded = true;
    const std::string saved = store::meta(kOrderMeta);
    g_savedOrder            = saved;
    std::unordered_map<int, int> stackIds;   // saved id -> this run's
    // A window saved under the key an older build gave its app: its exe's
    // path, before that build read the process's AppUserModelID (Windows
    // Terminal's). Matched by the key alone, its line was
    // skipped after the upgrade and its button went to the end, the others
    // keeping their places. Still the same window by its program; the saved
    // order of apps (task_order, keepAppOrder) is moved to the new key too.
    std::map<std::string, std::string> renamed;   // old key -> new
    size_t                       at = 0;
    while (at < saved.size())
    {
        size_t            end  = saved.find('\n', at);
        const std::string line = saved.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at                     = end == std::string::npos ? saved.size() : end + 1;
        const size_t t1 = line.find('\t'), t2 = line.rfind('\t');
        if (t1 == std::string::npos || t2 == t1)
            continue;
        const HWND           h  = (HWND)(uintptr_t)strtoull(line.c_str(), nullptr, 10);
        const TrackedWindow* w  = WindowTracker::instance().find(h);
        if (!w || std::find(g_order.begin(), g_order.end(), h) != g_order.end())
            continue;
        const std::string savedApp = line.substr(t1 + 1, t2 - t1 - 1);
        const std::string app      = app_of(*w);
        if (app != savedApp)
        {
            if (savedApp != program_key(*w))
                continue;   // another window under a handle given out again
            renamed.emplace(savedApp, app);
        }
        g_order.push_back(h);
        if (const int id = atoi(line.c_str() + t2 + 1); id > 0)
        {
            auto [it, fresh] = stackIds.emplace(id, 0);
            if (fresh)
                it->second = g_nextStack++;
            g_stackOf[h] = it->second;
        }
    }
    if (!renamed.empty())
    {
        std::vector<std::string>        order = store::task_order();
        std::unordered_set<std::string> have(order.begin(), order.end());
        bool                            moved = false;
        for (auto& k : order)
            if (auto r = renamed.find(k); r != renamed.end() && !have.count(r->second))
            {
                have.insert(r->second);
                k     = r->second;
                moved = true;
            }
        if (moved)
        {
            store::set_task_order(order);
            g_ranks_read = false;
        }
        dil::log_info("winzee", "tasks: %zu app(s) of the saved order known by a new key now", renamed.size());
    }
}

void save_order()
{
    if (!ui::Cfg::reorderTaskButtons())
        return;
    // (A stack made by combineTaskButtons is not saved: it is made again from
    // the windows; read back as a saved one it would be a hand-made stack,
    // kept after the setting was switched off.)
    std::string out;
    for (HWND h : g_order)
        out += std::to_string((unsigned long long)(uintptr_t)h) + "\t" + app_of(h) + "\t" +
               std::to_string(is_auto_stack(stack_of(h)) ? 0 : stack_of(h)) + "\n";
    if (out == g_savedOrder)
        return;
    g_savedOrder = out;
    store::set_meta(kOrderMeta, out);
}

// g_order brought up to the tracker's windows: closed ones out, new ones in.
// Without reorderTaskButtons, simply the tracker's order. `screens`: the
// monitors, when the caller has read them already (auto_combine).
void update_order(const std::unordered_set<std::string>* screens = nullptr)
{
    const auto& ws = WindowTracker::instance().windows();
    if (ui::Cfg::reorderTaskButtons() && !g_seeded && !ws.empty())
        seed_order();
    if (!ui::Cfg::reorderTaskButtons())
    {
        g_order.clear();
        g_row.clear();
        g_awayStack.clear();
        g_awayApp.clear();
        for (const auto& w : ws)
            g_order.push_back(w.hwnd);
    }
    else
    {
        std::unordered_set<HWND> live;
        for (const auto& w : ws)
            live.insert(w.hwnd);
        note_away(live);   // those that leave but are still open: their places kept
        g_order.erase(std::remove_if(g_order.begin(), g_order.end(), [&](HWND h) { return !live.count(h); }),
                      g_order.end());
        std::unordered_set<HWND> have(g_order.begin(), g_order.end());
        for (const auto& w : ws)
            if (!have.count(w.hwnd) && !place_back(w))
                place_new(w);
        forget_away_when_back();
    }
    // A closed window's app forgotten (a reused HWND is another app's).
    for (auto it = g_apps.begin(); it != g_apps.end();)
        it = WindowTracker::instance().find(it->first) ? std::next(it) : g_apps.erase(it);
    for (auto it = g_unsure.begin(); it != g_unsure.end();)
        it = WindowTracker::instance().find(it->first) ? std::next(it) : g_unsure.erase(it);
    auto_combine(screens);   // each app's windows in its own stack (combineTaskButtons)
    normalize_stacks();
}

// The apps' saved order after a drag: the apps on the bar take the places in
// the saved list that they held (new ones at its end), in the bar's order;
// apps not running keep theirs.
void save_app_order()
{
    std::vector<std::string>        now;
    std::unordered_set<std::string> seen;
    for (HWND h : g_order)
    {
        std::string app = app_of(h);
        if (!app.empty() && seen.insert(app).second)
            now.push_back(app);
    }
    std::vector<std::string> saved = keep_places(store::task_order(), now);   // saved_order.h
    // Apps that are gone leave the list: it kept every app that ever ran
    // during a drag, for good. Only a program by its
    // path, not running, on this machine's own disk (asked of no share or
    // removable drive, which may be away for now) and no longer there.
    saved.erase(std::remove_if(saved.begin(), saved.end(),
                               [&](const std::string& key) {
                                   if (seen.count(key) || key.compare(0, 6, "aumid:") == 0)
                                       return false;
                                   const std::wstring path = store::widen(key);
                                   return IsQuickLocalPath(path) &&
                                          ::GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
                               }),
                saved.end());
    store::set_task_order(saved);
    g_ranks_read = false;   // read again from what was just written
}
