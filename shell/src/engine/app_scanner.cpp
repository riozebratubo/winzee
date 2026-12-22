#include "src/engine/app_scanner.h"

#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propkey.h>   // PKEY_AppUserModel_ID (read_link)
#include <propsys.h>
#include <msi.h>        // MsiGetShortcutTarget, MsiGetComponentPath (shortcut_program)

#include <algorithm>
#include <cstddef>   // std::ptrdiff_t
#include <string>
#include <unordered_map>

#pragma comment(lib, "msi.lib")

namespace wz {
namespace engine {

std::wstring shortcut_program(IShellLinkW* link, const std::wstring& lnk)
{
    if (!link)
        return {};
    // Advertised: the shortcut names a product and component, not a file.
    IShellLinkDataList* data  = nullptr;
    DWORD               flags = 0;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&data))) && data)
    {
        if (FAILED(data->GetFlags(&flags)))
            flags = 0;
        data->Release();
    }
    if (flags & SLDF_HAS_DARWINID)
    {
        wchar_t product[39] = {}, feature[MAX_FEATURE_CHARS + 1] = {}, component[39] = {};
        if (::MsiGetShortcutTargetW(lnk.c_str(), product, feature, component) == ERROR_SUCCESS && component[0])
        {
            // At any length: a path past MAX_PATH answers INSTALLSTATE_MOREDATA
            // with the length it needs (less its null), and was taken for none.
            std::wstring path(MAX_PATH, L'\0');
            DWORD        n  = (DWORD)path.size();
            INSTALLSTATE st = ::MsiGetComponentPathW(product, component, path.data(), &n);
            if (st == INSTALLSTATE_MOREDATA)
            {
                path.assign((size_t)n + 1, L'\0');
                n  = (DWORD)path.size();
                st = ::MsiGetComponentPathW(product, component, path.data(), &n);
            }
            if ((st == INSTALLSTATE_LOCAL || st == INSTALLSTATE_SOURCE) && path[0])
            {
                path.resize(wcsnlen(path.c_str(), path.size()));
                return path;
            }
        }
        return {};   // its GetPath is the icon's file, which starts nothing
    }
    wchar_t target[1024] = {};   // INFOTIPSIZE: a long path whole (cut at MAX_PATH before)
    if (SUCCEEDED(link->GetPath(target, 1024, nullptr, 0)) && target[0])
        return target;
    return {};
}

namespace {

std::string narrow(const std::wstring& w)
{
    if (w.empty())
        return {};
    int         n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring known_folder(REFKNOWNFOLDERID id)
{
    PWSTR        p = nullptr;
    std::wstring out;
    if (SUCCEEDED(::SHGetKnownFolderPath(id, 0, nullptr, &p)) && p)
        out = p;
    ::CoTaskMemFree(p);
    return out;
}

int64_t ticks(const FILETIME& ft) { return (int64_t)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime); }

// A shortcut's program (its target, environment strings expanded) and its
// AppUserModelID, for apps::start_menu_entry: a window's "Pin" finds its
// app's shortcut by them. Before, neither was read -- `target`
// stayed empty, and every unpackaged app was pinned as its bare exe, without
// the shortcut's arguments, name and icon. COM is up (the scan's thread).
void read_link(const std::wstring& lnk, wz::db::App& a)
{
    IShellLinkW* link = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link)
        return;
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))) && file)
    {
        if (SUCCEEDED(file->Load(lnk.c_str(), STGM_READ)))
        {
            a.target = narrow(shortcut_program(link, lnk));   // an MSI-advertised one's real program too
            // Its arguments: with some, it is not its program's plain start
            // (apps::start_menu_entry passes it over).
            wchar_t args[1024] = {};   // INFOTIPSIZE, the most a shortcut holds
            if (SUCCEEDED(link->GetArguments(args, 1024)) && args[0])
                a.args = narrow(args);
            IPropertyStore* props = nullptr;
            if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&props))) && props)
            {
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(props->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
                    a.aumid = narrow(pv.pwszVal);
                PropVariantClear(&pv);
                props->Release();
            }
        }
        file->Release();
    }
    link->Release();
}

// The last scan's shortcuts, by path: one unchanged since (the same write
// time) is taken from here instead of being read again.
using Known = std::unordered_map<std::string, const wz::db::App*>;

// winzoo's EnumerateLnkFiles: every .lnk and .url below `dir`, `folder` its path from
// the Programs root ("Accessories\System Tools").
void walk(const std::wstring& dir, const std::wstring& folder, int64_t pass, std::vector<wz::db::App>& out,
          const Known& known)
{
    // No folder (SHGetKnownFolderPath failed): "\*" would be the current
    // drive's root, walked whole.
    if (dir.empty())
        return;
    WIN32_FIND_DATAW fd{};
    HANDLE           h = ::FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do
    {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..") &&
                !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                walk(dir + L"\\" + fd.cFileName, folder.empty() ? fd.cFileName : folder + L"\\" + fd.cFileName,
                     pass, out, known);
            continue;
        }
        // Shortcuts (.lnk) and Internet shortcuts (.url): Steam's and Epic's
        // games are .url files ("steam://rungameid/..."), as are many
        // installers' documentation links; Windows' All apps lists both, and
        // the .url ones were missing here. A .url opens
        // as any file does (pins::launch's ShellExecute) and its icon is the
        // shell's; it has no program, arguments or AppUserModelID to read.
        size_t     len = wcslen(fd.cFileName);
        const bool lnk = len > 4 && _wcsicmp(fd.cFileName + len - 4, L".lnk") == 0;
        const bool url = len > 4 && _wcsicmp(fd.cFileName + len - 4, L".url") == 0;
        if (!lnk && !url)
            continue;
        wz::db::App a;
        a.path   = narrow(dir + L"\\" + fd.cFileName);
        a.name   = narrow(std::wstring(fd.cFileName, len - 4));
        a.folder = narrow(folder);
        a.mtime  = ticks(fd.ftLastWriteTime);
        a.scan   = pass;
        if (auto k = known.find(a.path); k != known.end() && k->second->mtime == a.mtime)
        {
            // Unchanged since the last scan: what it said then.
            a.target = k->second->target;
            a.args   = k->second->args;
            a.aumid  = k->second->aumid;
        }
        else if (lnk)
            read_link(dir + L"\\" + fd.cFileName, a);
        out.push_back(std::move(a));
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
}

// The packaged apps: shell:AppsFolder items whose parsing name is an AUMID
// ("Microsoft.WindowsCalculator_8wekyb3d8bbwe!App"). The rest of that folder
// is the shortcuts walk() already found. False when the folder could not be
// read to its end (S_FALSE is the end; an error is not).
bool packaged(int64_t pass, std::vector<wz::db::App>& out)
{
    IShellItem* folder = nullptr;
    if (FAILED(::SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder))))
        return false;
    bool             whole = false;
    IEnumShellItems* items = nullptr;
    if (SUCCEEDED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items))))
    {
        IShellItem* it = nullptr;
        HRESULT     hr = S_OK;
        while ((hr = items->Next(1, &it, nullptr)) == S_OK)
        {
            PWSTR parsing = nullptr, name = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &parsing)) && parsing &&
                wcschr(parsing, L'!') && SUCCEEDED(it->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && name)
            {
                wz::db::App a;
                a.aumid = narrow(parsing);
                a.path  = "shell:AppsFolder\\" + a.aumid;
                a.name  = narrow(name);
                a.scan  = pass;
                out.push_back(std::move(a));
            }
            ::CoTaskMemFree(parsing);
            ::CoTaskMemFree(name);
            it->Release();
        }
        whole = SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_NO_MORE_ITEMS);
        items->Release();
    }
    folder->Release();
    return whole;
}

// Lower case as the file system compares names, not ASCII alone: the same
// shortcut in the user's and the common Programs folder with a name such as
// "Éditeur" / "ÉDITEUR" was kept twice. ASCII text, nearly
// every name, is done in place.
std::string lower(std::string s)
{
    bool ascii = true;
    for (char& c : s)
    {
        if ((unsigned char)c >= 0x80)
            ascii = false;
        else if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    }
    if (ascii)
        return s;
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0)
        return s;
    std::wstring w((size_t)n, L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    ::CharLowerBuffW(w.data(), (DWORD)w.size());
    return narrow(w);
}

} // namespace

std::vector<wz::db::App> scan_apps(int64_t pass, const std::vector<wz::db::App>& previous, bool packages,
                                   bool* packages_missed)
{
    static const std::string kApps = "shell:AppsFolder\\";
    auto is_packaged = [](const wz::db::App& a) { return a.path.compare(0, kApps.size(), kApps) == 0; };
    Known known;
    for (const auto& a : previous)
        if (!is_packaged(a))
            known.emplace(a.path, &a);
    std::vector<wz::db::App> apps;
    apps.reserve(400);
    walk(known_folder(FOLDERID_Programs), L"", pass, apps, known);
    walk(known_folder(FOLDERID_CommonPrograms), L"", pass, apps, known);

    // The same folder + name from both roots: once (the user's, found first).
    // Of the same kind only: a shortcut and an Internet shortcut of one name
    // in one folder ("Game.lnk", "Game.url") are two entries -- the second
    // was dropped as the first's copy.
    // Each app's key made once (its folder, name and kind, lower case, a
    // character no name holds between them): the sort lower-cased both sides'
    // strings in every comparison.
    auto kind = [](const wz::db::App& a) {
        return a.path.size() > 4 ? lower(a.path.substr(a.path.size() - 4)) : std::string();
    };
    struct Keyed
    {
        std::string key;
        wz::db::App app;
    };
    std::vector<Keyed> keyed;
    keyed.reserve(apps.size());
    for (auto& a : apps)
    {
        std::string key = lower(a.folder) + '\x01' + lower(a.name) + '\x01' + kind(a);
        keyed.push_back(Keyed{ std::move(key), std::move(a) });
    }
    std::stable_sort(keyed.begin(), keyed.end(), [](const Keyed& a, const Keyed& b) { return a.key < b.key; });
    keyed.erase(std::unique(keyed.begin(), keyed.end(), [](const Keyed& a, const Keyed& b) { return a.key == b.key; }),
                keyed.end());
    apps.clear();
    for (auto& k : keyed)
        apps.push_back(std::move(k.app));

    // The packaged apps: asked of the Apps folder, or -- no package came or
    // went (and the last scan had them) -- as the last scan found them.
    bool had = false;
    for (const auto& a : previous)
        if (is_packaged(a))
        {
            had = true;
            break;
        }
    // Asked and none found, when the last scan had some: the Apps folder did
    // not answer (Explorer just restarted, its COM call failed) -- Windows
    // always has packaged apps. Taken as it came, every one of them left the
    // menu and winzee.db until a package was next installed.
    // ...and so for one that stopped answering part way: the apps after that
    // were taken for uninstalled. With no scan before
    // to fall back on, what it gave is kept, and it is asked again.
    const size_t before = apps.size();
    bool         whole  = true;
    if (packages || !had)
        whole = packaged(pass, apps) && apps.size() > before;
    if (!whole && had)
        apps.erase(apps.begin() + (std::ptrdiff_t)before, apps.end());
    if (packages_missed)
        *packages_missed = !whole;
    if (!whole && had)
        dil::log_warning("winzee", "apps: the Apps folder did not list its packaged apps: the last scan's are kept");
    if (had && apps.size() == before)
        for (const auto& a : previous)
            if (is_packaged(a))
            {
                wz::db::App p = a;
                p.scan        = pass;
                apps.push_back(std::move(p));
            }
    return apps;
}

} // namespace engine
} // namespace wz
