// A pinned group's token taken apart and put back, a pin found again in a
// list that changed, and which saved list a bar reads.
//
// A part of src/pins.cpp, included there inside namespace wz::pins: not a
// translation unit of its own. It sees what the parts before it declare
// (src/pins.cpp lists them in order).

// winzoo's PinnedFolder.h markers.
constexpr char kSep    = '\x01';
constexpr char kMarker = 'F';
constexpr char kCover  = '\x02';
// A cover that is not one of the group's apps but an icon of its own, picked
// in Windows' Change Icon dialog (ask_group_icon): "<icon file>|<index>" --
// no path has a '|', so it is never taken for an app's. The file kept as the
// dialog gives it ("%SystemRoot%\System32\imageres.dll"); engine's wzfile
// provider reads such a source with SHDefExtractIcon.
constexpr char kIconAt = '|';

bool own_icon_cover(const std::string& cover) { return cover.find(kIconAt) != std::string::npos; }
// A group's own options (its menu's "Options...", ask_group_options), after
// its name and before its cover: "i" its popup shows the apps' icons only, in
// a grid; "c<n>" that grid's columns. Winzee's own (winzoo has neither): a
// token without it is a group with the default options.
constexpr char kOpts = '\x03';
constexpr int  kDefaultGroupColumns = 4;
constexpr int  kMaxGroupColumns     = 12;

// A group's token taken apart and put back together (winzoo's PinnedFolder:
// \x01F<name>[\x03<options>][\x02<cover>]\x01<child>\x01<child>...).
struct GroupToken
{
    std::string              name;
    std::string              cover;
    std::vector<std::string> children;
    bool                     icons_only = false;
    int                      columns    = kDefaultGroupColumns;
};

GroupToken parse_group(const std::string& token)
{
    GroupToken  g;
    size_t      end  = token.find(kSep, 2);
    std::string head = token.substr(2, end == std::string::npos ? std::string::npos : end - 2);
    size_t      cov  = head.find(kCover);
    g.cover          = cov == std::string::npos ? std::string() : head.substr(cov + 1);
    head             = cov == std::string::npos ? head : head.substr(0, cov);
    size_t opt       = head.find(kOpts);
    g.name           = opt == std::string::npos ? head : head.substr(0, opt);
    if (opt != std::string::npos)
    {
        const std::string o = head.substr(opt + 1);
        g.icons_only        = o.find('i') != std::string::npos;
        const size_t c      = o.find('c');
        if (c != std::string::npos)
        {
            const int n = std::atoi(o.c_str() + c + 1);
            if (n >= 1 && n <= kMaxGroupColumns)
                g.columns = n;
        }
    }
    while (end != std::string::npos)
    {
        size_t      next  = token.find(kSep, end + 1);
        std::string child = token.substr(end + 1, next == std::string::npos ? std::string::npos : next - end - 1);
        if (!child.empty())
            g.children.push_back(child);
        end = next;
    }
    return g;
}

std::string build_group(const GroupToken& g)
{
    std::string t;
    t += kSep;
    t += kMarker;
    t += g.name;
    // Written only when not the defaults: a plain group's token stays winzoo's.
    if (g.icons_only || g.columns != kDefaultGroupColumns)
    {
        t += kOpts;
        if (g.icons_only)
            t += 'i';
        t += 'c';
        t += std::to_string(g.columns);
    }
    if (!g.cover.empty())
    {
        t += kCover;
        t += g.cover;
    }
    for (const auto& c : g.children)
    {
        t += kSep;
        t += c;
    }
    return t;
}

// ---- What a menu (or a drag) named, found again
//
// The bar's menus say which pin they are for by its place in the saved list
// -- the place it had when the menu opened. While a menu is up the list may
// change (another bar sharing it, a pin stepping aside does not, but an edit
// on another monitor's bar does), and the place alone then unpinned, moved
// or ungrouped whatever had come there. So each also says
// what it saw there (the pin's token; a group's app by its path): the place
// counts while it still holds that, else wherever that is now; gone, or
// changed meanwhile, nothing is done. An empty token: the place as it is.

int locate(const std::vector<std::string>& list, int index, const std::string& token)
{
    const bool in = index >= 0 && (size_t)index < list.size();
    if (token.empty())
        return in ? index : -1;
    if (in && list[(size_t)index] == token)
        return index;
    const auto it = std::find(list.begin(), list.end(), token);
    return it == list.end() ? -1 : (int)(it - list.begin());
}

// The group `token` named at `index` -- found as locate() finds a pin, and a
// group -- and its app `path` named at `child`.
int locate_group(const std::vector<std::string>& list, int index, const std::string& token)
{
    const int at = locate(list, index, token);
    return at >= 0 && list[(size_t)at].size() >= 2 && list[(size_t)at][0] == kSep && list[(size_t)at][1] == kMarker
               ? at
               : -1;
}

int locate_child(const GroupToken& g, int child, const std::string& path)
{
    return locate(g.children, child, path);
}

// The list a bar's pins are kept under, or "" when every monitor shares one.
std::string list_key(const std::string& screen)
{
    if (!ui::Cfg::pinnedAppsPerMonitor())
        return {};
    return monitor_list(store::BarPins, screen);
}

} // namespace

std::string monitor_list(store::PinList list, const std::string& screen)
{
    const std::string prefix = "\\\\.\\";
    const std::string gdi    = screen.compare(0, prefix.size(), prefix) == 0 ? screen.substr(prefix.size()) : screen;
    std::string       id     = store::narrow(engine::monitor_id(store::widen(screen)));
    // The monitor's own name could not be read. An output that never had one
    // this run (a remote session's, a virtual display's) keeps its list under
    // the DISPLAYn name, as always. One that had: Windows could not say for
    // the moment (the monitors changing) -- the name it last had, not the
    // DISPLAYn list, which that monitor never reads again: a pin made then
    // was lost to it. Read again as the displays change
    // (displays_changed).
    static std::map<std::string, std::string> last_id;   // frame thread
    static std::unordered_set<std::string>    told;
    if (id.empty())
    {
        auto known = last_id.find(screen);
        if (known == last_id.end())
            return gdi;
        // Once a run for each output: it happens after most wakes (78 lines
        // of shell.log in 10 days, none of them a pin lost), and it was said
        // again after each one.
        if (told.insert(screen).second)
            dil::log_info("winzee", "pins: the monitor on %s could not be named: its list still %s (said once a run)",
                          gdi.c_str(), known->second.c_str());
        return known->second;
    }
    last_id[screen] = id;
    // A list still under the DISPLAYn name (winzoo's, and an early
    // winzee's): moved to the monitor's own name, once.
    const auto mons = store::pin_monitors(list);
    if (std::find(mons.begin(), mons.end(), gdi) != mons.end() &&
        std::find(mons.begin(), mons.end(), id) == mons.end())
    {
        // The old list goes only once the new one is there, read back: refused
        // (winzee.db busy for a moment) with the clear getting through, the
        // monitor's pins were gone. Kept under the old name until then, and
        // moved at a later ask.
        const std::vector<std::string> moved = store::pins(list, gdi);
        store::set_pins(list, id, moved);
        if (moved.empty())
            return gdi;
        if (store::pins(list, id) != moved)
        {
            // Only part of it written (a full disk): taken back. Left there,
            // the monitor had a list of its own by the next ask, the short
            // one, and the whole one was never read again (h).
            store::set_pins(list, id, {});
            return gdi;
        }
        store::set_pins(list, gdi, {});
        dil::log_info("winzee", "pins: list %d of %s now kept under %s", (int)list, gdi.c_str(), id.c_str());
    }
    return id;
}
