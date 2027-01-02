#include "src/backup.h"
#include "src/work.h"
#include "src/backup_json.h"
#include "src/backup_summary.h"
#include "src/tr.h"

#include "src/end_task_setting.h"
#include "src/engine/window_tracker.h"   // engine::monitor_id
#include "src/settings.h"
#include "src/store.h"

#include "winzee/common.h"   // kRegRoot, WriteRegDword

#include "api_settings.dil.h"
#include "globals.dil.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <windows.h>
#include <shlobj.h>   // SHGetKnownFolderPath
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <io.h>       // _get_osfhandle (the export's flush)
#include <locale.h>   // _create_locale (c_numbers)
#include <map>
#include <thread>
#include <vector>

namespace wz {
namespace backup {

namespace {

// The longest text setting an import takes (a clock format, a monitor's name:
// a few dozen bytes).
constexpr size_t kMaxTextSetting = 1024;

std::string portable(std::string s);   // below

void pin_lists(std::string& j, store::PinList list)
{
    j += "{";
    // Each monitor's own list, and the one every bar shares (pinnedAppsPerMonitor
    // off, Winzoo's PinnedPaths) under "": pin_monitors leaves that one out, and
    // it was never written -- a backup lost the shared pins, and its import
    // left them as they were. Written empty too: left out when it held no
    // pin, its import took the file for one from before the shared list was
    // written, and kept the shared pins there were -- a backup made with none
    // did not bring "none" back.
    auto monitors = store::pin_monitors(list);
    monitors.insert(monitors.begin(), std::string());
    bool first    = true;
    for (const auto& m : monitors)
    {
        j += first ? "\n      " : ",\n      ";
        first = false;
        quote(j, m);
        j += ": ";
        std::vector<std::string> items = store::pins(list, m);
        for (auto& p : items)
            p = portable(p);   // a group's token too: its apps and its icon are paths
        string_list(j, items, "      ");
    }
    j += first ? "}" : "\n    }";
}

// The most a backup is read of: far past any real one (a few KB).
constexpr size_t kMaxBackupBytes = 4u << 20;

// `too_big`: the file is past kMaxBackupBytes, and was not read. It was read
// up to there, cut, and said to be "not a Winzee backup".
bool read_file(const std::wstring& path, std::string& out, bool& too_big)
{
    too_big = false;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") || !f)
        return false;
    char buf[8192];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0)
    {
        if (out.size() + got > kMaxBackupBytes)
        {
            too_big = true;
            break;
        }
        out.append(buf, got);
    }
    const bool failed = ferror(f) != 0;
    fclose(f);
    if (too_big || failed)
        return false;
    if (out.size() >= 3 && (unsigned char)out[0] == 0xEF && (unsigned char)out[1] == 0xBB && (unsigned char)out[2] == 0xBF)
        out.erase(0, 3);
    return true;
}


void status(const std::string& text) { ui::SettingsUi::set_backupStatus(text); }

// The settings window, owner of the dialogs: ours and in front, or none.
HWND owner()
{
    HWND  fg  = ::GetForegroundWindow();
    DWORD pid = 0;
    ::GetWindowThreadProcessId(fg, &pid);
    return pid == ::GetCurrentProcessId() ? fg : nullptr;
}

// Windows' Save or Open dialog, on its own STA thread (its modal loop never
// runs inside DIL's frame); the chosen path, posted back to the frame thread.
void ask(bool save, std::function<void(const std::wstring&)> then)
{
    // One at a time: a double click on Export or Import opened two dialogs
    // (the second click came before the first disabled the settings window),
    // and a second import could run over the first.
    static std::atomic<bool> s_open{ false };
    if (s_open.exchange(true))
        return;
    HWND parent = owner();
    // The dialog's texts, translated here on the frame thread as the rest of
    // the shell's (src/tr.h; pins.cpp's pickers): they were English always.
    const std::wstring kind  = store::widen(tr("Winzee backup (*.json)"));
    const std::wstring every = store::widen(tr("Every file"));
    const std::wstring title = store::widen(save ? tr("Export Winzee's settings") : tr("Import Winzee's settings"));
    const bool ran = work::run("backup: file dialog", [save, parent, kind, every, title, then = std::move(then)] {
        const HRESULT   co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::wstring    chosen;
        IFileDialog*    dlg = nullptr;
        const CLSID&    cls = save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
        if (SUCCEEDED(::CoCreateInstance(cls, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) && dlg)
        {
            const COMDLG_FILTERSPEC types[] = { { kind.c_str(), L"*.json" }, { every.c_str(), L"*.*" } };
            dlg->SetFileTypes(2, types);
            dlg->SetDefaultExtension(L"json");
            dlg->SetTitle(title.c_str());
            if (save)
                dlg->SetFileName(L"winzee-settings.json");
            DWORD opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | (save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST));
            if (SUCCEEDED(dlg->Show(parent)))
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
        if (SUCCEEDED(co))   // let go only if taken (pins.cpp's pickers the same)
            ::CoUninitialize();
        s_open = false;
        if (!chosen.empty())
            dil::post([then, chosen] { then(chosen); });
    }, work::Lasting);
    // Not started (no thread to be had): free to be asked again.
    if (!ran)
        s_open = false;
}

std::string file_name(const std::wstring& path)
{
    size_t slash = path.find_last_of(L"\\/");
    return store::narrow(slash == std::wstring::npos ? path : path.substr(slash + 1));
}


std::vector<Place> places()
{
    std::vector<Place> out;
    const std::pair<const KNOWNFOLDERID*, const char*> known[] = {
        { &FOLDERID_LocalAppData, "%LOCALAPPDATA%" },
        { &FOLDERID_RoamingAppData, "%APPDATA%" },
        { &FOLDERID_Profile, "%USERPROFILE%" },
    };
    for (const auto& [id, token] : known)
    {
        PWSTR p = nullptr;
        if (SUCCEEDED(::SHGetKnownFolderPath(*id, KF_FLAG_DONT_VERIFY, nullptr, &p)) && p)
        {
            out.push_back(Place{ token, store::narrow(p) });
            ::CoTaskMemFree(p);
        }
    }
    return out;
}

std::string portable(std::string s)
{
    static const std::vector<Place> kPlaces = places();
    return portable_in(std::move(s), kPlaces);
}

// A text with paths in it (a pin's parameters) brought back: the user's
// folders portable() wrote as variables, as this user's -- nothing else of
// it touched (local_in).
std::string local_text(std::string s)
{
    if (s.find('%') == std::string::npos)
        return s;
    static const std::vector<Place> kPlaces = places();
    return local_in(std::move(s), kPlaces);
}

// Expanded again on import (a format-2 backup's paths): any %VAR% this
// Windows knows; one it does not is left as written.
std::string local(const std::string& s)
{
    if (s.find('%') == std::string::npos)
        return s;
    const std::wstring w = store::widen(s);
    const DWORD        n = ::ExpandEnvironmentStringsW(w.c_str(), nullptr, 0);
    if (!n)
        return s;
    std::wstring out(n, L'\0');
    // What the second call says, not the first: failed, or a variable grown
    // between the two (more room asked for, nothing written), the text was
    // cut at the first call's size, or kept with its nulls.
    const DWORD got = ::ExpandEnvironmentStringsW(w.c_str(), out.data(), n);
    if (!got || got > n)
        return s;
    out.resize(got - 1);
    return store::narrow(out);
}

// A task button's app key: an AppUserModelID ("aumid:..."), or an exe's path
// in lower case (tasks.cpp app_of) -- kept so once expanded.
std::string local_app_key(const std::string& k)
{
    if (k.compare(0, 6, "aumid:") == 0)
        return k;
    std::string out = local(k);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return out;
}

// ---- The monitors' own pin lists, on another set of monitors
//
// Per-monitor lists are kept under each monitor's own id (model and port,
// engine::monitor_id), which another PC's monitors do not have. The backup
// says where each of this PC's monitors is; an import gives a list whose
// monitor is not connected to a connected one that has no list in the file,
// matched as the monitors stand: the primary first, then left to right,
// top to bottom.

struct Monitor
{
    std::string id;
    long        x = 0, y = 0;
    bool        primary = false;
};

std::vector<Monitor> connected_monitors()
{
    std::vector<Monitor> out;
    ::EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof mi;
            if (::GetMonitorInfoW(m, &mi))
            {
                Monitor mon;
                mon.id      = store::narrow(engine::monitor_id(mi.szDevice));
                mon.x       = mi.rcMonitor.left;
                mon.y       = mi.rcMonitor.top;
                mon.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
                if (!mon.id.empty())
                    reinterpret_cast<std::vector<Monitor>*>(lp)->push_back(mon);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&out));
    return out;
}

void sort_places(std::vector<Monitor>& m)
{
    std::stable_sort(m.begin(), m.end(), [](const Monitor& a, const Monitor& b) {
        if (a.primary != b.primary)
            return a.primary;
        return a.x != b.x ? a.x < b.x : a.y < b.y;
    });
}

// The file's monitor ids -> this PC's: unchanged for a connected one.
std::map<std::string, std::string> monitor_map(const Json& root)
{
    std::map<std::string, std::string> map;
    std::vector<Monitor>               here = connected_monitors();
    auto connected = [&](const std::string& id) {
        return std::any_of(here.begin(), here.end(), [&](const Monitor& m) { return m.id == id; });
    };
    // Every id the file has a list for, with its place when the file says it.
    std::vector<Monitor> theirs;
    std::vector<std::string> seen;
    if (const Json* pins = root.get("pins"))
        for (const char* list : { "bar", "menu" })
            if (const Json* byMon = pins->get(list); byMon && byMon->type == Json::Obj)
                for (const auto& [id, v] : byMon->o)
                    if (!id.empty() && std::find(seen.begin(), seen.end(), id) == seen.end())
                    {
                        seen.push_back(id);
                        Monitor m;
                        m.id = id;
                        if (const Json* mons = root.get("monitors"))
                            if (const Json* at = mons->get(id.c_str()))
                            {
                                if (const Json* x = at->get("x"); x && x->type == Json::Num)
                                    m.x = (long)whole(x->n, LONG_MIN, LONG_MAX);
                                if (const Json* y = at->get("y"); y && y->type == Json::Num)
                                    m.y = (long)whole(y->n, LONG_MIN, LONG_MAX);
                                if (const Json* p = at->get("primary"); p && p->type == Json::Bool)
                                    m.primary = p->b;
                            }
                        if (connected(id))
                            map[id] = id;
                        else
                            theirs.push_back(m);
                    }
    std::vector<Monitor> free;
    for (const auto& m : here)
        if (std::find(seen.begin(), seen.end(), m.id) == seen.end())
            free.push_back(m);
    sort_places(theirs);
    sort_places(free);
    for (size_t i = 0; i < theirs.size(); ++i)
        map[theirs[i].id] = i < free.size() ? free[i].id : theirs[i].id;   // none left: kept for that monitor
    for (const auto& [from, to] : map)
        if (from != to)
            dil::log_info("winzee", "backup: the pins of monitor %s go to %s", from.c_str(), to.c_str());
    return map;
}

// ---- winzee.dll's own options (HKCU\Software\Winzee), read as Explorer
// starts: what the user may set (ipc.h, taskbar.h). The rest there is state
// (the shell's path, the crash guard, the taskbar's saved place), never
// carried to another PC.
const wchar_t* const kDllOptions[] = { L"HideTaskbar", L"LaunchShell", L"StartFromDesktop", L"CloakTaskbar", L"Trace" };

} // namespace

std::string export_to(const std::wstring& path)
{
    // Format 2: paths in the user's folders written portably (portable()),
    // the monitors' places, the launch history, Windows' End task and
    // winzee.dll's own options. A format-1 file still
    // imports: its paths as they were.
    if (!store::is_open())
        return tr("Winzee's own data (winzee.db) could not be read");
    const unsigned failures = store::read_failures();
    std::string j = "{\n  \"winzee\": 2,\n  \"settings\": {";
    bool        first = true;
    for (const auto& key : settings::keys())
    {
        j += first ? "\n    " : ",\n    ";
        first = false;
        quote(j, key);
        j += ": ";
        switch (settings::kind(key.c_str()))
        {
        case settings::Bool: j += settings::b(key.c_str()) ? "true" : "false"; break;
        case settings::Int: j += std::to_string(settings::i(key.c_str())); break;
        default: quote(j, settings::s(key.c_str())); break;   // colour "#RRGGBB", text
        }
    }
    j += "\n  },\n  \"pins\": {\n    \"bar\": ";
    pin_lists(j, store::BarPins);
    j += ",\n    \"menu\": ";
    pin_lists(j, store::MenuPins);
    j += "\n  },\n  \"pinOpenIn\": {";   // a pinned app's Options: the folder it starts in
    {
        bool firstOpt = true;
        for (const auto& [path, dir] : store::pin_open_ins())
        {
            j += firstOpt ? "\n    " : ",\n    ";
            firstOpt = false;
            quote(j, portable(path));
            j += ": ";
            quote(j, portable(dir));
        }
        j += firstOpt ? "}" : "\n  }";
    }
    j += ",\n  \"pinPlace\": {";   // a pinned app's Options: its window layout
    {
        bool firstOpt = true;
        for (const auto& [path, place] : store::pin_places())
        {
            j += firstOpt ? "\n    " : ",\n    ";
            firstOpt = false;
            quote(j, portable(path));
            j += ": ";
            quote(j, place);
        }
        j += firstOpt ? "}" : "\n  }";
    }
    j += ",\n  \"pinName\": {";   // a pinned app's Options: its name, where the user changed it
    {
        bool firstOpt = true;
        for (const auto& [path, name] : store::pin_names())
        {
            j += firstOpt ? "\n    " : ",\n    ";
            firstOpt = false;
            quote(j, portable(path));
            j += ": ";
            quote(j, name);
        }
        j += firstOpt ? "}" : "\n  }";
    }
    // A pinned app's Options: its parameters, as typed -- but for the user's
    // own folders in them, written to travel as the paths are ("Open in"
    // went to another PC, a file named here did not).
    j += ",\n  \"pinParams\": {";
    {
        bool firstOpt = true;
        for (const auto& [path, params] : store::all_pin_params())
        {
            j += firstOpt ? "\n    " : ",\n    ";
            firstOpt = false;
            quote(j, portable(path));
            j += ": ";
            quote(j, portable(params));
        }
        j += firstOpt ? "}" : "\n  }";
    }
    j += ",\n  \"trayOrder\": ";
    string_list(j, store::tray_order(), "  ");
    j += ",\n  \"trayHidden\": ";   // in the overflow
    string_list(j, store::tray_hidden(), "  ");
    j += ",\n  \"trayRemoved\": ";  // switched off: shown nowhere
    string_list(j, store::tray_removed(), "  ");
    j += ",\n  \"taskOrder\": ";    // the apps' order on the task buttons
    {
        std::vector<std::string> order = store::task_order();
        for (auto& k : order)
            k = portable(k);
        string_list(j, order, "  ");
    }
    // Where this PC's monitors are: per-monitor pins find their monitor on
    // another PC by it (monitor_map).
    j += ",\n  \"monitors\": {";
    {
        bool firstMon = true;
        for (const auto& m : connected_monitors())
        {
            j += firstMon ? "\n    " : ",\n    ";
            firstMon = false;
            quote(j, m.id);
            j += ": { \"x\": " + std::to_string(m.x) + ", \"y\": " + std::to_string(m.y) +
                 ", \"primary\": " + (m.primary ? "true" : "false") + " }";
        }
        j += firstMon ? "}" : "\n  }";
    }
    // What was started from Winzee, how often and when last: the apps
    // menu's most used and its search's ranking.
    j += ",\n  \"launches\": {";
    {
        bool firstLaunch = true;
        for (const auto& l : store::launches())
        {
            j += firstLaunch ? "\n    " : ",\n    ";
            firstLaunch = false;
            quote(j, portable(l.path));
            char score[32];
            _snprintf_l(score, sizeof score, "%.4f", c_numbers(), l.score);
            j += ": [" + std::to_string(l.count) + ", " + std::to_string(l.last) + ", " + score + "]";
        }
        j += firstLaunch ? "}" : "\n  }";
    }
    // What was picked for what was typed in the apps menu's search (its usual
    // pick first): [query as folded, app, score at `last`, last] each. An
    // older backup has none.
    j += ",\n  \"picks\": [";
    {
        bool firstPick = true;
        for (const auto& p : store::picks())
        {
            j += firstPick ? "\n    [" : ",\n    [";
            firstPick = false;
            quote(j, p.query);
            j += ", ";
            quote(j, portable(p.path));
            char score[32];
            _snprintf_l(score, sizeof score, "%.4f", c_numbers(), p.score);
            j += std::string(", ") + score + ", " + std::to_string(p.last) + "]";
        }
        j += firstPick ? "]" : "\n  ]";
    }
    // Windows' own settings Winzee's window switches (settings_ui.cpp's "win.").
    j += ",\n  \"windows\": { \"taskbarEndTask\": ";
    j += end_task_setting::on() ? "true" : "false";
    j += " }";
    // winzee.dll's options, those set (each read as Explorer starts).
    j += ",\n  \"explorer\": {";
    {
        bool firstOpt = true;
        for (const wchar_t* name : kDllOptions)
        {
            DWORD v = 0, sz = sizeof v;
            if (::RegGetValueW(HKEY_CURRENT_USER, kRegRoot, name, RRF_RT_REG_DWORD, nullptr, &v, &sz) != ERROR_SUCCESS)
                continue;
            j += firstOpt ? "\n    " : ",\n    ";
            firstOpt = false;
            quote(j, store::narrow(name));
            j += ": " + std::to_string(v);
        }
        j += firstOpt ? "}" : "\n  }";
    }
    j += "\n}\n";

    // A list that could not be read was written as an empty one: the backup
    // passed for good, over the one before, and its import emptied the user's
    // pins.
    // The settings likewise (settings::load): read as the defaults, they
    // were exported as what the user had set.
    if (store::read_failures() != failures || settings::read_failed())
        return tr("Winzee's own data (winzee.db) could not be read");

    // Written beside it first, then put in its place: written over in place,
    // a failure part-way (a full disk, the shell ending) left neither the
    // old backup nor the new one.
    // Under a name of its own, made new ("x"): a fixed "<name>.part" was
    // another file the user may have had there, written over.
    std::wstring part;
    FILE*        f = nullptr;
    for (int n = 0; n < 16 && !f; ++n)
    {
        part = path + L"." + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(::GetTickCount64() + n) +
               L".part";
        if (_wfopen_s(&f, part.c_str(), L"wbx"))
            f = nullptr;
    }
    if (!f)
        return tr("could not write the file");
    const bool ok = fwrite(j.data(), 1, j.size(), f) == j.size() && fflush(f) == 0 &&
                    ::FlushFileBuffers((HANDLE)_get_osfhandle(_fileno(f)));
    fclose(f);
    if (!ok)
    {
        ::DeleteFileW(part.c_str());
        return tr("could not write the whole file");
    }
    if (!::MoveFileExW(part.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        ::DeleteFileW(part.c_str());
        return tr("could not write the file");
    }
    return "";
}

namespace {

// A backup file read and taken apart: "" when it is one (`root` is it), else
// why not. Nothing is changed.
std::string read_backup(const std::wstring& path, Json& root)
{
    std::string text;
    bool        too_big = false;
    if (!read_file(path, text, too_big))
        return too_big ? tr("it is too large to be a Winzee backup") : tr("could not read the file");
    // One JSON value and nothing after it but spaces (two backups run
    // together are refused), by DIL's parser: backup_json.h read_json.
    std::string why;
    const bool  read = read_json(text, root, &why);
    if (!read)
        dil::log_info("winzee", "backup: the file is not JSON (%s)", why.c_str());
    if (!read || root.type != Json::Obj || !root.get("winzee"))
        return tr("it is not a Winzee backup");
    // Its format a number this Winzee knows (1, 2), and its settings there:
    // anything named "winzee" passed -- a later format read as this one, and
    // a file with no settings at all put every setting back to its default
    // and said "Imported".
    const Json* f = root.get("winzee");
    if (f->type != Json::Num || f->n < 1)
        return tr("it is not a Winzee backup");
    if (f->n > 2)
        return tr("it was made by a newer Winzee");
    const Json* set = root.get("settings");
    if (!set || set->type != Json::Obj)
        return tr("it is not a Winzee backup");
    return "";
}

std::string import_backup(const Json& root);   // below

// ---- The import asked before it is done (backup_summary.h)
//
// The file chosen is read and held, what it would do is shown in the settings
// window (SettingsUi.importAsked), and only the user's yes
// (import_confirmed) reads it in -- the very file's contents that were
// shown: it is not read from the disk a second time.
struct Pending
{
    bool        there = false;
    Json        root;
    std::string file;   // its name, for the status line
};
Pending g_pending;

// "a, b, c and 4 more": the first few of a list.
std::string first_few(const std::vector<std::string>& items)
{
    constexpr size_t kShown = 4;
    std::string      out;
    for (size_t i = 0; i < items.size() && i < kShown; ++i)
        out += (i ? "\n" : "") + std::string("    ") + items[i];
    if (items.size() > kShown)
        out += "\n    " + tr_args("...and %1 more", { std::to_string(items.size() - kShown) });
    return out;
}

// What the file holds, in a few lines.
std::string summary_text(const ImportSummary& s)
{
    std::string out = tr_args("%1 settings; %2 apps pinned to the bars (%3 groups) and %4 to the apps menu.",
                              { std::to_string(s.settings), std::to_string(s.bar_apps), std::to_string(s.groups),
                                std::to_string(s.menu_apps) });
    if (!s.explorer.empty() || s.end_task >= 0)
    {
        std::string what;
        for (const auto& name : s.explorer)
            what += (what.empty() ? "" : ", ") + name;
        if (s.end_task >= 0)
            what += (what.empty() ? "" : ", ") + (s.end_task ? tr("Windows' Force close on") : tr("Windows' Force close off"));
        out += "\n" + tr_args("It also sets Winzee's Explorer options and Windows' own: %1.", { what });
    }
    return out;
}

// What to look at before saying yes: "" when there is nothing.
std::string warning_text(const ImportSummary& s)
{
    std::string out;
    auto        add = [&](const std::string& heading, const std::vector<std::string>& items) {
        if (items.empty())
            return;
        out += (out.empty() ? "" : "\n\n") + heading + "\n" + first_few(items);
    };
    add(tr("Pinned apps on another computer (a network share):"), s.network);
    add(tr("Pinned scripts, or programs that run commands:"), s.commands);
    std::vector<std::string> named;
    for (const auto& [name, path] : s.named)
        named.push_back(name + "  =  " + path);
    add(tr("Pins shown under a name the file gives them, and what each really starts:"), named);
    std::vector<std::string> with;
    for (const auto& [path, params] : s.params)
        with.push_back(path + "  " + params);
    add(tr("Pinned apps the file starts with parameters:"), with);
    return out;
}

} // namespace

std::string import_from(const std::wstring& path)
{
    Json              root;
    const std::string why = read_backup(path, root);
    return why.empty() ? import_backup(root) : why;
}

namespace {

std::string import_backup(const Json& root)
{
    // Every list it replaces can be read now. One that cannot is not written
    // over either (store.cpp may_write): the import went through without it,
    // and "Imported" was said with the old pins still there. Nothing is
    // changed then.
    if (!store::is_open())
        return tr("Winzee's own data (winzee.db) could not be read");
    {
        const unsigned failures = store::read_failures();
        for (const store::PinList list : { store::BarPins, store::MenuPins })
        {
            store::pins(list, "");
            for (const auto& m : store::pin_monitors(list))
                store::pins(list, m);
        }
        store::tray_order();
        store::tray_hidden();
        store::tray_removed();
        store::task_order();
        if (store::read_failures() != failures)
            return tr("Winzee's own data (winzee.db) could not be read");
    }

    // Everything below in one transaction, and the bars and windows made
    // again once, as it ends (settings::Batch). All of it or none: a list
    // winzee.db refuses (store::write_failures) gives the whole import up.
    settings::Batch batch;
    // Not begun (winzee.db held by another program just then): nothing is
    // written at all -- without the transaction each list went in on its
    // own, and the import that "could not be written" had written half of it.
    if (!batch.began())
        return tr("Winzee's own data (winzee.db) could not be written");
    const unsigned  write_failures = store::write_failures();

    // Format 2 writes the user's folders as %VARS%: expanded for this user.
    const Json* format   = root.get("winzee");
    const bool  portable = format && format->type == Json::Num && format->n >= 2;
    auto        here     = [&](const std::string& s) { return portable ? local(s) : s; };

    // Pins first: the settings' change below redraws everything once. A
    // monitor's own list goes to its monitor, or to the one standing where
    // it stood (monitor_map).
    if (const Json* pins = root.get("pins"))
    {
        const std::map<std::string, std::string> mons = monitor_map(root);
        auto                                     to   = [&](const std::string& id) {
            auto it = mons.find(id);
            return it == mons.end() ? id : it->second;
        };
        const std::pair<const char*, store::PinList> lists[] = { { "bar", store::BarPins }, { "menu", store::MenuPins } };
        for (const auto& [name, list] : lists)
        {
            const Json* byMon = pins->get(name);
            if (!byMon || byMon->type != Json::Obj)
                continue;
            std::map<std::string, std::vector<std::string>> lists_here;
            for (const auto& [mon, arr] : byMon->o)
            {
                std::vector<std::string>& paths = lists_here[mon.empty() ? mon : to(mon)];
                for (const auto& v : arr.a)
                    if (v.type == Json::Str && !v.s.empty())
                        paths.push_back(here(v.s));
            }
            // Monitors' lists the file does not hold: emptied. The shared one
            // ("") is replaced only when the file has it: a backup written
            // before export wrote it holds none, and emptied, its import lost
            // the shared pins.
            for (const auto& m : store::pin_monitors(list))
                if (!lists_here.count(m))
                    store::set_pins(list, m, {});
            for (const auto& [mon, paths] : lists_here)
                store::set_pins(list, mon, paths);
        }
    }
    // The pinned apps' "Open in" folders: a backup made before they existed
    // empties them.
    {
        std::map<std::string, std::string> openIn;
        if (const Json* opts = root.get("pinOpenIn"); opts && opts->type == Json::Obj)
            for (const auto& [path, v] : opts->o)
                if (v.type == Json::Str && !v.s.empty())
                    openIn[here(path)] = here(v.s);
        store::set_pin_open_ins(openIn);
    }
    // Their window layouts, the same way.
    {
        std::map<std::string, std::string> place;
        if (const Json* opts = root.get("pinPlace"); opts && opts->type == Json::Obj)
            for (const auto& [path, v] : opts->o)
                if (v.type == Json::Str && !v.s.empty())
                    place[here(path)] = v.s;
        store::set_pin_places(place);
    }
    // And their names.
    {
        std::map<std::string, std::string> names;
        if (const Json* opts = root.get("pinName"); opts && opts->type == Json::Obj)
            for (const auto& [path, v] : opts->o)
                if (v.type == Json::Str && !v.s.empty())
                    names[here(path)] = v.s;
        store::set_pin_names(names);
    }
    // And their parameters.
    {
        std::map<std::string, std::string> params;
        if (const Json* opts = root.get("pinParams"); opts && opts->type == Json::Obj)
            for (const auto& [path, v] : opts->o)
                if (v.type == Json::Str && !v.s.empty())
                    params[here(path)] = portable ? local_text(v.s) : v.s;
        store::set_all_pin_params(params);
    }
    // The launch history: kept as it is when the backup predates it.
    if (const Json* ls = root.get("launches"); ls && ls->type == Json::Obj)
    {
        std::vector<store::Launch> all;
        for (const auto& [path, v] : ls->o)
            if (v.type == Json::Arr && v.a.size() >= 2 && v.a[0].type == Json::Num && v.a[1].type == Json::Num)
            {
                store::Launch l;
                l.path  = here(path);
                l.count = whole(v.a[0].n, 0, INT64_MAX);
                // No later than now: a time ahead (a file edited by hand, or
                // one in milliseconds) never aged and was never dropped, and
                // its app led the menu for good.
                l.last  = whole(v.a[1].n, 0, store::unix_now());
                // Its score (as of `last`); a backup from before it had
                // none: the count, as the database's own migration took.
                l.score = v.a.size() >= 3 && v.a[2].type == Json::Num && v.a[2].n >= 0 && v.a[2].n < 1e9
                              ? v.a[2].n
                              : (double)l.count;
                all.push_back(std::move(l));
            }
        store::set_launches(all);
    }
    // The search's picks: kept as they are when the backup predates them.
    if (const Json* ps = root.get("picks"); ps && ps->type == Json::Arr)
    {
        std::vector<store::Pick> all;
        for (const auto& v : ps->a)
            if (v.type == Json::Arr && v.a.size() >= 4 && v.a[0].type == Json::Str && v.a[1].type == Json::Str &&
                v.a[2].type == Json::Num && v.a[3].type == Json::Num && v.a[2].n > 0 && v.a[2].n < 1e9)
            {
                store::Pick p;
                p.query = v.a[0].s;
                p.path  = here(v.a[1].s);
                p.score = v.a[2].n;
                p.last  = whole(v.a[3].n, 0, store::unix_now());   // (as a launch's)
                all.push_back(std::move(p));
            }
        store::set_picks(all);
    }
    if (const Json* order = root.get("trayOrder"); order && order->type == Json::Arr)
    {
        std::vector<std::string> keys;
        for (const auto& v : order->a)
            if (v.type == Json::Str)
                keys.push_back(v.s);
        store::set_tray_order(keys);
    }
    // The overflow's icons and the ones switched off: a backup made before
    // either existed empties them.
    auto key_list = [&](const char* name) {
        std::vector<std::string> keys;
        if (const Json* arr = root.get(name); arr && arr->type == Json::Arr)
            for (const auto& v : arr->a)
                if (v.type == Json::Str)
                    keys.push_back(v.s);
        return keys;
    };
    store::set_tray_hidden(key_list("trayHidden"));
    store::set_tray_removed(key_list("trayRemoved"));
    // The apps' order on the task buttons: kept as it is when the backup
    // predates it.
    if (const Json* order = root.get("taskOrder"); order && order->type == Json::Arr)
    {
        std::vector<std::string> keys = key_list("taskOrder");
        if (portable)
            for (auto& k : keys)
                k = local_app_key(k);
        store::set_task_order(keys);
    }

    int skipped = 0;
    settings::reset_all();
    if (const Json* set = root.get("settings"); set && set->type == Json::Obj)
    {
        for (const auto& [key, v] : set->o)
        {
            const char* k = key.c_str();
            if (!settings::has(k))
            {
                ++skipped;
                continue;
            }
            uint32_t rgb = 0;
            switch (settings::kind(k))
            {
            case settings::Bool:
                if (v.type == Json::Bool)
                    settings::set_bool(k, v.b);
                else
                    ++skipped;
                break;
            case settings::Int:
                if (v.type == Json::Num)
                    settings::set_int(k, (int)whole(v.n, INT_MIN, INT_MAX));
                else if (v.type == Json::Bool)
                    // A switch that became a choice, its 0 and 1 kept
                    // (middleClickClose): a backup from before.
                    settings::set_int(k, v.b ? 1 : 0);
                else
                    ++skipped;
                break;
            case settings::Color:
                if (v.type == Json::Str && parse_rgb(v.s, rgb))
                    settings::set_color(k, rgb);
                else
                    ++skipped;
                break;
            case settings::Text:
                // No text setting is longer than a format or a name: one of
                // any length the file held was taken whole.
                if (v.type == Json::Str && v.s.size() <= kMaxTextSetting)
                    settings::set_text(k, v.s);
                else
                    ++skipped;
                break;
            }
        }
    }
    if (skipped)
        dil::log_info("winzee", "backup: %d setting(s) in the file skipped (unknown or of another kind)", skipped);
    // Not kept: nothing of it is. A list refused takes the rest back with it
    // (abandon); a commit refused has rolled everything back already, and the
    // settings -- set on Cfg as they were read -- are read again from
    // winzee.db, so none of them is written later.
    if (store::write_failures() != write_failures)
    {
        batch.abandon();
        return tr("Winzee's own data (winzee.db) could not be written");
    }
    if (!batch.finish())
    {
        settings::reload();
        return tr("Winzee's own data (winzee.db) could not be written");
    }
    // What is kept outside winzee.db, only once the import stands: the
    // registry has no part in its transaction and cannot be taken back.
    // Windows' End task, as Winzee's window switches it.
    if (const Json* win = root.get("windows"))
        if (const Json* et = win->get("taskbarEndTask"); et && et->type == Json::Bool && et->b != end_task_setting::on())
            end_task_setting::set(et->b);
    // winzee.dll's options: written now, read by it at Explorer's next start.
    if (const Json* ex = root.get("explorer"); ex && ex->type == Json::Obj)
        for (const wchar_t* name : kDllOptions)
        {
            const Json* v = ex->get(store::narrow(name).c_str());
            if (v && v->type == Json::Num)
                WriteRegDword(name, (DWORD)whole(v->n, 0, 0xFFFFFFFF));
            else
                ::RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegRoot, name);   // not set there: Winzee's default
        }
    return "";
}

} // namespace

void export_ask()
{
    status("");
    ask(true, [](const std::wstring& path) {
        std::string why = export_to(path);
        status(why.empty() ? tr_args("Exported to %1.", { file_name(path) }) : tr_args("Not exported: %1.", { why }));
    });
}

void import_ask()
{
    status("");
    g_pending = Pending{};
    ask(false, [](const std::wstring& path) {
        Pending           p;
        const std::string why = read_backup(path, p.root);
        if (!why.empty())
        {
            status(tr_args("Not imported: %1.", { why }));
            return;
        }
        p.there   = true;
        p.file    = file_name(path);
        g_pending = std::move(p);
        const ImportSummary s = summarize(g_pending.root);
        if (s.has_warnings())
            dil::log_info("winzee", "backup: %s has %zu network pin(s), %zu script or command pin(s), %zu named pin(s), "
                                    "%zu pin(s) with parameters: shown before the import", g_pending.file.c_str(),
                          s.network.size(), s.commands.size(), s.named.size(), s.params.size());
        ui::SettingsUi::importAsked(g_pending.file, summary_text(s), warning_text(s));
    });
}

void import_confirmed()
{
    if (!g_pending.there)
        return;   // asked twice, or nothing chosen
    Pending p;
    std::swap(p, g_pending);
    const std::string why = import_backup(p.root);
    status(why.empty() ? tr_args("Imported from %1.", { p.file }) : tr_args("Not imported: %1.", { why }));
}

void import_canceled()
{
    if (g_pending.there)
        status(tr_args("Not imported: %1 was left as it is.", { g_pending.file }));
    g_pending = Pending{};
}

} // namespace backup
} // namespace wz
