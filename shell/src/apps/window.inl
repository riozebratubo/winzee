// The menu's window: found, placed by its bar, shown and closed as it leaves
// the front.
//
// A part of src/apps.cpp, included there inside namespace wz::apps: not a
// translation unit of its own. It sees what the parts before it declare
// (src/apps.cpp lists them in order).

HWND menu_window()
{
    HWND h = nullptr;
    while ((h = ::FindWindowExW(nullptr, h, nullptr, kMenuTitle)) != nullptr)
    {
        DWORD pid = 0;
        ::GetWindowThreadProcessId(h, &pid);
        if (pid == ::GetCurrentProcessId())
            return h;
    }
    return nullptr;
}

HMONITOR monitor_named(const std::string& name)
{
    HMONITOR m = engine::monitor_by_name(store::widen(name));
    return m ? m : ::MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
}

void place();

// The height the menu may take on its monitor, told to the window in dp
// (AppsMenu.roomH): the work area's (a bar that reserves its strip is out of
// it already), less a top or bottom auto-hide bar and the menu's margin. 0
// when the monitor is not known.
void tell_room()
{
    double      room = 0;
    MONITORINFO mi{ sizeof mi };
    if (::GetMonitorInfoW(monitor_named(g_screen), &mi))
    {
        using P         = ui::BarPosition;
        const P    pos  = ui::Cfg::position();
        const HWND bar  = bar_window(g_screen);
        const UINT dpi  = bar ? ::GetDpiForWindow(bar) : ::GetDpiForSystem();
        const double r  = dpi ? dpi / 96.0 : 1.0;
        double      hgt = mi.rcWork.bottom - mi.rcWork.top;
        RECT        br{};
        if (ui::Cfg::autoHide() && (pos == P::Top || pos == P::Bottom) && bar && ::GetWindowRect(bar, &br))
            hgt -= br.bottom - br.top;
        hgt = hgt / r - ui::Cfg::appMenuMargin().value;
        if (hgt > 0)
            room = std::floor(hgt);
    }
    if (ui::AppsMenu::roomH() != room)
        ui::AppsMenu::set_roomH(room);
}

void stop_awaiting_show() { stop_waiting_for(kMenuTitle); }

// Puts the shown menu over the bar of its monitor -- at the work area's
// bottom-left, which the bar's strip ends -- and in front. Its window appears
// a frame or two after show(): when it is not there yet, its showing is
// awaited (when_own_window_shown, the one show-event wait the settings window
// and the floating bar use too; it had a copy of its own here), not looked
// for again and again.
void place()
{
    if (!g_open)
        return;
    HWND h = menu_window();
    if (!h || !::IsWindowVisible(h))
    {
        if (!when_own_window_shown(kMenuTitle, [](HWND) { place(); }))
            dil::log_warning("winzee", "apps: the menu is not placed");
        return;
    }
    stop_awaiting_show();
    MONITORINFO mi{ sizeof mi };
    ::GetMonitorInfoW(monitor_named(g_screen), &mi);
    RECT r{};
    ::GetWindowRect(h, &r);
    const int w = r.right - r.left, hgt = r.bottom - r.top;
    // Against the bar: under a bar at the top, over one at the bottom.
    // Beside a bar on the left or right, at the work area's top; by a right
    // one, at its right edge. (Top, left and right: at the top; floating: by
    // the bar, below.)
    // appMenuMargin (Winzoo's): that far out from the bar, in dp.
    using P = ui::BarPosition;
    const P   pos = ui::Cfg::position();
    const int m   = ::MulDiv(ui::Cfg::appMenuMargin().value, (int)::GetDpiForWindow(h), 96);
    // An auto-hide bar reserves no room -- the work area runs under it -- and
    // is in sight while the menu is open (bar.dil autoHideHold): the menu
    // against where the bar stands, as against one that reserves its strip.
    if (ui::Cfg::autoHide() && pos != P::Floating)
    {
        RECT br{};
        if (HWND bar = bar_window(g_screen); bar && ::GetWindowRect(bar, &br))
        {
            if (pos == P::Top)
                mi.rcWork.top = std::max(mi.rcWork.top, br.bottom);
            else if (pos == P::Left)
                mi.rcWork.left = std::max(mi.rcWork.left, br.right);
            else if (pos == P::Right)
                mi.rcWork.right = std::min(mi.rcWork.right, br.left);
            else
                mi.rcWork.bottom = std::min(mi.rcWork.bottom, br.top);
        }
    }
    int       y   = pos == P::Bottom ? mi.rcWork.bottom - hgt - m : mi.rcWork.top + (pos == P::Top ? m : 0);
    int       x   = pos == P::Right ? mi.rcWork.right - w - m : mi.rcWork.left + (pos == P::Left ? m : 0);
    // A floating bar may be anywhere: the menu by it -- under it when there
    // is room, else over it -- at its left edge, kept on its monitor. (It
    // opened at the work area's top-left wherever the bar was, and under a
    // bar dragged there.)
    if (pos == P::Floating)
    {
        HWND bar = bar_window(g_screen);
        if (!bar)
            bar = bar_window("");
        RECT br{};
        if (bar && ::GetWindowRect(bar, &br))
        {
            MONITORINFO bm{ sizeof bm };
            if (::GetMonitorInfoW(::MonitorFromRect(&br, MONITOR_DEFAULTTONEAREST), &bm))
                mi = bm;
            const RECT& wa = mi.rcWork;
            if (br.bottom + m + hgt <= wa.bottom)
                y = br.bottom + m;
            else if (br.top - m - hgt >= wa.top)
                y = br.top - m - hgt;
            else
                y = wa.top;
            x = std::clamp((int)br.left, (int)wa.left, std::max((int)wa.left, (int)wa.right - w));
            y = std::clamp(y, (int)wa.top, std::max((int)wa.top, (int)wa.bottom - hgt));
        }
    }
    // Moved only: its size is the .dil's (a layout's width). Written back
    // here, the size it had before kept the classic layout's width after a
    // switch to the list.
    ::SetWindowPos(h, HWND_TOPMOST, x, y, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE);
    // Onto a monitor of another scale: its size changed as it got there
    // (WM_DPICHANGED, inside the call above), and the place was worked out
    // from the one before -- over a bottom bar, the menu ran under the bar or
    // stood off it. Once more, from the size it has now.
    static bool s_again = false;
    if (RECT now{}; !s_again && ::GetWindowRect(h, &now) && (now.right - now.left != w || now.bottom - now.top != hgt))
    {
        s_again = true;
        place();
        s_again = false;
        return;
    }
    // Windows 11's own corners, border and shadow (Winzoo's GDI menu was
    // square): appMenuCorners 0 the theme's rounding -- DWMWCP_ROUND, 8 px,
    // the fluent theme's overlayRadius --, 1 DWMWCP_ROUNDSMALL (4 px), 2
    // DWMWCP_DONOTROUND.
    static const DWORD kCorners[] = { 2, 3, 1 };
    // Classic is square, as Windows 7's; classic, rounded the theme's.
    const ui::AppMenuLayout layout = ui::Cfg::appMenuLayout();
    const DWORD corner = layout == ui::AppMenuLayout::Classic          ? kCorners[2]
                         : layout == ui::AppMenuLayout::ClassicRounded ? kCorners[0]
                                                                       : kCorners[std::clamp(ui::Cfg::appMenuCorners().value, 0, 2)];
    ::DwmSetWindowAttribute(h, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof corner);
    // The bar had the click, so the shell may take the foreground. When
    // Windows refuses all the same, the way that always works (as a window
    // started from the bar is put in front: pins::bring_to_front). In front,
    // it is known to be from here on -- not only once the foreground event
    // says so: a menu that never got the foreground had no such event, never
    // counted as "has been in front", and stayed open over whatever was
    // clicked next.
    ::SetForegroundWindow(h);
    if (::GetForegroundWindow() != h)
        pins::bring_to_front(h);
    if (::GetForegroundWindow() == h)
        g_was_front = true;
}

// While it is open: gone from the front (another window, the desktop) is
// closed. Each foreground change, as Windows reports it (out of context: on
// the frame thread; the shell's own windows too -- the menu coming in front).
void CALLBACK on_foreground(HWINEVENTHOOK, DWORD, HWND hwnd, LONG, LONG, DWORD, DWORD)
{
    if (!g_open)
        return;
    HWND menu = menu_window();
    if (menu && hwnd == menu)
        g_was_front = true;
    else if (g_was_front)
        close();
}

// While it is open: a right click on a bar closes it. The bar never takes
// the foreground, so on_foreground hears nothing of a click there, and the
// menus a right click opens (a window's, a pin's, the bar's own) are the
// shell's own popups: the apps menu stayed open under them.
// A mouse hook of the frame thread's only -- the bars are its windows --
// there only while the menu is open. The left button is the bar's own: its
// apps button's click toggles the menu, and another button's activates a
// window, which closes it (on_foreground).
HHOOK g_bar_mouse = nullptr;

LRESULT CALLBACK on_bar_mouse(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && (wp == WM_RBUTTONDOWN || wp == WM_NCRBUTTONDOWN))
    {
        const auto* m = reinterpret_cast<const MOUSEHOOKSTRUCT*>(lp);
        if (m && is_bar_window(::GetAncestor(m->hwnd, GA_ROOT)))
            dil::post([] { close(); });   // not from inside the hook
    }
    return ::CallNextHookEx(nullptr, code, wp, lp);
}

void set_open(bool open)
{
    g_open = open;
    if (open && !g_bar_mouse)
        g_bar_mouse = ::SetWindowsHookExW(WH_MOUSE, &on_bar_mouse, nullptr, ::GetCurrentThreadId());
    else if (!open && g_bar_mouse)
    {
        ::UnhookWindowsHookEx(g_bar_mouse);
        g_bar_mouse = nullptr;
    }
    // The menu takes the keyboard: the tray's (Win+B) lets it go -- the menu
    // is the shell's own window, which the tray's foreground watch skips.
    if (open)
        tray::keyboard_done(false);
    // Its monitor first: what reads both (a bar solid while its menu is open,
    // bar.dil) was told "open" with the monitor of the time before.
    ui::AppsMenu::set_screen(g_screen);
    ui::AppsMenu::set_open(open);
    if (open && !g_front_hook)
        g_front_hook = ::SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, &on_foreground, 0,
                                         0, WINEVENT_OUTOFCONTEXT);
    else if (!open && g_front_hook)
    {
        ::UnhookWinEvent(g_front_hook);
        g_front_hook = nullptr;
    }
    if (!open)
        stop_awaiting_show();
}
