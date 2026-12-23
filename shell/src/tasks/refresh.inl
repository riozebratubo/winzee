// The rows made again: buttons coming and going, a bar's rows, one button
// patched; the module's start and each bar's models.
//
// A part of src/tasks.cpp, included there inside namespace wz::tasks: not a
// translation unit of its own. It sees what the parts before it declare
// (src/tasks.cpp lists them in order).

// A bar's buttons coming and going (animateButtonOpenClose), before its
// rows become `want`: the rows new to a bar that has had buttons are a batch
// of arrivals (TaskArrival), growing in; the rows leaving it leave a batch of
// ghosts where their buttons were (TaskGhost), shrinking away. The bar is
// told of each (buttonsCame, ghostsCame) before the rows change, so the
// buttons after them move in step with the growing or shrinking from the
// first frame -- one clock each, over buttonOpenCloseMs. A new batch
// replaces the one before (its last bit skipped): one batch of each a bar at
// most, also for a bar that draws no frames (hidden) and so never says it is
// done.
int g_ghostIds = 0;

void mark_comings_and_goings(Bar& bar, std::vector<ui::TaskRow>& want)
{
    const bool animate = ui::Cfg::animateButtonOpenClose() && bar.filled;
    if (!want.empty())
        bar.filled = true;
    if (!animate || !bar.ghosts || !bar.arrivals)
        return;
    // A stack's button is keyed by its first window: that one closed, the
    // stack lives on under the next one's key. Still the same button -- it
    // shrank away and grew back in at once in the same place. A row stays by what
    // sync_rows keeps it by (row_identity: its
    // key, a stack's anchor) -- the same rule, so what is drawn coming or
    // going is what the rows then do. (By "its key, or its stack on both
    // sides", a window popped out of a stack whose anchor it was counted as
    // staying while its row was made anew: it appeared without growing in.)
    std::unordered_set<std::string> had;
    for (const auto& r : bar.rows->rows())
        had.insert(row_identity(r));
    std::unordered_set<std::string> keys;
    for (const auto& r : want)
        keys.insert(row_identity(r));
    auto stays_new = [&](const ui::TaskRow& r) { return had.count(row_identity(r)) != 0; };
    auto stays_old = [&](const ui::TaskRow& r) { return keys.count(row_identity(r)) != 0; };
    std::vector<ui::TaskArrival> came;
    for (size_t j = 0; j < want.size(); ++j)
    {
        if (!stays_new(want[j]))
        {
            ui::TaskArrival a;
            a.at = (int)j;
            came.push_back(a);
        }
    }
    // A new batch replaces the one before (its last bit of growing skipped):
    // one batch a bar at most, also for a bar that draws no frames (hidden).
    if (!came.empty())
    {
        bar.arrivals->assign(std::move(came));
        ui::Tasks::buttonsCame(bar.screen);
    }

    // The batch before goes now (below): its copies of pictures with it.
    std::vector<int> before;
    before.swap(bar.ghostIcons);
    std::vector<ui::TaskGhost> batch;
    const auto&                old = bar.rows->rows();
    // The buttons that stay, by their places in the new row (in their order,
    // which is the old one's). A ghost's `at` is in the new row's places, as
    // the bar reads it (bar.dil ghostsBefore): it was the old row's, less the
    // ghosts before it -- the same only while no button came before it in the
    // same refresh. With one that did (keepAppOrder puts a new window by its
    // app's), the buttons between were counted a place off: they jumped and
    // were drawn over the ghost.
    std::vector<int> stayAt;
    for (size_t j = 0; j < want.size(); ++j)
        if (stays_new(want[j]))
            stayAt.push_back((int)j);
    size_t stayed = 0;   // of the old rows before `i`, those that stay
    for (size_t i = 0; i < old.size(); ++i)
    {
        if (stays_old(old[i]))
        {
            ++stayed;
            continue;
        }
        ui::TaskGhost g;
        g.ghostId = ++g_ghostIds;
        g.title   = old[i].title;
        // A copy of the picture its button shows now, not its window asked
        // again: closing, or gone, that is not the icon it had (win_icons.h).
        g.icon = engine::ghost_icon_source(hwnd_of(old[i].key), g.ghostId);
        if (g.icon.empty())
            g.icon = old[i].icon;   // never drawn (the bar not drawing): as it was named
        else
            bar.ghostIcons.push_back(g.ghostId);
        g.active  = old[i].active;
        g.rank    = (int)batch.size();
        // The first button after it, where it is now; none after: past the
        // last before it.
        g.at = stayed < stayAt.size() ? stayAt[stayed] : stayAt.empty() ? 0 : stayAt.back() + 1;
        batch.push_back(std::move(g));
    }
    if (batch.empty())
    {
        bar.ghostIcons.swap(before);   // no new batch: the one before stays
        return;
    }
    engine::drop_ghost_icons(before);
    bar.ghosts->assign(std::move(batch));
    ui::Tasks::ghostsCame(bar.screen);
}

// A stack's button on a bar: `r`, its first window's row, made the stack's --
// in front while any of its windows is, asking for attention when any does.
void stack_row(ui::TaskRow& r, int id, const std::vector<HWND>& members)
{
    r.stack      = id;
    r.stackCount = (int)members.size();
    bool all_minimized = true;
    for (HWND m : members)
        if (const TrackedWindow* mw = WindowTracker::instance().find(m))
        {
            if (mw->active)
            {
                r.active        = true;
                g_stackLast[id] = m;
            }
            all_minimized = all_minimized && mw->minimized;
            r.flashing    = r.flashing || mw->flashing;   // the stack's button asks for any of them
        }
    if (stack_buttons())
    {
        // Named after the window last in front (the first until one
        // has been); its key stays the first's, the stack's handle.
        // Minimized only when all its windows are.
        auto last = g_stackLast.find(id);
        if (last != g_stackLast.end() && std::find(members.begin(), members.end(), last->second) != members.end())
            if (const TrackedWindow* lw = WindowTracker::instance().find(last->second))
                r.title = store::narrow(lw->title);
        r.minimized = all_minimized;
    }
}

void refresh_bar(Bar& bar, MonitorNames& names)
{
    // Winzoo's filterByMonitor: only with a bar on every monitor -- the
    // primary's only bar shows every window.
    const bool only_here = ui::Cfg::showCurrentMonitorAppsOnly() && ui::Cfg::taskbarMonitorMode() == ui::MonitorMode::EveryMonitor;
    // Each stack's windows, gathered in one pass (members_of looked through
    // g_order again for every window of every stack).
    std::unordered_map<int, std::vector<HWND>> runs;
    for (HWND h : g_order)
        if (const int id = stack_of(h))
            runs[id].push_back(h);
    // Each stack's anchor (g_stackAnchor): its first window's key when it is
    // first shown. Taken again from its first window when the anchor's own
    // window is open outside the stack (popped out of it, or a handle given
    // out again): that window has a row of its own under that key.
    for (const auto& [id, run] : runs)
    {
        auto a = g_stackAnchor.find(id);
        if (a == g_stackAnchor.end())
        {
            g_stackAnchor.emplace(id, key_of(run.front()));
            continue;
        }
        const HWND anchor = hwnd_of(a->second);
        if (WindowTracker::instance().find(anchor) && std::find(run.begin(), run.end(), anchor) == run.end())
            a->second = key_of(run.front());
    }
    std::vector<ui::TaskRow> want;
    for (HWND h : g_order)
    {
        // A stack: one button, its first window's key (the stack's handle),
        // on every bar with one of its windows on its monitor; in front while
        // any of its windows is. (Only on the first window's bar: with the
        // windows apart, the others had no button anywhere.)
        const int id = stack_of(h);
        if (id && runs[id].front() != h)
            continue;
        static const std::vector<HWND> kNone;
        const std::vector<HWND>&       members = id ? runs[id] : kNone;
        const TrackedWindow* w = WindowTracker::instance().find(h);
        if (!w)
            continue;
        if (only_here)
        {
            bool here = name_of(names, w->monitor) == bar.screen;
            for (size_t k = 1; k < members.size() && !here; ++k)
                if (const TrackedWindow* mw = WindowTracker::instance().find(members[k]))
                    here = name_of(names, mw->monitor) == bar.screen;
            if (!here)
                continue;
        }
        ui::TaskRow r = row_of(*w);
        if (id)
            stack_row(r, id, members);
        want.push_back(std::move(r));
    }
    mark_comings_and_goings(bar, want);
    // Row by row: a button keeps its hover while another comes or goes -- and
    // a stack's button its column, matched by its anchor as its key changes.
    sync_rows(*bar.rows, want, &row_identity);

    // A bar left with no buttons while windows it should show are open:
    // logged once, with where the windows are (both bars empty
    // after a sleep with the monitors off, every app still running). With
    // per-monitor buttons only a window on its own monitor counts: every
    // window being on the other monitor is no fault, and was 186 lines of
    // shell.log in 10 days.
    bool expected = !g_order.empty();
    if (only_here)
    {
        expected = false;
        for (HWND h : g_order)
            // ...or on no monitor at all (a gone HMONITOR).
            if (const TrackedWindow* w = WindowTracker::instance().find(h);
                w && (name_of(names, w->monitor) == bar.screen || name_of(names, w->monitor).empty()))
            {
                expected = true;
                break;
            }
    }
    const bool none = want.empty() && expected;
    // Not while nobody sees the bars (locked, or the displays off): as the
    // displays come back Windows names the monitors again behind the lock
    // screen, and for a moment the windows are on none -- all 18 of these lines
    // in five days came then, each over before the unlock. The
    // bars are looked at again as they come back in sight (on_session_lock):
    // one still empty then is logged.
    if (!g_unseen && none && !bar.shownNone)
    {
        std::string where;
        int         n = 0;
        for (HWND h : g_order)
            if (const TrackedWindow* w = WindowTracker::instance().find(h); w && n++ < 6)
                where += " " + key_of(h) + "@" + (name_of(names, w->monitor).empty() ? std::string("(no monitor)")
                                                                                     : name_of(names, w->monitor));
        dil::log_info("winzee", "tasks: the bar on %s shows none of %zu window(s) (per monitor: %s):%s",
                         bar.screen.empty() ? "(no screen)" : bar.screen.c_str(), g_order.size(),
                         only_here ? "on" : "off", where.c_str());
    }
    else if (!g_unseen && !none && bar.shownNone)
        dil::log_info("winzee", "tasks: the bar on %s shows %zu button(s) again", bar.screen.c_str(), want.size());
    if (!g_unseen)
        bar.shownNone = none;

    // This bar's places of buttons it no longer has.
    std::unordered_set<std::string> shown;
    for (const auto& r : want)
        shown.insert(r.key);
    for (auto it = g_places.begin(); it != g_places.end();)
    {
        if (!shown.count(it->first))
            it->second.erase(bar.screen);
        it = it->second.empty() ? g_places.erase(it) : std::next(it);
    }
}

void refresh_bar(Bar& bar)
{
    update_order();
    MonitorNames names;
    refresh_bar(bar, names);
    // A stack that went in this look (update_order noted it): the other bars
    // have its rows only after a whole refresh, which also forgets the note --
    // left here, it stayed until some window's event, and a handle given out
    // again meanwhile could answer to the old anchor.
    if (!g_dissolved.empty() || !g_heirs.empty())
        refresh_soon();
}

// Each stack's column: its windows after the first (with a stack button,
// every one of them); a gone stack's emptied, once. (The models stay -- a
// bar's binding may hold one -- but a gone stack's empty one is skipped, not
// looked through g_order again on every refresh for the life of the shell.)
void refresh_stacks()
{
    std::unordered_set<int> live;
    for (const auto& [h, id] : g_stackOf)
        live.insert(id);
    for (auto& [id, model] : g_stackRows)
    {
        if (!live.count(id) && model->rows().empty())
            continue;
        std::vector<ui::TaskRow> want;
        const auto               members = members_of(id);
        for (size_t i = stack_buttons() ? 0 : 1; i < members.size(); ++i)
            if (const TrackedWindow* w = WindowTracker::instance().find(members[i]))
            {
                ui::TaskRow r = row_of(*w);
                r.stack       = id;
                want.push_back(std::move(r));
            }
        sync_rows(*model, want);
    }
}

// The monitors there are now, by Screen.name: one EnumDisplayMonitors a
// refresh.
std::unordered_set<std::string> live_screens()
{
    std::unordered_set<std::string> out;
    ::EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
            reinterpret_cast<std::unordered_set<std::string>*>(lp)->insert(store::narrow(engine::monitor_name(m)));
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&out));
    return out;
}

void refresh_all()
{
    // A bar's rows stay (its binding may hold them; rows_for hands them back
    // when that monitor returns) but are not made again for a monitor that
    // is gone: every display name seen stayed refreshed for the life of the
    // shell. Read once for the whole refresh: "when the
    // bar is full" (auto_combine) enumerated the monitors again before.
    const std::unordered_set<std::string> live = live_screens();
    update_order(&live);
    MonitorNames names;
    for (auto& [name, bar] : g_bars)
        if (name.empty() || live.count(name))
            refresh_bar(bar, names);
    // The stacks that just went have their rows now: no longer told apart
    // from any other (a handle given out again must not answer to an old anchor).
    g_dissolved.clear();
    g_heirs.clear();
    refresh_stacks();
    // What follows depends only on which windows there are, in what order,
    // on which monitor, in which stack and of which app: done again only
    // when one of those changed -- a window coming in front or a progress
    // step did all of it before.
    static std::vector<uintptr_t> s_layout;
    std::vector<uintptr_t>        layout;
    layout.reserve(g_order.size() * 3 + 1);
    layout.push_back(g_app_gen);
    layout.push_back(ui::Cfg::reorderTaskButtons() ? 1 : 0);   // save_order writes only with it on
    for (HWND h : g_order)
    {
        const TrackedWindow* w = WindowTracker::instance().find(h);
        layout.push_back((uintptr_t)h);
        layout.push_back((uintptr_t)(w ? w->monitor : nullptr));
        layout.push_back((uintptr_t)stack_of(h));
    }
    const bool laid_out = layout != s_layout;
    if (laid_out)
        s_layout = std::move(layout);
    // The buttons' pictures of windows gone (each bar's ghosts took copies
    // of theirs above, as their buttons left).
    if (laid_out)
    {
        std::vector<HWND> tracked;
        for (const auto& w : WindowTracker::instance().windows())
            tracked.push_back(w.hwnd);
        engine::keep_window_pictures(tracked);
    }
    // Which windows are in which stack: their minimize targets are their
    // stack's button (send_places), sent again when that changes -- no
    // button need move for it.
    {
        static std::vector<std::pair<HWND, int>> s_stacked;
        std::vector<std::pair<HWND, int>>        now;
        for (HWND h : g_order)
            if (const int id = stack_of(h))
                now.emplace_back(h, id);
        if (now != s_stacked)
        {
            s_stacked = std::move(now);
            send_places_again();
        }
    }
    if (laid_out)
    {
        save_order();
        // Pins that step aside while their app runs follow the windows too
        // (when the running apps changed: not on every title or progress step).
        pins::windows_changed();
    }
    // A window preview that is up: its title as it is now.
    thumbs::windows_changed();
#if WZ_SWITCH_DIAGNOSTICS
    check_click();   // a click's timing: whether its button shows it now
#endif
}

// The windows changed (a title, the front window, a progress step): the rows
// made again once, a frame later, however many changes came meanwhile -- a
// file copy reports its progress many times a second, a busy title often.
bool g_refresh_due = false;

void refresh_soon()
{
    if (g_refresh_due)
        return;
    g_refresh_due = true;
    dil::after(16, [] {
        g_refresh_due = false;
        refresh_all();
    });
}

// One window's button changed and nothing else (its title, its icon, its
// progress or overlay; whether it is in front, minimized or flashing): its
// row made again on each bar that shows it, a
// frame later, however many changes came meanwhile -- not every bar's rows,
// the order, the stacks and the pins (refresh_all). A window in a stack has
// its column's row and its stack's button set; one whose app comes with its
// new title (Unsure) goes the whole way.
std::unordered_set<HWND> g_rows_due;
bool                     g_patch_due = false;

void patch_rows()
{
    std::unordered_set<HWND> due;
    due.swap(g_rows_due);
    if (g_refresh_due)
        return;   // the whole refresh on its way covers them
    bool any = false;
    for (HWND h : due)
    {
        const TrackedWindow* w = WindowTracker::instance().find(h);
        if (!w)
            continue;
        if (auto u = g_unsure.find(h); u != g_unsure.end())
        {
            const std::string before = u->second.app;
            if (app_of(*w) != before)
            {
                refresh_soon();   // its app is known now: its place, its pin
                return;
            }
        }
        // A window in a stack: its row in the stack's column, and the stack's
        // button on each bar that has it, made again from its windows. Every
        // bar's rows, the order and every column were (refresh_all), at each
        // title change and each progress step of a stacked window.
        if (const int id = stack_of(h))
        {
            if (auto col = g_stackRows.find(id); col != g_stackRows.end())
            {
                ui::TaskRow cr = row_of(*w);
                cr.stack       = id;
                const auto& rows = col->second->rows();
                for (size_t i = 0; i < rows.size(); ++i)
                    if (rows[i].key == cr.key)
                    {
                        if (!(rows[i] == cr))
                        {
                            col->second->set((int)i, cr);
                            any = true;
                        }
                        break;
                    }
            }
            const std::vector<HWND> members = members_of(id);
            const TrackedWindow*    first   = members.empty() ? nullptr : WindowTracker::instance().find(members.front());
            if (!first)
            {
                refresh_soon();   // not as the bars have it: the whole way
                return;
            }
            ui::TaskRow sr = row_of(*first);
            stack_row(sr, id, members);
            for (auto& [name, bar] : g_bars)
            {
                const auto& rows = bar.rows->rows();
                for (size_t i = 0; i < rows.size(); ++i)
                    if (rows[i].stack == id)
                    {
                        if (!(rows[i] == sr))
                        {
                            bar.rows->set((int)i, sr);
                            any = true;
                        }
                        break;
                    }
            }
            continue;
        }
        const ui::TaskRow r = row_of(*w);
        for (auto& [name, bar] : g_bars)
        {
            const auto& rows = bar.rows->rows();
            for (size_t i = 0; i < rows.size(); ++i)
                if (rows[i].key == r.key && !rows[i].stack)
                {
                    if (!(rows[i] == r))
                    {
                        bar.rows->set((int)i, r);
                        any = true;
                    }
                    break;
                }
        }
    }
    if (any)
        thumbs::windows_changed();   // a preview up: its title as it is now
#if WZ_SWITCH_DIAGNOSTICS
    check_click();   // the front and minimizing come this way
#endif
}

void patch_soon(HWND hwnd)
{
    if (g_refresh_due)
        return;
    g_rows_due.insert(hwnd);
    if (g_patch_due)
        return;
    g_patch_due = true;
    dil::after(16, [] {
        g_patch_due = false;
        patch_rows();
    });
}

// The button Win+T is on, `key` ("" none): the rows of the button it leaves
// and the one it comes to set again, on every bar and stack column -- every
// bar's rows, the order, the stacks and the pins were made again (refresh_all)
// at each press of T, at Win's release and at a lock.
void set_chosen(const std::string& key)
{
    if (key == g_chosen)
        return;
    const std::string old = g_chosen;
    g_chosen               = key;
    auto fix = [&](dil::VecModel<ui::TaskRow>& model) {
        const auto& rows = model.rows();
        for (size_t i = 0; i < rows.size(); ++i)
        {
            const bool chosen = !key.empty() && rows[i].key == key;
            if (rows[i].chosen != chosen && (chosen || rows[i].key == old))
            {
                ui::TaskRow r = rows[i];
                r.chosen      = chosen;
                model.set((int)i, r);
            }
        }
    };
    for (auto& [name, bar] : g_bars)
        fix(*bar.rows);
    for (auto& [id, model] : g_stackRows)
        fix(*model);
}

} // namespace

void refresh_icons() { refresh_all(); }

std::string app_id(HWND hwnd) { return app_of(hwnd); }

void start()
{
    if (g_started)
        return;
    g_started = true;
    engine::start_window_icons();
    dil::add_image_sized_provider("wzoverlay", &provide_overlay);
    // The clock and the language indicator follow what the tracker hears
    // (the input language, the window in front, the system's time).
    WindowTracker::instance().on_language([](bool front) {
        if (front)
            clock::front_changed();   // the bars told only if its layout differs
        else
            clock::nudge();
    });
    // The "Windows" theme follows Windows' colours as they change.
    WindowTracker::instance().on_system_colors([] { settings::system_colors_changed(); });
    // The keyboard layout's 1 s look pauses while the session is locked or the displays are off.
    // A Win+T walk ends with the lock too: Win's release goes to the lock
    // screen, never to winzee.dll's hook, and the outline stayed on its button.
    WindowTracker::instance().on_session_lock([](bool locked) {
        clock::set_locked(locked);
        // The bars back in sight: looked at again, so one left empty is logged
        // (refresh_bar's "shows none", held back while unseen).
        g_unseen = locked;
        if (!locked)
            refresh_soon();
        if (locked && !g_chosen.empty())
            set_chosen("");
    });
    // A destroyed window that winzee.dll keeps something of -- a tray icon,
    // what ITaskbarList3 said of it -- is told to it (the DLL forgets it and
    // answers with the "gone" records): as it happens, not looked for on a
    // timer there.
    // Its thumbnail toolbar too: a window with only that (a media player: no
    // progress, no tray icon) was never told, and its buttons stayed on both
    // sides -- shown, and clicked, for whichever window Windows next gave
    // that handle.
    WindowTracker::instance().on_destroyed([](HWND h) {
        away_gone(h);   // a window away for a while (its place kept): gone for good
        g_loose.erase(h);   // ...and one taken out of its app's stack: its handle may be another window's next
        const uint32_t id = (uint32_t)(uintptr_t)h;
        if (g_info.count(id) || tray::owns_icon(id) || thumbs::has_buttons(h))
            link::window_gone(id);
    });
    // The monitors changed: which bar has the tray (the primary's) may have,
    // and which monitor's pins a bar shows (pins::displays_changed).
    WindowTracker::instance().on_displays([] {
        tray::screens_changed();
        pins::displays_changed();
        // Which monitor is the primary may have changed: the bars ask again
        // (api_tasks.dil isPrimaryScreen reads this).
        ui::Tasks::set_screensTick(ui::Tasks::screensTick() + 1);
    });
    WindowTracker::instance().set_all_desktops(ui::Cfg::showAllDesktops());
    WindowTracker::instance().set_keep_places(ui::Cfg::keepWindowPlaces());
    // The buttons' pictures, for their shrinking copies: kept only while
    // they shrink (win_icons.h keep_button_pictures).
    engine::keep_button_pictures(ui::Cfg::animateButtonOpenClose());
    // A title or an icon alone: that button only (patch_soon).
    WindowTracker::instance().on_row_changed(&patch_soon);
    if (!WindowTracker::instance().start(&refresh_soon))
        dil::log_warning("winzee", "tasks: the window tracker did not start");
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "showAllDesktops")
            WindowTracker::instance().set_all_desktops(ui::Cfg::showAllDesktops());
        if (key.empty() || key == "keepWindowPlaces")
            WindowTracker::instance().set_keep_places(ui::Cfg::keepWindowPlaces());
        if (key.empty() || key == "animateButtonOpenClose")
            engine::keep_button_pictures(ui::Cfg::animateButtonOpenClose());
        if (key.empty())   // a backup read in: its saved order of apps
            g_ranks_read = false;
        // Combining switched: the windows taken out of their apps' stacks by
        // hand are free to combine again.
        if (key.empty() || key == "combineTaskButtons" || key == "combineWhen")
            g_loose.clear();
        if (key.empty() || key == "showCurrentMonitorAppsOnly" || key == "taskbarMonitorMode" ||
            key == "reorderTaskButtons" || key == "stackTaskButtons" || key == "stackStyle" ||
            key == "combineTaskButtons" || key == "combineWhen")
            refresh_all();
    });
}

namespace {

Bar& bar_named(const std::string& screen)
{
    auto it = g_bars.find(screen);
    if (it == g_bars.end())
    {
        // A monitor name not seen before: a new monitor, or Windows naming
        // them again after they went (a sleep with the monitors off).
        dil::log_info("winzee", "tasks: buttons for the bar on %s", screen.empty() ? "(no screen)" : screen.c_str());
        Bar bar;
        bar.screen = screen;
        bar.rows   = std::make_unique<dil::VecModel<ui::TaskRow>>();
        bar.ghosts   = std::make_unique<dil::VecModel<ui::TaskGhost>>();
        bar.arrivals = std::make_unique<dil::VecModel<ui::TaskArrival>>();
        it         = g_bars.emplace(screen, std::move(bar)).first;
    }
    return it->second;
}

} // namespace

dil::Model<ui::TaskRow>* rows_for(const std::string& screen)
{
    WZ_FRAME_THREAD();
    Bar& bar = bar_named(screen);
    // Made now -- a known one too: its monitor may be back after a while
    // gone, in which its rows were not kept up (refresh_all).
    refresh_bar(bar);
    return bar.rows.get();
}

dil::Model<ui::TaskGhost>* ghosts_for(const std::string& screen)
{
    WZ_FRAME_THREAD();
    return bar_named(screen).ghosts.get();
}

dil::Model<ui::TaskArrival>* arrivals_for(const std::string& screen)
{
    WZ_FRAME_THREAD();
    return bar_named(screen).arrivals.get();
}

void bar_fits(const std::string& screen, int fits)
{
    auto it = g_fits.find(screen);
    if (it != g_fits.end() && it->second == fits)
        return;
    g_fits[screen] = fits;
    // Only "when the bar is full" reads it (a_bar_is_full).
    if (ui::Cfg::combineTaskButtons() && ui::Cfg::combineWhen() == ui::CombineWhen::WhenFull)
        refresh_soon();
}

void arrivals_done(const std::string& screen)
{
    auto it = g_bars.find(screen);
    if (it != g_bars.end() && it->second.arrivals && !it->second.arrivals->rows().empty())
        it->second.arrivals->clear();
}

void ghosts_gone(const std::string& screen)
{
    auto it = g_bars.find(screen);
    if (it == g_bars.end())
        return;
    engine::drop_ghost_icons(it->second.ghostIcons);
    it->second.ghostIcons.clear();
    if (it->second.ghosts && !it->second.ghosts->rows().empty())
        it->second.ghosts->clear();
}
