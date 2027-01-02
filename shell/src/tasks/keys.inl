// The keyboard and the mouse on a button: Win+digit and Win+T, a new
// instance, a click, a drag along the row.
//
// A part of src/tasks.cpp, included there inside namespace wz::tasks: not a
// translation unit of its own. It sees what the parts before it declare
// (src/tasks.cpp lists them in order).

namespace {

// A bar's menu opened from the keyboard (Win+Alt+digit): the bar on `screen`
// opens it -- a task button's (`key`) or a pin's (`at`, its place in the
// bar's saved list); api_tasks.dil MenuKind.
void ask_menu(const std::string& screen, ui::MenuKind kind, const std::string& key)
{
    ui::Tasks::menuAsked(screen, kind, key, -1);
}
void ask_menu(const std::string& screen, ui::MenuKind kind, int at)
{
    ui::Tasks::menuAsked(screen, kind, std::string(), at);
}

// What starts another copy of a window's app: a packaged app by its
// AppUserModelID (its frame's exe is ApplicationFrameHost's), else its exe.
std::string launch_path_of(HWND hwnd)
{
    const TrackedWindow* w = WindowTracker::instance().find(hwnd);
    if (!w)
        return {};
    std::wstring exe = w->exe;
    for (auto& c : exe)
        c = (wchar_t)towlower(c);
    const std::string app      = app_of(*w);
    const bool        packaged = exe.find(L"\\windowsapps\\") != std::wstring::npos ||
                          (exe.size() >= 24 && exe.compare(exe.size() - 24, 24, L"applicationframehost.exe") == 0);
    if (packaged && app.compare(0, 6, "aumid:") == 0)
        return "shell:AppsFolder\\" + app.substr(6);
    return store::narrow(w->exe);
}

// What a button on the bar brings forward: a stack button (stackStyle 1)
// the window of its stack last in front -- the one it is named after --
// else the button's own window.
std::string front_key_of(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id || !stack_buttons())
        return key;
    auto last = g_stackLast.find(id);
    if (last == g_stackLast.end())
        return key;
    const std::vector<HWND> members = members_of(id);
    return std::find(members.begin(), members.end(), last->second) != members.end() ? key_of(last->second) : key;
}

} // namespace

namespace {

// Where an app started from the keyboard opens (openAppsOnSameMonitor): the
// monitor of the window in front, as Windows opens it, when that monitor has
// a bar; else the primary's. (Win+digit counts the primary bar's items, but
// the new window went to the primary even with the window in front elsewhere.)
std::string launch_screen(const std::string& primary)
{
    HWND fg = ::GetForegroundWindow();
    if (!fg)
        return primary;
    const std::string here = store::narrow(engine::monitor_name(::MonitorFromWindow(fg, MONITOR_DEFAULTTOPRIMARY)));
    return !here.empty() && bar_window(here) ? here : primary;
}

bool in_front(HWND hwnd, HWND fg);   // below, with activate()

} // namespace

static HWND acting_of(HWND hwnd);   // below, with bring_forward()

void win_key(int vk, int mods)
{
    if (vk == VK_LWIN)   // Win let go after Win+T: to that window
    {
        // Before the primary bar is looked for: its outline goes even when
        // that bar went (a display change) during the walk.
        const std::string key = g_chosen;
        set_chosen("");
        // Its release never came (Win+L locked the session first): the
        // outline goes, and nothing is switched to.
        if (mods & kIpcWinKeyCancel)
            return;
        if (!key.empty())
        {
            // A stack button (stackStyle 1) stands for the window of it last
            // in front, whose title it shows: that one, not the stack's first.
            // In front already -- its window, or any window of a stack's
            // button -- nothing is switched: activate() takes a click on a
            // button in front as "minimize". Asked of that window alone, a
            // stack's first-window button (stackStyle 0) with another of its
            // windows in front had that one minimized as Win was let go, and
            // so had a packaged app whose inner window is the foreground.
            const std::string to    = front_key_of(key);
            const HWND        fg    = ::GetForegroundWindow();
            bool              front = hwnd_of(to) == fg;
            // Minimized as the window acting for it has it (a hung app's
            // ghost), as activate() reads it.
            for (HWND m : block_of(hwnd_of(key)))
                front = front || (in_front(m, fg) && !::IsIconic(acting_of(m)));
            if (!front)
                activate(to);
        }
        return;
    }
    const std::string primary = primary_screen();
    auto              bit     = g_bars.find(primary);
    if (bit == g_bars.end())
        return;
    const auto& tasks = bit->second.rows->rows();
    if (vk == 'T')   // along the buttons, from the one in front (Shift: backwards)
    {
        if (tasks.empty())
            return;
        const size_t n    = tasks.size();
        const size_t step = (mods & kIpcModShift) ? n - 1 : 1;
        size_t       at   = (mods & kIpcModShift) ? n - 1 : 0;
        auto cur = std::find_if(tasks.begin(), tasks.end(), [](const ui::TaskRow& r) { return r.key == g_chosen; });
        auto act = std::find_if(tasks.begin(), tasks.end(), [](const ui::TaskRow& r) { return r.active; });
        if (cur != tasks.end())
            at = ((size_t)(cur - tasks.begin()) + step) % n;
        else if (act != tasks.end())
            at = ((size_t)(act - tasks.begin()) + step) % n;
        const std::string next = tasks[at].key;   // copied: the rows change below
        set_chosen(next);
        return;
    }
    // Win+1..9, Win+0 the tenth: the primary bar's items, its pins first.
    const int n = vk == '0' ? 10 : vk - '0';
    if (n < 1)
        return;
    // Every pin has its number, a pin stepped aside for its running app too
    // (pinnedAppsAsButtonsWhenOpen off): with only the pins shown counted,
    // starting an app moved every later pin's number down one.
    const std::vector<ui::PinRow> pinRows = pins::numbered_rows(primary);
    const bool shift = (mods & kIpcModShift) != 0, ctrl = (mods & kIpcModCtrl) != 0, alt = (mods & kIpcModAlt) != 0;
    if ((size_t)n <= pinRows.size())
    {
        const ui::PinRow& p = pinRows[(size_t)n - 1];
        // A group: its apps' menu (Alt: its own menu), as a click opens them.
        if (p.group)
        {
            ask_menu(primary, alt ? ui::MenuKind::PinMenu : ui::MenuKind::GroupApps, p.at);
            return;
        }
        if (p.path.empty())
            return;
        if (alt)   // its jump list: the pin's menu -- or, stepped aside, its window's button's
        {
            bool shown = false;
            if (auto* pm = pins::rows_for(primary))
                for (int i = 0; i < pm->count() && !shown; ++i)
                    shown = pm->row(i).at == p.at;
            if (!shown)
                for (const auto& r : tasks)
                    if (pins::runs_as(p.path, hwnd_of(r.key)))
                    {
                        ask_menu(primary, ui::MenuKind::WindowMenu, r.key);
                        return;
                    }
            ask_menu(primary, ui::MenuKind::PinMenu, p.at);
            return;
        }
        if (shift)   // a new instance, whatever runs
        {
            pins::launch_pin(p.path, launch_screen(primary));
            return;
        }
        // A pin whose app has a window: to that window, as Windows does (in
        // the bar's order). Ctrl: the next of its windows after the one in
        // front, round.
        std::vector<HWND> mine;
        for (HWND h : g_order)
            if (pins::runs_as(p.path, h))
                mine.push_back(h);
        if (mine.empty())
        {
            pins::launch_pin(p.path, launch_screen(primary));
            return;
        }
        size_t at = 0;
        if (ctrl)
        {
            // In front as a click reads it (in_front): its dialog, a packaged
            // app's inner window or a hung app's ghost counts as the window.
            // Asked of the foreground alone, those started again at the first.
            const HWND fg  = ::GetForegroundWindow();
            auto       cur = std::find_if(mine.begin(), mine.end(), [fg](HWND h) { return in_front(h, fg); });
            if (cur != mine.end())
                at = ((size_t)(cur - mine.begin()) + 1) % mine.size();
        }
        activate(key_of(mine[at]));
        return;
    }
    // Then the task buttons, without those a stepped-aside pin's number
    // already reaches.
    std::vector<const ui::TaskRow*> buttons;
    for (const auto& r : tasks)
        if (!pins::steps_aside_for(primary, hwnd_of(r.key)))
            buttons.push_back(&r);
    const size_t t = (size_t)n - pinRows.size() - 1;
    if (t >= buttons.size())
        return;
    const ui::TaskRow& row = *buttons[t];
    if (alt)
        ask_menu(primary, ui::MenuKind::WindowMenu, row.key);
    else if (shift)
        launch_new(row.key, launch_screen(primary));
    else if (row.stack && stack_buttons())
        // A stack button: its column, as its click opens it (taskbutton.dil).
        ask_menu(primary, ui::MenuKind::StackColumn, row.key);
    else
        activate(row.key);
}

void activate_button(const std::string& key) { activate(front_key_of(key)); }

void launch_new(const std::string& key, const std::string& screen)
{
    // A window of the shell's own (its Settings): another winzee_shell.exe
    // only waits for this one and ends (app.cpp only_one_shell) -- nothing
    // came of the click. Brought forward instead, as a single-instance app
    // answers it.
    DWORD pid = 0;
    if (::GetWindowThreadProcessId(hwnd_of(key), &pid) && pid == ::GetCurrentProcessId())
    {
        bring_forward(key);   // never minimized, as activate() would one in front
        return;
    }
    // A pinned app's window: another one as its pin starts it, with the pin's
    // options (its parameters, its folder, its window's layout), as Windows'
    // taskbar starts the pinned shortcut. It started without them -- the same
    // app one way from its pin and another from its button, and with the pins
    // stepping aside for running apps there is no pin left to click. The pin
    // on the button's own bar, else on the primary's (Win+Shift+digit counts
    // that bar's, and may open elsewhere). Not a shortcut with arguments of
    // its own that the window is not known to be (pins::starts_as_pin): its
    // program's other windows start the program, not the shortcut's command.
    std::string pin = pins::pinned_as(screen, key);
    if (pin.empty())
        pin = pins::pinned_as(primary_screen(), key);
    if (!pin.empty() && pins::starts_as_pin(pin, key))
    {
        pins::launch_pin(pin, screen);
        return;
    }
    // What pinning it would save (its app's relaunch command, its Start Menu
    // shortcut, its program), as Windows' own taskbar starts another one;
    // else its program or packaged ID as the window shows it.
    std::string path = pins::launch_target(key);
    if (path.empty())
        path = launch_path_of(hwnd_of(key));
    if (path.empty())
    {
        dil::log_info("winzee", "tasks: no app known to start again for window %s", key.c_str());
        return;
    }
    pins::launch(path, screen);
}

std::string front_key(const std::string& key) { return front_key_of(key); }

// What a button does goes to the window acting for its own (a hung app's
// ghost: WindowTracker::acting), each action below.
static HWND acting_of(HWND hwnd) { return WindowTracker::instance().acting(hwnd); }

// The window to put in front for `acts`: the popup it owns that was last
// active, when that is in sight -- as Windows' own taskbar, and
// pins::bring_to_front, do. With a dialog up the window itself is disabled:
// brought forward alone it was the active window and took no key, its dialog
// left without the focus. A popup with a button of its
// own is only meant when the window cannot take the focus itself.
static HWND front_target(HWND acts)
{
    if (::IsIconic(acts))
        return acts;   // its popups are hidden with it: restored, they come back
    const HWND popup = ::GetLastActivePopup(acts);
    if (!popup || popup == acts || !::IsWindowVisible(popup))
        return acts;
    if (::IsWindowEnabled(acts) && WindowTracker::instance().find(popup))
        return acts;
    return popup;
}

void bring_forward(const std::string& key) { switch_to(front_key_of(key)); }

void switch_to(const std::string& key)
{
    const HWND acts = acting_of(hwnd_of(key));
    if (!::IsWindow(acts))
        return;
    const HWND hwnd = front_target(acts);
    if (::GetForegroundWindow() == hwnd && !::IsIconic(hwnd))
        return;   // there already
    // A minimized one goes the whole way at once: SwitchToThisWindow's restore
    // comes later, on top of bring_to_front's, and the two of them left a
    // maximized window (Firefox) at its normal size.
    if (::IsIconic(hwnd))
    {
        pins::bring_to_front(hwnd);
        return;
    }
    // activate()'s way forward, without its minimize.
    ::SwitchToThisWindow(hwnd, TRUE);
    if (::GetForegroundWindow() == hwnd)
        return;
    // Refused: the user's last press was in the program the drag comes from,
    // not here, and Windows then only flashes the button (the foreground
    // lock). The whole way, then. Its unassigned key and its joined input
    // leave the drag alive (tools/drag-forward-probe).
    pins::bring_to_front(hwnd);
}

bool is_minimized(const std::string& key)
{
    const HWND hwnd = acting_of(hwnd_of(key));
    return ::IsWindow(hwnd) && ::IsIconic(hwnd);
}

namespace {

DWORD content_pid(HWND hwnd);   // below, with End task's helpers

// Whether `hwnd` counts as the window in front, `fg` being the foreground.
// The tracker's `active` is right where the foreground is an untracked inner
// window of the app's (ApplicationFrameWindow, WinUI 3): it is trusted then.
// But it stays on when the foreground goes to a window the tracker never
// marks -- the shell's own apps menu (its WinEvents skip this process), a
// tool window, another app's window -- and a click then minimized a window
// that was behind.
bool in_front(HWND hwnd, HWND fg)
{
    if (fg == hwnd || (fg && fg == acting_of(hwnd)))
        return true;
    const TrackedWindow* w = WindowTracker::instance().find(hwnd);
    if (!w || !w->active)
        return false;
    if (!fg)
        return true;
    DWORD pid = 0;
    ::GetWindowThreadProcessId(fg, &pid);
    if (pid == ::GetCurrentProcessId())
        return false;   // a window of the shell's: the apps menu, settings
    const HWND root  = ::GetAncestor(fg, GA_ROOT);
    const HWND owner = ::GetAncestor(fg, GA_ROOTOWNER);
    if (root == hwnd || owner == hwnd)
        return true;    // its dialog, or a part of it
    if (WindowTracker::instance().find(root) || WindowTracker::instance().find(owner))
        return false;   // another window with a button of its own
    // An untracked window: the app's own inner one counts as it (a packaged
    // app's content), one of another process's does not. A packaged app's
    // frame (ApplicationFrameHost's) counts its content's process only: any
    // process counted, and a click with an untracked popup of another app in
    // front (a launcher's) minimized Calculator.
    DWORD mine = 0;
    ::GetWindowThreadProcessId(hwnd, &mine);
    if (pid == mine)
        return true;
    wchar_t cls[64] = {};
    ::GetClassNameW(hwnd, cls, 64);
    if (wcscmp(cls, L"ApplicationFrameWindow") != 0)
        return false;
    const DWORD content = content_pid(hwnd);
    return content != 0 && pid == content;
}

} // namespace

void activate(const std::string& key)
{
    HWND hwnd = hwnd_of(key);
    if (!::IsWindow(hwnd))
        return;
    HWND fg = ::GetForegroundWindow();
    // A stack's button (its first window's key): it shows the stack in front
    // while any of its windows is, so its click is the stack's -- that window
    // minimized; none in front, the first brought forward. (It always went to
    // the first window: with another of the stack in front, a click brought
    // the first instead of minimizing -- "sometimes it works".)
    // (With a stack button, no window's key is the stack's button: each click
    // is a column entry's, for its own window.)
    if (const int id = stack_of(hwnd); id && !stack_buttons())
    {
        const std::vector<HWND> members = members_of(id);
        if (!members.empty() && members.front() == hwnd)
            for (HWND m : members)
            {
                if (in_front(m, fg) && !::IsIconic(acting_of(m)))
                {
                    // clickMinimizesFront off: the stack is in front already,
                    // and stays as it is.
                    if (ui::Cfg::clickMinimizesFront())
                        ::PostMessageW(acting_of(m), WM_SYSCOMMAND, SC_MINIMIZE, 0);
                    return;
                }
            }
    }
    // Both checks, as winzoo: `active` from the shell hook is right for
    // ApplicationFrameWindow apps, the foreground for every other -- `active`
    // only while nothing else with a say is in front (in_front).
    const bool front = in_front(hwnd, fg);
    const HWND acts  = acting_of(hwnd);
    if (front && !::IsIconic(acts) && !ui::Cfg::clickMinimizesFront())
        return;   // in front already, and a click does not minimize it
    const bool mini  = front && !::IsIconic(acts);
#if WZ_SWITCH_DIAGNOSTICS
    // The click's timing (ClickTrace): only when the button has something to
    // show for it (not lit already, not minimized already).
    const TrackedWindow* tw = WindowTracker::instance().find(hwnd);
    g_click.pending  = tw && (mini ? !tw->minimized : !tw->active);
    g_click.hwnd     = hwnd;
    g_click.minimize = mini;
    // In DWORD arithmetic, as GetMessageTime's own value is the tick count
    // cast: a signed subtraction overflowed once the count passed 2^31.
    g_click.input_ms = (long)(::GetTickCount() - (DWORD)::GetMessageTime());
    g_click.t0       = std::chrono::steady_clock::now();
#endif
    if (mini)
    {
        // Through the app's own window procedure: an ApplicationFrameWindow
        // app minimizes its frame and its content together.
        ::PostMessageW(acts, WM_SYSCOMMAND, SC_MINIMIZE, 0);
#if WZ_SWITCH_DIAGNOSTICS
        g_click.call_ms = ms_since(g_click.t0);
#endif
        return;
    }
    // Restores a minimized window or brings one forward, across integrity
    // levels, where SetForegroundWindow would only flash its button. Its
    // dialog, when it has one up (front_target).
    ::SwitchToThisWindow(front_target(acts), TRUE);
#if WZ_SWITCH_DIAGNOSTICS
    g_click.call_ms = ms_since(g_click.t0);
    const HWND after = ::GetForegroundWindow();
    if (after != hwnd)
        dil::log_info("winzee", "tasks: click on %p: not in front when SwitchToThisWindow returned (%p is)", (void*)hwnd,
                      (void*)after);
#endif
}

void move(const std::string& from, const std::string& to)
{
    if (!ui::Cfg::reorderTaskButtons() || from == to)
        return;
    const HWND f = hwnd_of(from), t = hwnd_of(to);
    if (order_index(f) >= g_order.size() || order_index(t) >= g_order.size())
        return;
    // What each button stands for: a stack moves as a whole, and lands
    // beside a stack, never inside it.
    const std::vector<HWND> moving = block_of(f), target = block_of(t);
    if (std::find(target.begin(), target.end(), f) != target.end())
        return;
    // Dragged towards the end: after `to`'s run; towards the start: before it.
    const bool later = order_index(moving.front()) < order_index(target.front());
    erase_from_order(moving);
    const size_t at = later ? order_index(target.back()) + 1 : order_index(target.front());
    g_order.insert(g_order.begin() + (ptrdiff_t)std::min(at, g_order.size()), moving.begin(), moving.end());
    save_app_order();
    refresh_all();
}
