// Stacks of buttons, kept whole and in order; an app's windows combined by
// themselves.
//
// A part of src/tasks.cpp, included there inside namespace wz::tasks: not a
// translation unit of its own. It sees what the parts before it declare
// (src/tasks.cpp lists them in order).

// ---- Stacks (stackTaskButtons; needs reorderTaskButtons, by which they are made)
//
// A task button dragged onto the middle of another stacks them
// (user request): the bar shows the stack's first window's button; hovered,
// a column of the others grows out of it, glued to the bar (taskbutton.dil).
// A stack is a run of windows next to each other in g_order, each marked with
// the stack's id: moving the stack's button moves the run, breaking the stack
// forgets the ids -- its buttons spread where it was, in its order. A stack
// lives as long as two of its windows do; nothing is saved.
std::unordered_map<HWND, int> g_stackOf;   // window -> its stack's id
int                           g_nextStack = 1;
// Each stack's column: its windows after the first (Tasks.stack_rows). Kept
// for the life of the shell: a bar's binding holds the pointer.
std::map<int, std::unique_ptr<dil::VecModel<ui::TaskRow>>> g_stackRows;

bool stacks_on() { return ui::Cfg::reorderTaskButtons() && ui::Cfg::stackTaskButtons(); }

// stackStyle 1 (the default, user's choice): a stack's button on
// the bar stands for the stack -- a stack glyph and the title of the window
// of it last in front; a click opens the column, which holds every window.
// 0: the button is the stack's first window's, the column the others.
bool stack_buttons() { return ui::Cfg::stackStyle() == ui::StackStyle::StackButton; }

// Each stack's window last in front (for its stack button's title).
std::unordered_map<int, HWND> g_stackLast;

// Each stack's button's identity on the bars (sync_rows): the key it had as
// the stack was first shown, kept while the stack lives. Its key is its first
// window's, and that one closing re-keyed it: the bar made the button again,
// and a column open on it closed. Matched by its anchor,
// the row is the same one with a new key. The button the stack was made on
// keeps its delegate too (its anchor is that button's key).
std::unordered_map<int, std::string> g_stackAnchor;

// A stack left with one window (the others closed, or popped out of it) is
// no stack any more -- but on the bars it is still that one button, which the
// window left takes over. Kept for the refresh that follows (normalize_stacks
// notes them, refresh_all forgets them): the gone stack's anchor by its id
// (the row the bars still hold names the stack), and the same anchor by the
// key of the window left (its new row names no stack). Without them the two
// were different rows: a stack of two whose first window closed shrank its
// button away and grew the other window's in at the same place, and its
// delegate was made anew -- what g_stackAnchor already spares a stack of
// three or more.
std::unordered_map<int, std::string>         g_dissolved;   // stack id -> the anchor it had
std::unordered_map<std::string, std::string> g_heirs;       // the window left's key -> that anchor

// What makes a bar's row the same row from one refresh to the next: its key,
// or -- a stack's button -- its stack's anchor (a stack just gone: the one it
// had, which the window left of it answers to as well). One rule for the rows
// (sync_rows) and for which buttons came and went (mark_comings_and_goings).
std::string row_identity(const ui::TaskRow& r)
{
    if (r.stack)
    {
        if (auto a = g_stackAnchor.find(r.stack); a != g_stackAnchor.end())
            return a->second;
        if (auto d = g_dissolved.find(r.stack); d != g_dissolved.end())
            return d->second;
    }
    else if (auto h = g_heirs.find(r.key); h != g_heirs.end())
        return h->second;
    return r.key;
}

int stack_of(HWND h)
{
    auto it = g_stackOf.find(h);
    return it == g_stackOf.end() ? 0 : it->second;
}

// A stack's windows, in their order.
std::vector<HWND> members_of(int id)
{
    std::vector<HWND> out;
    if (id)
        for (HWND h : g_order)
            if (stack_of(h) == id)
                out.push_back(h);
    return out;
}

// What a button on the bar stands for: a stack's windows, or the window.
std::vector<HWND> block_of(HWND h)
{
    const int id = stack_of(h);
    return id ? members_of(id) : std::vector<HWND>{ h };
}

size_t order_index(HWND h)
{
    return (size_t)(std::find(g_order.begin(), g_order.end(), h) - g_order.begin());
}

void erase_from_order(const std::vector<HWND>& hs)
{
    g_order.erase(std::remove_if(g_order.begin(), g_order.end(),
                                 [&](HWND h) { return std::find(hs.begin(), hs.end(), h) != hs.end(); }),
                  g_order.end());
}

// The stacks kept right: closed windows out, a stack of one no stack, and each
// stack's windows together where its first one is (a window placed between
// them -- keepAppOrder's -- goes after the run).
void normalize_stacks()
{
    if (!stacks_on())
    {
        g_stackOf.clear();
        g_stackAnchor.clear();
        return;
    }
    const std::unordered_set<HWND> live(g_order.begin(), g_order.end());
    std::unordered_map<int, int>   count;
    for (auto it = g_stackOf.begin(); it != g_stackOf.end();)
    {
        if (!live.count(it->first))
            it = g_stackOf.erase(it);
        else
        {
            ++count[it->second];
            ++it;
        }
    }
    // A stack left with one window: its button is that window's from now on
    // (g_dissolved, g_heirs). The window answers to the anchor only when it
    // is not the anchor itself and the anchor's own window is gone: one that
    // is still open (popped out of the stack) has a row of its own by that key.
    for (const auto& [h, id] : g_stackOf)
        if (count[id] == 1)
            if (auto a = g_stackAnchor.find(id); a != g_stackAnchor.end())
            {
                // The anchor's own window still open and not the one left
                // (it was popped out, the other stays): the stack's button
                // goes on as the window left, by that window's own key --
                // named by the anchor, it became the popped window's row,
                // and the window that never left grew in anew.
                const bool anchor_left = a->second != key_of(h) &&
                                         WindowTracker::instance().find(hwnd_of(a->second)) != nullptr;
                g_dissolved[id] = anchor_left ? key_of(h) : a->second;
                if (a->second != key_of(h) && !anchor_left)
                    g_heirs[key_of(h)] = a->second;
            }
    for (auto it = g_stackOf.begin(); it != g_stackOf.end();)
        it = count[it->second] < 2 ? g_stackOf.erase(it) : std::next(it);
    // A gone stack's last window forgotten.
    for (auto it = g_stackLast.begin(); it != g_stackLast.end();)
        it = count[it->first] < 2 ? g_stackLast.erase(it) : std::next(it);
    for (auto it = g_stackAnchor.begin(); it != g_stackAnchor.end();)
        it = count[it->first] < 2 ? g_stackAnchor.erase(it) : std::next(it);
    std::vector<HWND>       order;
    std::unordered_set<int> placed;
    order.reserve(g_order.size());
    for (HWND h : g_order)
    {
        const int id = stack_of(h);
        if (!id)
            order.push_back(h);
        else if (placed.insert(id).second)
            for (HWND m : g_order)
                if (stack_of(m) == id)
                    order.push_back(m);
    }
    g_order = std::move(order);
}

// ---- An app's windows combined by themselves (combineTaskButtons)
//
// Windows' "combine taskbar buttons", with the stacks there already are: each
// app's windows (app_of) are given a stack of their app's own as the order is
// brought up to date -- made again from the windows each time, so a window
// that opens, closes or takes another app ID is where it belongs with nothing
// to undo. Stacks made by hand (a drag) are the user's: their windows are
// left where they are. So is a window taken out of its app's stack by hand
// (dragged out of the column, popped, the stack broken): it stays out
// (g_loose) until it is dragged back or the setting is switched.
//
// "When the bar is full" (combineWhen): only while a bar has more buttons
// than fit at their narrowest -- counted with nothing combined, against what
// each bar says fits (bar_fits), which does not depend on how many buttons
// there are: combining does not change the answer back.
std::unordered_map<std::string, int> g_autoStacks;   // app -> its automatic stack's id
std::unordered_set<int>              g_autoIds;      // ...those ids
std::unordered_set<HWND>             g_loose;        // taken out of its app's stack by hand
std::map<std::string, int>           g_fits;         // Screen.name -> the buttons that fit on its bar (0: no bar up)

bool is_auto_stack(int id) { return id && g_autoIds.count(id) != 0; }
