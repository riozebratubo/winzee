// The buttons' order: an app's key, its rank, where a new window's button
// goes.
//
// A part of src/tasks.cpp, included there inside namespace wz::tasks: not a
// translation unit of its own. It sees what the parts before it declare
// (src/tasks.cpp lists them in order).

// ---- The buttons' order (reorderTaskButtons, keepAppOrder)
//
// With reorderTaskButtons the bars show the windows in g_order, not in the
// tracker's order: a window the tracker lists again elsewhere (Explorer
// restarted, a window hidden and shown) keeps its button's place. One order
// for every bar; each shows its own windows of it.
std::vector<HWND> g_order;

// Each window's app: its AppUserModelID when it has one (a packaged app's,
// or one an app set on its window), else its exe's path in lower case. An ID
// found is kept for the window's life (a property store each read).
std::unordered_map<HWND, std::string> g_apps;

// A window that had no ID when last asked: what it was then -- its title,
// icon generation and whether it was in front -- and the exe-based answer.
// Asked again (its window only) once any of them changed, never on every
// refresh. An app may set its window's ID after showing it, and Windows says
// nothing when it does: no shell hook message, no WinEvent for the window.
// Read once at first sight, its
// windows went by their exe for good -- another profile's pin stepped aside
// for them, Win+digit went to them. A packaged app's frame before its
// content came in is one of these too (its content's ID comes onto it, and
// retitles it). Its process is asked only at first sight: a process's
// package identity never changes.
struct Unsure
{
    std::wstring title;
    uint32_t     iconGen = 0;
    bool         active  = false;
    std::string  app;
    // When it was last asked (GetTickCount64), and whether an ask held back
    // since is still owed (app_of).
    ULONGLONG    askedAt = 0;
    bool         owed    = false;
};
std::unordered_map<HWND, Unsure> g_unsure;

// A window with no ID is asked again at most once in kAskGapMs, the last ask
// always made: each is a read of its property store on the frame thread, and
// a busy title asked as often as it moved.
constexpr ULONGLONG kAskGapMs = 300;
void refresh_soon();   // below
std::string app_of(HWND hwnd);

// Bumped whenever a window's app (app_of's answer) is new or another one:
// what the pins' stepping aside and the saved order depend on (refresh_all).
uint32_t g_app_gen = 0;

std::wstring process_aumid(DWORD pid);   // below, with End task's helpers

// A window's app by its program, when it has no ID: the exe's path in lower
// case -- its app's, for a helper's window (TrackedWindow::app_exe): it goes
// by that app's buttons and keeps that app's place. (Also the key an older
// build gave every window: seed_order.)
std::string program_key(const TrackedWindow& w)
{
    std::wstring exe = w.app_exe.empty() ? w.exe : w.app_exe;
    for (auto& c : exe)
        c = (wchar_t)towlower(c);
    return store::narrow(exe);
}

std::string app_of(const TrackedWindow& w)
{
    auto it = g_apps.find(w.hwnd);
    if (it != g_apps.end())
        return it->second;
    const auto unsure = g_unsure.find(w.hwnd);
    if (unsure != g_unsure.end() && unsure->second.title == w.title && unsure->second.iconGen == w.iconGen &&
        unsure->second.active == w.active)
        return unsure->second.app;
    // Asked a moment ago: what it was then, and asked once more when the gap
    // is over -- its app another one by then, the bars are made again (its
    // place, its pin).
    const ULONGLONG tick = ::GetTickCount64();
    if (unsure != g_unsure.end() && tick - unsure->second.askedAt < kAskGapMs)
    {
        if (!unsure->second.owed)
        {
            unsure->second.owed = true;
            const HWND      hwnd = w.hwnd;
            const ULONGLONG left = kAskGapMs - (tick - unsure->second.askedAt);
            dil::after((int)left + 1, [hwnd] {
                auto u = g_unsure.find(hwnd);
                if (u == g_unsure.end())
                    return;
                u->second.owed           = false;
                const std::string before = u->second.app;
                if (app_of(hwnd) != before)
                    refresh_soon();
            });
        }
        return unsure->second.app;
    }
    const bool      first = unsure == g_unsure.end();
    std::wstring    id;
    IPropertyStore* ps = nullptr;
    if (SUCCEEDED(::SHGetPropertyStoreForWindow(w.hwnd, IID_PPV_ARGS(&ps))) && ps)
    {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(ps->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
            id = pv.pwszVal;
        PropVariantClear(&pv);
        ps->Release();
    }
    // None on the window: its process's package identity. A packaged desktop
    // app (Windows Terminal) puts its ID on its process only -- it went by its
    // exe under WindowsApps, so its shell:AppsFolder pin never stepped aside,
    // Win+digit started a second copy, and "Pin to taskbar" pinned that exe.
    // Not for a
    // packaged app's frame: ApplicationFrameHost has none of its own, and its
    // content's ID comes onto the frame (asked again below). At first sight
    // only (Unsure).
    if (id.empty() && first)
    {
        static const std::wstring kHost = L"applicationframehost.exe";
        std::wstring              low   = w.exe;
        for (auto& c : low)
            c = (wchar_t)towlower(c);
        const bool frame = low.size() >= kHost.size() && low.compare(low.size() - kHost.size(), kHost.size(), kHost) == 0;
        if (!frame)
        {
            DWORD pid = 0;
            ::GetWindowThreadProcessId(w.hwnd, &pid);
            if (pid)
                id = process_aumid(pid);
        }
    }
    std::string app;
    if (!id.empty())
        app = "aumid:" + store::narrow(id);
    else
    {
        app = program_key(w);
        // No ID yet: asked again as the window changes (Unsure).
        if (first || unsure->second.app != app)
            ++g_app_gen;
        const bool owed = !first && unsure->second.owed;
        g_unsure[w.hwnd] = Unsure{ w.title, w.iconGen, w.active, app, tick, owed };
        return app;
    }
    ++g_app_gen;
    if (!first)
        dil::log_info("winzee", "tasks: window %s took its app ID %s after it showed", key_of(w.hwnd).c_str(),
                      app.c_str());
    g_unsure.erase(w.hwnd);
    g_apps[w.hwnd] = app;
    return app;
}

std::string app_of(HWND hwnd)
{
    const TrackedWindow* w = WindowTracker::instance().find(hwnd);
    return w ? app_of(*w) : std::string();
}

// The saved order of apps (store::task_order) as ranks, read once.
std::unordered_map<std::string, int> g_ranks;
bool                                 g_ranks_read = false;

int rank_of(const std::string& app)
{
    if (!g_ranks_read)
    {
        g_ranks_read = true;
        g_ranks.clear();
        int r = 0;
        for (const auto& k : store::task_order())
            g_ranks.emplace(k, r++);
    }
    auto it = g_ranks.find(app);
    return it == g_ranks.end() ? -1 : it->second;
}

// A window new to g_order: at the end; with keepAppOrder, after its app's
// last button, else (its app saved) before the first button of an app saved
// after it.
void place_new(const TrackedWindow& w)
{
    if (ui::Cfg::keepAppOrder())
    {
        const std::string app = app_of(w);
        for (size_t i = g_order.size(); i-- > 0;)
            if (app_of(g_order[i]) == app)
            {
                g_order.insert(g_order.begin() + (ptrdiff_t)i + 1, w.hwnd);
                return;
            }
        const int r = rank_of(app);
        if (r >= 0)
            for (size_t i = 0; i < g_order.size(); ++i)
                if (rank_of(app_of(g_order[i])) > r)
                {
                    g_order.insert(g_order.begin() + (ptrdiff_t)i, w.hwnd);
                    return;
                }
    }
    g_order.push_back(w.hwnd);
}
