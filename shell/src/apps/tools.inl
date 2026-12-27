// Windows' own folders and tools, and the shell items the search finds (the
// All Tasks folder).
//
// A part of src/apps.cpp, included there inside namespace wz::apps: not a
// translation unit of its own. It sees what the parts before it declare
// (src/apps.cpp lists them in order).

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
    const bool ran = work::run("apps: Windows' tools read", [] {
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
    // Not started (no thread to be had): free to be asked again.
    if (!ran)
        g_tools_state = 0;
}

// ...when each was last started (Unix seconds), and its score then.
using LaunchTimes = decltype(qry::Launches::LaunchTimes().run(std::declval<dil::sql::Database&>()).values);
LaunchTimes g_launch_times;
using LaunchScores = decltype(qry::Launches::LaunchScores().run(std::declval<dil::sql::Database&>()).values);
LaunchScores g_launch_scores;
