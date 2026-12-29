// The list edited: a program picked, a pin removed, pins healed after an app
// moved, a group made or renamed.
//
// A part of src/pins.cpp, included there inside namespace wz::pins: not a
// translation unit of its own. It sees what the parts before it declare
// (src/pins.cpp lists them in order).

namespace {

// Windows' pickers the bar opens ("Pin a program...", a group's "Change
// icon..."), each on a thread of its own. Without an owner on purpose: a
// modal dialog disables its owner, and the bar would take no clicks while one
// is up. One of each at a time: asked again, the one open comes to the front
// -- a second copy opened before, and several could pile up. Frame thread asks; the
// picker's thread lets it go.
struct Picker
{
    std::atomic<bool>  busy{ false };
    std::atomic<DWORD> thread{ 0 };   // the picker's thread, once it runs
};
Picker g_pin_picker, g_icon_picker, g_folder_picker;

// True when `p` is up already (brought to the front: the shell has the
// click, so it may); else it is taken for the caller, who starts it.
bool picker_open(Picker& p)
{
    if (!p.busy.exchange(true))
        return false;
    if (const DWORD tid = p.thread.load())
        ::EnumThreadWindows(
            tid,
            [](HWND w, LPARAM) -> BOOL {
                if (!::IsWindowVisible(w) || ::GetWindow(w, GW_OWNER))
                    return TRUE;
                if (::IsIconic(w))
                    ::ShowWindow(w, SW_RESTORE);
                ::SetForegroundWindow(w);
                return FALSE;
            },
            0);
    return true;
}

// On the picker's thread, as it starts and as it ends.
void picker_running(Picker& p) { p.thread = ::GetCurrentThreadId(); }
void picker_done(Picker& p)
{
    p.thread = 0;
    p.busy   = false;
}

} // namespace

void ask_pin_program(const std::string& screen)
{
    // Windows' Open dialog on an STA thread of its own (its modal loop never
    // runs inside DIL's frame), as the Backup page's; the file chosen is
    // pinned from the frame thread. A shortcut is pinned as itself
    // (FOS_NODEREFERENCELINKS), so it keeps its name, icon and arguments.
    if (picker_open(g_pin_picker))
        return;
    // Translated here, on the frame thread, as the rest of the shell's text
    // (src/tr.h): read on the picker's thread before, which a catalog being
    // loaded need not allow.
    const std::wstring programs = store::widen(tr("Programs and shortcuts (*.exe; *.lnk; *.bat; *.cmd)"));
    const std::wstring every    = store::widen(tr("Every file"));
    const std::wstring title    = store::widen(tr("Pin to the taskbar"));
    const std::wstring ok       = store::widen(tr("Pin"));
    const bool ran = work::run("pins: program picker", [screen, programs, every, title, ok] {
        picker_running(g_pin_picker);
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::wstring     chosen;
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) && dlg)
        {
            // The texts (the thread's own copies) stay alive while the dialog is up.
            const COMDLG_FILTERSPEC types[] = { { programs.c_str(), L"*.exe;*.lnk;*.bat;*.cmd" },
                                                { every.c_str(), L"*.*" } };
            dlg->SetFileTypes(2, types);
            dlg->SetTitle(title.c_str());
            dlg->SetOkButtonLabel(ok.c_str());
            DWORD opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_NODEREFERENCELINKS);
            if (SUCCEEDED(dlg->Show(nullptr)))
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
        picker_done(g_pin_picker);
        if (!chosen.empty())
            dil::post([screen, path = store::narrow(chosen)] {
                if (!pin_path_at(screen, path, -1))
                    dil::log_info("winzee", "pins: %s is pinned already", path.c_str());
            });
    }, work::Lasting);
    // Not started (no thread to be had): free to be asked again.
    if (!ran)
        picker_done(g_pin_picker);
}

namespace {

// Every pinned app of the bar on `screen` that `gone` says: off the bar, and
// out of its groups too (an app in a group counts as pinned: path_pinned,
// is_pinned) -- a group's cover with the app it was. One rule for unpin_path
// and unpin_window, which each wrote it out with their own test.
template <class Gone>
void unpin_where(const std::string& screen, Gone gone)
{
    auto list    = store::pins(store::BarPins, list_key(screen));
    bool changed = false;
    for (auto& t : list)
    {
        if (!is_group_token(t))
            continue;
        GroupToken g    = parse_group(t);
        const auto gend = std::remove_if(g.children.begin(), g.children.end(), gone);
        if (gend == g.children.end())
            continue;
        g.children.erase(gend, g.children.end());
        // (An icon of its own is no app's: own_icon_cover.)
        if (!g.cover.empty() && !own_icon_cover(g.cover) && gone(g.cover))
            g.cover.clear();   // its cover went with it
        t       = build_group(g);
        changed = true;
    }
    const auto end = std::remove_if(list.begin(), list.end(),
                                    [&](const std::string& t) { return !is_group_token(t) && gone(t); });
    if (end != list.end())
    {
        list.erase(end, list.end());
        changed = true;
    }
    if (changed)
        write(screen, list);
}

} // namespace

// The apps menu's "Unpin from taskbar": the pins that start the same app as
// `path` (path_pinned's rule).
void unpin_path(const std::string& screen, const std::string& path)
{
    unpin_where(screen, [&](const std::string& pin) { return same_app(pin, path); });
}

// A window's menu's "Unpin from taskbar": every pin it runs as (is_pinned's
// rule). The menu offered only "Pin", and nothing once pinned.
void unpin_window(const std::string& screen, const std::string& task_key)
{
    const HWND hwnd = (HWND)(uintptr_t)strtoull(task_key.c_str(), nullptr, 10);
    unpin_where(screen, [&](const std::string& pin) { return runs_as(pin, hwnd); });
}

void unpin(const std::string& screen, int index, const std::string& token)
{
    auto      list = store::pins(store::BarPins, list_key(screen));
    const int at   = locate(list, index, token);
    if (at < 0)
        return;   // gone or changed while the menu was up
    list.erase(list.begin() + at);
    write(screen, list);
}

void refresh_icons()
{
    reread_shortcuts();   // shortcuts read again too
    refresh_all();
}

namespace {

// A healed pin's options go with it: they are kept by the pin's path, and
// the renamed shortcut's had none -- its options were lost
// without a word. Not over options the new path has.
void carry_options(const std::string& was, const std::string& now)
{
    if (const std::string dir = store::pin_open_in(was); !dir.empty())
    {
        if (store::pin_open_in(now).empty())
            store::set_pin_open_in(now, dir);
        store::set_pin_open_in(was, {});
    }
    if (const std::string place = store::pin_place(was); !place.empty())
    {
        if (store::pin_place(now).empty())
            store::set_pin_place(now, place);
        store::set_pin_place(was, {});
    }
    if (const std::string name = store::pin_name(was); !name.empty())
    {
        if (store::pin_name(now).empty())
            store::set_pin_name(now, name);
        store::set_pin_name(was, {});
    }
    if (const std::string params = store::pin_params(was); !params.empty())
    {
        if (store::pin_params(now).empty())
            store::set_pin_params(now, params);
        store::set_pin_params(was, {});
    }
}

} // namespace

void heal(std::string (*renamed)(const std::string&))
{
    std::vector<std::string> lists = store::pin_monitors(store::BarPins);
    lists.push_back("");
    bool any = false;
    for (const auto& list : lists)
    {
        auto pins    = store::pins(store::BarPins, list);
        bool changed = false;
        for (auto& t : pins)
        {
            if (is_group_token(t))
            {
                GroupToken g       = parse_group(t);
                bool       touched = false;
                for (auto& c : g.children)
                    if (std::string now = renamed(c); !now.empty())
                    {
                        dil::log_info("winzee", "pins: group app %s is gone: now %s", c.c_str(), now.c_str());
                        carry_options(c, now);
                        c       = now;
                        touched = true;
                    }
                // An icon of its own is no app's shortcut: nothing to heal.
                // Nor is no cover at all.
                if (std::string now = g.cover.empty() || own_icon_cover(g.cover) ? std::string() : renamed(g.cover);
                    !now.empty())
                {
                    g.cover = now;
                    touched = true;
                }
                if (touched)
                {
                    // The app one became in the group already: once (scan.inl heal_pins).
                    std::vector<std::string> once;
                    for (auto& c : g.children)
                        if (std::none_of(once.begin(), once.end(),
                                         [&c](const std::string& have) { return store::same_path(have, c); }))
                            once.push_back(std::move(c));
                    g.children = std::move(once);
                    t          = build_group(g);
                    changed    = true;
                }
            }
            else if (std::string now = renamed(t); !now.empty())
            {
                dil::log_info("winzee", "pins: bar pin %s is gone: now %s", t.c_str(), now.c_str());
                carry_options(t, now);
                t       = now;
                changed = true;
            }
        }
        if (changed)
        {
            // ...and on the bar: a pin healed into an app pinned there already
            // made two pins of it. Groups are each their own token, kept.
            std::vector<std::string> once;
            for (auto& t : pins)
                if (is_group_token(t) ||
                    std::none_of(once.begin(), once.end(), [&t](const std::string& have) {
                        return !is_group_token(have) && store::same_path(have, t);
                    }))
                    once.push_back(std::move(t));
            store::set_pins(store::BarPins, list, once);
            any = true;
        }
    }
    if (any)
    {
        reread_shortcuts();
        refresh_all();
    }
}

std::vector<ui::PinRow> numbered_rows(const std::string& screen)
{
    std::vector<ui::PinRow> out;
    int                     at = 0;
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
    {
        ui::PinRow r = row_of(t);
        r.at         = at++;
        out.push_back(std::move(r));
    }
    return out;
}

bool steps_aside_for(const std::string& screen, HWND hwnd)
{
    if (ui::Cfg::pinnedAppsAsButtonsWhenOpen())
        return false;
    const engine::TrackedWindow* w = engine::WindowTracker::instance().find(hwnd);
    if (!w || !bar_shows(screen, *w))
        return false;
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
        if (!is_group_token(t) && runs_as(t, hwnd))
            return true;
    return false;
}

void ask_new_group(const std::string& screen)
{
    g_ask = NameAsk{ NameAsk::NewGroup, screen, -1, {}, next_ticket() };
    ui::Pins::nameAsked(g_ask.ticket, tr("New pinned group"), tr("New group"));
}

void ask_rename_group(const std::string& screen, int index, const std::string& token)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    g_ask = NameAsk{ NameAsk::RenameGroup, screen, index, list[(size_t)index], next_ticket() };
    ui::Pins::nameAsked(g_ask.ticket, tr("Rename group"), parse_group(list[(size_t)index]).name);
}

void name_answered(int ticket, const std::string& text)
{
    if (ticket != g_ask.ticket)
        return;   // an ask no longer open
    const NameAsk ask = g_ask;
    g_ask             = NameAsk{};
    const std::string name = clean_name(text);
    if (ask.kind == NameAsk::None || name.empty())
        return;
    auto list = store::pins(store::BarPins, list_key(ask.screen));
    if (ask.kind == NameAsk::NewGroup)
        list.push_back(build_group(GroupToken{ name, {}, {} }));
    else
    {
        // The group asked about, wherever it is now: another bar's edit
        // (a shared list) or a drag meanwhile moved it, and the index alone
        // renamed whatever had come to that place. (locate_group: the one
        // rule the menus' picks go by; it was written out again here.)
        const int found = locate_group(list, ask.index, ask.token);
        if (found < 0)
            return;   // gone meanwhile
        const size_t at = (size_t)found;
        GroupToken   g  = parse_group(list[at]);
        g.name       = name;
        list[at]     = build_group(g);
    }
    write(ask.screen, list);
}
