// Where each button is on its bar, told to winzee.dll (a window minimizes
// into its button).
//
// A part of src/tasks.cpp, included there inside namespace wz::tasks: not a
// translation unit of its own. It sees what the parts before it declare
// (src/tasks.cpp lists them in order).

namespace {

// The primary monitor's bar's name (Screen.name).
std::string primary_screen()
{
    return store::narrow(engine::monitor_name(::MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY)));
}

void send_places()
{
    g_places_due = false;
    IpcTaskRects out;
    // Each bar's window and rectangle looked up once per send (an EnumWindows
    // each), not once per button.
    struct BarAt { bool ok = false; RECT rc{}; HWND h = nullptr; };
    std::map<std::string, BarAt> bars;
    auto bar_at = [&bars](const std::string& screen) -> const BarAt& {
        auto it = bars.find(screen);
        if (it == bars.end())
        {
            BarAt b;
            b.h  = bar_window(screen);
            b.ok = b.h && ::GetWindowRect(b.h, &b.rc);
            it   = bars.emplace(screen, b).first;
        }
        return it->second;
    };
    MonitorNames      names;
    const std::string primary = primary_screen();
    // One window's row: its button `byScreen` on the window's own monitor's
    // bar, else the primary's, else any -- where the eye expects it to go.
    auto put = [&](HWND hwnd, const TrackedWindow& w, const std::map<std::string, Place>& byScreen) {
        if (out.count >= kIpcMaxTaskRects || byScreen.empty())
            return;
        const std::string& own = name_of(names, w.monitor);
        std::string        screen;
        if (byScreen.count(own))
            screen = own;
        else if (byScreen.count(primary))
            screen = primary;
        else
            screen = byScreen.begin()->first;
        const BarAt& b = bar_at(screen);
        if (!b.ok)
            return;
        const RECT&  br = b.rc;
        const Place& p  = byScreen.at(screen);
        const double s  = scale_of(p, b.h);
        IpcTaskRect& r  = out.rects[out.count++];
        r.hwnd   = (uint32_t)(uintptr_t)hwnd;
        r.left   = IpcCoord(br.left + std::lround(p.x * s));
        r.top    = IpcCoord(br.top + std::lround(p.y * s));
        r.right  = IpcCoord(br.left + std::lround((p.x + p.w) * s));
        r.bottom = IpcCoord(br.top + std::lround((p.y + p.h) * s));
    };
    for (auto pit = g_places.begin(); pit != g_places.end();)
    {
        const HWND           hwnd = hwnd_of(pit->first);
        const TrackedWindow* w    = WindowTracker::instance().find(hwnd);
        if (!w || pit->second.empty())
        {
            pit = g_places.erase(pit);   // a window the tracker dropped
            continue;
        }
        put(hwnd, *w, pit->second);
        ++pit;
    }
    // A stack's other windows have no button of their own: the stack's (its
    // first window's) is theirs. Without a row they minimized toward
    // Windows' hidden taskbar, Explorer's own answer.
    // Each stack's first window found in one pass (g_order was looked through
    // again for every window of every stack).
    std::unordered_map<int, HWND> firsts;
    for (HWND h : g_order)
        if (const int id = stack_of(h))
            firsts.try_emplace(id, h);
    for (HWND h : g_order)
    {
        const int id = stack_of(h);
        if (!id || g_places.count(key_of(h)))
            continue;
        const HWND head = firsts[id];
        if (head == h)
            continue;
        auto                 first = g_places.find(key_of(head));
        const TrackedWindow* w     = WindowTracker::instance().find(h);
        if (first != g_places.end() && w)
            put(h, *w, first->second);
    }
    // Not reached (winzee.dll's thread busy or hung): sent again a while
    // later, as they are then -- it answered minimizes from stale places.
    if (!link::send_task_rects(out) && !g_places_due)
    {
        g_places_due = true;
        dil::after(1000, &send_places);
    }
}

void places_changed()
{
    if (g_places_due)
        return;
    g_places_due = true;
    dil::after(150, &send_places);
}

} // namespace

void placed(const std::string& key, const std::string& screen, double x, double y, double w, double h, double ratio)
{
    Place& p = g_places[key][screen];
    if (p.x == x && p.y == y && p.w == w && p.h == h && p.ratio == ratio)
        return;
    p = Place{ x, y, w, h, ratio };
    places_changed();
}

bool button_rect(const std::string& key, const std::string& screen, RECT& out)
{
    auto k = g_places.find(key);
    if (k == g_places.end())
        return false;
    auto s = k->second.find(screen);
    if (s == k->second.end())
        return false;
    HWND bar = bar_window(screen);
    RECT br{};
    if (!bar || !::GetWindowRect(bar, &br))
        return false;
    const Place& p = s->second;
    const double r = scale_of(p, bar);
    out = RECT{ br.left + (LONG)std::lround(p.x * r), br.top + (LONG)std::lround(p.y * r),
                br.left + (LONG)std::lround((p.x + p.w) * r), br.top + (LONG)std::lround((p.y + p.h) * r) };
    return true;
}

HWND window_of(const std::string& key) { return hwnd_of(key); }

void send_places_again()
{
    if (!g_places.empty())
        places_changed();
}
