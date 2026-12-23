// Winzee's installer (src/installer.h). probe() reads what is there; install()
// and uninstall() run their steps on a thread of their own, each step a line
// in SetupState.log, and probe again at the end.
//
// The order of the steps matters, and is the one winzee_install.exe uses:
//   1. out of Explorer, while it still runs winzee.dll: the shell asked to end
//      (its bars give their strip back, and it says Bye: winzee.dll shows
//      Windows' taskbar and does not start it again), the taskbar's auto-hide
//      and location put back, the registration removed, ShellExperienceHost
//      ended (it holds winzee_xaml.dll);
//   2. the files: a file Explorer still has mapped cannot be overwritten or
//      deleted, but it can be renamed -- moved aside, the new one copied in,
//      the old one deleted after Explorer has restarted;
//   3. registered again and Explorer restarted, which loads the new winzee.dll.

#include "src/installer.h"
#include "src/pack.h"

#include "globals.dil.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_app_window.h"
#include "dil/runtime/dil_log.h"

#include "winzee/common.h"
#include "winzee/install_ops.h"
#include "winzee/ipc.h"
#include "winzee/registry.h"
#include "winzee/taskbar_location.h"
#include "winzee/taskbar_state.h"

#include <shellapi.h>
#include <shlobj.h>
#include <winver.h>

#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <functional>
#include <string>
#include <vector>

namespace wz {
namespace setup {

namespace {

namespace ops = wz::install;   // winzee/install_ops.h (not install() below)

// Apps & features' entry: it holds the version installed and where.
constexpr wchar_t kUninstallKey[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Winzee";
constexpr wchar_t kSetupExe[]     = L"winzee_setup.exe";
constexpr wchar_t kShellExe[]     = L"winzee_shell.exe";
constexpr wchar_t kXamlDll[]      = L"winzee_xaml.dll";
constexpr wchar_t kInstallExe[]   = L"winzee_install.exe";

// The files that make Winzee: packed into this installer (src/pack.h,
// package\pack_setup.py, which lists the same names), or else beside it.
// winzee_install.exe (the command-line tool: --quit-shell, --settings...)
// goes along when it is there.
struct Payload
{
    const wchar_t* name;
    bool           required;
};
constexpr Payload kPayload[] = {
    { kLoaderDll,  true },
    { kCoreDll,    true },
    { kXamlDll,    true },
    { kShellExe,   true },
    { kInstallExe, false },
};

// ---- small things

std::string narrow(const std::wstring& w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring own_path()
{
    // The whole of it, however long: a result as long as the buffer is a
    // path cut short (Setup run from a deep folder then read its pack from,
    // and copied itself as, a file that is not there).
    std::wstring buf(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
        if (!n)
            return {};
        if (n < buf.size())
        {
            buf.resize(n);
            return buf;
        }
        if (buf.size() >= 32768)
            return {};
        buf.resize(buf.size() * 2);
    }
}

// The folder of `path`, with its trailing backslash.
std::wstring folder_of(const std::wstring& path) { return path.substr(0, path.find_last_of(L'\\') + 1); }

// `dir` with exactly one trailing backslash, made full.
std::wstring as_dir(const std::wstring& dir)
{
    if (dir.empty())
        return {};
    // Made full only when it fits: over the buffer the call says how much
    // room it needs and writes nothing (`full` was read all the same).
    wchar_t           full[MAX_PATH * 2] = {};
    constexpr DWORD   room               = (DWORD)(sizeof full / sizeof full[0]);
    const DWORD       got                = GetFullPathNameW(dir.c_str(), room, full, nullptr);
    std::wstring      d                  = got && got < room ? std::wstring(full) : dir;
    while (!d.empty() && d.back() == L'\\')
        d.pop_back();
    return d + L'\\';
}

std::wstring no_slash(std::wstring dir)
{
    while (!dir.empty() && dir.back() == L'\\')
        dir.pop_back();
    return dir;
}

bool same_dir(const std::wstring& a, const std::wstring& b)
{
    return !a.empty() && !b.empty() && _wcsicmp(as_dir(a).c_str(), as_dir(b).c_str()) == 0;
}

bool is_file(const std::wstring& path)
{
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// At any length: its size asked first. Read into 520 characters before, a
// longer value (an install folder, or the loader registered from one, deep in
// a long path) was ERROR_MORE_DATA and taken for none -- Winzee "not
// installed", or its registration left in Explorer by an uninstall.
// A value that grows between the two reads is asked
// again.
std::wstring reg_text(HKEY root, const wchar_t* sub, const wchar_t* name)
{
    for (int tries = 0; tries < 3; ++tries) {
        DWORD size = 0;
        if (RegGetValueW(root, sub, name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS ||
            size < sizeof(wchar_t))
            return {};
        std::wstring buf(size / sizeof(wchar_t), L'\0');
        const LSTATUS r = RegGetValueW(root, sub, name, RRF_RT_REG_SZ, nullptr, buf.data(), &size);
        if (r == ERROR_MORE_DATA)
            continue;
        if (r != ERROR_SUCCESS)
            return {};
        buf.resize(wcsnlen(buf.c_str(), buf.size()));
        return buf;
    }
    return {};
}

// A key with all under it, gone (or not there to begin with: no failure).
LSTATUS remove_key(HKEY root, const wchar_t* sub)
{
    LSTATUS r = RegDeleteTreeW(root, sub);
    if (r == ERROR_SUCCESS)
        r = RegDeleteKeyW(root, sub);   // the key itself, if the tree's delete left it
    return r == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : r;
}

std::wstring error_text(DWORD err)
{
    wchar_t* msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   err, 0, reinterpret_cast<wchar_t*>(&msg), 0, nullptr);
    std::wstring s = msg ? msg : L"";
    LocalFree(msg);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.'))
        s.pop_back();
    return s + L" (" + std::to_wstring(err) + L")";
}

// A file's ProductVersion (the version resource DIL writes from the
// manifest's "version"): "1.0.0". "" when it has none.
std::wstring product_version(const std::wstring& path)
{
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (!size)
        return {};
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data()))
        return {};
    struct Lang { WORD lang, page; };
    Lang* langs = nullptr;
    UINT  bytes = 0;
    std::vector<std::wstring> tries;
    if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&langs), &bytes))
        for (UINT i = 0; i < bytes / sizeof(Lang); ++i) {
            wchar_t sub[64];
            swprintf(sub, 64, L"\\StringFileInfo\\%04x%04x\\ProductVersion", langs[i].lang, langs[i].page);
            tries.push_back(sub);
        }
    tries.push_back(L"\\StringFileInfo\\040904b0\\ProductVersion");
    for (const auto& t : tries) {
        wchar_t* text = nullptr;
        UINT     len  = 0;
        if (VerQueryValueW(data.data(), t.c_str(), reinterpret_cast<void**>(&text), &len) && text && len)
            return text;
    }
    return {};
}

// Dotted versions compared number by number ("0.10.0" > "0.9.1"; a missing
// part is 0): <0, 0, >0.
int compare_versions(const std::wstring& a, const std::wstring& b)
{
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        unsigned long x = 0, y = 0;
        while (i < a.size() && a[i] != L'.') {
            if (iswdigit(a[i]))
                x = x * 10 + (a[i] - L'0');
            ++i;
        }
        while (j < b.size() && b[j] != L'.') {
            if (iswdigit(b[j]))
                y = y * 10 + (b[j] - L'0');
            ++j;
        }
        if (x != y)
            return x < y ? -1 : 1;
        ++i;
        ++j;
    }
    return 0;
}

std::wstring program_files_winzee()
{
    PWSTR p = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &p)))
        dir = p;
    CoTaskMemFree(p);
    if (dir.empty())
        dir = L"C:\\Program Files";
    return as_dir(dir + L"\\Winzee");
}

// ---- what is there

struct Found
{
    std::wstring self;               // this exe
    std::wstring src_dir;            // its folder: where the files come from when none are packed
    bool         packed = false;     // the files come from this exe (g_pack)
    std::wstring pack_error;         // its pack is there but unreadable
    std::wstring this_version;
    std::wstring install_dir;        // where Winzee is, or would be installed
    std::wstring installed_version;  // "" not installed
    bool         installed = false;
    std::wstring registered_loader;  // what Explorer is told to load; "" none
    std::wstring other_dir;          // registered_loader's folder, when it is not install_dir
    std::wstring missing;            // required files src_dir lacks
    bool         from_install_dir = false;
    bool         can_install      = false;
    int          relation         = 0;
};

std::wstring inproc_key()
{
    return std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsidStr + L"\\InProcServer32";
}

// What this exe carries: read once in start(), before any work's thread, and
// only read after.
Pack g_pack;

Found probe()
{
    Found f;
    f.self         = own_path();
    f.src_dir      = folder_of(f.self);
    f.this_version = product_version(f.self);
    f.packed       = g_pack.present;
    f.pack_error   = g_pack.error;

    const std::wstring location = reg_text(HKEY_LOCAL_MACHINE, kUninstallKey, L"InstallLocation");
    f.install_dir = location.empty() ? program_files_winzee() : as_dir(location);
    if (!location.empty() && is_file(f.install_dir + kLoaderDll)) {
        f.installed         = true;
        f.installed_version = reg_text(HKEY_LOCAL_MACHINE, kUninstallKey, L"DisplayVersion");
        if (f.installed_version.empty())
            f.installed_version = product_version(f.install_dir + kSetupExe);
        if (f.installed_version.empty())
            f.installed_version = L"?";
    }

    f.registered_loader = reg_text(HKEY_LOCAL_MACHINE, inproc_key().c_str(), nullptr);
    if (!f.registered_loader.empty() && !same_dir(folder_of(f.registered_loader), f.install_dir))
        f.other_dir = no_slash(folder_of(f.registered_loader));

    if (f.pack_error.empty())
        for (const auto& p : kPayload)
            if (p.required && !(f.packed ? g_pack.find(p.name) != nullptr : is_file(f.src_dir + p.name)))
                f.missing += (f.missing.empty() ? L"" : L", ") + std::wstring(p.name);
    f.from_install_dir = same_dir(f.src_dir, f.install_dir);
    f.can_install      = f.missing.empty() && f.pack_error.empty() && !f.from_install_dir && !f.this_version.empty();

    if (f.installed) {
        const int c = compare_versions(f.installed_version, f.this_version);
        f.relation  = c < 0 ? 1 : c == 0 ? 2 : 3;
    }
    return f;
}

Found g_found;                   // frame thread
std::vector<std::string> g_log;  // frame thread: SetupState.log

void publish(const Found& f)
{
    ui::SetupState::set_thisVersion(narrow(f.this_version));
    ui::SetupState::set_installedVersion(narrow(f.installed_version));
    ui::SetupState::set_installDir(narrow(no_slash(f.install_dir)));
    ui::SetupState::set_relation(f.relation);
    ui::SetupState::set_otherRegistration(narrow(f.other_dir));
    ui::SetupState::set_canInstall(f.can_install);
    ui::SetupState::set_fromInstallDir(f.from_install_dir);
    ui::SetupState::set_missing(narrow(f.missing));
    ui::SetupState::set_packed(f.packed);
    ui::SetupState::set_packError(narrow(f.pack_error));
}

// "254 KB", "2.8 MB".
std::wstring size_text(std::uint64_t bytes)
{
    wchar_t buf[32];
    if (bytes < 1024ull * 1024)
        swprintf(buf, 32, L"%llu KB", (bytes + 1023) / 1024);
    else
        swprintf(buf, 32, L"%.1f MB", bytes / (1024.0 * 1024.0));
    return buf;
}

// The pack's files, a line each, for the window's list of them.
void publish_pack()
{
    std::vector<std::string> lines;
    for (const auto& p : g_pack.files)
        lines.push_back(narrow(p.name + L"  \x2014  " + size_text(p.size) +
                               (p.method ? L" (" + size_text(p.packed) + L" packed)" : L" (stored)")));
    if (g_pack.present)
        lines.push_back(narrow(L"winzee_setup.exe  \x2014  " + size_text(g_pack.exe_size) + L" (this installer)"));
    ui::SetupState::set_packedFiles(lines);
}

// A line of the log, from any thread.
void say(const std::wstring& line)
{
    std::string s = narrow(line);
    dil::log_info("setup", "%s", s.c_str());
    dil::post([s = std::move(s)] {
        g_log.push_back(s);
        ui::SetupState::set_log(g_log);
    });
}

// ---- the work

struct Job
{
    ops::Say say;
    bool         reboot = false;   // something was left for Windows' restart
    std::vector<std::wstring> at_restart;   // ...the files it was (remove_file), for remove_dir
};

struct Outcome
{
    bool         ok = false;
    std::wstring text;
};

// Deleted now, or -- in use -- when Windows next restarts. False only when
// neither could be done.
bool remove_file(Job& j, const std::wstring& path)
{
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(path.c_str()))
        return true;
    const DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
        return true;
    if (MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) {
        j.reboot = true;
        j.at_restart.push_back(path);
        j.say(L"In use, removed when Windows restarts: " + path);
        return true;
    }
    j.say(L"Could not remove " + path + L": " + error_text(err));
    return false;
}

// An empty folder removed (now, or at restart when what it holds is left for
// then too). A folder still holding something else is left, and said so.
void remove_dir(Job& j, const std::wstring& dir)
{
    const std::wstring d = no_slash(dir);
    if (RemoveDirectoryW(d.c_str()))
        return;
    if (const DWORD err = GetLastError(); err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
        return;
    // Left for the restart only when all it still holds goes then too: with
    // any file of Windows' restart under way (j.reboot), a folder holding the
    // user's own files was put down for deleting -- which fails then, without
    // a word -- and "Left" was not said.
    bool only_ours = true;
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileW((d + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
                continue;
            const std::wstring path = d + L"\\" + fd.cFileName;
            only_ours = std::any_of(j.at_restart.begin(), j.at_restart.end(),
                                    [&](const std::wstring& p) { return _wcsicmp(p.c_str(), path.c_str()) == 0; });
        } while (only_ours && FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (only_ours && j.reboot && MoveFileExW(d.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT))
        return;   // emptied at restart first: those entries run in order
    j.say(L"Left " + d + L": it holds files Winzee did not put there.");
}

// A link (a junction, a symbolic link) rather than a real file or folder.
bool is_link(const std::wstring& path)
{
    const DWORD a = GetFileAttributesW(no_slash(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT);
}

// A folder and all in it. Links and junctions are removed, not followed --
// the folder itself too: one that is a link has only the link removed, never
// what it points at.
void remove_tree(Job& j, const std::wstring& dir)
{
    const std::wstring d = no_slash(dir);
    if (is_link(d)) {
        RemoveDirectoryW(d.c_str());   // the link alone
        j.say(L"Removed the link " + d + L", not what it points at.");
        return;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((d + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;   // not there
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..")
            continue;
        const std::wstring path = d + L"\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
                RemoveDirectoryW(path.c_str());
            else
                remove_tree(j, path);
        } else {
            remove_file(j, path);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (!RemoveDirectoryW(d.c_str()) && MoveFileExW(d.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT))
        j.reboot = true;
}

// The files a move aside left in `dir` (name.old-<n>): from this run, or an
// earlier one that could not delete them yet.
void remove_old_copies(Job& j, const std::wstring& dir)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"*.old-*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    std::vector<std::wstring> found;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            found.push_back(dir + fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    for (const auto& p : found)
        remove_file(j, p);
}

// The deletes an uninstall left for Windows' restart (remove_file,
// remove_dir, delete_self_after_exit) inside `dir`, taken back: installed
// again before that restart, the new files would go at it. Windows keeps
// them in Session Manager's PendingFileRenameOperations, pairs of names --
// "\??\C:\path" and where it goes, "" for a delete. Only deletes inside
// `dir` are dropped; every other entry is written back as it was. False only
// when there were some and they could not be taken back: the install does
// not go on (its files would be deleted at the restart).
bool clear_pending_deletes(Job& j, const std::wstring& dir)
{
    constexpr wchar_t kKey[]   = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager";
    constexpr wchar_t kValue[] = L"PendingFileRenameOperations";
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kKey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return true;
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(key, kValue, nullptr, &type, nullptr, &size) != ERROR_SUCCESS || type != REG_MULTI_SZ ||
        size < sizeof(wchar_t)) {
        RegCloseKey(key);
        return true;
    }
    std::vector<wchar_t> buf(size / sizeof(wchar_t) + 2, L'\0');
    if (RegQueryValueExW(key, kValue, nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &size) != ERROR_SUCCESS) {
        RegCloseKey(key);
        return true;
    }
    // Every string in the value, empty ones too (a delete's target): read by
    // its size, not up to the first empty one.
    std::vector<std::wstring> names;
    const size_t              count = size / sizeof(wchar_t);
    for (size_t at = 0; at < count;) {
        size_t end = at;
        while (end < count && buf[end])
            ++end;
        names.emplace_back(buf.data() + at, end - at);
        at = end + 1;
    }
    if (names.size() % 2)
        names.pop_back();   // the value's closing NUL
    const std::wstring inside = as_dir(dir);
    std::vector<std::wstring> kept;
    int                       dropped = 0;
    for (size_t i = 0; i + 1 < names.size(); i += 2) {
        std::wstring from = names[i];
        if (from.compare(0, 4, L"\\??\\") == 0)
            from.erase(0, 4);
        const bool ours = names[i + 1].empty() &&
                          (_wcsnicmp(from.c_str(), inside.c_str(), inside.size()) == 0 ||
                           _wcsicmp(from.c_str(), no_slash(inside).c_str()) == 0);
        if (ours) {
            ++dropped;
            continue;
        }
        kept.push_back(names[i]);
        kept.push_back(names[i + 1]);
    }
    bool ok = true;
    if (dropped) {
        LSTATUS wrote = ERROR_SUCCESS;
        if (kept.empty()) {
            wrote = RegDeleteValueW(key, kValue);
        } else {
            std::vector<wchar_t> out;
            for (const auto& s : kept) {
                out.insert(out.end(), s.begin(), s.end());
                out.push_back(L'\0');
            }
            out.push_back(L'\0');
            wrote = RegSetValueExW(key, kValue, 0, REG_MULTI_SZ, reinterpret_cast<const BYTE*>(out.data()),
                                   (DWORD)(out.size() * sizeof(wchar_t)));
        }
        // Said as it went: "Took back" was said whatever the registry
        // answered, and the files installed now were deleted at the restart
        // all the same.
        if (wrote == ERROR_SUCCESS)
            j.say(L"Took back " + std::to_wstring(dropped) + L" delete(s) an uninstall had left for Windows' restart.");
        else {
            j.say(L"Could not take back the deletes an uninstall left for Windows' restart (" + error_text((DWORD)wrote) +
                  L").");
            ok = false;
        }
    }
    RegCloseKey(key);
    return ok;
}

// Step 1: winzee out of the running Explorer.
void take_out_of_explorer(Job& j, const Found& f)
{
    if (ops::QuitShell())
        j.say(L"Closed Winzee's shell.");
    if (RestoreTaskbarState())
        j.say(L"Put the taskbar's auto-hide setting back.");
    if (RestoreTaskbarLocation())
        j.say(L"Put the taskbar's location back.");
    if (!f.registered_loader.empty()) {
        // Said as it went: "Removed" was said whatever the registry answered.
        const HRESULT hr = winzee::Unregister();
        if (SUCCEEDED(hr)) {
            j.say(L"Removed Winzee from Explorer (" + f.registered_loader + L").");
        } else {
            wchar_t code[16];
            swprintf(code, 16, L"0x%08X", (unsigned)hr);
            j.say(L"Winzee's registration with Explorer could not be removed whole (" + std::wstring(code) +
                  L"): Explorer may load " + f.registered_loader + L" again.");
        }
        // Only when winzee ran: else it never attached winzee_xaml.dll there.
        // The processes holding its copies, through the Restart Manager.
        if (ops::EndXamlHosts(j.say) > 0)
            j.say(L"Restarted the Notification Center's process (it held winzee_xaml.dll).");
    }
}

void write_uninstall_entry(Job& j, const Found& f, DWORD size_kb)
{
    HKEY key = nullptr;
    if (const LSTATUS made = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kUninstallKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key,
                                             nullptr);
        made != ERROR_SUCCESS) {
        j.say(L"Could not add Winzee to Apps & features: " + error_text((DWORD)made));
        return;
    }
    // Each value's write looked at: "Added" was said whatever came of them,
    // and an entry without its UninstallString or InstallLocation is one
    // Apps & features cannot uninstall, and Setup takes for no install.
    LSTATUS failed = ERROR_SUCCESS;
    auto    note   = [&](LSTATUS r) {
        if (r != ERROR_SUCCESS && failed == ERROR_SUCCESS)
            failed = r;
    };
    auto text = [&](const wchar_t* name, const std::wstring& v) {
        note(RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()),
                            (DWORD)((v.size() + 1) * sizeof(wchar_t))));
    };
    auto dword = [&](const wchar_t* name, DWORD v) {
        note(RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof v));
    };
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t date[16];
    swprintf(date, 16, L"%04u%02u%02u", now.wYear, now.wMonth, now.wDay);

    const std::wstring setup = f.install_dir + kSetupExe;
    text(L"DisplayName", L"Winzee");
    text(L"DisplayVersion", f.this_version);
    text(L"Publisher", L"Winzee");
    text(L"InstallLocation", no_slash(f.install_dir));
    text(L"InstallDate", date);
    text(L"DisplayIcon", f.install_dir + kShellExe + L",0");
    text(L"UninstallString", L"\"" + setup + L"\"");
    dword(L"NoModify", 1);
    dword(L"NoRepair", 1);
    dword(L"EstimatedSize", size_kb);
    RegCloseKey(key);
    if (failed == ERROR_SUCCESS)
        j.say(L"Added Winzee to Apps & features.");
    else
        j.say(L"Winzee's entry in Apps & features could not be written whole (" + error_text((DWORD)failed) +
              L"): run Setup again to uninstall it.");
}

Outcome do_install(Job& j, const Found& f)
{
    const std::wstring& dir = f.install_dir;
    if (f.installed)
        j.say(L"Winzee " + f.installed_version + L" -> " + f.this_version + L", in " + no_slash(dir) + L".");
    else
        j.say(L"Winzee " + f.this_version + L" to " + no_slash(dir) + L".");

    // An uninstall's deletes left for the restart, taken back first: when
    // they cannot be, nothing is touched -- installed all the same, the new
    // files went at the next restart.
    if (!clear_pending_deletes(j, dir))
        return { false, L"Not installed: restart Windows to finish the uninstall before, then install again." };

    // 1.
    take_out_of_explorer(j, f);

    // 2. Each file moved aside when it cannot be deleted (Explorer may still
    // map the DLLs), then copied; on a failure, everything put back.
    struct Aside { std::wstring target, old; };
    std::vector<Aside>        asides;
    std::vector<std::wstring> copied;
    std::wstring              failure;
    DWORD                     total_kb = 0;

    const int made = SHCreateDirectoryExW(nullptr, no_slash(dir).c_str(), nullptr);
    if (made != ERROR_SUCCESS && made != ERROR_ALREADY_EXISTS && made != ERROR_FILE_EXISTS)
        failure = L"Could not make " + no_slash(dir) + L": " + error_text((DWORD)made);

    // Where each file comes from: the pack, or a file beside this one. This
    // exe itself goes too (Apps & features' uninstaller), without its pack.
    struct Source
    {
        std::wstring      name;
        std::wstring      path;              // a file to copy
        const PackedFile* packed = nullptr;  // or one to unpack
        std::uint64_t     prefix = 0;        // or `path`'s first bytes
    };
    std::vector<Source> files;
    for (const auto& p : kPayload) {
        if (f.packed) {
            if (const PackedFile* pf = g_pack.find(p.name))
                files.push_back({ p.name, {}, pf, 0 });
        } else if (is_file(f.src_dir + p.name)) {
            files.push_back({ p.name, f.src_dir + p.name, nullptr, 0 });
        }
    }
    files.push_back({ kSetupExe, f.self, nullptr, f.packed ? g_pack.exe_size : 0 });
    j.say(f.packed ? L"From the files packed in Winzee Setup."
                   : L"From the files in " + no_slash(f.src_dir) + L".");

    const unsigned long long stamp = GetTickCount64();
    for (const auto& [name, source, packed, prefix] : files) {
        if (!failure.empty())
            break;
        const std::wstring target = dir + name;
        if (is_file(target)) {
            // Always moved aside, never deleted here: a file not in use was
            // deleted outright, and when a later copy failed the rollback
            // below had nothing of it to put back -- the old install was left
            // short of files and registered again. The
            // asides go once everything is in place.
            SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
            const std::wstring old = target + L".old-" + std::to_wstring(stamp);
            if (!MoveFileExW(target.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                failure = L"Could not replace " + target + L": " + error_text(GetLastError());
                break;
            }
            asides.push_back({ target, old });
        }
        std::wstring why;
        bool         put;
        if (packed) {
            put = extract(f.self, *packed, target, why);
        } else if (prefix) {
            put = copy_prefix(source, prefix, target, why);
        } else {
            put = CopyFileW(source.c_str(), target.c_str(), FALSE) != FALSE;
            if (!put)
                why = error_text(GetLastError());
        }
        if (!put) {
            failure = L"Could not " + std::wstring(packed ? L"unpack " : L"copy ") + name + L" to " + no_slash(dir) +
                      L": " + why;
            break;
        }
        copied.push_back(target);
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (GetFileAttributesExW(target.c_str(), GetFileExInfoStandard, &fa))
            total_kb += (DWORD)((((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) / 1024);
        j.say((packed ? L"Unpacked " : L"Copied ") + name + L".");
    }

    // 3. Registered with Explorer -- a failure here is put back as a failed
    // copy is: it left the new files in place, Winzee out of Explorer, the old
    // registration gone and the files moved aside lying about.
    const std::wstring loader = dir + kLoaderDll;
    if (failure.empty()) {
        const HRESULT hr = winzee::Register(loader);
        if (FAILED(hr)) {
            wchar_t code[16];
            swprintf(code, 16, L"0x%08X", (unsigned)hr);
            failure = L"Registering " + loader + L" with Explorer failed (" + code + L")";
            winzee::Unregister();   // whatever of it was written
        }
    }

    if (!failure.empty()) {
        j.say(failure);
        for (const auto& c : copied)
            DeleteFileW(c.c_str());
        bool restored = true;
        for (const auto& a : asides)
            if (!MoveFileExW(a.old.c_str(), a.target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                // Said, with where it is: "put back" was said whatever happened.
                j.say(L"Could not put " + a.target + L" back (" + error_text(GetLastError()) + L"): it is " + a.old +
                      L" now.");
                restored = false;
            }
        if (!f.installed)
            RemoveDirectoryW(no_slash(dir).c_str());
        if (restored)
            j.say(L"Put the files back as they were.");
        // Explorer as it was: the registration there was, back.
        if (!f.registered_loader.empty()) {
            winzee::Register(f.registered_loader);
            j.say(L"Registered " + f.registered_loader + L" again; restarting Explorer...");
            ops::RestartExplorer(j.say);
        }
        return { false, L"Not installed: " + failure };
    }

    j.say(L"Registered " + loader + L" with Explorer.");

    // Said when it could not be written: winzee.dll then starts no shell (its
    // log alone said why), and the install read as done.
    const std::wstring shell = dir + kShellExe;
    const LSTATUS      wrote = RegSetKeyValueW(HKEY_CURRENT_USER, kRegRoot, kRegShellPath, REG_SZ, shell.c_str(),
                                               (DWORD)((shell.size() + 1) * sizeof(wchar_t)));
    if (wrote == ERROR_SUCCESS)
        j.say(L"Winzee starts " + shell + L".");
    else
        j.say(L"Could not write where the shell is (HKCU\\" + std::wstring(kRegRoot) + L"\\" + kRegShellPath + L": " +
              error_text((DWORD)wrote) + L"): Winzee stays out of Explorer for this user.");

    write_uninstall_entry(j, f, total_kb);

    j.say(L"Restarting Explorer...");
    // Whatever else holds the old files (moved aside) is ended with it.
    std::vector<std::wstring> old_files;
    for (const auto& a : asides)
        old_files.push_back(a.old);
    const bool back = ops::RestartExplorer(j.say, old_files);

    // The old files Explorer had mapped are free now.
    for (const auto& a : asides)
        remove_file(j, a.old);
    remove_old_copies(j, dir);

    std::wstring done = f.installed ? (f.relation == 1 ? L"Winzee upgraded to " : L"Winzee reinstalled: ")
                                    : L"Winzee installed: ";
    done += f.this_version + L".";
    if (!back)
        done += L" Start Explorer to see it.";
    return { true, done };
}

// The installer's own exe, when it is the installed one: deleted, with its
// folder, once this process has ended (a running exe can't be).
void delete_self_after_exit(Job& j, const Found& f)
{
    // Left for Windows' restart only when the helper below cannot start: put
    // there always, the entries outlived a helper that had done the work, and
    // a Winzee installed again before the restart lost its winzee_setup.exe
    // at it (install also clears them, clear_pending_deletes).
    // A PowerShell '...' string. Its typographic quotes end one too (U+2018 to
    // U+201B, which PowerShell reads as '): an install folder with one in its
    // name cut the string there, and what followed ran as a command, with an
    // administrator's rights. Any of them twice is
    // itself.
    auto quoted = [](const std::wstring& s) {
        std::wstring q = L"'";
        for (wchar_t c : s) {
            if (c == L'\'' || (c >= 0x2018 && c <= 0x201B))
                q += c;
            q += c;
        }
        return q + L"'";
    };
    // (Empty when Windows does not say where System32 is: the helper then
    // does not start, and the files are left for Windows' restart, below.
    // The buffer was read as it lay, unset.)
    wchar_t    sys[MAX_PATH] = {};
    const UINT got           = GetSystemDirectoryW(sys, MAX_PATH);
    if (!got || got >= MAX_PATH)
        sys[0] = L'\0';
    const std::wstring ps = std::wstring(sys) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    std::wstring cmd = L"\"" + ps + L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \"" +
                       L"Wait-Process -Id " + std::to_wstring(GetCurrentProcessId()) +
                       L" -ErrorAction SilentlyContinue; try { Remove-Item -LiteralPath " + quoted(f.self) +
                       L" -Force -ErrorAction Stop; Remove-Item -LiteralPath " + quoted(no_slash(f.install_dir)) +
                       L" -Force -ErrorAction Stop } catch {}\"";
    STARTUPINFOW        si{ sizeof si };
    PROCESS_INFORMATION pi{};
    // Started in System32: left to inherit this process's folder -- the install
    // folder, when Setup was opened there from Explorer -- the helper held the
    // very folder it removes, and it stayed behind. With
    // no System32 read, not started at all (`ps` would be looked for at the
    // drive's root, with an administrator's rights).
    if (sys[0] &&
        CreateProcessW(ps.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, sys, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        j.say(L"Winzee Setup removes itself when it is closed.");
    } else {
        MoveFileExW(f.self.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        MoveFileExW(no_slash(f.install_dir).c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        j.reboot = true;
        j.say(L"Winzee Setup is removed when Windows restarts.");
    }
}

Outcome do_uninstall(Job& j, const Found& f, bool remove_data)
{
    // Before Explorer restarts: found through its token, and that token kept
    // to remove their data with their own rights (below).
    const std::wstring local = ops::DesktopUserLocalAppData();
    HANDLE             user  = ops::DesktopUserToken();

    j.say(f.installed ? L"Removing Winzee " + f.installed_version + L" from " + no_slash(f.install_dir) + L"."
                      : L"Removing Winzee from Explorer.");

    // 1.
    take_out_of_explorer(j, f);

    // Where the shell is, gone now: nothing starts it again meanwhile.
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegRoot, kRegShellPath);

    j.say(L"Restarting Explorer...");
    {
        // Whatever else holds Winzee's files is ended with it.
        std::vector<std::wstring> held;
        if (f.installed)
            for (const auto& p : kPayload)
                held.push_back(f.install_dir + p.name);
        ops::RestartExplorer(j.say, held);
    }

    // The rest of the user's values once the Explorer that ran winzee.dll has
    // gone: removed before, that winzee.dll still wrote some back as it ran
    // on (the crash guard's count reset a minute after its Explorer started,
    // the taskbar's saved state put back), and the key came back.
    if (remove_data) {
        if (const LSTATUS r = remove_key(HKEY_CURRENT_USER, kRegRoot); r == ERROR_SUCCESS)
            j.say(L"Removed HKCU\\Software\\Winzee.");
        else
            j.say(L"Could not remove HKCU\\Software\\Winzee: " + error_text((DWORD)r));
    }

    // 2. The files: only Winzee's own, by name.
    bool self_inside = false;
    if (f.installed) {
        std::vector<std::wstring> names;
        for (const auto& p : kPayload)
            names.push_back(p.name);
        names.push_back(kSetupExe);
        for (const auto& n : names) {
            const std::wstring path = f.install_dir + n;
            if (_wcsicmp(path.c_str(), f.self.c_str()) == 0) {
                self_inside = true;
                continue;
            }
            remove_file(j, path);
        }
        remove_old_copies(j, f.install_dir);
        if (!self_inside)
            remove_dir(j, f.install_dir);
        j.say(L"Removed the files in " + no_slash(f.install_dir) + L".");

        if (const LSTATUS r = remove_key(HKEY_LOCAL_MACHINE, kUninstallKey); r == ERROR_SUCCESS)
            j.say(L"Removed Winzee from Apps & features.");
        else
            j.say(L"Could not remove Winzee from Apps & features: " + error_text((DWORD)r));
    }
    if (!f.other_dir.empty())
        j.say(L"The files in " + f.other_dir + L" are left as they are.");

    // The copies of winzee_xaml.dll winzee.dll made for ShellExperienceHost;
    // with remove_data, all the user's Winzee data. Removed as the desktop
    // user, not as the administrator this runs as: the user can put links
    // in their own folders, and an administrator's delete following one
    // could reach any folder. Without their token, left.
    if (!local.empty()) {
        const std::vector<std::wstring> dirs = remove_data ? std::vector<std::wstring>{ L"winzee", L"winzee_shell" }
                                                           : std::vector<std::wstring>{ L"winzee\\xaml" };
        if (!user) {
            j.say(L"Could not act as the desktop user: their Winzee data in " + local + L" is left as it is.");
        } else if (!SetThreadToken(nullptr, user)) {
            j.say(L"Could not act as the desktop user (" + error_text(GetLastError()) + L"): their Winzee data in " +
                  local + L" is left as it is.");
        } else {
            // Said once back to this process's own rights: the log is
            // written as the administrator.
            std::vector<std::wstring> said;
            Job                       as_user;
            as_user.say = [&said](const std::wstring& s) { said.push_back(s); };
            for (const auto& rel : dirs) {
                // A folder on the way that is a link ("winzee" of
                // "winzee\xaml"): not walked through.
                std::wstring path = local, link;
                for (size_t at = 0; at <= rel.size();) {
                    const size_t end = (std::min)(rel.find(L'\\', at), rel.size());
                    path += L"\\" + rel.substr(at, end - at);
                    at = end + 1;
                    if (at <= rel.size() && is_link(path)) {
                        link = path;
                        break;
                    }
                }
                if (!link.empty())
                    said.push_back(L"Left " + local + L"\\" + rel + L": " + link + L" is a link.");
                else
                    remove_tree(as_user, local + L"\\" + rel);
            }
            RevertToSelf();
            for (const auto& s : said)
                j.say(s);
            // What is gone, said of each folder as it is now: "Removed" was
            // said of both whatever happened -- one left for being a link,
            // or holding a file still in use, which the user's own rights
            // cannot leave for Windows' restart.
            if (remove_data)
                for (const auto& rel : dirs) {
                    const std::wstring dir = local + L"\\" + rel;
                    if (GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES)
                        j.say(L"Removed " + dir + L".");
                    else
                        j.say(L"Not all of " + dir + L" could be removed: what is left can be deleted by hand.");
                }
        }
    }
    if (user)
        CloseHandle(user);

    if (self_inside)
        delete_self_after_exit(j, f);

    return { true, remove_data ? L"Winzee uninstalled, with its settings." : L"Winzee uninstalled. Your settings were kept." };
}

// Runs `work` on a thread of its own, the window busy meanwhile.
template <class Work>
void run(const char* task, Work work)
{
    if (ui::SetupState::busy())
        return;
    g_log.clear();
    ui::SetupState::set_log(g_log);
    ui::SetupState::set_result("");
    ui::SetupState::set_failed(false);
    ui::SetupState::set_rebootNeeded(false);
    ui::SetupState::set_task(task);
    ui::SetupState::set_busy(true);

    // A thread started by CreateThread, its failure looked at: std::thread's
    // is an abort (the build has no exceptions). Not started: said, nothing
    // is touched, and the window is free to try again.
    auto* job = new std::function<void()>([f = g_found, work]() mutable {
        Job j;
        j.say = say;
        const Outcome o = work(j, f);
        Found after = probe();
        const bool reboot = j.reboot;
        say(o.text);
        dil::post([o, after = std::move(after), reboot] {
            g_found = after;
            publish(after);
            ui::SetupState::set_result(narrow(o.text));
            ui::SetupState::set_failed(!o.ok);
            ui::SetupState::set_rebootNeeded(reboot);
            ui::SetupState::set_busy(false);
        });
    });
    HANDLE t = CreateThread(
        nullptr, 0,
        [](void* p) -> DWORD {
            auto* fn = static_cast<std::function<void()>*>(p);
            (*fn)();
            delete fn;
            return 0;
        },
        job, 0, nullptr);
    if (t) {
        CloseHandle(t);
        return;
    }
    const DWORD err = GetLastError();
    delete job;
    const std::wstring why = L"Windows gave no thread for the work (" + error_text(err) + L"): nothing was changed.";
    say(why);
    ui::SetupState::set_result(narrow(why));
    ui::SetupState::set_failed(true);
    ui::SetupState::set_busy(false);
}

} // namespace

void start()
{
    // HKCU is the desktop user's, before anything reads or writes it.
    ops::UseShellUsersHive([](const std::wstring& line) { g_log.push_back(narrow(line)); });
    // The crash guard (winzee_loader.dll) keeping winzee out of Explorer:
    // said here, where someone looking for why winzee stopped comes. A
    // reinstall clears it (registry.h Register).
    if (const DWORD boots = wz::ReadRegDword(wz::kRegBootCount, 0); boots >= wz::kCrashGuardLimit)
        g_log.push_back(narrow(L"Winzee's crash guard has kept it out of Explorer (" + std::to_wstring(boots) +
                               L" Explorer starts in a row ended within a minute). Reinstalling turns it on again."));
    ui::SetupState::set_log(g_log);
    // The window closed (its X, Alt+F4) while an install or uninstall runs:
    // kept up until it is done. Closing ended the process, and the work's
    // thread with it, mid-step -- Explorer taken out, the DLLs moved aside
    // and the new ones not yet in. The guard says "hide"
    // only while busy, and the window is shown again at once.
    dil::app_window::set_close_hides(true);
    dil::app_window::set_close_hides_guard([]() -> bool {
        if (!ui::SetupState::busy())
            return false;   // a real close
        dil::post([] { dil::app_window::show(); });
        say(L"Winzee Setup can be closed once this is done.");
        return true;
    });
    g_pack = read_pack(own_path());
    if (!g_pack.error.empty())
        g_log.push_back(narrow(L"The files packed in Winzee Setup can't be read: " + g_pack.error + L"."));
    ui::SetupState::set_log(g_log);
    publish_pack();
    g_found = probe();
    publish(g_found);
}

void install()
{
    const char* task = g_found.relation == 1 ? "Upgrading" : g_found.relation == 2 ? "Reinstalling" : "Installing";
    run(task, [](Job& j, const Found& f) { return do_install(j, f); });
}

void uninstall(bool remove_data)
{
    run("Uninstalling", [remove_data](Job& j, const Found& f) { return do_uninstall(j, f, remove_data); });
}

void open_folder()
{
    ShellExecuteW(nullptr, L"open", no_slash(g_found.install_dir).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void close() { dil::app_window::quit(); }

} // namespace setup
} // namespace wz
