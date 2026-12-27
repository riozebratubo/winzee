#include "src/jumps.h"
#include "src/work.h"
#include "src/tr.h"

#include "src/engine/jump_list.h"
#include "src/engine/path_util.h"
#include "src/engine/window_tracker.h"
#include "src/apps.h"   // shortcut_of_program
#include "src/pins.h"   // launch_folder
#include "globals.dil.h"   // ui::Cfg (jumpListItems)
#include "src/store.h"
#include "src/tasks.h"   // app_id (the cache's key)

#include "dil/runtime/dil_log.h"

#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>   // IApplicationActivationManager

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace wz {
namespace jumps {

namespace {

// A category as the menu says it: translated when it is one of winzee's own
// names (engine/jump_list.cpp gives every item one).
std::string heading_of(const std::wstring& c)
{
    if (c.empty() || c == L"Tasks")
        return tr("Tasks");
    if (c == L"Recent")
        return tr("Recent");
    if (c == L"Frequent")
        return tr("Frequent");
    if (c == L"Pinned")
        return tr("Pinned");
    // An app's own section whose indirect name did not load.
    if (c == L"More")
        return tr("More");
    return store::narrow(c);
}

// What was read, per window or pinned app, while the files it was read from
// stay as they were: an app with no AppID costs Winzoo's search (~50 ms,
// mostly loading Start Menu shortcuts) and found the same each right-click.
// Each entry is checked against its own app's files (engine::JumpListSources)
// -- against every jump list file only when it was searched for or is
// Explorer's. One signature of every file was checked before, and any app
// adding to its recent items (each file it opened) threw every entry away,
// so most right-clicks read their list again.
struct Cached
{
    unsigned long long                sig  = 0;   // of `sources` as they were read; 0: read again
    unsigned long long                used = 0;   // when it was last kept or found (g_uses)
    int                               max  = 0;   // the jumpListItems it was read with
    engine::JumpListSources           sources;
    std::vector<engine::JumpListItem> items;
};
// Read on the frame thread (a menu opening) and by prefetch workers: under
// g_cache_lock, never held while a list is read.
std::mutex                     g_cache_lock;
std::map<std::wstring, Cached> g_cache;
std::set<std::wstring>         g_reading;   // keys a worker is reading now
std::condition_variable        g_read_done; // a worker's read landed (g_reading lost a key)

// How long a menu opening waits for a prefetch of its own list that is under
// way, before reading the list itself. It read it again at once before, on
// the frame thread, while the worker was reading the same files.
constexpr int kPrefetchWaitMs = 300;

// The cache's size: the apps last asked about, the one used longest ago
// dropped as a new one comes. (An entry was a window's, dropped as it closed:
// see key_of.) g_cache_lock held.
constexpr size_t   kCacheMax = 48;
unsigned long long g_uses    = 0;

void drop_oldest()
{
    while (g_cache.size() > kCacheMax)
    {
        auto oldest = std::min_element(g_cache.begin(), g_cache.end(),
                                       [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
        g_cache.erase(oldest);
    }
}

// A signature of files: each one's name, size and write time (or its being
// missing), hashed; `newest` the latest write time among them.
struct Signer
{
    unsigned long long h      = 1469598103934665603ull;
    unsigned long long newest = 0;
    void mix(const void* p, size_t n)
    {
        const unsigned char* b = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i)
            h = (h ^ b[i]) * 1099511628211ull;
    }
    void file(const wchar_t* name, const FILETIME& written, DWORD size)
    {
        mix(name, wcslen(name) * sizeof(wchar_t));
        mix(&written, sizeof written);
        mix(&size, sizeof size);
        newest = std::max(newest, ((unsigned long long)written.dwHighDateTime << 32) | written.dwLowDateTime);
    }
};

// The jump list folders as they are: every file. (~40 files.)
void sign_folders(Signer& s)
{
    static const std::wstring recent = GetKnownFolder(FOLDERID_Recent);
    for (const wchar_t* sub : { L"\\CustomDestinations\\*", L"\\AutomaticDestinations\\*" })
    {
        WIN32_FIND_DATAW fd;
        HANDLE           f = ::FindFirstFileW((recent + sub).c_str(), &fd);
        if (f == INVALID_HANDLE_VALUE)
            continue;
        do
            s.file(fd.cFileName, fd.ftLastWriteTime, fd.nFileSizeLow);
        while (::FindNextFileW(f, &fd));
        ::FindClose(f);
    }
}

// What a list was read from, as it is now.
Signer sign(const engine::JumpListSources& sources)
{
    Signer s;
    if (sources.all)
    {
        sign_folders(s);
        return s;
    }
    for (const auto& path : sources.files)
    {
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a))
            s.file(path.c_str(), a.ftLastWriteTime, a.nFileSizeLow);
        else
            s.mix(path.c_str(), path.size() * sizeof(wchar_t));   // missing: its name alone
    }
    return s;
}

unsigned long long now_filetime()
{
    FILETIME ft{};
    ::GetSystemTimeAsFileTime(&ft);
    return ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

// The menu's rows: the items, and a heading row before each section after
// the first (where the category changes: the menu shows the first heading
// itself, JumpList.heading).
ui::JumpList list_of(const std::vector<engine::JumpListItem>& items)
{
    ui::JumpList out;
    out.heading = heading_of(items.empty() ? std::wstring() : items[0].category);
    for (size_t i = 0; i < items.size(); ++i)
    {
        const engine::JumpListItem& it = items[i];
        // A list can have sections (an app's own, Recent, then its tasks):
        // each after the first gets its heading row.
        if (i > 0 && (it.category != items[i - 1].category || it.section != items[i - 1].section))
        {
            ui::JumpRow h;
            h.name      = heading_of(it.category);
            h.isHeading = true;
            out.rows.push_back(std::move(h));
        }
        ui::JumpRow r;
        r.name       = store::narrow(it.displayName);
        r.path       = store::narrow(it.path);
        r.arguments  = store::narrow(it.arguments);
        r.workingDir = store::narrow(it.workingDir);
        r.appId      = store::narrow(it.appId);
        r.folder     = it.isFolder;
        r.showCmd    = it.showCmd;
        r.runAs      = it.runAs;
        out.rows.push_back(std::move(r));
    }
    return out;
}

// COM on the frame thread, once (the jump list code asks the shell).
void com_once()
{
    static bool done = false;
    if (!done)
    {
        // As every other thread of the shell's that uses COM (no OLE1 DDE).
        ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        done = true;
    }
}

// Keyed by the path, and by the window's app: its AppID (a browser's
// profile, say) can name another list than the exe's -- what picks the list.
// It was keyed by the window itself: a second Terminal window, or each new
// Explorer folder window, missed and read its list again. The app is tasks::app_id's
// (its AppUserModelID, else its
// program). Frame thread.
std::wstring key_of(HWND hwnd, const std::wstring& path)
{
    const std::string app = hwnd ? tasks::app_id(hwnd) : std::string();
    return path + L"|" + store::widen(app);
}

// The recent, frequent and app's own items a list keeps, at most
// (jumpListItems; its tasks besides). Frame thread only.
int max_items() { return ui::Cfg::jumpListItems().value; }

// The cached list for `key` while the files it was read from are unchanged,
// read with the same `max` (a list read before jumpListItems changed is read
// again). Its signature is taken outside the lock (it reads the disk).
bool cached(const std::wstring& key, int max, std::vector<engine::JumpListItem>& out)
{
    engine::JumpListSources sources;
    unsigned long long      sig = 0;
    {
        std::lock_guard<std::mutex> lock(g_cache_lock);
        auto                        it = g_cache.find(key);
        if (it == g_cache.end() || !it->second.sig || it->second.max != max)
            return false;
        sources = it->second.sources;
        sig     = it->second.sig;
    }
    if (sign(sources).h != sig)
        return false;
    std::lock_guard<std::mutex> lock(g_cache_lock);
    auto                        it = g_cache.find(key);
    if (it == g_cache.end() || it->second.sig != sig)
        return false;
    it->second.used = ++g_uses;
    out             = it->second.items;
    return true;
}

// `started`: when the read began (FILETIME). A file written since then may
// have changed under the read: kept, but read again next time.
void keep(const std::wstring& key, int max, const engine::JumpListSources& sources,
          const std::vector<engine::JumpListItem>& items, unsigned long long started)
{
    const Signer s = sign(sources);
    std::lock_guard<std::mutex> lock(g_cache_lock);
    Cached c;
    c.sig     = s.newest >= started ? 0 : s.h;
    c.used    = ++g_uses;
    c.max     = max;
    c.sources = sources;
    c.items   = items;
    g_cache.insert_or_assign(key, std::move(c));
    drop_oldest();
}

// The list for (hwnd, path), from the cache while its files are unchanged.
ui::JumpList lookup(HWND hwnd, const std::wstring& path, const std::string& what)
{
    com_once();
    const ULONGLONG                   t0  = ::GetTickCount64();
    const std::wstring                key = key_of(hwnd, path);
    const int                         max = max_items();
    std::vector<engine::JumpListItem> items;
    bool                              hit = cached(key, max, items);
    if (!hit)
    {
        // A prefetch reading this very list: its answer, if it comes soon.
        bool waited = false;
        {
            std::unique_lock<std::mutex> lock(g_cache_lock);
            if (g_reading.count(key))
            {
                waited = true;
                g_read_done.wait_for(lock, std::chrono::milliseconds(kPrefetchWaitMs),
                                     [&] { return !g_reading.count(key); });
            }
        }
        if (waited)
            hit = cached(key, max, items);
    }
    if (!hit)
    {
        const unsigned long long started = now_filetime();
        engine::JumpListSources  sources;
        const std::wstring       shortcut = store::widen(apps::shortcut_of_program(path));
        items = engine::GetJumpListItems(hwnd, path, max, &sources, &shortcut);
        keep(key, max, sources, items, started);
    }
    // Said only for a slow read (a right-click waits on it): every menu
    // wrote a line.
    if (const ULONGLONG ms = ::GetTickCount64() - t0; ms >= 100)
        dil::log_info("winzee", "jumps: %zu for %s in %llu ms%s", items.size(), what.c_str(), ms,
                      hit ? " (cached)" : "");
    return list_of(items);
}

// lookup's read, ahead of time on a worker (prefetch_*).
void prefetch(HWND hwnd, const std::wstring& path)
{
    const std::wstring                key = key_of(hwnd, path);
    // The setting read here, on the frame thread: the worker reads no Cfg.
    const int                         max = max_items();
    std::vector<engine::JumpListItem> unused;
    if (cached(key, max, unused))
        return;
    {
        std::lock_guard<std::mutex> lock(g_cache_lock);
        if (!g_reading.insert(key).second)
            return;   // being read already
    }
    // The program's Start Menu shortcut, as the apps list has it: read here,
    // on the frame thread (the list is its), for the worker's fallback search.
    const std::wstring shortcut = store::widen(apps::shortcut_of_program(path));
    const bool ran = work::run("jumps: read ahead", [hwnd, path, key, shortcut, max] {
        // Let go only if taken (open() below the same).
        const HRESULT            co      = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const unsigned long long started = now_filetime();
        engine::JumpListSources  sources;
        auto items = engine::GetJumpListItems(hwnd, path, max, &sources, &shortcut);
        if (SUCCEEDED(co))
            ::CoUninitialize();
        keep(key, max, sources, items, started);
        {
            std::lock_guard<std::mutex> lock(g_cache_lock);
            g_reading.erase(key);
        }
        g_read_done.notify_all();
    });
    // Not started (no thread to be had): free to be asked again.
    if (!ran)
    {
        {
            std::lock_guard<std::mutex> lock(g_cache_lock);
            g_reading.erase(key);
        }
        g_read_done.notify_all();
    }
}

// The window of the program at `path` that is open now, for its AppID.
HWND window_running(const std::wstring& wpath)
{
    for (const auto& w : engine::WindowTracker::instance().windows())
        if (_wcsicmp(w.exe.c_str(), wpath.c_str()) == 0)
            return w.hwnd;
    return nullptr;
}

} // namespace

ui::JumpList for_window(const std::string& task_key)
{
    HWND                         hwnd = (HWND)(uintptr_t)strtoull(task_key.c_str(), nullptr, 10);
    const engine::TrackedWindow* w    = engine::WindowTracker::instance().find(hwnd);
    return lookup(hwnd, w ? w->exe : std::wstring(), "window " + task_key);
}

ui::JumpList for_path(const std::string& path)
{
    // Running now: through one of its windows, whose AppID names its list
    // exactly (engine/jump_list.cpp); else by the path alone.
    const std::wstring wpath = store::widen(path);
    return lookup(window_running(wpath), wpath, path);
}

void prefetch_window(const std::string& task_key)
{
    HWND                         hwnd = (HWND)(uintptr_t)strtoull(task_key.c_str(), nullptr, 10);
    const engine::TrackedWindow* w    = engine::WindowTracker::instance().find(hwnd);
    if (w)
        prefetch(hwnd, w->exe);
}

void prefetch_path(const std::string& path)
{
    if (path.empty())
        return;
    const std::wstring wpath = store::widen(path);
    prefetch(window_running(wpath), wpath);
}

void open(const ui::JumpRow& row, const std::string& screen)
{
    if (row.isHeading || (row.path.empty() && row.appId.empty()))
        return;
    engine::JumpListItem it;
    it.displayName = store::widen(row.name);
    it.path        = store::widen(row.path);
    it.arguments   = store::widen(row.arguments);
    it.workingDir  = store::widen(row.workingDir);
    it.appId       = store::widen(row.appId);
    it.isFolder    = row.folder;
    it.showCmd     = row.showCmd;
    it.runAs       = row.runAs;
    // A folder (Explorer's pinned ones): as a pinned folder opens. "explore"
    // here started an explorer.exe of its own, which handed the window to
    // the shell's -- not on the bar's monitor, often behind.
    if (it.isFolder)
    {
        pins::launch_folder(store::narrow(it.path), screen);
        return;
    }
    // The app it opens in (often already running) may take the foreground:
    // the shell had the click (see pins::launch).
    ::AllowSetForegroundWindow(ASFW_ANY);
    // Off the frame thread: ShellExecuteEx can wait on a cold shell.
    work::run("jumps: open", [it] {
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        // A packaged app's task: the app activated with its arguments, as
        // Windows' taskbar does -- it has no program to start (its link's
        // path is made up, and opening it failed).
        if (!it.appId.empty())
        {
            IApplicationActivationManager* am = nullptr;
            HRESULT hr = ::CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER,
                                            IID_PPV_ARGS(&am));
            if (SUCCEEDED(hr) && am)
            {
                DWORD pid = 0;
                hr = am->ActivateApplication(it.appId.c_str(), it.arguments.empty() ? nullptr : it.arguments.c_str(),
                                             AO_NONE, &pid);
                am->Release();
            }
            if (FAILED(hr))
                dil::log_warning("winzee", "jumps: %s not activated (0x%08lX)", store::narrow(it.appId).c_str(),
                                 (unsigned long)hr);
            if (SUCCEEDED(co))
                ::CoUninitialize();
            return;
        }
        SHELLEXECUTEINFOW sei{ sizeof sei };
        sei.fMask        = SEE_MASK_NOASYNC;
        // A task marked "Run as administrator" (Windows PowerShell's): elevated,
        // through UAC, as Windows' taskbar starts it.
        // (A folder never comes here: opened above, as a pinned one.)
        // Otherwise its default command, as a double click picks it: a recent
        // file whose type's default is not "open" (an "edit" or "play" of its
        // own) was not opened the way Explorer opens it. Null asks for the
        // default, and "open" where there is none.
        sei.lpVerb       = it.runAs ? L"runas" : nullptr;
        sei.lpFile       = it.path.c_str();
        sei.lpParameters = it.arguments.empty() ? nullptr : it.arguments.c_str();
        sei.lpDirectory  = it.workingDir.empty() ? nullptr : it.workingDir.c_str();
        sei.nShow        = it.showCmd;
        // Said when it fails (it was not): a pick that did nothing left no
        // trace. A consent prompt answered No is no failure.
        // The error read once, first: the message's own calls (the path made
        // UTF-8) may set it again before a second read.
        if (!::ShellExecuteExW(&sei))
            if (const DWORD err = ::GetLastError(); err != ERROR_CANCELLED)
                dil::log_warning("winzee", "jumps: %s not opened (%lu)", store::narrow(it.path).c_str(), err);
        if (SUCCEEDED(co))
            ::CoUninitialize();
    });
}

} // namespace jumps
} // namespace wz
