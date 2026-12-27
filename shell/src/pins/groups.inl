// Pinned groups edited: apps moved in, out and within, a group's cover,
// ungrouping, and a pin dragged along the bar.
//
// A part of src/pins.cpp, included there inside namespace wz::pins: not a
// translation unit of its own. It sees what the parts before it declare
// (src/pins.cpp lists them in order).

void remove_from_group(const std::string& screen, int group_index, const std::string& group_token, int child,
                       const std::string& child_path)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    child        = locate_child(g, child, child_path);
    if (child < 0)
        return;
    if (g.cover == g.children[(size_t)child])
        g.cover.clear();
    g.children.erase(g.children.begin() + child);
    list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

namespace {

// The pin at `app` moved into the group at `group` (both places in `list`),
// at the group's end -- once: a group that has that app already (pinned on
// the bar too, by a list made per monitor or an older import) keeps the one
// it has, and the pin on the bar goes. It was added a second time.
void add_to_group(std::vector<std::string>& list, size_t group, size_t app)
{
    GroupToken        g    = parse_group(list[group]);
    const std::string path = list[app];
    if (std::none_of(g.children.begin(), g.children.end(), [&](const std::string& c) { return same_app(c, path); }))
    {
        g.children.push_back(path);
        list[group] = build_group(g);
    }
    list.erase(list.begin() + (ptrdiff_t)app);
}

} // namespace

std::vector<std::string> group_names(const std::string& screen)
{
    std::vector<std::string> out;
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
        if (is_group_token(t))
            out.push_back(parse_group(t).name);
    return out;
}

void move_into_group(const std::string& screen, int app_index, const std::string& app_token, int group_ordinal,
                     const std::string& group_name)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    app_index = locate(list, app_index, app_token);
    if (app_index < 0 || is_group_token(list[(size_t)app_index]))
        return;
    // The group the menu listed at `group_ordinal`, by its name: that place
    // while it still holds a group so named, else the first so named.
    std::vector<size_t> groups;
    for (size_t i = 0; i < list.size(); ++i)
        if (is_group_token(list[i]))
            groups.push_back(i);
    auto named = [&](size_t i) { return group_name.empty() || parse_group(list[i]).name == group_name; };
    size_t target = list.size();
    if (group_ordinal >= 0 && (size_t)group_ordinal < groups.size() && named(groups[(size_t)group_ordinal]))
        target = groups[(size_t)group_ordinal];
    else if (!group_name.empty())
        for (size_t i : groups)
            if (named(i))
            {
                target = i;
                break;
            }
    if (target >= list.size())
        return;   // no such group any more
    add_to_group(list, target, (size_t)app_index);
    write(screen, list);
}

void drop_into_group(const std::string& screen, int app_index, const std::string& app_token, int group_index,
                     const std::string& group_token)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    app_index   = locate(list, app_index, app_token);
    group_index = locate_group(list, group_index, group_token);
    if (app_index < 0 || group_index < 0 || app_index == group_index || is_group_token(list[(size_t)app_index]))
        return;
    add_to_group(list, (size_t)group_index, (size_t)app_index);
    write(screen, list);
}

void add_files_to_group(const std::string& screen, int group_index, const std::string& group_token,
                        const std::string& files)
{
    // The group by what it was where the files were let go, as the menus'
    // picks name theirs (locate): the place alone took whatever was there.
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g     = parse_group(list[(size_t)group_index]);
    bool       added = false;
    for (const auto& f : split_lines(files))
    {
        // As a drop between pins: an app pinned on this bar already (on the
        // bar or in a group) is not pinned twice.
        const std::string p = store::narrow(f);
        if (path_pinned(screen, p) ||
            std::any_of(g.children.begin(), g.children.end(), [&](const std::string& c) { return same_app(c, p); }))
            continue;
        g.children.push_back(p);
        added = true;
    }
    if (!added)
        return;
    list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

void move_in_group(const std::string& screen, int group_index, const std::string& group_token, int from,
                   const std::string& from_path, int to)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    from         = locate_child(g, from, from_path);   // the app dragged, wherever it is now
    if (from < 0 || to < 0 || from == to)
        return;
    to = std::min(to, (int)g.children.size() - 1);
    std::string c = g.children[(size_t)from];
    g.children.erase(g.children.begin() + from);
    g.children.insert(g.children.begin() + to, c);
    list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

void take_out_of_group(const std::string& screen, int group_index, const std::string& group_token, int child,
                       const std::string& child_path)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    child        = locate_child(g, child, child_path);
    if (child < 0)
        return;
    const std::string app = g.children[(size_t)child];
    g.children.erase(g.children.begin() + child);
    if (g.cover == app)
        g.cover.clear();   // its cover went with it
    list[(size_t)group_index] = build_group(g);
    list.insert(list.begin() + group_index + 1, app);   // right after the group
    write(screen, list);
}

void set_group_cover(const std::string& screen, int group_index, const std::string& group_token, int child,
                     const std::string& child_path)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    child        = locate_child(g, child, child_path);
    if (child < 0)
        return;
    g.cover = g.children[(size_t)child];
    list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

void ask_group_icon(const std::string& screen, int index, const std::string& asked)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, asked);
    if (index < 0)
        return;
    const std::string token = list[(size_t)index];
    const GroupToken  g     = parse_group(token);
    // Opened on the icon it has, else on Windows' own icon library.
    std::wstring file = L"%SystemRoot%\\System32\\imageres.dll";
    int          at   = 0;
    if (own_icon_cover(g.cover))
    {
        const size_t bar = g.cover.rfind(kIconAt);
        file             = store::widen(g.cover.substr(0, bar));
        at               = atoi(g.cover.c_str() + bar + 1);
    }
    // Windows' Change Icon dialog on a thread of its own (ask_pin_program):
    // its modal loop never runs inside DIL's frame. One at a time (Picker).
    if (picker_open(g_icon_picker))
        return;
    const bool ran = work::run("pins: icon picker", [screen, index, token, file, at] {
        picker_running(g_icon_picker);
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        wchar_t buf[MAX_PATH] = {};
        wcsncpy_s(buf, file.c_str(), _TRUNCATE);
        int        i  = at;
        const bool ok = ::PickIconDlg(nullptr, buf, MAX_PATH, &i) != 0 && buf[0];
        if (SUCCEEDED(co))
            ::CoUninitialize();
        picker_done(g_icon_picker);
        if (!ok)
            return;
        std::string cover = store::narrow(buf);
        cover += kIconAt;
        cover += std::to_string(i);
        dil::post([screen, index, token, cover] {
            // The group asked about, wherever it is now (name_answered).
            auto      list  = store::pins(store::BarPins, list_key(screen));
            const int found = locate_group(list, index, token);
            if (found < 0)
                return;   // gone or changed meanwhile
            const size_t pos = (size_t)found;
            GroupToken   g   = parse_group(list[pos]);
            g.cover      = cover;
            list[pos]    = build_group(g);
            dil::log_info("winzee", "pins: group %s has its own icon %s", g.name.c_str(), cover.c_str());
            write(screen, list);
        });
    }, work::Lasting);
    // Not started (no thread to be had): free to be asked again.
    if (!ran)
        picker_done(g_icon_picker);
}

void reset_group_icon(const std::string& screen, int index, const std::string& token)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)index]);
    if (g.cover.empty())
        return;
    g.cover.clear();
    list[(size_t)index] = build_group(g);
    write(screen, list);
}

void ungroup(const std::string& screen, int index, const std::string& token)
{
    dil::log_info("winzee", "pins: ungroup %d on %s", index, screen.c_str());
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    const GroupToken g = parse_group(list[(size_t)index]);
    list.erase(list.begin() + index);
    list.insert(list.begin() + index, g.children.begin(), g.children.end());   // its apps where it was
    write(screen, list);
}

void move(const std::string& screen, int from, const std::string& from_token, int to, const std::string& to_token)
{
    // Both by what they were as the drag ended (locate): the pin dragged, and
    // the one whose place it takes.
    auto list = store::pins(store::BarPins, list_key(screen));
    from      = locate(list, from, from_token);
    to        = locate(list, to, to_token);
    if (from < 0 || to < 0 || from == to)
        return;
    to = std::min(to, (int)list.size() - 1);
    std::string t = list[(size_t)from];
    list.erase(list.begin() + from);
    list.insert(list.begin() + to, t);
    write(screen, list);
}
