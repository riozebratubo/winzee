// What is done to a stack: made by a drop, reordered, broken, its windows
// opened, hidden or closed.
//
// A part of src/tasks.cpp, included there inside namespace wz::tasks: not a
// translation unit of its own. It sees what the parts before it declare
// (src/tasks.cpp lists them in order).

dil::Model<ui::TaskRow>* stack_rows(int id)
{
    auto& model = g_stackRows[id];
    if (!model)
    {
        model = std::make_unique<dil::VecModel<ui::TaskRow>>();
        refresh_stacks();
    }
    return model.get();
}

void stack_onto(const std::string& from, const std::string& onto)
{
    if (!stacks_on() || from == onto)
        return;
    const HWND f = hwnd_of(from), o = hwnd_of(onto);
    if (order_index(f) >= g_order.size() || order_index(o) >= g_order.size())
        return;
    if (stack_of(f) && stack_of(f) == stack_of(o))
        return;   // already together
    // The stack it joins: `onto`'s, or a new one with `onto` first.
    int id = stack_of(o);
    if (!id)
    {
        id           = g_nextStack++;
        g_stackOf[o] = id;
    }
    // What joins: a stack's whole run when its bar button was dragged (its
    // first window), else the window alone (one dragged out of a column).
    const std::vector<HWND> b = block_of(f);
    const std::vector<HWND> moving = (stack_of(f) && b.front() == f) ? b : std::vector<HWND>{ f };
    // Onto an app's automatic stack (combineTaskButtons): a window of that app
    // taken out earlier is simply back in it; anything else makes the stack
    // the user's own from here on (auto_combine leaves it alone, and makes the
    // app a new one when two more of its windows open).
    if (is_auto_stack(id))
    {
        const std::string app   = app_of(o);
        bool              other = false;
        for (HWND h : moving)
            other = other || app_of(h) != app;
        if (other)
        {
            g_autoStacks.erase(app);
            g_autoIds.erase(id);
        }
    }
    for (HWND h : moving)
    {
        g_loose.erase(h);
        g_awayStack.erase(h);   // the stack it was in before is not its any more
    }
    erase_from_order(moving);
    for (HWND h : moving)
        g_stackOf[h] = id;
    const std::vector<HWND> members = members_of(id);
    const size_t            at      = order_index(members.back()) + 1;
    g_order.insert(g_order.begin() + (ptrdiff_t)std::min(at, g_order.size()), moving.begin(), moving.end());
    save_app_order();
    refresh_all();
}

void stack_move(const std::string& key, int to)
{
    const HWND h  = hwnd_of(key);
    const int  id = stack_of(h);
    if (!id)
        return;
    std::vector<HWND> members = members_of(id);
    const auto        mine    = std::find(members.begin(), members.end(), h);
    if (mine == members.end())
        return;   // marked for the stack but not in the order (never, as they are kept): nothing to move
    const size_t first = order_index(members.front());
    members.erase(mine);
    members.insert(members.begin() + std::clamp<ptrdiff_t>(to, 0, (ptrdiff_t)members.size()), h);
    // The run rewritten in place: a stack's windows are side by side in g_order.
    std::copy(members.begin(), members.end(), g_order.begin() + (ptrdiff_t)first);
    // The apps' saved order too, as every other drag keeps it: a stack of
    // several apps reordered in its column put a new app first on the bar,
    // and a new window of those apps went by the order from before.
    save_app_order();
    refresh_all();
}

void stack_drop(const std::string& key, const std::string& screen)
{
    const HWND h  = hwnd_of(key);
    const int  id = stack_of(h);
    if (!id)
        return;
    const std::vector<HWND> members = members_of(id);
    if (members.empty())
        return;
    POINT                   pt{};
    ::GetCursorPos(&pt);
    RECT r{};
    // On the stack's own button: its first window from now on -- or, a stack
    // button standing for them all, it stays where it was.
    if (button_rect(key_of(members.front()), screen, r) && ::PtInRect(&r, pt))
    {
        if (!stack_buttons())
            stack_move(key, 0);
        return;
    }
    // Out of the stack. Over the bar: beside the button under the pointer,
    // before or after it by which half; elsewhere: right after the stack.
    // (Out of its app's automatic stack: it stays out, g_loose.)
    if (is_auto_stack(id))
        g_loose.insert(h);
    g_stackOf.erase(h);
    g_awayStack.erase(h);
    erase_from_order({ h });
    const std::vector<HWND> rest = members_of(id);
    size_t                  at   = rest.empty() ? g_order.size() : order_index(rest.back()) + 1;
    RECT                    br{};
    const HWND              bar  = bar_window(screen);
    if (bar && ::GetWindowRect(bar, &br) && ::PtInRect(&br, pt))
    {
        const bool vertical = ui::Cfg::vertical();
        auto       bit      = g_bars.find(screen);
        if (bit != g_bars.end())
            for (const auto& row : bit->second.rows->rows())
                if (button_rect(row.key, screen, r) &&
                    (vertical ? (pt.y >= r.top && pt.y < r.bottom) : (pt.x >= r.left && pt.x < r.right)))
                {
                    // Level with its own stack's button (its row still names
                    // this window, the stack's first until now, which is out
                    // of the order): after what is left of the stack, as
                    // above -- it went to the end of the row.
                    if (hwnd_of(row.key) == h)
                        break;
                    const std::vector<HWND> under = block_of(hwnd_of(row.key));
                    const bool after = vertical ? pt.y >= (r.top + r.bottom) / 2 : pt.x >= (r.left + r.right) / 2;
                    at = after ? order_index(under.back()) + 1 : order_index(under.front());
                    break;
                }
    }
    g_order.insert(g_order.begin() + (ptrdiff_t)std::min(at, g_order.size()), h);
    save_app_order();
    refresh_all();
}

bool pointer_on_own_popup()
{
    POINT pt{};
    if (!::GetCursorPos(&pt))
        return false;
    HWND at = ::WindowFromPoint(pt);
    HWND root = at ? ::GetAncestor(at, GA_ROOT) : nullptr;
    DWORD pid = 0;
    if (!root || !::GetWindowThreadProcessId(root, &pid) || pid != ::GetCurrentProcessId())
        return false;
    // Not a bar (the button's own hover covers that): a window of the shell's
    // that pops up -- the column. Told apart as bar_window.cpp tells its bars,
    // not by a second copy of their title here.
    return !is_bar_window(root);
}

void break_stack(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    // Its windows stay where they are, side by side in the stack's order:
    // spread on the bar where the stack was. (An app's automatic stack: its
    // windows stay out of it, g_loose; the app's later windows combine anew.)
    const bool automatic = is_auto_stack(id);
    for (auto it = g_stackOf.begin(); it != g_stackOf.end();)
    {
        if (it->second != id)
        {
            ++it;
            continue;
        }
        if (automatic)
            g_loose.insert(it->first);
        it = g_stackOf.erase(it);
    }
    // Broken for its windows away just now too.
    for (auto it = g_awayStack.begin(); it != g_awayStack.end();)
        it = it->second == id ? g_awayStack.erase(it) : std::next(it);
    refresh_all();
}

void stack_pop(const std::string& key, bool first)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    const std::vector<HWND> members = members_of(id);
    if (members.empty())
        return;
    // Its place in g_order is the run's first or last already: out of the
    // stack, its button comes right before or after the stack's. (A stack
    // left with one window is none: normalize_stacks.)
    const HWND out = first ? members.front() : members.back();
    if (is_auto_stack(id))
        g_loose.insert(out);   // out of its app's automatic stack: it stays out
    g_stackOf.erase(out);
    g_awayStack.erase(out);
    refresh_all();
}

void stack_open_all(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    const std::vector<HWND> members = members_of(id);
    // Each put in front in turn, the last first: the stack's order from the
    // top down, the first in front. Each the whole way (bring_to_front):
    // raised without the front (SetWindowPos, SWP_NOACTIVATE), Windows kept
    // other apps' windows under the one in front -- only one came forward.
    for (auto it = members.rbegin(); it != members.rend(); ++it)
        pins::bring_to_front(*it);
}

void stack_hide_all(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    for (HWND h : members_of(id))
        if (!::IsIconic(acting_of(h)))
            ::PostMessageW(acting_of(h), WM_SYSCOMMAND, SC_MINIMIZE, 0);
}

void stack_close_all(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    // Asked, as "Close window" asks each: an app may still ask to save.
    for (HWND h : members_of(id))
        ::PostMessageW(acting_of(h), WM_SYSCOMMAND, SC_CLOSE, 0);
}
