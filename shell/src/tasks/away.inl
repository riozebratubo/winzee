// Windows away for a while and put back in their places; combining while a
// bar is full.
//
// A part of src/tasks.cpp, included there inside namespace wz::tasks: not a
// translation unit of its own. It sees what the parts before it declare
// (src/tasks.cpp lists them in order).

// ---- Windows away for a while
//
// A window may leave the tracker and still be open: its virtual desktop left
// (without showAllDesktops), hidden to the tray. It left g_order with that,
// and came back as a new one -- every switch of desktops and back undid the
// order the user had dragged the buttons into, and took their stacks apart.
// Its place is kept now, and the stack made by hand it
// was in. Nothing is kept while no window is away.
//
// Every window's place, those away among the ones shown: g_order as it stands
// with each one away after what it came after.
std::vector<HWND>             g_row;
// The stack made by hand each was in as one of its windows left (the ones that
// stayed too: a stack of two left with one is none until the other is back).
std::unordered_map<HWND, int> g_awayStack;
// Each one's app as it left: a packaged app's frame may come back as another
// app's (ApplicationFrameHost keeps them), which is a new window to the bar.
std::unordered_map<HWND, std::string> g_awayApp;

bool keeps_place(HWND h) { return std::find(g_row.begin(), g_row.end(), h) != g_row.end(); }

// g_order is about to lose the windows not in `live`: those still open noted.
void note_away(const std::unordered_set<HWND>& live)
{
    bool leaving = false;
    for (HWND h : g_order)
    {
        if (live.count(h) || !::IsWindow(h))
            continue;
        leaving = true;
        // (Not app_of: the tracker no longer has it. Its answer is still kept.)
        if (const auto a = g_apps.find(h); a != g_apps.end())
            g_awayApp[h] = a->second;
        else if (const auto u = g_unsure.find(h); u != g_unsure.end())
            g_awayApp[h] = u->second.app;
        const int id = stack_of(h);
        if (id && !is_auto_stack(id))   // (an app's own is made again by itself)
            for (const auto& [m, s] : g_stackOf)
                if (s == id)
                    g_awayStack[m] = id;
    }
    if (!leaving && g_row.empty())
        return;
    std::vector<HWND> row;
    for (HWND h : g_order)
        if (live.count(h) || ::IsWindow(h))
            row.push_back(h);
    std::unordered_set<HWND> in(row.begin(), row.end());
    size_t                   at = 0;   // after the one before it in the old row
    for (HWND h : g_row)
    {
        if (in.count(h))
        {
            at = (size_t)(std::find(row.begin(), row.end(), h) - row.begin()) + 1;
            continue;
        }
        if (!::IsWindow(h))
            continue;
        row.insert(row.begin() + (ptrdiff_t)at, h);
        in.insert(h);
        ++at;
    }
    g_row = std::move(row);
}

// Destroyed, or another app's window by now: its place is not kept.
void away_gone(HWND h)
{
    if (g_row.empty())
        return;
    g_row.erase(std::remove(g_row.begin(), g_row.end(), h), g_row.end());
    g_awayStack.erase(h);
    g_awayApp.erase(h);
}

// A window the tracker lists again: back after the nearest one before it that
// is shown, else before the nearest after it; and in its stack, once another
// of that stack is shown too. False: it was not away.
bool place_back(const TrackedWindow& w)
{
    const HWND h = w.hwnd;
    if (!keeps_place(h))
        return false;
    // Read first: it may ask the window's property store, and nothing here is
    // held across that.
    const std::string app = app_of(w);
    if (const auto a = g_awayApp.find(h); a != g_awayApp.end() && a->second != app)
    {
        away_gone(h);
        return false;
    }
    const auto me = std::find(g_row.begin(), g_row.end(), h);
    if (me == g_row.end())
        return false;
    if (const auto s = g_awayStack.find(h); s != g_awayStack.end() && stacks_on())
    {
        const int id = s->second;
        for (const auto& [m, kept] : g_awayStack)
            if (m != h && kept == id && order_index(m) < g_order.size() && (!stack_of(m) || stack_of(m) == id))
            {
                g_stackOf[m] = id;
                g_stackOf[h] = id;
            }
    }
    for (auto p = me; p != g_row.begin();)
        if (const size_t at = order_index(*--p); at < g_order.size())
        {
            g_order.insert(g_order.begin() + (ptrdiff_t)at + 1, h);
            return true;
        }
    for (auto n = std::next(me); n != g_row.end(); ++n)
        if (const size_t at = order_index(*n); at < g_order.size())
        {
            g_order.insert(g_order.begin() + (ptrdiff_t)at, h);
            return true;
        }
    g_order.push_back(h);
    return true;
}

// Every window back: nothing to keep.
void forget_away_when_back()
{
    if (!g_row.empty() &&
        std::all_of(g_row.begin(), g_row.end(), [](HWND h) { return order_index(h) < g_order.size(); }))
    {
        g_row.clear();
        g_awayStack.clear();
        g_awayApp.clear();
    }
}

std::unordered_set<std::string> live_screens();   // below

// A bar has more buttons than fit, were nothing combined by itself: a window
// each, a hand-made stack one (called with the automatic stacks taken apart).
// Only the bars of monitors there are now: a name Windows no longer uses (a
// monitor unplugged, the DISPLAYn names given out again after a wake) keeps
// the fit its bar last told, and every window was counted against it.
// `live`: live_screens(), as the caller has it this refresh.
bool a_bar_is_full(const std::unordered_set<std::string>& live)
{
    const bool   only_here = ui::Cfg::showCurrentMonitorAppsOnly() && ui::Cfg::taskbarMonitorMode() == ui::MonitorMode::EveryMonitor;
    MonitorNames names;
    for (const auto& [screen, fits] : g_fits)
    {
        if (fits <= 0 || !live.count(screen))
            continue;
        int                     buttons = 0;
        std::unordered_set<int> stacks;
        for (HWND h : g_order)
        {
            const TrackedWindow* w = WindowTracker::instance().find(h);
            if (!w || (only_here && name_of(names, w->monitor) != screen))
                continue;
            const int id = stack_of(h);
            if (!id || stacks.insert(id).second)
                ++buttons;
        }
        if (buttons > fits)
            return true;
    }
    return false;
}

// `screens`: the monitors there are, when the caller has read them this
// refresh (refresh_all); null: read here, and only when "when the bar is
// full" asks.
void auto_combine(const std::unordered_set<std::string>* screens)
{
    // Out of their automatic stacks first: what follows is made from the
    // windows as they are now.
    for (auto it = g_stackOf.begin(); it != g_stackOf.end();)
        it = g_autoIds.count(it->second) ? g_stackOf.erase(it) : std::next(it);
    const bool wanted = stacks_on() && ui::Cfg::combineTaskButtons();
    if (!wanted)
    {
        // Their ids forgotten (the anchors go with the stacks: normalize_stacks).
        g_loose.clear();
        g_autoStacks.clear();
        g_autoIds.clear();
        return;
    }
    // Not full: nothing combined, but each app keeps its stack's id for when
    // the bar is full again. Forgotten here, every switch between full and
    // not full made new ids, and each stack shown leaves a model of its rows
    // behind for the life of the shell (g_stackRows).
    if (ui::Cfg::combineWhen() == ui::CombineWhen::WhenFull &&
        !(screens ? a_bar_is_full(*screens) : a_bar_is_full(live_screens())))
        return;
    const std::unordered_set<HWND> live(g_order.begin(), g_order.end());
    for (auto it = g_loose.begin(); it != g_loose.end();)
        it = live.count(*it) || keeps_place(*it) ? std::next(it) : g_loose.erase(it);
    // Each app's windows, in the bar's order: not those in a stack made by
    // hand, nor those taken out by hand.
    std::vector<std::string>                           apps;
    std::unordered_map<std::string, std::vector<HWND>> of_app;
    for (HWND h : g_order)
    {
        if (g_stackOf.count(h) || g_loose.count(h))
            continue;
        const std::string app = app_of(h);
        if (app.empty())
            continue;
        auto [it, fresh] = of_app.try_emplace(app);
        if (fresh)
            apps.push_back(app);
        it->second.push_back(h);
    }
    for (const std::string& app : apps)
    {
        const std::vector<HWND>& windows = of_app[app];
        auto                     known   = g_autoStacks.find(app);
        if (windows.size() < 2 && known == g_autoStacks.end())
            continue;
        const int id = known != g_autoStacks.end() ? known->second : g_nextStack++;
        for (HWND h : windows)
            g_stackOf[h] = id;
        // Down to one window: marked once more, so normalize_stacks sees the
        // stack go and hands its button to the window left; a later pair of
        // the app's windows is a new stack.
        if (windows.size() < 2)
            g_autoStacks.erase(known);
        else if (known == g_autoStacks.end())
            g_autoStacks.emplace(app, id);
    }
    // An app with no window left to combine has no stack.
    for (auto it = g_autoStacks.begin(); it != g_autoStacks.end();)
        it = of_app.count(it->first) ? std::next(it) : g_autoStacks.erase(it);
    g_autoIds.clear();
    for (const auto& [app, id] : g_autoStacks)
        g_autoIds.insert(id);
}
