#include "src/apps.h"
#include "src/work.h"
#include "src/bar_window.h"   // when_own_window_shown
#include "src/tr.h"
#include "src/system_tools.h"

#include "src/engine/app_scanner.h"
#include "src/engine/fuzzy.h"
#include "src/engine/shell_menu.h"
#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/model_sync.h"
#include "src/pins.h"
#include "src/settings.h"
#include "src/store.h"
#include "src/tasks.h"
#include "src/tray.h"   // keyboard_done (the menu opening)

#include "winzee.qry.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <dwmapi.h>
#include <objbase.h>
#include <powrprof.h>
#include <shellapi.h>
#include <shldisp.h>   // IShellDispatch (Run...)
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <utility>

#pragma comment(lib, "powrprof.lib")
#pragma comment(lib, "dwmapi.lib")

namespace wz {
namespace apps {

namespace {

constexpr wchar_t kMenuTitle[] = L"winzee apps";   // ui/appsmenu.dil's title

// Windows' own programs, where Windows is (not always C:\Windows). Each
// folder read once: in_windows_dir asks for every row a menu is opened on.
std::string windows_dir_path(const char* rest)
{
    static const std::string dir = [] {
        wchar_t    buf[MAX_PATH] = {};
        const UINT n             = ::GetWindowsDirectoryW(buf, MAX_PATH);
        return n && n < MAX_PATH ? store::narrow(buf) : std::string();
    }();
    return dir + "\\" + rest;
}

std::string system_dir_path(const char* rest)
{
    static const std::string dir = [] {
        wchar_t    buf[MAX_PATH] = {};
        const UINT n             = ::GetSystemDirectoryW(buf, MAX_PATH);
        return n && n < MAX_PATH ? store::narrow(buf) : std::string();
    }();
    return dir + "\\" + rest;
}

std::vector<wz::db::App>                   g_apps;       // frame thread
std::unique_ptr<dil::VecModel<ui::AppRow>> g_rows;
std::set<std::string>                      g_expanded;   // folder paths open in the tree
// The grid layout (appMenuLayout 1): the folder it shows, "" the top. A
// folder's tile opens it in place, a Back tile goes up.
std::string                                g_grid_folder;

bool grid_layout() { return ui::Cfg::appMenuLayout() == ui::AppMenuLayout::Grid; }

// Where a system tool's file is, for its icon: System32's, with ".exe" when
// the command names none (mmc's .msc files and the .cpl applets have theirs).
// Found as ShellExecute finds it first: along the PATH, where System32 and
// System32\WindowsPowerShell\v1.0 are -- System32 alone named a powershell.exe
// that is not there, and its row drew the generic program icon.
std::string system_tool_path(const std::string& command)
{
    const std::wstring wcmd = store::widen(command);
    wchar_t            found[MAX_PATH] = {};
    const DWORD        n = ::SearchPathW(nullptr, wcmd.c_str(), L".exe", MAX_PATH, found, nullptr);
    if (n && n < MAX_PATH)
        return store::narrow(found);
    // System32's, by the one read of that folder (system_dir_path: it was
    // read again here, its result not looked at).
    std::string name = command;
    if (command.find('.') == std::string::npos)
        name += ".exe";
    return system_dir_path(name.c_str());
}

// The classic layouts (appMenuLayout 2 square, 3 rounded): Windows 7's two
// columns. The left one shows the pins and the most used apps, with "All
// programs" under them, which turns it into the whole tree (a Back row on top).
bool classic_layout()
{
    return ui::Cfg::appMenuLayout() == ui::AppMenuLayout::Classic ||
           ui::Cfg::appMenuLayout() == ui::AppMenuLayout::ClassicRounded;
}
bool g_classic_all = false;
std::string                                g_query;
std::string                                g_screen;     // where it is open
bool                                       g_open      = false;
bool                                       g_was_front = false;   // it has been in front since it opened
std::atomic<bool>                          g_scanning{ false };
// The scan's number, which winzee.db's rows carry (the scan that last wrote
// each): one past the highest there is (start() reads it). Gone apps are
// dropped by path (scanned), not by this number.
int64_t                                    g_pass  = 0;

// What the search reads for each app, made once per list (set_apps), not for
// every app at every key typed: its name folded, its word starts.
std::vector<engine::FoldedName>            g_folded;   // parallel to g_apps
// ...and its program's file name folded ("winword" for Word, "cmd" for
// Command Prompt), empty when it has none or starts it with arguments: found
// by it too, a kind lower than the same match in its name. Only names were
// read: "cmd" found nothing.
std::vector<engine::FoldedName>            g_folded_exe;   // parallel to g_apps
// The list's number: bumped by set_apps, so a search's kept hits (below)
// are of the list they were found in.
int g_list_gen = 0;
// The last search: its query (folded), how it matched, and every app that
// matched it (places in g_apps) -- a query typed on scores only those.
struct LastSearch
{
    std::wstring        needle;
    bool                partial = false;
    int                 gen     = 0;
    std::vector<size_t> hits;
    bool                valid   = false;
};
LastSearch g_last_search;
// The launch counts, read when the menu opens (a launch closes it).
using LaunchCounts = decltype(qry::Launches::LaunchCounts().run(std::declval<dil::sql::Database&>()).values);
LaunchCounts                               g_launches;

// ---- Windows' "All Tasks" folder (appMenuSearchSystemDynamic, Winzoo's
// God-Mode search): every Control Panel task by its own, localized name. Read
// once on a worker (some 200 shell items); each item's ID list kept, so a hit
// opens exactly that item (a parsing name alone does not always parse back).
struct ShellTool
{
    std::string        name;
    std::string        parsing;   // its desktop-absolute parsing name: the row's key and icon
    engine::FoldedName folded;
};
std::vector<ShellTool> g_shell_tools;        // frame thread
std::atomic<int>       g_tools_state{ 0 };   // 0 not read, 1 being read, 2 read
std::mutex                                     g_idlists_lock;
std::unordered_map<std::wstring, std::vector<BYTE>> g_idlists;   // parsing name -> absolute ID list

void refresh();

void load_shell_tools()
{
    int expected = 0;
    if (!g_tools_state.compare_exchange_strong(expected, 1))
        return;
    work::run("apps: Windows' tools read", [] {
        // Let go only if taken (each worker below the same).
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::vector<ShellTool>                              tools;
        std::unordered_map<std::wstring, std::vector<BYTE>> lists;
        bool                                                ok     = false;
        IShellItem*                                         folder = nullptr;
        if (SUCCEEDED(::SHCreateItemFromParsingName(L"shell:::{ED7BA470-8E54-465E-825C-99712043E01C}", nullptr,
                                                    IID_PPV_ARGS(&folder))))
        {
            IEnumShellItems* items = nullptr;
            if (SUCCEEDED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items))))
            {
                ok             = true;
                IShellItem* it = nullptr;
                while (items->Next(1, &it, nullptr) == S_OK)
                {
                    PWSTR name = nullptr, parsing = nullptr;
                    PIDLIST_ABSOLUTE pidl = nullptr;
                    if (SUCCEEDED(it->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && name &&
                        SUCCEEDED(it->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &parsing)) && parsing &&
                        SUCCEEDED(::SHGetIDListFromObject(it, &pidl)) && pidl)
                    {
                        const BYTE* b = reinterpret_cast<const BYTE*>(pidl);
                        lists[parsing].assign(b, b + ::ILGetSize(pidl));
                        ShellTool t;
                        t.name    = store::narrow(name);
                        t.parsing = store::narrow(parsing);
                        t.folded  = engine::fold_name(name);
                        tools.push_back(std::move(t));
                    }
                    ::CoTaskMemFree(pidl);
                    ::CoTaskMemFree(name);
                    ::CoTaskMemFree(parsing);
                    it->Release();
                }
                items->Release();
            }
            folder->Release();
        }
        if (SUCCEEDED(co))
            ::CoUninitialize();
        {
            std::lock_guard<std::mutex> lock(g_idlists_lock);
            g_idlists = std::move(lists);
        }
        dil::post([tools = std::move(tools), ok]() mutable {
            g_shell_tools = std::move(tools);
            g_tools_state = ok ? 2 : 0;   // failed: read again at the next search
            dil::log_info("winzee", "apps: %zu task(s) of Windows' All Tasks folder", g_shell_tools.size());
            if (g_open)   // a search typed meanwhile, a pinned task's name
                refresh();
        });
    });
}

// ...when each was last started (Unix seconds), and its score then.
using LaunchTimes = decltype(qry::Launches::LaunchTimes().run(std::declval<dil::sql::Database&>()).values);
LaunchTimes g_launch_times;
using LaunchScores = decltype(qry::Launches::LaunchScores().run(std::declval<dil::sql::Database&>()).values);
LaunchScores g_launch_scores;

// ---- What was picked for what was typed (store::note_pick)
//
// The search ranked by how an app's name holds the query and how much the
// app is used -- never by what the user took the last times they typed that
// query. Now each pick from a search is kept (the query as folded, the app),
// with a score as the launches' (1 a pick, halving every two weeks), and an
// app picked for this query before comes first once its score reaches
// kPickFirst: two picks of the very query, or three of a longer or shorter
// one it begins or is begun by (those count half). One pick alone moves
// nothing: a slip is not learned. (the user's choice.)
struct KeptPick
{
    std::wstring query;   // folded
    std::string  path;
    double       score = 0;   // decayed to when the menu opened
};
std::vector<KeptPick> g_picks;   // read when the menu opens, with the launches
constexpr double      kPickFirst = 1.5;

using store::unix_now;   // the launches' and picks' clock (src/store.h)

// Each app's score for `needle` (folded), by path: only those at kPickFirst or more.
std::unordered_map<std::string, double> picks_for(const std::wstring& needle)
{
    std::unordered_map<std::string, double> sum;
    for (const auto& p : g_picks)
    {
        // (None is kept with no query -- store::note_pick -- but one would
        // begin every query typed.)
        if (p.query.empty())
            continue;
        if (p.query == needle)
            sum[p.path] += p.score;
        else if (p.query.compare(0, needle.size(), needle) == 0 || needle.compare(0, p.query.size(), p.query) == 0)
            sum[p.path] += p.score * 0.5;
    }
    for (auto it = sum.begin(); it != sum.end();)
        it = it->second >= kPickFirst ? std::next(it) : sum.erase(it);
    return sum;
}

void load_launches()
{
    g_launches.clear();
    g_launch_times.clear();
    g_launch_scores.clear();
    g_picks.clear();
    if (store::is_open())
    {
        const int64_t now = unix_now();
        for (const auto& p : store::picks())
            if (const double s = store::launch_score_now(p.score, p.last, now); s > 0.05)
                g_picks.push_back({ store::widen(p.query), p.path, s });
        g_launches       = qry::Launches::LaunchCounts().run(store::db()).values;
        g_launch_times   = qry::Launches::LaunchTimes().run(store::db()).values;
        g_launch_scores  = qry::Launches::LaunchScores().run(store::db()).values;
    }
}

// How much an app is used, 0..1: its launch score decayed to now
// (store::launch_score_now -- each launch adds 1, halving every two weeks),
// taken to 0..1 smoothly: 0 never, a half at four recent launches, nearer 1
// the more. It was the count (each doubling the same, 63 the most) by a step
// for how lately (3, 30, 180 days): an app's rank jumped at those ages, and
// a burst of recent use counted no more than one launch.
constexpr double kHalfUsageScore = 4.0;

double usage_of(const std::string& path, int64_t now)
{
    auto s = g_launch_scores.find(path);
    auto t = g_launch_times.find(path);
    if (s == g_launch_scores.end() || t == g_launch_times.end() || s->second <= 0)
        return 0.0;
    const double score = store::launch_score_now(s->second, t->second, now);
    return score / (score + kHalfUsageScore);
}

// Names in the user's own order (their language's, accents where it puts
// them, "App 2" before "App 10"), not by their bytes: "Écran" came after "Z".
bool name_less(const std::wstring& a, const std::wstring& b)
{
    return ::CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, a.c_str(),
                             (int)a.size(), b.c_str(), (int)b.size(), nullptr, nullptr, 0) == CSTR_LESS_THAN;
}
// While it is open: the foreground followed (EVENT_SYSTEM_FOREGROUND), not
// looked at every 100 ms -- it closes once something else comes in front.
HWINEVENTHOOK                              g_front_hook = nullptr;
// A change came in while a scan ran: scanned again once it is done.
bool                                       g_rescan_again = false;

std::string stem(const std::string& path)
{
    size_t      slash = path.find_last_of("\\/");
    std::string name  = slash == std::string::npos ? path : path.substr(slash + 1);
    size_t      dot   = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0)
        name.resize(dot);
    return name;
}

std::string menu_list_key()
{
    if (!ui::Cfg::appMenuPinnedPerMonitor())
        return {};
    return pins::monitor_list(store::MenuPins, g_screen);
}

// ASCII lower case: what _stricmp compares by.
std::string ascii_lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

// What look-ups read of each app, made once per list (set_apps): each was
// worked out again for every app at every look-up -- a linear search with a
// string compare per app for each pin's name, its folder widened and
// upper-cased per app for each folder of the tree, a versionless copy of
// every name for each pin after a scan.
std::unordered_map<std::string, size_t> g_path_index;   // ascii_lower(path) -> its place in g_apps
std::vector<std::wstring>               g_folder_w;     // parallel to g_apps: its folder, wide
std::vector<std::wstring>               g_folder_k;     // ...and as folder_key() has it
// ascii_lower(its shortcut's folder) + '\n' + versionless(its name) -> how
// many apps have that, and the first one's place (renamed_to).
std::unordered_map<std::string, std::pair<int, size_t>> g_renames;
// The apps by name, in the user's order (name_less): places in g_apps. The
// flat list sorted every app with CompareStringEx at each refresh.
std::vector<size_t>                     g_by_name;

const wz::db::App* app_at(const std::string& path)
{
    auto it = g_path_index.find(ascii_lower(path));
    return it == g_path_index.end() ? nullptr : &g_apps[it->second];
}

ui::AppRow app_row(const wz::db::App& a, int depth, const char* prefix)
{
    ui::AppRow r;
    r.key   = std::string(prefix) + a.path;
    r.name  = a.name;
    r.icon  = engine::file_icon_source(a.path);
    r.depth = depth;
    r.path  = a.path;
    return r;
}

std::string pin_name(const std::string& p);   // below

// A menu pin's name as its row shows it: the user's own, when the same path
// is pinned on a bar and named there (its Options' "Name") -- the bar showed
// that name and the menu's pin of the same app the default one -- else the
// app's as the list has it (`listed`, null: no app of the list), else
// pin_name's.
std::string menu_pin_name(const std::string& p, const wz::db::App* listed)
{
    const std::string own = store::pin_name(p);
    if (!own.empty())
        return own;
    return listed ? listed->name : pin_name(p);
}

// A menu pin's name when it is no app of the list: a task of Windows' All
// Tasks folder by its own name (read in, if need be), else the file's stem.
std::string pin_name(const std::string& p)
{
    if (p.compare(0, 2, "::") == 0)
    {
        for (const auto& t : g_shell_tools)
            if (t.parsing == p)
                return t.name;
        load_shell_tools();   // named once it is read (it refreshes the open menu)
    }
    // One of the search's system tools, pinned from its row (pin): by its
    // name there ("Device Manager"), not its file's ("devmgmt").
    const std::string s = stem(p);
    for (const auto& t : kSystemTools)
        if (_stricmp(stem(t.command).c_str(), s.c_str()) == 0)
            return tr(t.name);
    return s;
}

// A Start Menu folder's path as the file system tells folders apart: case
// aside. The user's Programs and all users' may spell one folder two ways
// ("Accessories", "accessories"); the scan merges them (app_scanner.cpp),
// but each app keeps its own spelling -- matched by it exactly, a folder
// opened showed only the apps of the spelling it was listed under.
// Upper-cased in place: the same length, character for
// character, so a place in it is a place in the path.
std::wstring folder_key(const std::wstring& folder)
{
    std::wstring k = folder;
    if (!k.empty())
        ::CharUpperBuffW(k.data(), (DWORD)k.size());
    return k;
}

// The folders directly inside `parent` ("" the root), and its apps, by name;
// with `nest`, an open folder's own rows under it (the list's tree).
void tree(const std::string& parent, int depth, std::vector<ui::AppRow>& out, bool nest = true)
{
    std::map<std::wstring, std::string> folders;   // folder_key(name) -> name, as first listed
    std::vector<const wz::db::App*>     here;
    const std::string                   pre  = parent.empty() ? "" : parent + "\\";
    const std::wstring                  pkey = folder_key(store::widen(parent));
    const std::wstring                  prek = folder_key(store::widen(pre));
    for (size_t n = 0; n < g_apps.size() && n < g_folder_k.size(); ++n)
    {
        const auto&         a  = g_apps[n];
        const std::wstring& wf = g_folder_w[n];
        const std::wstring& k  = g_folder_k[n];
        if (k == pkey)
            here.push_back(&a);
        else if (k.size() > prek.size() && k.compare(0, prek.size(), prek) == 0)
        {
            const std::wstring rest = wf.substr(prek.size());
            const std::wstring name = rest.substr(0, rest.find(L'\\'));
            folders.emplace(folder_key(name), store::narrow(name));
        }
    }
    struct Entry { std::wstring sort; bool folder; std::string name; const wz::db::App* app; };
    std::vector<Entry> all;
    for (const auto& [k, name] : folders)
        all.push_back({ store::widen(name), true, name, nullptr });
    for (const auto* a : here)
        all.push_back({ store::widen(a->name), false, a->name, a });
    std::stable_sort(all.begin(), all.end(), [](const Entry& x, const Entry& y) { return name_less(x.sort, y.sort); });

    for (const auto& e : all)
    {
        if (!e.folder)
        {
            out.push_back(app_row(*e.app, depth, "a:"));
            continue;
        }
        std::string path = pre + e.name;
        ui::AppRow  r;
        r.key      = "f:" + path;
        r.name     = e.name;
        r.folder   = true;
        r.expanded = g_expanded.count(path) != 0;
        r.depth    = depth;
        out.push_back(r);
        if (nest && r.expanded)
            tree(path, depth + 1, out);
    }
}

void refresh()
{
    if (!g_rows)
        return;
    std::vector<ui::AppRow> want;
    // The query without the spaces around it: a space typed after a word
    // ranked "studio " under "studio" (held only as "its words in any order"),
    // and a lone space searched for nothing and found nothing -- it shows the
    // menu as it is, as no query does.
    std::string query = g_query;
    {
        const size_t a = query.find_first_not_of(" \t");
        const size_t b = query.find_last_not_of(" \t");
        query = a == std::string::npos ? std::string() : query.substr(a, b - a + 1);
    }
    if (!query.empty())
    {
        // Every app that matches, best first. How it matched comes first --
        // the whole name, its start, a word's start, anywhere, its letters in
        // order (engine::match_kind) -- and among apps that matched the same
        // way, how well and how much each is used count together: the score
        // there only tells a shorter name or an earlier place apart (at most
        // a few hundred), and an app used often and lately is worth as much
        // (kUsage). Before, the starts only broke exact ties, which hardly
        // ever happen: "te" always put the shortest name first, whatever was
        // started every day. For letters in order the
        // score's own differences are small, and so is what usage adds.
        const std::wstring needle  = engine::fold(store::widen(query));
        const bool         partial = ui::Cfg::appMenuSearchFuzzy();
        const int64_t      now     = unix_now();
        constexpr double   kUsage      = 300.0;
        constexpr double   kUsageLoose = 40.0;
        // `pick`: its score as this query's usual pick (picks_for), 0 none.
        struct Hit { int kind; double rank; const wz::db::App* app; double pick; };
        const std::unordered_map<std::string, double> picked = picks_for(needle);
        std::vector<Hit>    hits;
        std::vector<size_t> matched;   // every app that matched, for the next key typed
        auto consider = [&](size_t k) {
            int sc   = engine::match_score(g_folded[k], needle, partial);
            int kind = sc ? engine::match_kind(sc) : 0;
            // Not by its name: by its program's file name, as written only
            // (no letters in order), a kind lower.
            if (!sc && k < g_folded_exe.size() && !g_folded_exe[k].text.empty())
            {
                sc   = engine::match_score(g_folded_exe[k], needle, false);
                kind = sc ? std::max(0, engine::match_kind(sc) - 1) : 0;
            }
            if (sc)
            {
                const auto& a = g_apps[k];
                const auto  pk = picked.find(a.path);
                hits.push_back({ kind, sc + usage_of(a.path, now) * (kind ? kUsage : kUsageLoose), &a,
                                 pk == picked.end() ? 0.0 : pk->second });
                matched.push_back(k);
            }
        };
        // The query typed on (the last one with more letters after it): only
        // the apps the last one matched can match it -- a name holds the
        // longer query, as written or its letters in order, only where it held
        // the shorter. Not across the short queries' own rules (one or two
        // letters must start a word) nor with words in any order (a word of
        // one letter must start a word): every app is scored then.
        const bool narrower = g_last_search.valid && g_last_search.gen == g_list_gen &&
                              g_last_search.partial == partial && g_last_search.needle.size() >= 3 &&
                              needle.size() > g_last_search.needle.size() &&
                              needle.compare(0, g_last_search.needle.size(), g_last_search.needle) == 0 &&
                              needle.find(L' ') == std::wstring::npos;
        if (narrower)
        {
            for (size_t k : g_last_search.hits)
                if (k < g_apps.size() && k < g_folded.size())
                    consider(k);
        }
        else
            for (size_t k = 0; k < g_apps.size() && k < g_folded.size(); ++k)
                consider(k);
        g_last_search = LastSearch{ needle, partial, g_list_gen, std::move(matched), true };
        std::stable_sort(hits.begin(), hits.end(), [](const Hit& x, const Hit& y) {
            // What the user usually picks for this query first, the most
            // picked before the less; then as before.
            if (x.pick != y.pick)
                return x.pick > y.pick;
            return x.kind != y.kind ? x.kind > y.kind : x.rank > y.rank;
        });
        const size_t max_apps  = (size_t)ui::Cfg::appMenuSearchMaxApps().value;
        const size_t max_tools = (size_t)ui::Cfg::appMenuSearchMaxTools().value;
        for (size_t i = 0; i < hits.size() && i < max_apps; ++i)
            want.push_back(app_row(*hits[i].app, 0, "a:"));

        // Windows' own tools too (Winzoo's appMenuSearchSystem): with
        // appMenuSearchSystemDynamic, every task of Windows' "All Tasks"
        // folder (read once, on a worker: load_shell_tools); else, or while
        // it is being read, the curated table, by name or the words they are
        // known by. After the apps, at most appMenuSearchMaxTools (10 by default).
        const bool dynamic = ui::Cfg::appMenuSearchSystemDynamic();
        // Two letters typed, not two bytes: one accented letter ("é") is two
        // in UTF-8, and alone already searched Windows' tools.
        const bool two = needle.size() >= 2;
        if (ui::Cfg::appMenuSearchSystem() && two && dynamic)
            load_shell_tools();
        if (ui::Cfg::appMenuSearchSystem() && two && dynamic && g_tools_state == 2 &&
            !g_shell_tools.empty())
        {
            struct Hit { int score; const ShellTool* tool; };
            std::vector<Hit> found;
            for (const auto& t : g_shell_tools)
                if (int sc = engine::match_score(t.folded, needle, partial))
                    found.push_back({ sc, &t });
            std::stable_sort(found.begin(), found.end(), [](const Hit& x, const Hit& y) {
                return x.score != y.score ? x.score > y.score : x.tool->name.size() < y.tool->name.size();
            });
            // The folder lists some tasks twice: once by name, and once by
            // item -- its parsing name is the row's key, which must be one
            // row's alone (sync_rows).
            std::set<std::string> seen, items;
            for (size_t i = 0; i < found.size() && seen.size() < max_tools; ++i)
            {
                if (items.count(found[i].tool->parsing) || !seen.insert(found[i].tool->name).second)
                    continue;
                items.insert(found[i].tool->parsing);
                ui::AppRow r;
                r.key  = "g:" + found[i].tool->parsing;
                r.name = found[i].tool->name;
                r.icon = engine::file_icon_source(found[i].tool->parsing);
                want.push_back(r);
            }
        }
        else if (ui::Cfg::appMenuSearchSystem() && two)
        {
            struct Tool { int score; const SystemTool* tool; };
            // `there`: this Windows has it. Home has no Group Policy, Local
            // Security Policy or Local Users and Groups console: each was found
            // all the same, and picked, nothing opened.
            // The consoles and applets only, which are System32's own; a
            // program may be an alias elsewhere (Snipping Tool's).
            struct FoldedTool { engine::FoldedName name; std::wstring keywords; bool there; };
            static const std::vector<FoldedTool> folded_tools = [] {
                std::vector<FoldedTool> v;
                for (const auto& t : kSystemTools)
                {
                    const std::string cmd   = t.command;
                    const bool        ours  = cmd.size() > 4 && (cmd.compare(cmd.size() - 4, 4, ".msc") == 0 ||
                                                         cmd.compare(cmd.size() - 4, 4, ".cpl") == 0);
                    const bool        there = !ours || ::GetFileAttributesW(store::widen(system_dir_path(t.command)).c_str()) !=
                                                           INVALID_FILE_ATTRIBUTES;
                    v.push_back({ engine::fold_name(store::widen(t.name)), engine::fold(store::widen(t.keywords)), there });
                }
                return v;
            }();
            std::vector<Tool> tools;
            size_t            k = 0;
            for (const auto& t : kSystemTools)
            {
                const FoldedTool& f  = folded_tools[k++];
                if (!f.there)
                    continue;
                int               sc = engine::match_score(f.name, needle, partial);
                if (!sc && f.keywords.find(needle) != std::wstring::npos)
                    sc = 1;   // one of its words
                if (sc)
                    tools.push_back({ sc, &t });
            }
            std::stable_sort(tools.begin(), tools.end(), [](const Tool& x, const Tool& y) { return x.score > y.score; });
            for (size_t i = 0; i < tools.size() && i < max_tools; ++i)
            {
                ui::AppRow r;
                r.key  = std::string("s:") + tools[i].tool->command;
                r.name = tr(tools[i].tool->name);
                r.icon = engine::file_icon_source(system_tool_path(tools[i].tool->command));
                want.push_back(r);
            }
        }
    }
    else if (grid_layout() && !g_grid_folder.empty())
    {
        // A folder open in the grid: Back, then what it holds.
        ui::AppRow back;
        back.key    = "b:";
        back.name   = tr("Back");
        back.folder = true;
        want.push_back(back);
        tree(g_grid_folder, 0, want, false);
    }
    else if (classic_layout() && !g_classic_all)
    {
        // Windows 7's left column: the pins, the most used apps, All programs.
        std::vector<std::string> pinned = store::pins(store::MenuPins, menu_list_key());
        for (const auto& p : pinned)
        {
            ui::AppRow r;
            const wz::db::App* a = app_at(p);
            r.key    = "p:" + p;
            r.name   = menu_pin_name(p, a);
            r.icon   = engine::file_icon_source(p);
            r.path   = p;
            r.pinned = true;
            want.push_back(r);
        }
        if (!want.empty())
            want.back().lastPinned = true;
        {
            // By how much each is used (usage_of: how often, by how lately),
            // as the search ranks them, the count breaking ties. By the count
            // alone, an app started often long ago kept the top for good.
            const auto&   counts = g_launches;
            const int64_t now    = unix_now();
            struct Used { double usage; int64_t count; const wz::db::App* app; };
            std::vector<Used> used;
            // The pins by path, case aside (as app_at looks paths up): one
            // look-up per app, not a compare with every pin.
            std::unordered_set<std::string> pinned_keys;
            for (const auto& p : pinned)
                pinned_keys.insert(ascii_lower(p));
            for (const auto& a : g_apps)
            {
                // Its count first: most apps were never started from here, and
                // each was looked for among the pins before that was asked.
                auto c = counts.find(a.path);
                if (c == counts.end() || c->second <= 0)
                    continue;
                if (!pinned_keys.count(ascii_lower(a.path)))
                    used.push_back({ usage_of(a.path, now), (int64_t)c->second, &a });
            }
            std::stable_sort(used.begin(), used.end(), [](const Used& x, const Used& y) {
                return x.usage != y.usage ? x.usage > y.usage : x.count > y.count;
            });
            const size_t most = (size_t)ui::Cfg::appMenuClassicMostUsed().value;
            for (size_t i = 0; i < used.size() && i < most; ++i)
                want.push_back(app_row(*used[i].app, 0, "a:"));
            if (!used.empty() && most > 0)
                want.back().lastPinned = true;   // the line before All programs
        }
        ui::AppRow all;
        all.key    = "A:";
        all.name   = tr("All programs");
        all.folder = true;
        want.push_back(all);
    }
    else if (classic_layout())
    {
        // All programs: Back, then the whole tree.
        ui::AppRow back;
        back.key        = "B:";
        back.name       = tr("Back");
        back.folder     = true;
        back.lastPinned = true;
        want.push_back(back);
        tree("", 0, want);
    }
    else
    {
        // The pins first, then everything (winzoo's flatten "All": one list).
        for (const auto& p : store::pins(store::MenuPins, menu_list_key()))
        {
            ui::AppRow r;
            const wz::db::App* a = app_at(p);
            r.key    = "p:" + p;
            r.name   = menu_pin_name(p, a);
            r.icon   = engine::file_icon_source(p);
            r.path   = p;
            r.pinned = true;
            want.push_back(r);
        }
        if (!want.empty())
            want.back().lastPinned = true;
        if (ui::Cfg::appMenuFlattenMode().value == 2)
        {
            for (size_t n : g_by_name)   // sorted once per list (set_apps)
                if (n < g_apps.size())
                    want.push_back(app_row(g_apps[n], 0, "a:"));
        }
        else
            tree("", 0, want, !grid_layout());   // the grid: one level at a time
    }
    // Row by row: a folder opened or closed inserts or removes its rows and the
    // list keeps its scroll position (assign() made it again, at the top).
    sync_rows(*g_rows, want);
}

// A name with its version numbers left out, lower case: "Qt Creator 19.0.1
// (Community)" and "Qt Creator 20.0.2 (Community)" are the same app.
std::string versionless(const std::string& name)
{
    std::string out;
    for (char c : name)
    {
        if ((c >= '0' && c <= '9') || c == '.')
            continue;
        if (c == ' ' && (out.empty() || out.back() == ' '))
            continue;
        out += (char)tolower((unsigned char)c);
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

std::string parent_dir(const std::string& path)
{
    const size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

// A pinned shortcut that is gone, as an update that renames its shortcut
// leaves it (Qt Creator 19.0.1's became 20.0.2's: the pin drew no icon and
// started nothing): the one app scanned in the same folder whose name is the
// same once versions are left out, "" when there is none (or more than one).
//
// The scan's list first, the disk last: run on the frame thread after every
// scan, for every pin of the bars and the menu, it asked the disk of each --
// a pin on a share that is slow or gone froze every bar. Now only a pin with
// a renamed shortcut beside it in a scanned folder is looked for on the disk,
// and the scanned folders are the Start Menu's own.
std::string renamed_to(const std::string& p)
{
    if (p.empty() || p.rfind("shell:", 0) == 0)
        return {};
    if (app_at(p))
        return {};   // scanned just now: not gone
    auto it = g_renames.find(ascii_lower(parent_dir(p)) + "\n" + versionless(stem(p)));
    if (it == g_renames.end() || it->second.first != 1 ||
        ::GetFileAttributesW(store::widen(p).c_str()) != INVALID_FILE_ATTRIBUTES)
        return {};
    return g_apps[it->second.second].path;
}

// Such pins take the renamed shortcut's place, and are saved so: the apps
// menu's and the bar's (its groups' apps too, pins::heal) -- only the menu's
// were, and a bar pin of the same app stayed broken.
void heal_pins()
{
    std::vector<std::string> lists = store::pin_monitors(store::MenuPins);
    lists.push_back("");
    for (const auto& list : lists)
    {
        auto pins    = store::pins(store::MenuPins, list);
        bool changed = false;
        for (auto& p : pins)
            if (std::string now = renamed_to(p); !now.empty())
            {
                dil::log_info("winzee", "apps: menu pin %s is gone: now %s", p.c_str(), now.c_str());
                p       = now;
                changed = true;
            }
        if (changed)
            store::set_pins(store::MenuPins, list, pins);
    }
    pins::heal(&renamed_to);
}

// The app list, and what the search reads of it.
void set_apps(std::vector<wz::db::App> apps)
{
    g_apps = std::move(apps);
    ++g_list_gen;   // a search's kept hits are of the old list
    g_folded.clear();
    g_folded.reserve(g_apps.size());
    g_folded_exe.clear();
    g_folded_exe.reserve(g_apps.size());
    g_path_index.clear();
    g_folder_w.clear();
    g_folder_k.clear();
    g_renames.clear();
    g_folder_w.reserve(g_apps.size());
    g_folder_k.reserve(g_apps.size());
    for (size_t n = 0; n < g_apps.size(); ++n)
    {
        const auto& a = g_apps[n];
        g_folded.push_back(engine::fold_name(store::widen(a.name)));
        // Its program's plain start only: a shortcut with arguments starts
        // it another way (thirteen shortcuts start cmd.exe so).
        g_folded_exe.push_back(a.target.empty() || !a.args.empty() ? engine::FoldedName{}
                                                                    : engine::fold_name(store::widen(stem(a.target))));
        g_path_index.emplace(ascii_lower(a.path), n);   // the first of a path, as the search was
        g_folder_w.push_back(store::widen(a.folder));
        g_folder_k.push_back(folder_key(g_folder_w.back()));
        auto& r = g_renames[ascii_lower(parent_dir(a.path)) + "\n" + versionless(a.name)];
        if (r.first++ == 0)
            r.second = n;
    }
    std::vector<std::wstring> names;
    names.reserve(g_apps.size());
    for (const auto& a : g_apps)
        names.push_back(store::widen(a.name));
    g_by_name.resize(g_apps.size());
    for (size_t n = 0; n < g_by_name.size(); ++n)
        g_by_name[n] = n;
    std::stable_sort(g_by_name.begin(), g_by_name.end(),
                     [&](size_t x, size_t y) { return name_less(names[x], names[y]); });
}

bool same_app(const wz::db::App& a, const wz::db::App& b)
{
    return a.path == b.path && a.name == b.name && a.folder == b.folder && a.target == b.target &&
           a.aumid == b.aumid && a.args == b.args && a.mtime == b.mtime;
}

void rescan();

// Whether a query ran: its result's `success` (a bare bool taken as it is).
template <class R>
bool query_ran(const R& r)
{
    if constexpr (std::is_same_v<R, bool>)
        return r;
    else
        return r.success;
}

// The scan's result: the list, and winzee.db's copy of it -- only what
// changed written (every row was, on every scan).
void scanned(std::vector<wz::db::App> apps, int64_t pass)
{
    (void)pass;
    g_scanning = false;
    // An app installed since: its windows' AppUserModelID may name it now.
    engine::forget_missing_app_ids();
    // The list as it was (a file written under the Start Menu that changed
    // no shortcut starts a scan too): nothing to make again -- the list, what
    // the search reads of it, the rows, and the search's kept hits all stay.
    // Every one of them was made again after every scan.
    if (apps.size() == g_apps.size() &&
        std::equal(apps.begin(), apps.end(), g_apps.begin(),
                   [](const wz::db::App& a, const wz::db::App& b) { return same_app(a, b); }))
    {
        if (g_rescan_again)
        {
            g_rescan_again = false;
            rescan();
        }
        return;
    }
    std::unordered_map<std::string, const wz::db::App*> before;
    std::vector<wz::db::App>                            old = std::move(g_apps);
    for (const auto& a : old)
        before.emplace(a.path, &a);
    set_apps(std::move(apps));
    if (store::is_open())
    {
        dil::sql::Transaction t(store::db());
        // Each row's write looked at: a statement refused inside the
        // transaction does not fail its commit, and the rows not written
        // were counted as written, winzee.db's copy short without a word.
        // Said once, with how many.
        size_t written = 0, dropped = 0, refused = 0;
        for (auto& a : g_apps)
        {
            auto it = before.find(a.path);
            if (it == before.end() || !same_app(*it->second, a))
            {
                if (query_ran(qry::Apps::PutApp().run(store::db(), a)))
                    ++written;
                else
                    ++refused;
            }
            if (it != before.end())
                before.erase(it);
        }
        for (const auto& [path, a] : before)   // gone since the last scan
        {
            if (query_ran(qry::Apps::DropApp().set_path(path).run(store::db())))
                ++dropped;
            else
                ++refused;
        }
        if (refused)
            dil::log_warning("winzee", "apps: %zu app row(s) of the scan not saved: %s", refused,
                             store::db().error().c_str());
        if (!t.commit())
            dil::log_warning("winzee", "apps: saving the scan: %s", store::db().error().c_str());
        if (written || dropped)
            dil::log_info("winzee", "apps: scanned: %zu app(s), %zu new or changed, %zu gone", g_apps.size(), written,
                          dropped);
        heal_pins();   // pins an update renamed, on the apps scanned now
        if (written || dropped)
            pins::names_changed();   // a pin is named after its app here (app_name)
    }
    refresh();
    if (g_rescan_again)
    {
        g_rescan_again = false;
        rescan();
    }
}

// The packaged apps asked of the Apps folder at the next scan: at the first
// (what changed while the shell was not running) and after a package came or
// went (the registry watch); a Start Menu folder's change reads only its
// shortcuts (engine::scan_apps).
bool g_rescan_packages = true;

void rescan()
{
    if (g_scanning.exchange(true))
    {
        g_rescan_again = true;   // a change during this scan: once more after it
        return;
    }
    const int64_t pass     = ++g_pass;
    const bool    packages = g_rescan_packages;
    g_rescan_packages      = false;
    // What the last scan found, for the shortcuts unchanged since.
    work::run("apps: scan", [pass, packages, previous = g_apps] {
        const HRESULT co     = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        bool          missed = false;
        auto          apps   = engine::scan_apps(pass, previous, packages, &missed);
        if (SUCCEEDED(co))
            ::CoUninitialize();
        dil::post([apps = std::move(apps), pass, missed]() mutable {
            // The Apps folder did not answer: the next scan, whatever brings
            // it, asks it again -- only the next package installed did.
            if (missed)
                g_rescan_packages = true;
            scanned(std::move(apps), pass);
        });
    });
}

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

// ---- New and removed apps, as they happen
//
// The menu scanned every app on every opening (the Start Menu's folders and
// shell:AppsFolder, through COM, and wrote each row back). Now a worker waits
// on what changes the list: the user's and the machine's Start Menu folders
// (a shortcut added, removed or renamed) and the user's package registrations
// (a packaged app installed or removed: HKCU's AppModel Repository\Packages
// gains or loses a key). Each change scans once, after the burst an install
// makes has settled.
//
// Settled: 2 s with no change (each change sets the wait again) -- counted
// from the first change, an install writing shortcuts for 10 s scanned five
// times. At most 15 s from the first, so a folder that keeps changing is
// still scanned.
constexpr ULONGLONG kRescanQuietMs = 2000;
constexpr ULONGLONG kRescanMaxMs   = 15000;
ULONGLONG           g_rescan_first = 0;   // GetTickCount64 of the burst's first change, 0: none
ULONGLONG           g_rescan_last  = 0;   // ...and its latest
int                 g_rescan_gen   = 0;

void rescan_soon()
{
    const ULONGLONG now = ::GetTickCount64();
    if (!g_rescan_first)
        g_rescan_first = now;
    g_rescan_last = now;
    const ULONGLONG due  = std::min(g_rescan_last + kRescanQuietMs, g_rescan_first + kRescanMaxMs);
    const int       gen  = ++g_rescan_gen;
    dil::after((int)(due > now ? due - now : 0), [gen] {
        if (gen != g_rescan_gen)
            return;   // a later change set its own wait
        g_rescan_first = 0;
        rescan();
    });
}

void watch_app_sources()
{
    work::run("apps: watch for installed apps", [] {
        std::vector<HANDLE> waits;
        for (const KNOWNFOLDERID* id : { &FOLDERID_Programs, &FOLDERID_CommonPrograms })
        {
            PWSTR dir = nullptr;
            if (SUCCEEDED(::SHGetKnownFolderPath(*id, 0, nullptr, &dir)) && dir)
            {
                HANDLE h = ::FindFirstChangeNotificationW(
                    dir, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
                if (h != INVALID_HANDLE_VALUE)
                    waits.push_back(h);
            }
            ::CoTaskMemFree(dir);
        }
        HKEY   packages = nullptr;
        HANDLE regEvent = nullptr;
        if (::RegOpenKeyExW(HKEY_CURRENT_USER,
                            L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\"
                            L"Repository\\Packages",
                            0, KEY_NOTIFY, &packages) == ERROR_SUCCESS &&
            (regEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr)) != nullptr &&
            ::RegNotifyChangeKeyValue(packages, FALSE, REG_NOTIFY_CHANGE_NAME, regEvent, TRUE) == ERROR_SUCCESS)
            waits.push_back(regEvent);
        // What the watch holds, let go as it ends (the key and its event were
        // left open when the notice could not be asked for, and all of it when
        // the wait failed).
        const bool regWatched = regEvent && !waits.empty() && waits.back() == regEvent;
        auto       let_go     = [&] {
            for (HANDLE h : waits)
                if (h != regEvent)
                    ::FindCloseChangeNotification(h);
            if (regEvent)
                ::CloseHandle(regEvent);
            if (packages)
                ::RegCloseKey(packages);
        };
        if (!regWatched)
            dil::log_info("winzee", "apps: packaged apps' registrations are not watched: one installed shows after a "
                                    "Start Menu change or a restart");
        if (waits.empty())
        {
            dil::log_warning("winzee", "apps: nothing to watch: new apps show after a restart");
            let_go();
            return;
        }
        for (;;)
        {
            const DWORD r = ::WaitForMultipleObjects((DWORD)waits.size(), waits.data(), FALSE, INFINITE);
            if (r >= WAIT_OBJECT_0 + waits.size())
            {
                // The watch is over: said so, else new apps silently showed
                // only after a restart.
                dil::log_warning("winzee", "apps: the watch for new apps stopped (wait %lu, error %lu): new apps show "
                                           "after a restart", r, ::GetLastError());
                break;
            }
            HANDLE     h       = waits[r - WAIT_OBJECT_0];
            const bool package = h == regEvent;
            if (package)
            {
                // Asked for again: the notice is for one change. Refused (the
                // key deleted), its event never fires again -- said, not silent.
                const LSTATUS again = ::RegNotifyChangeKeyValue(packages, FALSE, REG_NOTIFY_CHANGE_NAME, regEvent, TRUE);
                if (again != ERROR_SUCCESS)
                    dil::log_warning("winzee", "apps: packaged apps' registrations are no longer watched (%ld)",
                                     (long)again);
                dil::post([] { g_rescan_packages = true; });
            }
            else if (!::FindNextChangeNotification(h))
            {
                // The folder cannot be watched any more (deleted, its drive
                // gone): its handle stays signalled, and the wait came back
                // at once, again and again -- a busy thread posting scans.
                // Left out; the other sources are still watched.
                dil::log_warning("winzee", "apps: a Start Menu folder is no longer watched (%lu)", ::GetLastError());
                ::FindCloseChangeNotification(h);
                waits.erase(waits.begin() + (r - WAIT_OBJECT_0));
                if (waits.empty())
                    break;
            }
            dil::post([] { rescan_soon(); });
        }
        let_go();
    }, work::Lasting);
}

// SeShutdownPrivilege enabled in the process's token: ExitWindowsEx's
// restart and shut down, InitiateShutdown and SetSuspendState (Sleep) all
// need it. Not held (a token without it) or not enabled is said in
// shell.log: the call that follows then fails with error 1314, and that
// alone did not say why. AdjustTokenPrivileges succeeds without enabling
// it; ERROR_NOT_ALL_ASSIGNED is what says so.
void shutdown_privilege()
{
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
    {
        dil::log_warning("winzee", "apps: no token to enable the shutdown privilege in (%lu)", ::GetLastError());
        return;
    }
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount           = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    // (Spelled out: SE_SHUTDOWN_NAME is a TEXT() string, and the shell builds
    // without UNICODE.)
    if (!::LookupPrivilegeValueW(nullptr, L"SeShutdownPrivilege", &tp.Privileges[0].Luid))
        dil::log_warning("winzee", "apps: the shutdown privilege is not known (%lu)", ::GetLastError());
    else if (!::AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr) ||
             ::GetLastError() == ERROR_NOT_ALL_ASSIGNED)
        dil::log_warning("winzee", "apps: the shutdown privilege could not be enabled (%lu)", ::GetLastError());
    ::CloseHandle(token);
}

// ---- "Update and shut down" / "Update and restart", as Windows' Start does
// them (HeMiDock's findings, tools/analysis_hemidock.md item 2).

#ifndef SHUTDOWN_INSTALL_UPDATES
#define SHUTDOWN_INSTALL_UPDATES 0x00000040
#endif
#ifndef SHUTDOWN_ARSO
#define SHUTDOWN_ARSO 0x00002000
#endif

constexpr wchar_t kOrchestrator[] = L"SOFTWARE\\Microsoft\\WindowsUpdate\\Orchestrator";

// ---- A method of an undocumented interface, called by its place in the
// vtable (announce_to_updates, below). The interface's IID answering
// QueryInterface is all that says the layout is the one known: should a
// build of Windows keep the IID and move the method, the call went wherever
// that slot then pointed -- in the shell's own process. Two guards: the slot
// must hold the address of committed, executable code (slot_code), and the
// call runs under a structured exception handler, so a method of another
// shape that faults ends as "not told" and the shutdown goes on with the
// flags as they were. (Each call in a function of its own: one with __try
// can hold no C++ object.)
bool readable(const void* p, size_t bytes)
{
    MEMORY_BASIC_INFORMATION mbi{};
    if (::VirtualQuery(p, &mbi, sizeof mbi) != sizeof mbi || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    const auto* end = static_cast<const BYTE*>(mbi.BaseAddress) + mbi.RegionSize;
    return static_cast<const BYTE*>(p) + bytes <= end;
}

void* slot_code(IUnknown* o, int slot)
{
    if (!o || !readable(o, sizeof(void*)))
        return nullptr;
    void** vt = *reinterpret_cast<void***>(o);
    if (!vt || !readable(vt + 3 + slot, sizeof(void*)))
        return nullptr;
    void*                    fn = vt[3 + slot];
    MEMORY_BASIC_INFORMATION mbi{};
    constexpr DWORD          kExec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!fn || ::VirtualQuery(fn, &mbi, sizeof mbi) != sizeof mbi || mbi.State != MEM_COMMIT || !(mbi.Protect & kExec))
        return nullptr;
    return fn;
}

HRESULT call_create(IUnknown* o, int slot, IUnknown** out)
{
    using Fn = HRESULT(STDMETHODCALLTYPE*)(IUnknown*, IUnknown**);
    void* fn = slot_code(o, slot);
    if (!fn)
        return E_NOINTERFACE;
    __try
    {
        return reinterpret_cast<Fn>(fn)(o, out);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        *out = nullptr;
        return E_UNEXPECTED;
    }
}

HRESULT call_set_flags(IUnknown* o, int slot, DWORD flags, DWORD* changed)
{
    using Fn = HRESULT(STDMETHODCALLTYPE*)(IUnknown*, DWORD, DWORD*);
    void* fn = slot_code(o, slot);
    if (!fn)
        return E_NOINTERFACE;
    __try
    {
        return reinterpret_cast<Fn>(fn)(o, flags, changed);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return E_UNEXPECTED;
    }
}

// With Windows Update's enhanced shutdown on (its Orchestrator key's
// EnhancedShutdownEnabled), Windows installs the prepared updates at a
// shutdown only when the shutdown was told to its update orchestrator first,
// as Windows' own shutdown does (shutdownux's UsoCommitHelper). Its
// interface is not documented: the class, the interfaces and the method's
// place are Open-Shell's (and HeMiDock's), for Windows 10 and 11 -- each
// tried in turn. It may hand back other flags, which are used then. Without
// the setting, or when any step fails: the flags as they are. COM is up.
DWORD announce_to_updates(DWORD flags)
{
    // On: the value there and not 0. Its presence alone was taken -- a
    // value of 0 (off) still had the orchestrator told.
    DWORD enhanced = 0, size = sizeof enhanced;
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, kOrchestrator, L"EnhancedShutdownEnabled", RRF_RT_REG_DWORD, nullptr,
                       &enhanced, &size) != ERROR_SUCCESS ||
        enhanced == 0)
        return flags;
    static const CLSID kSession = { 0xB91D5831, 0xB1BD, 0x4608, { 0x81, 0x98, 0xD7, 0x2E, 0x15, 0x50, 0x20, 0xF7 } };
    static const IID   kSessionIid = { 0x07F3AFAC, 0x7C8A, 0x4CE7, { 0xA5, 0xE0, 0x3D, 0x24, 0xEE, 0x8A, 0x77, 0xE0 } };
    struct Ux
    {
        IID iid;
        int slot;   // SetAndModifyShutdownFlags' place after IUnknown's three
    };
    static const Ux kUx[] = {
        { { 0x833EE9A0, 0x2999, 0x432C, { 0x8E, 0xF2, 0x87, 0xA8, 0xEC, 0x2D, 0x74, 0x8D } }, 30 },   // Windows 10
        { { 0xB96BA95F, 0x9479, 0x4656, { 0xB7, 0xA1, 0x6F, 0x3A, 0x69, 0x09, 0x19, 0x10 } }, 31 },   // Windows 11
    };

    DWORD     out  = flags;
    IUnknown* orch = nullptr;
    if (FAILED(::CoCreateInstance(kSession, nullptr, CLSCTX_LOCAL_SERVER, kSessionIid, reinterpret_cast<void**>(&orch))) ||
        !orch)
    {
        dil::log_warning("winzee", "apps: the update orchestrator could not be reached");
        return flags;
    }
    IUnknown* manager = nullptr;
    if (SUCCEEDED(call_create(orch, 3, &manager)) && manager)
    {
        bool told = false;
        for (const auto& ux : kUx)
        {
            IUnknown* m = nullptr;
            if (FAILED(manager->QueryInterface(ux.iid, reinterpret_cast<void**>(&m))) || !m)
                continue;
            DWORD changed = flags;
            if (SUCCEEDED(call_set_flags(m, ux.slot, flags, &changed)))
            {
                out  = changed;
                told = true;
            }
            m->Release();
            break;
        }
        if (!told)
            dil::log_warning("winzee", "apps: the update orchestrator took no shutdown flags");
        manager->Release();
    }
    orch->Release();
    return out;
}

// Off the frame thread: the orchestrator is another process.
void shut_down_installing_updates(bool restart)
{
    // The question asked when other people are signed in (below), translated
    // here on the frame thread as the rest of the shell's texts.
    const std::wstring ask   = store::widen(restart
        ? tr("Other people are still signed in to this PC. Restarting now could make them lose unsaved work.\n\nRestart anyway?")
        : tr("Other people are still signed in to this PC. Shutting down now could make them lose unsaved work.\n\nShut down anyway?"));
    const std::wstring title = store::widen(restart ? tr("Update and restart") : tr("Update and shut down"));
    work::run("apps: update and shut down", [restart, ask, title] {
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        shutdown_privilege();
        // As Windows does it: the updates installed and (a restart) the user
        // signed in again to finish them (ARSO, which the user's own "Use my
        // sign-in info" setting governs). Other users' sessions are not ended
        // without a word: SHUTDOWN_FORCE_OTHERS went with every pick, and
        // whoever else was signed in lost their work unasked. Windows refuses
        // the shutdown while they are there; asked then, as Windows' own
        // Start asks, and only a "yes" ends them.
        DWORD flags = (restart ? SHUTDOWN_RESTART : SHUTDOWN_POWEROFF) | SHUTDOWN_INSTALL_UPDATES | SHUTDOWN_ARSO;
        flags = announce_to_updates(flags) & ~(DWORD)SHUTDOWN_FORCE_OTHERS;
        dil::log_info("winzee", "apps: %s with the updates (flags 0x%lx)", restart ? "restarting" : "shutting down",
                      (unsigned long)flags);
        DWORD r = ::InitiateShutdownW(nullptr, nullptr, 0, flags, SHTDN_REASON_FLAG_PLANNED);
        if (r == ERROR_SHUTDOWN_USERS_LOGGED_ON)
        {
            if (::MessageBoxW(nullptr, ask.c_str(), title.c_str(),
                              MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND | MB_TOPMOST) == IDYES)
                r = ::InitiateShutdownW(nullptr, nullptr, 0, flags | SHUTDOWN_FORCE_OTHERS, SHTDN_REASON_FLAG_PLANNED);
            else
            {
                dil::log_info("winzee", "apps: other users are signed in: not %s", restart ? "restarted" : "shut down");
                r = ERROR_SUCCESS;
            }
        }
        if (r != ERROR_SUCCESS)
            dil::log_warning("winzee", "apps: InitiateShutdown failed (%lu)", (unsigned long)r);
        if (SUCCEEDED(co))
            ::CoUninitialize();
    }, work::Lasting);
}

// ---- Sleep on a Modern Standby machine (AoAc)
//
// Such a machine has no S1-S3 sleep for SetSuspendState to enter: it goes to
// standby as its displays go off. Two things Windows' own Sleep does are done
// here as well:
// - the session locked first, when the user's settings ask for sign-in on
//   waking -- the displays merely going off did not lock it;
// - the displays turned off through a window of winzee's own, not by posting
//   WM_SYSCOMMAND to every top-level window on the desktop.

// winnt.h's NO_SUBGROUP_GUID and GUID_LOCK_CONSOLE_ON_WAKE (CONSOLELOCK),
// spelled out: the header defines them only with INITGUID.
const GUID kNoSubgroup        = { 0xfea3413e, 0x7e05, 0x4911, { 0x9a, 0x71, 0x70, 0x03, 0x31, 0xf1, 0xc2, 0x94 } };
const GUID kLockConsoleOnWake = { 0x0e796bdb, 0x100d, 0x47d6, { 0xa2, 0xd5, 0xf7, 0xd2, 0xda, 0xa5, 0x1f, 0x51 } };

// Whether waking from sleep asks for sign-in at once: Sign-in options' "If
// you've been away" (DelayLockInterval, seconds; absent or 0 "every time",
// a delay or "never" otherwise -- Windows' own timer then decides), then the
// power plan's "require a password on wakeup" for the power source in use.
bool lock_before_sleep()
{
    DWORD delay = 0, size = sizeof delay;
    if (::RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"DelayLockInterval", RRF_RT_REG_DWORD, nullptr,
                       &delay, &size) == ERROR_SUCCESS &&
        delay != 0)
        return false;
    GUID* scheme = nullptr;
    if (::PowerGetActiveScheme(nullptr, &scheme) != ERROR_SUCCESS || !scheme)
        return true;   // not known: as Windows' default, sign-in required
    SYSTEM_POWER_STATUS ps{};
    const bool on_battery = ::GetSystemPowerStatus(&ps) && ps.ACLineStatus == 0;
    DWORD      value      = 1;
    const DWORD r = on_battery ? ::PowerReadDCValueIndex(nullptr, scheme, &kNoSubgroup, &kLockConsoleOnWake, &value)
                               : ::PowerReadACValueIndex(nullptr, scheme, &kNoSubgroup, &kLockConsoleOnWake, &value);
    ::LocalFree(scheme);
    return r != ERROR_SUCCESS || value != 0;
}

// The displays off, by a hidden window of this thread's: DefWindowProc does
// SC_MONITORPOWER for any window, sent here and answered at once.
void displays_off()
{
    WNDCLASSW wc{};
    wc.lpfnWndProc   = &::DefWindowProcW;
    wc.hInstance     = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = L"winzee.sleep";
    ::RegisterClassW(&wc);   // there already (a second Sleep): fine
    HWND w = ::CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                               wc.hInstance, nullptr);
    if (!w)
    {
        dil::log_warning("winzee", "apps: no window to turn the displays off with (%lu)", ::GetLastError());
        return;
    }
    ::SendMessageW(w, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
    ::DestroyWindow(w);
}

} // namespace

bool updates_pending()
{
    // Windows Update's own marks, what its power menu goes by: the servicing
    // stack's RebootPending is also set by maintenance Windows offers no
    // update for (HeMiDock found), so it is not read.
    DWORD options = 0, size = sizeof options;
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, kOrchestrator, L"ShutdownFlyoutOptions", RRF_RT_REG_DWORD, nullptr, &options,
                       &size) == ERROR_SUCCESS &&
        options != 0)
        return true;
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\WindowsUpdate\\Auto Update\\RebootRequired", 0,
                        KEY_READ, &key) == ERROR_SUCCESS)
    {
        ::RegCloseKey(key);
        return true;
    }
    return false;
}

void refresh_icons() { refresh(); }

bool shell_item_idlist(const std::wstring& parsing, std::vector<unsigned char>& out)
{
    std::lock_guard<std::mutex> lock(g_idlists_lock);
    auto                        it = g_idlists.find(parsing);
    if (it == g_idlists.end())
        return false;
    out = it->second;
    return true;
}

void start()
{
    g_rows = std::make_unique<dil::VecModel<ui::AppRow>>();
    // The "g:" rows' icons: their parsing names do not parse back, their ID
    // lists do (engine::set_idlist_finder).
    engine::set_idlist_finder(&shell_item_idlist);

    // What winzee.db had, at once; the scan after.
    if (store::is_open())
    {
        auto r = qry::Apps::AllApps().run(store::db());
        if (r.success)
        {
            for (const auto& a : r.rows)
                g_pass = std::max<int64_t>(g_pass, a.scan);
            set_apps(std::move(r.rows));
        }
    }
    store::drop_old_launches();   // what was last started years ago
    load_launches();
    refresh();
    rescan();               // what changed while the shell was not running
    watch_app_sources();    // and from now on, as it changes
    // Every setting refresh() reads: the search's limits and sources and the
    // classic column's most used were left out -- an open
    // menu kept the old rows until the next key typed.
    settings::on_change([](const std::string& key) {
        static const char* const kKeys[] = { "appMenuFlattenMode",     "appMenuLayout",
                                             "appMenuPinnedPerMonitor", "appMenuSearchFuzzy",
                                             "appMenuSearchSystem",    "appMenuSearchSystemDynamic",
                                             "appMenuSearchMaxApps",   "appMenuSearchMaxTools",
                                             "appMenuClassicMostUsed" };
        if (key.empty() || std::any_of(std::begin(kKeys), std::end(kKeys), [&](const char* k) { return key == k; }))
            refresh();
    });
}

dil::Model<ui::AppRow>* rows() { return g_rows.get(); }

void toggle(const std::string& screen)
{
    if (g_open)
    {
        close();
        return;
    }
    g_screen    = screen;
    g_query.clear();
    g_grid_folder.clear();   // the grid opens at its top
    g_classic_all = false;   // classic: the pins and the most used
    ui::AppsMenu::set_query("");
    g_was_front   = false;
    load_launches();   // the counts as they are now (launches since the last opening)
    refresh();
    set_open(true);
    dil::post([] { place(); });
}

void toggle_at(int x, int y)
{
    // The point is the window in front's monitor (winzee.dll's choice, as
    // Windows' Start); appMenuOpenOn 1 takes the mouse's instead.
    POINT pt{ x, y };
    if (ui::Cfg::appMenuOpenOn().value == 1)
        ::GetCursorPos(&pt);
    toggle(store::narrow(engine::monitor_name(::MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY))));
}

void close()
{
    if (!g_open)
        return;
    set_open(false);
}

void set_query(const std::string& text)
{
    if (text == g_query)
        return;
    g_query = text;
    refresh();
}

void activate(const std::string& key)
{
    if (key.size() < 2)
        return;
    std::string rest = key.substr(2);
    if (key[0] == 'A' || key[0] == 'B')   // classic: All programs, and back
    {
        g_classic_all = key[0] == 'A';
        refresh();
        return;
    }
    if (key[0] == 'b')   // the grid's Back: one folder up
    {
        const size_t slash = g_grid_folder.find_last_of('\\');
        g_grid_folder      = slash == std::string::npos ? std::string() : g_grid_folder.substr(0, slash);
        refresh();
        return;
    }
    if (key[0] == 'f' && grid_layout())   // the grid: the folder opens in place
    {
        g_grid_folder = rest;
        refresh();
        return;
    }
    if (key[0] == 'f')
    {
        if (!g_expanded.erase(rest))
            g_expanded.insert(rest);
        refresh();
        return;
    }
    // Picked from a search: kept for the next time this is typed (an app's
    // row only; the query as the search folds it, the spaces around it off).
    if (key[0] == 'a')
    {
        std::string query = g_query;
        const size_t a = query.find_first_not_of(" \t");
        const size_t b = query.find_last_not_of(" \t");
        query = a == std::string::npos ? std::string() : query.substr(a, b - a + 1);
        if (!query.empty())
            store::note_pick(store::narrow(engine::fold(store::widen(query))), rest);
    }
    pins::launch(rest, g_screen);
    close();
}

std::string first_key()
{
    // Asked before the list is made (the .dil's Enter before start()): none.
    // It was read through the null model (refresh() checks it; this did not).
    if (!g_rows)
        return {};
    for (const auto& r : g_rows->rows())
        if (!r.folder)
            return r.key;
    return {};
}

namespace {

// What a row's key pins to the menu: the path after its prefix -- for one of
// the search's system tools ("s:devmgmt.msc"), its file found
// (system_tool_path), so the pin draws the tool's own icon; the bare command
// drew the generic one.
std::string menu_pin_path(const std::string& key)
{
    std::string rest = key.substr(2);
    if (key[0] == 's')
    {
        const std::string found = system_tool_path(rest);
        if (::GetFileAttributesW(store::widen(found).c_str()) != INVALID_FILE_ATTRIBUTES)
            return found;
    }
    return rest;
}

} // namespace

bool is_pinned(const std::string& key)
{
    if (key.size() < 2)
        return false;
    std::string path = menu_pin_path(key);
    for (const auto& p : store::pins(store::MenuPins, menu_list_key()))
        if (_stricmp(p.c_str(), path.c_str()) == 0)
            return true;
    return false;
}

void pin(const std::string& key)
{
    // Not a folder nor one of the list's own rows (the grid's and the classic
    // menu's Back, All programs: "b:", "B:", "A:"), which name no path: only
    // 'f' was refused, and the others pinned an empty entry, a blank pin that
    // started nothing.
    if (key.size() < 3 || key[0] == 'f' || key[0] == 'b' || key[0] == 'A' || key[0] == 'B' || is_pinned(key))
        return;
    const std::string path = menu_pin_path(key);
    if (path.empty())
        return;
    auto list = store::pins(store::MenuPins, menu_list_key());
    list.push_back(path);
    store::set_pins(store::MenuPins, menu_list_key(), list);
    refresh();
}

void unpin(const std::string& key)
{
    if (key.size() < 2)
        return;
    std::string path = menu_pin_path(key);
    auto        list = store::pins(store::MenuPins, menu_list_key());
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const std::string& p) { return _stricmp(p.c_str(), path.c_str()) == 0; }),
               list.end());
    store::set_pins(store::MenuPins, menu_list_key(), list);
    refresh();
}

namespace {

// The apps-menu list a bar on `screen` adds to: that monitor's own with
// appMenuPinnedPerMonitor, else the shared one.
std::string menu_list_for(const std::string& screen)
{
    return ui::Cfg::appMenuPinnedPerMonitor() ? pins::monitor_list(store::MenuPins, screen) : std::string();
}

HWND task_hwnd(const std::string& task_key)
{
    return (HWND)(uintptr_t)strtoull(task_key.c_str(), nullptr, 10);
}

} // namespace

bool window_pinned(const std::string& screen, const std::string& task_key)
{
    const HWND hwnd = task_hwnd(task_key);
    for (const auto& p : store::pins(store::MenuPins, menu_list_for(screen)))
        if (pins::runs_as(p, hwnd))
            return true;
    return false;
}

namespace {

// The path an app row's key stands for, when it can be a bar pin: an app
// ("a:") or a menu pin ("p:"); not a folder, a system tool or a task.
std::string bar_path_of(const std::string& key)
{
    if (key.size() < 3 || key[1] != ':' || (key[0] != 'a' && key[0] != 'p'))
        return {};
    return key.substr(2);
}

} // namespace

bool can_pin_to_bar(const std::string& key) { return !bar_path_of(key).empty(); }

bool bar_pinned(const std::string& key)
{
    const std::string path = bar_path_of(key);
    return !path.empty() && pins::path_pinned(g_screen, path);
}

void pin_to_bar(const std::string& key)
{
    const std::string path = bar_path_of(key);
    if (!path.empty())
        pins::pin_path(g_screen, path);
}

void unpin_from_bar(const std::string& key)
{
    const std::string path = bar_path_of(key);
    if (!path.empty())
        pins::unpin_path(g_screen, path);
}

// ---- A row's own menu, the rest of it: Run as administrator,
// Open file location, Uninstall, and the shell's own menu ("More options").
// Each closes the apps menu first: what it opens -- a consent prompt, a folder
// window, Windows' menu -- takes the foreground, which closes the menu anyway.

namespace {

// What a row is, for these: its path -- a shortcut or a program on a disk, or
// a packaged app's "shell:AppsFolder\<aumid>" -- for an app ("a:"), a menu pin
// ("p:") or one of the search's system tools ("s:", its file found); "" for
// the rest (a folder, a Control Panel task).
std::string item_path_of(const std::string& key)
{
    if (key.size() < 3 || key[1] != ':')
        return {};
    if (key[0] == 'a' || key[0] == 'p')
        return key.substr(2);
    if (key[0] == 's')
    {
        const std::string found = system_tool_path(key.substr(2));
        if (::GetFileAttributesW(store::widen(found).c_str()) != INVALID_FILE_ATTRIBUTES)
            return found;
    }
    return {};
}

bool on_a_disk(const std::string& path)
{
    return (path.size() > 2 && path[1] == ':' && (path[2] == '\\' || path[2] == '/')) ||
           (path.size() > 2 && path[0] == '\\' && path[1] == '\\');
}

bool packaged(const std::string& path) { return _strnicmp(path.c_str(), "shell:AppsFolder\\", 17) == 0; }

// Whether `path` ends in one of `exts` (".lnk"), case aside.
bool has_ext(const std::string& path, std::initializer_list<const char*> exts)
{
    for (const char* e : exts)
    {
        const size_t n = strlen(e);
        if (path.size() > n && _stricmp(path.c_str() + path.size() - n, e) == 0)
            return true;
    }
    return false;
}

// Under the Windows folder: Windows' own, which no list of installed apps has.
bool in_windows_dir(const std::string& path)
{
    const std::string dir = windows_dir_path("");   // "C:\Windows\"
    return dir.size() > 1 && _strnicmp(path.c_str(), dir.c_str(), dir.size()) == 0;
}

} // namespace

// What Windows can start elevated: a shortcut, a program, a script, a console
// of Windows' (.msc). Any file on a disk was offered it: a document or an
// Internet shortcut has no "runas", and the pick did nothing.
bool can_run_as_admin(const std::string& key)
{
    const std::string path = item_path_of(key);
    return on_a_disk(path) && has_ext(path, { ".lnk", ".exe", ".bat", ".cmd", ".msc" });
}

void run_as_admin(const std::string& key)
{
    const std::string path = item_path_of(key);
    if (!can_run_as_admin(key))
        return;
    close();
    ::AllowSetForegroundWindow(ASFW_ANY);
    // Off the frame thread: ShellExecuteEx waits for the consent prompt.
    work::run("apps: run as administrator", [path, file = store::widen(path)] {
        const HRESULT co  = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::wstring  dir = file.substr(0, file.find_last_of(L"\\/"));
        if (dir.size() == 2 && dir[1] == L':')
            dir += L'\\';
        SHELLEXECUTEINFOW sei{ sizeof sei };
        sei.fMask       = SEE_MASK_NOASYNC | SEE_MASK_FLAG_LOG_USAGE;
        sei.lpVerb      = L"runas";
        sei.lpFile      = file.c_str();
        // A shortcut starts in its own Start in; a program in its folder.
        const bool lnk  = file.size() > 4 && _wcsicmp(file.c_str() + file.size() - 4, L".lnk") == 0;
        sei.lpDirectory = lnk ? nullptr : dir.c_str();
        sei.nShow       = SW_SHOWNORMAL;
        if (::ShellExecuteExW(&sei))
            dil::post([path] { store::note_launch(path); });
        else if (const DWORD err = ::GetLastError(); err != ERROR_CANCELLED)   // the prompt answered No is no failure
            dil::log_warning("winzee", "apps: Run as administrator failed (%lu)", err);
        if (SUCCEEDED(co))
            ::CoUninitialize();
    }, work::Lasting);
}

bool has_file_location(const std::string& key) { return on_a_disk(item_path_of(key)); }

void open_file_location(const std::string& key)
{
    const std::string path = item_path_of(key);
    if (!on_a_disk(path))
        return;
    close();
    ::AllowSetForegroundWindow(ASFW_ANY);
    // Its folder with it selected, as Windows' Start does for a shortcut
    // (the Start Menu folder it is in); a folder window of the shell's own.
    work::run("apps: open file location", [file = store::widen(path)] {
        const HRESULT    co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        PIDLIST_ABSOLUTE id = nullptr;
        HRESULT          hr = ::SHParseDisplayName(file.c_str(), nullptr, &id, 0, nullptr);
        if (SUCCEEDED(hr) && id)
            hr = ::SHOpenFolderAndSelectItems(id, 0, nullptr, 0);
        if (FAILED(hr))
            dil::log_warning("winzee", "apps: Open file location failed (0x%08lX)", (unsigned long)hr);
        ::CoTaskMemFree(id);
        if (SUCCEEDED(co))
            ::CoUninitialize();
    });
}

// An app: a packaged one, or a shortcut or program on a disk that is not
// Windows' own (the shortcut itself, and the program it starts). Any row with
// a path had it: a pinned Control Panel task, a shell place, a System32 tool
// pinned from the search, an Internet shortcut -- each opened Windows' list of
// installed apps, which has none of them.
bool can_uninstall(const std::string& key)
{
    if (key.size() <= 2 || (key[0] != 'a' && key[0] != 'p'))
        return false;
    const std::string path = item_path_of(key);
    if (packaged(path))
        return true;
    if (!on_a_disk(path) || !has_ext(path, { ".lnk", ".exe" }) || in_windows_dir(path))
        return false;
    const wz::db::App* a = app_at(path);
    return !(a && !a->target.empty() && in_windows_dir(a->target));
}

void uninstall(const std::string& key)
{
    if (!can_uninstall(key))
        return;
    const std::string path = item_path_of(key);
    close();
    ::AllowSetForegroundWindow(ASFW_ANY);
    // A packaged app: the "uninstall" command of its own menu in the Apps
    // folder, Windows' own question and all (what Start's Uninstall runs).
    // Anything else -- and a packaged app whose menu has no such command --
    // Windows' list of installed apps, where it is uninstalled from: a
    // shortcut does not say which installed program it belongs to.
    work::run("apps: uninstall", [path, item = store::widen(path), own = packaged(path)] {
        if (own && engine::shell_invoke_verb(item, L"uninstall"))
            return;
        if (own)
            dil::log_info("winzee", "apps: %s has no uninstall command of its own: Windows' list opened", path.c_str());
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        // Said when it fails, as shell_open.h says its own: Uninstall that
        // opened nothing left no trace.
        if ((INT_PTR)::ShellExecuteW(nullptr, L"open", L"ms-settings:appsfeatures", nullptr, nullptr, SW_SHOWNORMAL) <= 32)
            dil::log_warning("winzee", "apps: Windows' list of installed apps did not open (%lu)", ::GetLastError());
        if (SUCCEEDED(co))
            ::CoUninitialize();
    }, work::Lasting);
}

bool has_more_options(const std::string& key) { return !item_path_of(key).empty(); }

void more_options(const std::string& key)
{
    const std::string path = item_path_of(key);
    if (path.empty())
        return;
    POINT at{};
    ::GetCursorPos(&at);
    const bool extended = ::GetKeyState(VK_SHIFT) < 0;
    close();
    ::AllowSetForegroundWindow(ASFW_ANY);
    engine::shell_context_menu(store::widen(path), at, extended);
}

std::string start_menu_entry(const std::string& aumid, const std::wstring& exe)
{
    if (!aumid.empty())
        for (const auto& a : g_apps)
            if (!a.aumid.empty() && _stricmp(a.aumid.c_str(), aumid.c_str()) == 0)
                return a.path;
    // By its program -- but not a shortcut that is another app of the same
    // program (another Chrome or Edge profile: one exe, an ID each), when
    // the window has an ID of its own. And only a shortcut with no arguments,
    // the program's plain start: one with some starts it another way
    // ("New document", a developer prompt, an uninstaller) and is not what a
    // window of that program is pinned as -- none plain: "" (its exe is pinned).
    const std::string program = store::narrow(exe);
    if (!program.empty())
        for (const auto& a : g_apps)
            if (!a.target.empty() && a.args.empty() && _stricmp(a.target.c_str(), program.c_str()) == 0 &&
                (aumid.empty() || a.aumid.empty() || _stricmp(a.aumid.c_str(), aumid.c_str()) == 0))
                return a.path;
    return {};
}

std::string shortcut_of_program(const std::wstring& exe)
{
    const std::string  program = store::narrow(exe);
    const wz::db::App* found   = nullptr;
    if (!program.empty())
        for (const auto& a : g_apps)
            if (!a.target.empty() && _stricmp(a.target.c_str(), program.c_str()) == 0)
            {
                if (a.args.empty())
                    return a.path;
                if (!found)
                    found = &a;
            }
    return found ? found->path : std::string();
}

std::string app_name(const std::string& path)
{
    const wz::db::App* a = app_at(path);
    return a ? a->name : std::string();
}

void pin_window(const std::string& screen, const std::string& task_key)
{
    if (window_pinned(screen, task_key))
        return;
    // What a bar's "Pin to taskbar" saves too (pins::pin_target).
    const std::string path = pins::pin_target(task_key);
    if (path.empty())
        return;
    const std::string key  = menu_list_for(screen);
    auto              list = store::pins(store::MenuPins, key);
    list.push_back(path);
    store::set_pins(store::MenuPins, key, list);
    refresh();
}

// A window's menu's "Unpin from apps menu": the menu pins it runs as
// (window_pinned's rule), from the list a bar on `screen` adds to.
void unpin_window(const std::string& screen, const std::string& task_key)
{
    const HWND        hwnd = task_hwnd(task_key);
    const std::string key  = menu_list_for(screen);
    auto              list = store::pins(store::MenuPins, key);
    const auto        end  = std::remove_if(list.begin(), list.end(),
                                            [&](const std::string& p) { return pins::runs_as(p, hwnd); });
    if (end == list.end())
        return;
    list.erase(end, list.end());
    store::set_pins(store::MenuPins, key, list);
    refresh();
}

void action(int what)
{
    close();
    // By name (api_apps.dil AppsAction): its numbers were written out again here.
    using A = ui::AppsAction;
    switch ((A)what)
    {
    case A::Explorer: pins::launch(windows_dir_path("explorer.exe"), g_screen); break;
    case A::WindowsSettings: pins::launch("ms-settings:", g_screen); break;
    case A::Run:   // Windows' own Run dialog, through the shell's automation object
        work::run("apps: Run dialog", [] {
            const HRESULT   co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            IShellDispatch* sd = nullptr;
            if (SUCCEEDED(::CoCreateInstance(CLSID_Shell, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sd))) && sd)
            {
                sd->FileRun();
                sd->Release();
            }
            if (SUCCEEDED(co))
                ::CoUninitialize();
        }, work::Lasting);
        break;
    case A::TaskManager: pins::launch(system_dir_path("Taskmgr.exe"), g_screen); break;
    // The classic menu's right column: places, opened as Windows 7's were.
    case A::Documents: pins::launch("shell:Personal", g_screen); break;
    case A::Pictures: pins::launch("shell:My Pictures", g_screen); break;
    case A::Music: pins::launch("shell:My Music", g_screen); break;
    case A::Downloads: pins::launch("shell:Downloads", g_screen); break;
    case A::RecentItems: pins::launch("shell:Recent", g_screen); break;
    case A::ThisPC: pins::launch("shell:MyComputerFolder", g_screen); break;
    case A::ControlPanel: pins::launch(system_dir_path("control.exe"), g_screen); break;
    // Said when Windows refuses (each of these, and Restart and Shut down
    // below): a pick that did nothing left no trace in shell.log.
    case A::Lock:
        if (!::LockWorkStation())
            dil::log_warning("winzee", "apps: Lock refused (%lu)", ::GetLastError());
        break;
    case A::SignOut:
        if (!::ExitWindowsEx(EWX_LOGOFF, SHTDN_REASON_FLAG_PLANNED))
            dil::log_warning("winzee", "apps: Sign out refused (%lu)", ::GetLastError());
        break;
    case A::Sleep:
        // On a thread of its own: the call returns only once the computer is
        // awake again. On the frame thread the menu's closing was not drawn
        // until then, and winzee.dll's records timed out on the way down.
        // A Modern Standby machine (AoAc): locked when its settings say so,
        // then its displays off (lock_before_sleep, displays_off).
        work::run("apps: sleep", [] {
            SYSTEM_POWER_CAPABILITIES caps{};
            const bool known   = ::GetPwrCapabilities(&caps) != FALSE;
            const bool standby = known && caps.AoAc && !caps.SystemS1 && !caps.SystemS2 && !caps.SystemS3;
            if (standby)
            {
                const bool lock = lock_before_sleep();
                dil::log_info("winzee", "apps: Sleep on a Modern Standby machine: %sthe displays turned off",
                              lock ? "locked, " : "");
                if (lock && !::LockWorkStation())
                    dil::log_warning("winzee", "apps: could not lock before Sleep (%lu)", ::GetLastError());
                displays_off();
                return;
            }
            // SetSuspendState needs the shutdown privilege enabled, as a
            // restart does: only Restart and Shut down enabled it, and a
            // Sleep picked first failed with error 1314.
            shutdown_privilege();
            if (!::SetSuspendState(FALSE, FALSE, FALSE))
                dil::log_warning("winzee", "apps: Sleep refused (%lu)", ::GetLastError());
        }, work::Lasting);
        break;
    case A::UpdateAndShutDown: shut_down_installing_updates(false); break;
    case A::UpdateAndRestart: shut_down_installing_updates(true); break;
    case A::Restart:
        shutdown_privilege();
        if (!::ExitWindowsEx(EWX_REBOOT, SHTDN_REASON_FLAG_PLANNED))
            dil::log_warning("winzee", "apps: Restart refused (%lu)", ::GetLastError());
        break;
    case A::ShutDown: {
        shutdown_privilege();
        // As Windows' Start shuts down: a hybrid shutdown while Fast Startup
        // is on (HiberbootEnabled), so the next start is the fast one; a full
        // one when it is off, or when the hybrid one is refused (no hibernation).
        DWORD      hiber = 0, size = sizeof hiber;
        const bool fast  = ::RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power",
                                          L"HiberbootEnabled", RRF_RT_REG_DWORD, nullptr, &hiber, &size) ==
                              ERROR_SUCCESS &&
                          hiber == 1;
#ifndef EWX_HYBRID_SHUTDOWN
#define EWX_HYBRID_SHUTDOWN 0x00400000
#endif
        if ((!fast || !::ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF | EWX_HYBRID_SHUTDOWN, SHTDN_REASON_FLAG_PLANNED)) &&
            !::ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF, SHTDN_REASON_FLAG_PLANNED))
            dil::log_warning("winzee", "apps: Shut down refused (%lu)", ::GetLastError());
        break;
    }
    default: break;
    }
}

} // namespace apps
} // namespace wz
