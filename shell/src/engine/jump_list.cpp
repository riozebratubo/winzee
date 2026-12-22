// Winzoo's JumpList.cpp, copied:
// the app's jump list -- its tasks, pinned and recent items -- read from the
// shell's destination files and the document lists API. Changed here: the
// namespace; UNICODE defined for this file (the shell builds without it, and
// Winzoo's code calls the wide API by its plain names); and the lookup at the
// end of the file, Winzee's own: an app's files found by its AppID's hash,
// Winzoo's search kept as the fallback (ScanForJumpListItems).
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX   // std::min below, not windows.h's macro (tools/jumpprobe builds without it)
#endif
#include "src/engine/jump_list.h"
#include "src/engine/path_util.h"
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shobjidl_core.h>
#include <propkey.h>
#include <propsys.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <appmodel.h>   // GetApplicationUserModelId (Winzee)
#include <objidl.h>
#include <algorithm>
#include <cctype>
#include <functional>   // std::boyer_moore_horspool_searcher
#include <iterator>     // std::make_move_iterator

using Microsoft::WRL::ComPtr;

namespace wz {
namespace engine {


// CLSID for ApplicationDocumentLists
static const CLSID CLSID_AppDocLists =
    { 0x86c14003, 0x4d6b, 0x4ef3, { 0xa7, 0xb4, 0x05, 0x06, 0x66, 0x3b, 0x2e, 0x68 } };

// --------------------------------------------------------------------------
// AUMID discovery strategies
// --------------------------------------------------------------------------

// Strategy 1: Read AUMID from the window's property store
static std::wstring GetAumidFromWindow(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd))
        return {};

    ComPtr<IPropertyStore> store;
    HRESULT hr = SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store));
    if (FAILED(hr) || !store)
        return {};

    PROPVARIANT pv;
    PropVariantInit(&pv);
    hr = store->GetValue(PKEY_AppUserModel_ID, &pv);
    if (FAILED(hr) || pv.vt != VT_LPWSTR || !pv.pwszVal) {
        PropVariantClear(&pv);
        return {};
    }

    std::wstring appId(pv.pwszVal);
    PropVariantClear(&pv);
    return appId;
}

// Strategy 2: Read AUMID from a .lnk shortcut's property store
static std::wstring GetAumidFromShortcut(const std::wstring& lnkPath)
{
    ComPtr<IShellLinkW> link;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
    if (FAILED(hr)) return {};

    ComPtr<IPersistFile> pf;
    hr = link.As(&pf);
    if (FAILED(hr)) return {};

    hr = pf->Load(lnkPath.c_str(), STGM_READ);
    if (FAILED(hr)) return {};

    ComPtr<IPropertyStore> store;
    hr = link.As(&store);
    if (FAILED(hr) || !store) return {};

    PROPVARIANT pv;
    PropVariantInit(&pv);
    hr = store->GetValue(PKEY_AppUserModel_ID, &pv);
    if (FAILED(hr) || pv.vt != VT_LPWSTR || !pv.pwszVal) {
        PropVariantClear(&pv);
        return {};
    }

    std::wstring appId(pv.pwszVal);
    PropVariantClear(&pv);
    return appId;
}

// Strategy 3: Search Start Menu shortcuts for one targeting the exe
static std::wstring FindShortcutForExe(const std::wstring& exePath)
{
    std::wstring dirs[] = { GetKnownFolder(FOLDERID_Programs),
                            GetKnownFolder(FOLDERID_CommonPrograms) };
    int shortcutsChecked = 0;
    constexpr int kMaxShortcuts = 150; // Limit to avoid UI lag on right-click

    for (const auto& dir : dirs) {
        if (dir.empty()) continue;

        std::vector<std::wstring> dirsToScan = { dir };

        while (!dirsToScan.empty() && shortcutsChecked < kMaxShortcuts) {
            std::wstring current = dirsToScan.back();
            dirsToScan.pop_back();

            WIN32_FIND_DATAW fd;
            std::wstring pattern = current + L"\\*";
            HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
            if (hFind == INVALID_HANDLE_VALUE) continue;

            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    // Winzee: links and junctions not followed, as the app
                    // scan's walk: a loop of them held no shortcut to count
                    // against kMaxShortcuts, and the walk never ended.
                    if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0 &&
                        !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                        dirsToScan.push_back(current + L"\\" + fd.cFileName);
                    continue;
                }

                const wchar_t* ext = PathFindExtensionW(fd.cFileName);
                if (_wcsicmp(ext, L".lnk") != 0) continue;

                if (++shortcutsChecked > kMaxShortcuts) break;

                std::wstring lnkPath = current + L"\\" + fd.cFileName;

                ComPtr<IShellLinkW> link;
                if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr,
                                           CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
                    continue;
                ComPtr<IPersistFile> pf;
                if (FAILED(link.As(&pf))) continue;
                if (FAILED(pf->Load(lnkPath.c_str(), STGM_READ))) continue;

                wchar_t target[1024] = {};   // Winzee: a long path whole (ExtractFromShellLink)
                if (SUCCEEDED(link->GetPath(target, 1024, nullptr, 0)) && target[0]) {
                    if (_wcsicmp(target, exePath.c_str()) == 0) {
                        FindClose(hFind);
                        return lnkPath;
                    }
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
    }
    return {};
}

// --------------------------------------------------------------------------
// AutomaticDestinations-ms file reader (OLE Structured Storage)
// --------------------------------------------------------------------------
// System.AppUserModel.ActivationContext (not in every SDK's propkey.h; its
// key as tools\jumpprobe -props printed it).
static const PROPERTYKEY kPKEY_ActivationContext = {
    { 0x9F4C2855, 0x9F79, 0x4B39, { 0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3 } }, 20 };

// Winzee: an indirect string ("@dll,-id", "@{package?ms-resource://...}",
// "ms-resource:key") as its text, for a jump list's titles and section names
// (only section names were, and only when they needed no
// package). A bare "ms-resource:" resolves only with its package named: it
// is found from `appId` (a packaged app's "Family!App"). Unresolved, the
// resource's last name ("ms-resource:RecentFiles" -> "RecentFiles"), never
// the raw string; anything not indirect is kept as it is.
static std::wstring PackageFullNameOf(const std::wstring& appId)
{
    const size_t bang = appId.find(L'!');
    if (bang == std::wstring::npos || bang == 0)
        return {};
    const std::wstring family = appId.substr(0, bang);
    UINT32 count = 0, length = 0;
    if (GetPackagesByPackageFamily(family.c_str(), &count, nullptr, &length, nullptr) != ERROR_INSUFFICIENT_BUFFER ||
        count == 0 || length == 0)
        return {};
    std::vector<PWSTR>   names(count);
    std::vector<wchar_t> buffer(length);
    if (GetPackagesByPackageFamily(family.c_str(), &count, names.data(), &length, buffer.data()) != ERROR_SUCCESS ||
        count == 0 || !names[0])
        return {};
    return names[0];
}

static void ResolveIndirect(std::wstring& text, const std::wstring& appId)
{
    constexpr wchar_t kRes[]  = L"ms-resource:";
    constexpr size_t  kResLen = _countof(kRes) - 1;
    const bool        res     = _wcsnicmp(text.c_str(), kRes, kResLen) == 0;
    // Indirect only as Windows writes one: "@{...}" or "@file,-id" (also
    // "@file,id"). Any '@' was taken: a task "@alice" or a section "@work"
    // that did not load was emptied.
    // The id after the last comma, digits alone: any comma was taken, and a
    // recent item "@Team, General" that did not load was emptied too.
    auto ends_in_id = [&] {
        const size_t comma = text.rfind(L',');
        if (comma == std::wstring::npos || comma < 2)
            return false;
        size_t k = comma + 1;
        if (k < text.size() && text[k] == L'-')
            ++k;
        if (k >= text.size())
            return false;
        for (; k < text.size(); ++k)
            if (text[k] < L'0' || text[k] > L'9')
                return false;
        return true;
    };
    const bool at = !text.empty() && text[0] == L'@' &&
                    ((text.rfind(L"@{", 0) == 0 && text.back() == L'}') || ends_in_id());
    if (text.empty() || (!at && !res))
        return;
    auto load = [](const std::wstring& source, std::wstring& out) {
        wchar_t buf[512] = {};
        if (SUCCEEDED(SHLoadIndirectString(source.c_str(), buf, _countof(buf), nullptr)) && buf[0]) {
            out = buf;
            return true;
        }
        return false;
    };
    std::wstring out;
    // A bare "ms-resource:" is not loaded as it is: SHLoadIndirectString
    // copies a string that is not indirect to its output and succeeds, so
    // the raw "ms-resource:..." came back as its text and the package and
    // last-name fallbacks below were never reached (found by
    // tests/test_jump_list.cpp resolve_indirect).
    if (!res && load(text, out)) {
        text = out;
        return;
    }
    if (res) {
        // "@{FullName?ms-resource://Name/...}": the package's name is its
        // family's less the publisher hash.
        const std::wstring full = PackageFullNameOf(appId);
        if (!full.empty()) {
            const std::wstring family = appId.substr(0, appId.find(L'!'));
            const size_t       us     = family.rfind(L'_');
            const std::wstring name   = us == std::wstring::npos ? family : family.substr(0, us);
            const std::wstring key    = text.substr(kResLen);
            std::wstring       uri;
            if (key.rfind(L"//", 0) == 0)
                uri = text;                                           // ms-resource://Name/...
            else if (!key.empty() && key[0] == L'/')
                uri = L"ms-resource://" + name + key;                 // ms-resource:///Resources/x
            else
                uri = L"ms-resource://" + name + L"/resources/" + key;   // ms-resource:x
            if (load(L"@{" + full + L"?" + uri + L"}", out)) {
                text = out;
                return;
            }
        }
        const size_t cut = text.find_last_of(L"/:");
        text = text.substr(cut + 1);
        return;
    }
    // "@dll,-id" or "@{...}" that did not load: shown as nothing rather than
    // as itself (the caller falls back to the description or the file name).
    text.clear();
}

// `task`: the link is a task of the app's own (a CustomDestinations file's
// tasks): only then may a link with no path at all be a packaged app's task.
// `appId`: the app's, for an indirect title that needs its package.
static void ExtractFromShellLink(IShellLinkW* link, JumpListItem& item, bool task = false,
                                 const std::wstring& appId = {})
{
    // Winzee: up to INFOTIPSIZE (1024) for the path and the folder too, as the
    // arguments below: a recent file or a task's program deep in a long
    // folder came back cut at MAX_PATH and opened nothing.
    wchar_t buf[1024] = {};

    if (SUCCEEDED(link->GetPath(buf, 1024, nullptr, 0)) && buf[0])
        item.path = buf;

    // Up to INFOTIPSIZE (1024), the most a shortcut holds: cut at MAX_PATH, a
    // task with long arguments (an editor's remote folder) started broken.
    wchar_t args[1024] = {};
    if (SUCCEEDED(link->GetArguments(args, 1024)) && args[0])
        item.arguments = args;

    buf[0] = L'\0';
    if (SUCCEEDED(link->GetWorkingDirectory(buf, 1024)) && buf[0]) {
        item.workingDir = buf;
        // Winzee: its variables put in. The link keeps the folder as written
        // ("%HOMEDRIVE%%HOMEPATH%", Windows PowerShell's), GetWorkingDirectory
        // gives it so, and ShellExecuteEx takes it as it is: no such folder,
        // and the task started in the shell's own.
        wchar_t     full[2048];
        const DWORD n = ExpandEnvironmentStringsW(buf, full, _countof(full));
        if (n && n <= _countof(full))
            item.workingDir = full;
    }

    // Winzee: only what a link may say (normal, maximized, minimized). Anything
    // else -- 0, from a link written without one, is SW_HIDE -- went to
    // ShellExecuteEx as it was (jumps.cpp open), and the task's app started
    // with its window hidden. Normal then (the item's default).
    int showCmd = 0;
    if (SUCCEEDED(link->GetShowCmd(&showCmd)) &&
        (showCmd == SW_SHOWNORMAL || showCmd == SW_SHOWMAXIMIZED || showCmd == SW_SHOWMINNOACTIVE))
        item.showCmd = showCmd;

    // Winzee: "Run as administrator" is a flag of the link, not in its path
    // or arguments -- left out, such a task started at the user's level.
    {
        ComPtr<IShellLinkDataList> data;
        DWORD flags = 0;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&data))) && data && SUCCEEDED(data->GetFlags(&flags)))
            item.runAs = (flags & SLDF_RUNAS_USER) != 0;
    }

    // Display name: prefer PKEY_Title (concise jump list label), fallback to Description
    // The link's own AppUserModelID, else the app's: what an indirect title
    // or description is loaded with (the description used the app's alone).
    std::wstring ownId = appId;
    {
        ComPtr<IPropertyStore> ps;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&ps))) && ps) {
            // A string property, as an LPWSTR or a BSTR (Winzee: a packaged
            // app's task keeps its title as a BSTR -- Snipping Tool's were
            // named by their AppID, tools\jumpprobe -props).
            auto text = [&](const PROPERTYKEY& key) {
                std::wstring out;
                PROPVARIANT  pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(ps->GetValue(key, &pv))) {
                    if (pv.vt == VT_LPWSTR && pv.pwszVal)
                        out = pv.pwszVal;
                    else if (pv.vt == VT_BSTR && pv.bstrVal)
                        out = pv.bstrVal;
                }
                PropVariantClear(&pv);
                return out;
            };
            const std::wstring id = text(PKEY_AppUserModel_ID);
            if (!id.empty())
                ownId = id;
            item.displayName = text(PKEY_Title);
            ResolveIndirect(item.displayName, ownId);
            // Winzee: a packaged app's task points at no program -- its path
            // is made up, the desktop's folder and the AppID as a file name: it
            // is activated by its AppID, with the arguments the link keeps as
            // a property (GetArguments gives none). Told by the name, not by
            // asking the file system (a recent file on a share that is gone
            // would stall the menu). No path at all counts only for a task: a
            // recent item outside the file system (a URL) has none either, and
            // was started as the app alone.
            const bool made_up = !item.path.empty() && _wcsicmp(PathFindFileNameW(item.path.c_str()), id.c_str()) == 0;
            if (!id.empty() && (made_up || (task && item.path.empty()))) {
                item.appId = id;
                if (item.arguments.empty())
                    item.arguments = text(PKEY_Link_Arguments);
                if (item.arguments.empty())
                    item.arguments = text(kPKEY_ActivationContext);
                item.path.clear();
            }
        }
    }

    if (item.displayName.empty()) {
        // Up to INFOTIPSIZE, as the arguments (a description may be longer
        // than MAX_PATH; it was cut there).
        wchar_t desc[1024] = {};
        if (SUCCEEDED(link->GetDescription(desc, 1024)) && desc[0]) {
            item.displayName = desc;
            ResolveIndirect(item.displayName, ownId);
        }
    }

    // Fall back to file name from path
    if (item.displayName.empty() && !item.path.empty()) {
        const wchar_t* fname = PathFindFileNameW(item.path.c_str());
        if (fname)
            item.displayName = fname;
    }

    // Winzee: a link to something outside the file system (a web address, a
    // Control Panel page) has no path, only an ID list: the shell's own name
    // for it, which ShellExecuteEx opens. Listed with no path, a click on it
    // did nothing (jumps.cpp open). Only a link with a name: one with nothing
    // in it is a separator between tasks, and stays one.
    if (item.path.empty() && item.appId.empty() && !item.displayName.empty()) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(link->GetIDList(&pidl)) && pidl && !ILIsEmpty(pidl)) {
            PWSTR name = nullptr;
            if (SUCCEEDED(SHGetNameFromIDList(pidl, SIGDN_DESKTOPABSOLUTEPARSING, &name)) && name)
                item.path = name;
            CoTaskMemFree(name);
        }
        CoTaskMemFree(pidl);
    }
}

// Winzee: a shell item's path, or -- outside the file system (a web address)
// -- the shell's own name for it, as GetExplorerPinnedItems takes one.
static std::wstring PathOfShellItem(IShellItem* item)
{
    for (const SIGDN form : { SIGDN_FILESYSPATH, SIGDN_DESKTOPABSOLUTEPARSING }) {
        LPWSTR            path = nullptr;
        std::wstring      out;
        if (SUCCEEDED(item->GetDisplayName(form, &path)) && path)
            out = path;
        CoTaskMemFree(path);
        if (!out.empty())
            return out;
    }
    return {};
}

// Winzee: the DestList stream of an AutomaticDestinations file -- its entries
// in order of use, each with the number of the stream holding its link (its
// name in hex), whether the user pinned it in the jump list (pin >= 0, the
// place among the pins) and its path. Layout from version 2 on (Windows 10
// and 11), as tools\destlist-probe.py reads it (version 6 on this machine): a 32-byte
// header (version, count, pinned count, ...), then
// per entry 0x58 its stream number, 0x64 its last use (FILETIME), 0x6C its
// pin, 0x80 its path's length in characters, 0x82 the path, 4 bytes more.
// False for anything else (version 1, or not ending where it says): the
// caller goes by the streams' own order then.
struct DestEntry {
    DWORD        stream = 0;
    int          pin    = -1;
    ULONGLONG    last   = 0;
    std::wstring path;
};

static bool ReadDestList(IStorage* stg, std::vector<DestEntry>& out)
{
    ComPtr<IStream> dl;
    if (FAILED(stg->OpenStream(L"DestList", nullptr, STGM_READ | STGM_SHARE_EXCLUSIVE, 0, &dl)) || !dl)
        return false;
    STATSTG st = {};
    if (FAILED(dl->Stat(&st, STATFLAG_NONAME)) || st.cbSize.QuadPart < 32 || st.cbSize.QuadPart > 16 * 1024 * 1024)
        return false;
    std::vector<BYTE> d(static_cast<size_t>(st.cbSize.QuadPart));
    ULONG got = 0;
    if (FAILED(dl->Read(d.data(), static_cast<ULONG>(d.size()), &got)) || got != d.size())
        return false;
    auto u16 = [&](size_t at) { WORD v; memcpy(&v, d.data() + at, 2); return v; };
    auto u32 = [&](size_t at) { DWORD v; memcpy(&v, d.data() + at, 4); return v; };
    auto u64 = [&](size_t at) { ULONGLONG v; memcpy(&v, d.data() + at, 8); return v; };
    const DWORD version = u32(0), count = u32(4);
    if (version < 2 || count > 100000)
        return false;
    size_t pos = 32;
    for (DWORD i = 0; i < count; ++i) {
        if (pos + 0x82 > d.size())
            return false;
        DestEntry e;
        e.stream          = u32(pos + 0x58);
        e.last            = u64(pos + 0x64);
        e.pin             = static_cast<int>(u32(pos + 0x6C));
        const size_t len  = u16(pos + 0x80);
        if (pos + 0x82 + len * 2 + 4 > d.size())
            return false;
        e.path.assign(reinterpret_cast<const wchar_t*>(d.data() + pos + 0x82), len);
        pos += 0x82 + len * 2 + 4;
        out.push_back(std::move(e));
    }
    return pos == d.size();
}

// One DestList entry as a menu item: its link from its own stream (Windows
// 10's files), else -- Windows 11 keeps no such streams -- its path.
static bool DestItem(IStorage* stg, const DestEntry& e, JumpListItem& item)
{
    wchar_t name[16];
    swprintf_s(name, L"%x", e.stream);
    ComPtr<IStream> stream;
    if (SUCCEEDED(stg->OpenStream(name, nullptr, STGM_READ | STGM_SHARE_EXCLUSIVE, 0, &stream)) && stream) {
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistStream> ps;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
            SUCCEEDED(link.As(&ps)) && SUCCEEDED(ps->Load(stream.Get()))) {
            ExtractFromShellLink(link.Get(), item);
            if (item.displayName.empty())
                item.displayName = item.path;
            return !item.displayName.empty();
        }
    }
    if (e.path.empty())
        return false;
    item.path = e.path;
    // "knownfolder:{...}" (a pinned Documents) by the shell's name for it;
    // anything else by its file's name (a drive, "C:\", by itself).
    if (_wcsnicmp(e.path.c_str(), L"knownfolder:", 12) == 0) {
        ComPtr<IShellItem> si;
        if (SUCCEEDED(SHCreateItemFromParsingName(e.path.c_str(), nullptr, IID_PPV_ARGS(&si))) && si) {
            LPWSTR n = nullptr;
            if (SUCCEEDED(si->GetDisplayName(SIGDN_NORMALDISPLAY, &n)) && n) {
                item.displayName = n;
                CoTaskMemFree(n);
            }
            LPWSTR p = nullptr;
            if (SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                item.path = p;
                CoTaskMemFree(p);
            }
        }
        item.isFolder = true;
    }
    if (item.displayName.empty()) {
        const wchar_t* fn = PathFindFileNameW(item.path.c_str());
        item.displayName  = fn && *fn ? fn : item.path;
    }
    return true;
}

// Winzee: an AutomaticDestinations file, opened and its DestList parsed once
// for one read of a list -- its recent items, its pinned ones and the
// fallback each opened the storage and parsed it again.
// Opened at the first need (OpenAutoFile), let go as the read ends.
struct AutoFile {
    ComPtr<IStorage>       stg;
    std::vector<DestEntry> entries;
    bool                   destList = false;   // entries are DestList's
    bool                   tried    = false;   // OpenAutoFile has run
};

// Winzee: a compound file opened to read. Held open for writing just then (the
// shell adding to the list): opened transacted, as it was last saved -- the
// one way a file others may write is let be read. It gave no recent nor pinned
// items at all for that menu. Null when neither does.
static ComPtr<IStorage> OpenToRead(const std::wstring& filePath)
{
    ComPtr<IStorage> stg;
    if (FAILED(StgOpenStorage(filePath.c_str(), nullptr, STGM_READ | STGM_SHARE_DENY_WRITE, nullptr, 0,
                              stg.ReleaseAndGetAddressOf())) &&
        FAILED(StgOpenStorage(filePath.c_str(), nullptr, STGM_READ | STGM_TRANSACTED | STGM_SHARE_DENY_NONE, nullptr, 0,
                              stg.ReleaseAndGetAddressOf())))
        stg.Reset();
    return stg;
}

static bool OpenAutoFile(const std::wstring& filePath, AutoFile& f)
{
    if (!f.tried) {
        f.tried = true;
        f.stg   = OpenToRead(filePath);
        if (f.stg) {
            f.destList = ReadDestList(f.stg.Get(), f.entries);
            if (!f.destList)
                f.entries.clear();   // a layout it did not end as said: none of it
        }
    }
    return f.stg != nullptr;
}

// Winzee: the items the user pinned in an app's jump list (its
// AutomaticDestinations file's DestList), in their pinned order; Windows'
// own taskbar shows them as "Pinned", above the recent ones. None were shown.
static std::vector<JumpListItem> ReadPinnedDestinations(AutoFile& f, int maxItems)
{
    std::vector<JumpListItem> out;
    if (!f.stg || !f.destList)
        return out;
    std::vector<const DestEntry*> pinned;
    for (const auto& e : f.entries)
        if (e.pin >= 0)
            pinned.push_back(&e);
    std::stable_sort(pinned.begin(), pinned.end(), [](const DestEntry* a, const DestEntry* b) { return a->pin < b->pin; });
    for (const DestEntry* e : pinned) {
        if (static_cast<int>(out.size()) >= maxItems)
            break;
        JumpListItem item;
        if (!DestItem(f.stg.Get(), *e, item))
            continue;
        item.category = L"Pinned";
        item.section  = -1;   // its own heading, before any of the list's sections
        out.push_back(std::move(item));
    }
    return out;
}

static std::vector<JumpListItem> ReadAutoDestinations(AutoFile& f, int maxItems)
{
    std::vector<JumpListItem> results;
    if (!f.stg)
        return results;
    IStorage* stg = f.stg.Get();
    HRESULT   hr  = S_OK;

    // Winzee: the recent items most recent first, as DestList lists their
    // uses (the pinned ones are ReadPinnedDestinations'). The streams'
    // enumeration below goes by their names ("1", "10", "2"...), not by use,
    // and cut at maxItems took whichever came first.
    {
        const std::vector<DestEntry>& entries = f.entries;
        if (f.destList) {
            std::vector<const DestEntry*> recent;
            for (const auto& e : entries)
                if (e.pin < 0)
                    recent.push_back(&e);
            std::stable_sort(recent.begin(), recent.end(),
                             [](const DestEntry* a, const DestEntry* b) { return a->last > b->last; });
            for (const DestEntry* e : recent) {
                if (static_cast<int>(results.size()) >= maxItems)
                    break;
                JumpListItem item;
                if (!DestItem(stg, *e, item))
                    continue;
                item.category = L"Recent";
                results.push_back(std::move(item));
            }
            return results;
        }
    }

    // Enumerate streams inside the storage.
    // Classic format (Win7/8/10): numbered streams ("0", "1", "2"...) each contain a shell link.
    // New format (Win11+): only DestList + DestListPropertyStore, no per-item streams.
    ComPtr<IEnumSTATSTG> enumStat;
    hr = stg->EnumElements(0, nullptr, 0, &enumStat);
    if (FAILED(hr) || !enumStat)
        return results;

    STATSTG stat;
    while (enumStat->Next(1, &stat, nullptr) == S_OK) {
        if (stat.type != STGTY_STREAM || !stat.pwcsName) {
            if (stat.pwcsName) CoTaskMemFree(stat.pwcsName);
            continue;
        }

        // Skip known metadata streams
        if (_wcsicmp(stat.pwcsName, L"DestList") == 0 ||
            _wcsicmp(stat.pwcsName, L"DestListPropertyStore") == 0) {
            CoTaskMemFree(stat.pwcsName);
            continue;
        }

        ComPtr<IStream> stream;
        hr = stg->OpenStream(stat.pwcsName, nullptr, STGM_READ | STGM_SHARE_EXCLUSIVE, 0, &stream);
        CoTaskMemFree(stat.pwcsName);

        if (FAILED(hr) || !stream) continue;

        // Load a shell link from the stream
        ComPtr<IShellLinkW> link;
        hr = CoCreateInstance(CLSID_ShellLink, nullptr,
                              CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
        if (FAILED(hr)) continue;

        ComPtr<IPersistStream> ps;
        hr = link.As(&ps);
        if (FAILED(hr)) continue;

        hr = ps->Load(stream.Get());
        if (FAILED(hr)) continue;

        JumpListItem item;
        ExtractFromShellLink(link.Get(), item);

        if (item.displayName.empty() && item.path.empty())
            continue;
        if (item.displayName.empty())
            item.displayName = item.path;
        // The app's recent files: "Recent", not the "Tasks" every item without
        // a category was given.
        item.category = L"Recent";

        results.push_back(std::move(item));
        if (static_cast<int>(results.size()) >= maxItems)
            break;
    }

    return results;
}

// By its path alone (Winzoo's search): opened for this read only.
static std::vector<JumpListItem> ReadAutoDestinations(const std::wstring& filePath, int maxItems)
{
    AutoFile f;
    return OpenAutoFile(filePath, f) ? ReadAutoDestinations(f, maxItems) : std::vector<JumpListItem>{};
}

// --------------------------------------------------------------------------
// CustomDestinations-ms file reader (binary format with serialized shell links)
// --------------------------------------------------------------------------
static std::vector<JumpListItem> ReadCustomDestinations(const std::wstring& filePath, int maxItems)
{
    std::vector<JumpListItem> results;

    HANDLE hFile = CreateFileW(filePath.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
    if (hFile == INVALID_HANDLE_VALUE)
        return results;

    LARGE_INTEGER fileSize;
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart < 24 || fileSize.QuadPart > 10 * 1024 * 1024) {
        CloseHandle(hFile);
        return results;
    }

    DWORD size = static_cast<DWORD>(fileSize.QuadPart);
    std::vector<BYTE> data(size);
    DWORD read = 0;
    if (!ReadFile(hFile, data.data(), size, &read, nullptr) || read != size) {
        CloseHandle(hFile);
        return results;
    }
    CloseHandle(hFile);

    // CustomDestinations format:
    // Repeated entries of shell links separated by category headers.
    // Each shell link can be found by scanning for the CLSID_ShellLink binary pattern
    // (the IPersistStream header starts with the CLSID).

    // Shell link serialization magic: the first 4 bytes of a serialized link are 0x0000004C
    // (the size of the SHELL_LINK_HEADER structure, which is always 0x4C = 76 bytes)
    // Followed by the CLSID {00021401-0000-0000-C000-000000000046}
    static const BYTE kLinkClsid[] = {
        0x01, 0x14, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46
    };

    // Winzee: one stream over the whole file, sought to each link, and the
    // 20-byte header found with a Boyer-Moore-Horspool search -- Winzoo copied
    // the rest of the file into a new HGLOBAL for every candidate (quadratic
    // in a file of up to 10 MB) and stepped through it a byte at a time.
    BYTE kHeader[20] = { 0x4C, 0x00, 0x00, 0x00 };
    memcpy(kHeader + 4, kLinkClsid, sizeof kLinkClsid);
    const std::boyer_moore_horspool_searcher find_header(kHeader, kHeader + sizeof kHeader);

    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(data.data(), size));
    if (!stream)
        return results;

    DWORD pos = 0;
    while (pos + 20 < size && static_cast<int>(results.size()) < maxItems) {
        // The next link header (its size field, 0x4C, and CLSID_ShellLink).
        const BYTE* at = std::search(data.data() + pos, data.data() + size, find_header);
        if (at == data.data() + size)
            break;
        pos = static_cast<DWORD>(at - data.data());

        LARGE_INTEGER to = {};
        to.QuadPart = pos;
        if (FAILED(stream->Seek(to, STREAM_SEEK_SET, nullptr))) {
            ++pos;
            continue;
        }

        ComPtr<IShellLinkW> link;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr,
                                    CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
            ++pos;
            continue;
        }

        ComPtr<IPersistStream> ps;
        if (FAILED(link.As(&ps))) { ++pos; continue; }

        HRESULT hr = ps->Load(stream.Get());
        if (FAILED(hr)) {
            pos += 4; // Skip past this false positive
            continue;
        }

        // Get stream position to advance our scan past this link
        ULARGE_INTEGER streamPos{};
        LARGE_INTEGER zero = {};
        stream->Seek(zero, STREAM_SEEK_CUR, &streamPos);
        DWORD consumed = streamPos.QuadPart > pos ? static_cast<DWORD>(streamPos.QuadPart - pos) : 0;
        if (consumed > 20)
            pos += consumed;
        else
            pos += 20;

        JumpListItem item;
        ExtractFromShellLink(link.Get(), item, /*task*/ true);   // this scan's items are all "Tasks"

        if (item.displayName.empty() && item.path.empty())
            continue;
        if (item.displayName.empty())
            item.displayName = item.path;

        // Avoid duplicates
        bool dup = false;
        for (const auto& existing : results) {
            if (_wcsicmp(existing.path.c_str(), item.path.c_str()) == 0 &&
                existing.arguments == item.arguments) {
                dup = true;
                break;
            }
        }
        if (!dup)
            results.push_back(std::move(item));
    }

    return results;
}

// --------------------------------------------------------------------------
// Winzee: a CustomDestinations file read by its structure, its sections in
// order (the scan above gives every item "Tasks", and an
// app whose file also asks for Windows' Recent list -- three on this machine,
// tools\customdest-categories.py -- showed its tasks alone).
//
//   u32 version (2), u32 sections, u32 reserved; per section a u32 type:
//     0 the app's own:  u16 name length, UTF-16 name, u32 count, items
//     1 Windows' known: u32 id (1 Frequent, 2 Recent; -1 seen: none)
//     2 its tasks:      u32 count, items
//   and after each section the footer 0xBABFFBAB. An item: the CLSID of the
//   object (CLSID_ShellLink for a link), then the object as its
//   IPersistStream saved it.
//
// False on anything else: the caller scans the file as before.
// --------------------------------------------------------------------------
struct CustomSection {
    std::wstring              name;        // the app's own section's
    int                       known = 0;   // 1 Frequent, 2 Recent
    bool                      tasks = false;
    std::vector<JumpListItem> items;
};

static bool ReadWholeFile(const std::wstring& filePath, std::vector<BYTE>& data)
{
    HANDLE hFile = CreateFileW(filePath.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
    if (hFile == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER fileSize;
    bool ok = GetFileSizeEx(hFile, &fileSize) && fileSize.QuadPart >= 12 && fileSize.QuadPart <= 10 * 1024 * 1024;
    if (ok) {
        const DWORD size = static_cast<DWORD>(fileSize.QuadPart);
        data.resize(size);
        DWORD read = 0;
        ok = ReadFile(hFile, data.data(), size, &read, nullptr) && read == size;
    }
    CloseHandle(hFile);
    return ok;
}

// One item at `pos` (its CLSID, then the object): read into `item`, `pos`
// past it. False when it cannot be read -- its length is then unknown.
static bool ReadCustomItem(IStream* stream, const std::vector<BYTE>& data, size_t& pos, JumpListItem& item,
                           bool task, const std::wstring& appId)
{
    if (pos + 16 > data.size())
        return false;
    CLSID clsid;
    memcpy(&clsid, data.data() + pos, sizeof clsid);
    LARGE_INTEGER to = {};
    to.QuadPart = static_cast<LONGLONG>(pos + 16);
    if (FAILED(stream->Seek(to, STREAM_SEEK_SET, nullptr)))
        return false;
    // A link or a shell item only, the two objects a jump list holds: the
    // CLSID comes from a file any app can write, and whatever it named was
    // created in the shell's process. Anything else: not
    // read here (the caller scans the file as before).
    static const CLSID kShellItem = { 0x9AC9FBE1, 0xE0A2, 0x4AD6, { 0xB4, 0xEE, 0xE2, 0x12, 0x01, 0x3E, 0xA9, 0x17 } };
    if (!IsEqualCLSID(clsid, CLSID_ShellLink) && !IsEqualCLSID(clsid, kShellItem))
        return false;
    ComPtr<IPersistStream> ps;
    if (FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&ps))) ||
        FAILED(ps->Load(stream)))
        return false;
    ULARGE_INTEGER at{};
    LARGE_INTEGER  zero = {};
    if (FAILED(stream->Seek(zero, STREAM_SEEK_CUR, &at)) || at.QuadPart <= pos + 16 || at.QuadPart > data.size())
        return false;
    pos = static_cast<size_t>(at.QuadPart);

    ComPtr<IShellLinkW> link;
    ComPtr<IShellItem>  shellItem;
    if (SUCCEEDED(ps.As(&link))) {
        ExtractFromShellLink(link.Get(), item, task, appId);
    } else if (SUCCEEDED(ps.As(&shellItem))) {
        LPWSTR name = nullptr;
        if (SUCCEEDED(shellItem->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && name) {
            item.displayName = name;
            CoTaskMemFree(name);
        }
        item.path = PathOfShellItem(shellItem.Get());
    }
    if (item.displayName.empty())
        item.displayName = item.path;
    return true;
}

// `appId`: the app's, for its indirect names.
static bool ReadCustomSections(const std::wstring& filePath, const std::wstring& appId, std::vector<CustomSection>& out)
{
    std::vector<BYTE> data;
    if (!ReadWholeFile(filePath, data))
        return false;
    auto u32 = [&](size_t& pos, DWORD& v) {
        if (pos + 4 > data.size())
            return false;
        memcpy(&v, data.data() + pos, 4);
        pos += 4;
        return true;
    };
    size_t pos = 0;
    DWORD  version = 0, sections = 0, reserved = 0;
    if (!u32(pos, version) || version != 2 || !u32(pos, sections) || !u32(pos, reserved) || sections > 64)
        return false;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(data.data(), static_cast<UINT>(data.size())));
    if (!stream)
        return false;
    constexpr DWORD kFooter = 0xBABFFBAB;
    for (DWORD s = 0; s < sections; ++s) {
        CustomSection sec;
        DWORD         type = 0, count = 0;
        if (!u32(pos, type))
            return false;
        if (type == 1) {
            DWORD id = 0;
            if (!u32(pos, id))
                return false;
            sec.known = (id == 1 || id == 2) ? static_cast<int>(id) : 0;
        } else if (type == 0 || type == 2) {
            if (type == 0) {
                if (pos + 2 > data.size())
                    return false;
                const WORD len = static_cast<WORD>(data[pos] | (data[pos + 1] << 8));
                pos += 2;
                if (pos + len * 2u > data.size())
                    return false;
                // Copied as bytes: the name may start at an odd place in the
                // file, and read through a wchar_t* there it was a misaligned
                // access (UBSan, tests/test_jump_list.cpp).
                sec.name.resize(len);
                if (len)
                    memcpy(sec.name.data(), data.data() + pos, len * 2u);
                pos += len * 2u;
                // An indirect name ("@dll,-id", "ms-resource:..."): its text,
                // with the app's package when it needs one. One that did not
                // load: "More" (jumps.cpp translates it), not the raw string.
                ResolveIndirect(sec.name, appId);
                if (sec.name.empty())
                    sec.name = L"More";
            } else {
                sec.tasks = true;
            }
            if (!u32(pos, count) || count > 1000)
                return false;
            for (DWORD i = 0; i < count; ++i) {
                JumpListItem item;
                if (!ReadCustomItem(stream.Get(), data, pos, item, sec.tasks, appId))
                    return false;
                // A separator between tasks (a link with nothing in it): left out.
                if (item.displayName.empty())
                    continue;
                item.category = sec.tasks ? L"Tasks" : sec.name;
                sec.items.push_back(std::move(item));
            }
        } else {
            return false;
        }
        DWORD footer = 0;
        if (!u32(pos, footer) || footer != kFooter)
            return false;
        if (sec.known || !sec.items.empty())
            out.push_back(std::move(sec));
    }
    return true;
}

// --------------------------------------------------------------------------
// Find destination files matching a given AUMID or exe path
// --------------------------------------------------------------------------
static std::wstring GetRecentDestDir()
{
    // FOLDERID_Recent IS %APPDATA%\Microsoft\Windows\Recent — ask for it
    // directly instead of composing it from CSIDL_APPDATA.
    return GetKnownFolder(FOLDERID_Recent);
}

// Winzee: how `text` (lower case) holds `name` (lower case): 2 as a file's
// name in a path (after a separator), 1 only as part of something else, 0 not
// at all. A plain substring took "code.exe" in "vscode.exe" -- another app's
// list for an app with no AppID. A path match is
// preferred over every file before a loose one is taken (a link's name can
// also sit in its ID list, where no separator comes before it).
static int HoldsFileName(const std::wstring& text, const std::wstring& name)
{
    int found = 0;
    for (size_t at = text.find(name); at != std::wstring::npos; at = text.find(name, at + 1))
    {
        if (at == 0 || text[at - 1] == L'\\' || text[at - 1] == L'/')
            return 2;
        found = 1;
    }
    return found;
}

// Check if a DestList stream or any link stream in the storage references the exe
// Winzee: how (HoldsFileName's 0, 1, 2).
static int StorageMatchesExe(IStorage* stg, const std::wstring& exePath)
{
    // Read DestList stream — it contains path strings in UTF-16
    // We do a substring search for the exe filename
    std::wstring exeFileName;
    {
        const wchar_t* fn = PathFindFileNameW(exePath.c_str());
        if (fn) exeFileName = fn;
        for (auto& c : exeFileName) c = towlower(c);
    }
    if (exeFileName.empty()) return 0;
    int found = 0;

    ComPtr<IStream> destList;
    HRESULT hr = stg->OpenStream(L"DestList", nullptr,
                                  STGM_READ | STGM_SHARE_EXCLUSIVE, 0, &destList);
    if (SUCCEEDED(hr) && destList) {
        // Read up to 64KB of the DestList and search for the exe name in UTF-16
        STATSTG stat = {};
        destList->Stat(&stat, STATFLAG_NONAME);
        DWORD toRead = static_cast<DWORD>(std::min(stat.cbSize.QuadPart, (ULONGLONG)65536));
        if (toRead > 0) {
            std::vector<BYTE> buf(toRead);
            ULONG readBytes = 0;
            if (SUCCEEDED(destList->Read(buf.data(), toRead, &readBytes)) && readBytes > 2) {
                // Search for the exe filename as UTF-16 in the binary data
                std::wstring lower(reinterpret_cast<const wchar_t*>(buf.data()),
                                   readBytes / sizeof(wchar_t));
                for (auto& c : lower) c = towlower(c);
                found = HoldsFileName(lower, exeFileName);
                if (found == 2)
                    return 2;
            }
        }
    }

    // Fallback: check first shell link stream
    ComPtr<IEnumSTATSTG> enumStat;
    hr = stg->EnumElements(0, nullptr, 0, &enumStat);
    if (FAILED(hr)) return found;

    STATSTG st;
    while (enumStat->Next(1, &st, nullptr) == S_OK) {
        if (st.type != STGTY_STREAM || !st.pwcsName ||
            _wcsicmp(st.pwcsName, L"DestList") == 0) {
            if (st.pwcsName) CoTaskMemFree(st.pwcsName);
            continue;
        }

        ComPtr<IStream> stream;
        hr = stg->OpenStream(st.pwcsName, nullptr,
                             STGM_READ | STGM_SHARE_EXCLUSIVE, 0, &stream);
        CoTaskMemFree(st.pwcsName);
        if (FAILED(hr)) continue;

        ComPtr<IShellLinkW> link;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr,
                                    CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
            continue;
        ComPtr<IPersistStream> ps;
        if (FAILED(link.As(&ps))) continue;
        if (FAILED(ps->Load(stream.Get()))) continue;

        wchar_t target[1024] = {};   // Winzee: a long path whole (ExtractFromShellLink)
        if (SUCCEEDED(link->GetPath(target, 1024, nullptr, 0)) && target[0]) {
            const wchar_t* fn = PathFindFileNameW(target);
            if (fn && _wcsicmp(fn, exeFileName.c_str()) == 0)
                return 2;   // its target's own file name
        }
        break; // Only check first link as a quick probe
    }

    return found;
}

// Try to find the AutomaticDestinations-ms file for the given app.
// Note: On Win11, many files are locked (STG_E_LOCKVIOLATION) and the format
// has changed (no numbered shell link streams). This is a best-effort fallback.
static std::wstring FindAutoDestFile(const std::wstring& recentDir, const std::wstring& /*appId*/, const std::wstring& exePath)
{
    std::wstring autoDir = recentDir + L"\\AutomaticDestinations";

    if (exePath.empty()) return {};

    WIN32_FIND_DATAW fd;
    std::wstring pattern = autoDir + L"\\*.automaticDestinations-ms";
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE)
        return {};

    // Winzee: the files most lately written first -- the lists of apps in
    // use. The first kMaxFiles in the folder's own order were looked at
    // before, which is no order at all: an app in use every day could be
    // past the cut.
    struct Found {
        std::wstring name;
        ULONGLONG    written;
    };
    std::vector<Found> found;
    do {
        found.push_back({ fd.cFileName, (static_cast<ULONGLONG>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                                            fd.ftLastWriteTime.dwLowDateTime });
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.written > b.written; });

    std::wstring bestFile, looseFile;   // Winzee: a path match first, a loose one only failing that
    int filesChecked = 0;
    constexpr int kMaxFiles = 30;

    for (const Found& f : found) {
        if (++filesChecked > kMaxFiles) break;

        std::wstring filePath = autoDir + L"\\" + f.name;

        // (One the shell was writing just then was passed over: the list of
        // the app in use, the very one looked for.)
        const ComPtr<IStorage> stg = OpenToRead(filePath);
        if (!stg) continue;

        const int how = StorageMatchesExe(stg.Get(), exePath);
        if (how == 2) {
            bestFile = filePath;
            break;
        }
        if (how == 1 && looseFile.empty())
            looseFile = filePath;
    }

    return bestFile.empty() ? looseFile : bestFile;
}

static std::wstring FindCustomDestFile(const std::wstring& recentDir, const std::wstring& /*appId*/, const std::wstring& exePath)
{
    std::wstring customDir = recentDir + L"\\CustomDestinations";

    if (exePath.empty()) return {};

    // Primary search term: the exe filename (e.g. "firefox.exe")
    std::wstring exeFileName;
    {
        const wchar_t* fn = PathFindFileNameW(exePath.c_str());
        if (fn) exeFileName = fn;
        for (auto& c : exeFileName) c = towlower(c);
    }
    if (exeFileName.empty()) return {};

    // Secondary search term for UWP/Store apps: extract the package name
    // (e.g. "Microsoft.WindowsTerminal" from WindowsApps path)
    std::wstring packageName;
    {
        std::wstring pathLower = exePath;
        for (auto& c : pathLower) c = towlower(c);
        auto waPos = pathLower.find(L"\\windowsapps\\");
        if (waPos != std::wstring::npos) {
            size_t start = waPos + 13; // length of "\\windowsapps\\"
            auto underscore = pathLower.find(L'_', start);
            if (underscore != std::wstring::npos && underscore > start)
                packageName = pathLower.substr(start, underscore - start);
        }
    }

    WIN32_FIND_DATAW fd;
    std::wstring pattern = customDir + L"\\*.customDestinations-ms";
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE)
        return {};

    std::wstring bestFile, looseFile;   // Winzee: a path match first, a loose one only failing that
    // Each file's first 64 KB, into one buffer on the heap (Winzee: 64 KB of
    // the worker's stack, for every file).
    std::vector<BYTE> buf(65536);
    do {
        std::wstring filePath = customDir + L"\\" + fd.cFileName;

        HANDLE hFile = CreateFileW(filePath.c_str(), GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, 0, nullptr);
        if (hFile == INVALID_HANDLE_VALUE) continue;

        DWORD readBytes = 0;
        if (!ReadFile(hFile, buf.data(), static_cast<DWORD>(buf.size()), &readBytes, nullptr))
            readBytes = 0;
        CloseHandle(hFile);

        if (readBytes > 4) {
            std::wstring content(reinterpret_cast<const wchar_t*>(buf.data()),
                                 readBytes / sizeof(wchar_t));
            for (auto& c : content) c = towlower(c);

            // Winzee: from the second byte on as well: what comes before a
            // link's texts (its ID list) may be an odd number of bytes, and a
            // name there was never seen.
            std::wstring odd((readBytes - 1) / sizeof(wchar_t), L'\0');
            memcpy(odd.data(), buf.data() + 1, odd.size() * sizeof(wchar_t));
            for (auto& c : odd) c = towlower(c);

            const int how = std::max(HoldsFileName(content, exeFileName), HoldsFileName(odd, exeFileName));
            if (how == 2) {
                bestFile = filePath;
                break;
            }
            // For UWP apps, also search by package name
            if (!packageName.empty() && (content.find(packageName) != std::wstring::npos ||
                                         odd.find(packageName) != std::wstring::npos)) {
                bestFile = filePath;
                break;
            }
            if (how == 1 && looseFile.empty())
                looseFile = filePath;
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    return bestFile.empty() ? looseFile : bestFile;
}

// --------------------------------------------------------------------------
// Try IApplicationDocumentLists API (works when AUMID is known)
// --------------------------------------------------------------------------
// `only` 0: recent, else frequent (Winzee: one of them, for a section an
// app's task file asks for); -1 both, the first that has any (Winzoo's).
static std::vector<JumpListItem> TryDocumentListsApi(const std::wstring& appId, int maxItems, int only = -1)
{
    std::vector<JumpListItem> results;

    ComPtr<IApplicationDocumentLists> docLists;
    HRESULT hr = CoCreateInstance(CLSID_AppDocLists, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&docLists));
    if (FAILED(hr) || !docLists)
        return results;

    hr = docLists->SetAppID(appId.c_str());
    if (FAILED(hr))
        return results;

    // Try ADLT_RECENT first, then ADLT_FREQUENT
    for (int listType = only < 0 ? 0 : only; listType < (only < 0 ? 2 : only + 1) && results.empty(); ++listType) {
        APPDOCLISTTYPE adlt = (listType == 0) ? ADLT_RECENT : ADLT_FREQUENT;

        ComPtr<IObjectArray> objArray;
        hr = docLists->GetList(adlt, static_cast<UINT>(maxItems), IID_PPV_ARGS(&objArray));
        if (FAILED(hr) || !objArray)
            continue;

        UINT count = 0;
        objArray->GetCount(&count);

        for (UINT i = 0; i < count && static_cast<int>(results.size()) < maxItems; ++i) {
            JumpListItem item;

            ComPtr<IShellLinkW> link;
            if (SUCCEEDED(objArray->GetAt(i, IID_PPV_ARGS(&link)))) {
                ExtractFromShellLink(link.Get(), item);
            } else {
                ComPtr<IShellItem> shellItem;
                if (SUCCEEDED(objArray->GetAt(i, IID_PPV_ARGS(&shellItem)))) {
                    LPWSTR name = nullptr;
                    if (SUCCEEDED(shellItem->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && name) {
                        item.displayName = name;
                        CoTaskMemFree(name);
                    }
                    item.path = PathOfShellItem(shellItem.Get());
                } else {
                    continue;
                }
            }

            if (item.displayName.empty() && item.path.empty())
                continue;
            // No name of its own: its file's, else its whole path. (The path
            // was taken first, so the file name after it never ran.)
            if (item.displayName.empty()) {
                const wchar_t* fname = PathFindFileNameW(item.path.c_str());
                item.displayName     = fname && *fname ? fname : item.path;
            }
            item.category = listType == 0 ? L"Recent" : L"Frequent";   // the document lists API's

            results.push_back(std::move(item));
        }
    }

    return results;
}

// --------------------------------------------------------------------------
// Explorer special case: enumerate Quick Access pinned folders
// --------------------------------------------------------------------------
static std::vector<JumpListItem> GetExplorerPinnedItems(int maxItems)
{
    std::vector<JumpListItem> results;

    // Quick Access CLSID: {679F85CB-0220-4080-B29B-5540CC05AAB6}
    ComPtr<IShellItem> qaFolder;
    HRESULT hr = SHCreateItemFromParsingName(
        L"shell:::{679F85CB-0220-4080-B29B-5540CC05AAB6}",
        nullptr, IID_PPV_ARGS(&qaFolder));
    if (FAILED(hr) || !qaFolder)
        return results;

    ComPtr<IEnumShellItems> enumItems;
    hr = qaFolder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&enumItems));
    if (FAILED(hr) || !enumItems)
        return results;

    ComPtr<IShellItem> item;
    while (static_cast<int>(results.size()) < maxItems &&
           enumItems->Next(1, &item, nullptr) == S_OK) {
        JumpListItem ji;
        ji.category = L"Pinned";
        ji.isFolder = true;

        LPWSTR name = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && name) {
            ji.displayName = name;
            CoTaskMemFree(name);
        }

        LPWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
            ji.path = path;
            CoTaskMemFree(path);
        } else {
            // For non-filesystem items (like network shares), try URL or parsing name
            if (SUCCEEDED(item->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &path)) && path) {
                ji.path = path;
                CoTaskMemFree(path);
            }
        }

        if (!ji.displayName.empty() && !ji.path.empty())
            results.push_back(std::move(ji));

        item.Reset();
    }

    return results;
}

// --------------------------------------------------------------------------
// Public API
// --------------------------------------------------------------------------
// Winzoo's lookup, unchanged: Winzee's GetJumpListItems (below) falls back to
// it for an app with no AppID it can name.
std::vector<JumpListItem> ScanForJumpListItems(HWND hwnd, const std::wstring& exePath, int maxItems,
                                               const std::wstring* shortcut)
{
    std::vector<JumpListItem> results;

    // Special case: Explorer — use Quick Access pinned folders
    if (!exePath.empty()) {
        const wchar_t* fn = PathFindFileNameW(exePath.c_str());
        if (fn && _wcsicmp(fn, L"explorer.exe") == 0) {
            results = GetExplorerPinnedItems(maxItems);
            return results;
        }
    }

    std::wstring recentDir = GetRecentDestDir();

    // 1. Try to get AUMID from the window property store
    std::wstring appId = GetAumidFromWindow(hwnd);

    // 2. If we have an AUMID, try the IApplicationDocumentLists API first (fast)
    if (!appId.empty())
        results = TryDocumentListsApi(appId, maxItems);

    // 3. Read destination files directly (most reliable on modern Windows)
    if (results.empty() && !recentDir.empty()) {
        // Try CustomDestinations first (app-defined jump lists — most common on Win10/11)
        std::wstring customFile = FindCustomDestFile(recentDir, appId, exePath);
        if (!customFile.empty())
            results = ReadCustomDestinations(customFile, maxItems);

        // If still empty, try AutomaticDestinations (recent docs — classic format)
        if (results.empty()) {
            std::wstring autoFile = FindAutoDestFile(recentDir, appId, exePath);
            if (!autoFile.empty())
                results = ReadAutoDestinations(autoFile, maxItems);
        }
    }

    // 4. If direct file search failed and we had no AUMID,
    //    try finding one from a Start Menu shortcut and retry the API
    if (results.empty() && appId.empty() && !exePath.empty()) {
        // Winzee: the shortcut the caller knows (the apps menu's list has
        // every Start Menu shortcut's program), else looked for -- up to 150
        // shortcuts loaded, most of what this search cost.
        std::wstring lnkPath = shortcut ? *shortcut : FindShortcutForExe(exePath);
        if (!lnkPath.empty()) {
            appId = GetAumidFromShortcut(lnkPath);
            if (!appId.empty())
                results = TryDocumentListsApi(appId, maxItems);
        }
    }

    // Set default category for items without one
    for (auto& item : results) {
        if (item.category.empty())
            item.category = L"Tasks";
    }

    return results;
}

// ---------------------------------------------------------------------------
// Winzee's lookup: the app's own files, by name.
//
// Windows names an app's destination files after its AppUserModelID:
//   <Recent>\CustomDestinations\<h>.customDestinations-ms     (its tasks)
//   <Recent>\AutomaticDestinations\<h>.automaticDestinations-ms (recent items)
// where <h> is a CRC-64 of the AppID -- reflected polynomial
// 0x92C64265D32139A4, initial value all ones, no final xor -- over the AppID
// upper-cased in UTF-16LE, in hex without leading zeros. Checked on this
// machine against Explorer's well-known f01b4d95cf55d32a and Firefox's,
// Windows Terminal's, VS Code's and Settings' files
// (tools\jumplist-appid-probe.py, tools\jumplist-window-appids.ps1).
//
// So with the AppID there is nothing to search: Winzoo's scan opened up to 30
// compound files, or read every task file's first 64 KB and took the first
// that merely named the exe -- slow, and another app's list when that app's
// tasks launch this exe. It stays as the fallback for an app with no AppID
// Winzee can name (a classic app that sets none: Windows derives an implicit
// one that is not its path).
// ---------------------------------------------------------------------------

static std::wstring DestinationName(const std::wstring& appId)
{
    unsigned long long crc = 0xFFFFFFFFFFFFFFFFull;
    // Upper-cased in one call (the same mapping as CharUpperW's one character
    // at a time, which this did through its pointer-as-character form).
    std::wstring upper = appId;
    if (!upper.empty())
        CharUpperBuffW(upper.data(), static_cast<DWORD>(upper.size()));
    for (wchar_t up : upper) {
        const unsigned char bytes[2] = { static_cast<unsigned char>(up & 0xFF), static_cast<unsigned char>(up >> 8) };
        for (unsigned char b : bytes) {
            crc ^= b;
            for (int k = 0; k < 8; ++k)
                crc = (crc & 1) ? (crc >> 1) ^ 0x92C64265D32139A4ull : crc >> 1;
        }
    }
    wchar_t buf[24];
    swprintf_s(buf, L"%llx", crc);
    return buf;
}

// A packaged app's AUMID (Windows Terminal, Store apps), from its process:
// their windows often carry none of their own.
static std::wstring GetAumidFromProcess(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd))
        return {};
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    return GetProcessAumid(pid);   // path_util.h
}

// Explorer's own answer to "which app is this window's": the shell's app
// resolver (CLSID_StartMenuCacheAndAppResolver, IApplicationResolver as
// Windows 8 and later have it -- undocumented). It gives every window an
// AppUserModelID, also
// a classic app's that never set one: the implicit ID Windows makes up for
// it, which names its jump list's files and which no documented call
// returns. "" when the resolver is not there or does not know the window.
static const CLSID kCLSID_AppResolver = { 0x660b90c8, 0x73a9, 0x4b58, { 0x8c, 0xae, 0x35, 0x5b, 0x7f, 0x55, 0x34, 0x1b } };
static const IID   kIID_AppResolver8  = { 0xde25675a, 0x72de, 0x44b4, { 0x93, 0x73, 0x05, 0x17, 0x04, 0x50, 0xc1, 0x40 } };
struct IAppResolver8 : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForShortcut(IShellItem* item, PWSTR* appId) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForShortcutObject() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAppIDForWindow(HWND hwnd, PWSTR* appId, void* u1, void* u2, void* u3) = 0;
};

std::wstring ResolveAppIdOfWindow(HWND hwnd)
{
    std::wstring out;
    if (!hwnd || !IsWindow(hwnd))
        return out;
    IAppResolver8* resolver = nullptr;
    if (FAILED(CoCreateInstance(kCLSID_AppResolver, nullptr, CLSCTX_INPROC_SERVER, kIID_AppResolver8,
                                reinterpret_cast<void**>(&resolver))) || !resolver)
        return out;
    PWSTR id = nullptr;
    if (SUCCEEDED(resolver->GetAppIDForWindow(hwnd, &id, nullptr, nullptr, nullptr)) && id)
        out = id;
    CoTaskMemFree(id);
    resolver->Release();
    return out;
}

std::wstring ResolveAppIdOfPath(const std::wstring& path)
{
    std::wstring out;
    if (path.empty())
        return out;
    IAppResolver8* resolver = nullptr;
    if (FAILED(CoCreateInstance(kCLSID_AppResolver, nullptr, CLSCTX_INPROC_SERVER, kIID_AppResolver8,
                                reinterpret_cast<void**>(&resolver))) || !resolver)
        return out;
    IShellItem* item = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item))) && item) {
        PWSTR id = nullptr;
        if (SUCCEEDED(resolver->GetAppIDForShortcut(item, &id)) && id)
            out = id;
        CoTaskMemFree(id);
        item->Release();
    }
    resolver->Release();
    return out;
}

// A program's implicit AppID from its path alone, spelled as the resolver
// spells a window's: its path, with a known folder's GUID in place of that
// folder -- System32, the Windows folder and the two Program Files (seen from
// the resolver: "{6D809377-...}\Sublime Merge\sublime_merge.exe",
// "{1AC14E77-...}\WindowsPowerShell\v1.0\powershell.exe"; a program under
// %LOCALAPPDATA%\Programs keeps its full path). Which folders count is taken
// from what was seen, not from a rule: a guess where it was not.
static std::wstring ImplicitAppIdOfExe(const std::wstring& exePath)
{
    static const struct { const KNOWNFOLDERID* id; const wchar_t* guid; } kFolders[] = {
        { &FOLDERID_System,          L"{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}" },
        { &FOLDERID_SystemX86,       L"{D65231B0-B2F1-4857-A4CE-A8E7C6EA7D27}" },
        { &FOLDERID_Windows,         L"{F38BF404-1D43-42F2-9305-67DE0B28FC23}" },
        { &FOLDERID_ProgramFilesX64, L"{6D809377-6AF0-444B-8957-A3773F02200E}" },
        { &FOLDERID_ProgramFilesX86, L"{7C5A40EF-A0FB-4BFC-874A-C0F2E0B9FA8E}" },
    };
    for (const auto& f : kFolders) {
        PWSTR root = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(*f.id, 0, nullptr, &root)) && root) {
            const size_t n = wcslen(root);
            const bool   under = exePath.size() > n + 1 && _wcsnicmp(exePath.c_str(), root, n) == 0 && exePath[n] == L'\\';
            CoTaskMemFree(root);
            if (under)
                return std::wstring(f.guid) + exePath.substr(n);
        } else {
            CoTaskMemFree(root);
        }
    }
    return exePath;
}

std::wstring JumpListFileName(const std::wstring& appId)
{
    return DestinationName(appId);
}

static bool FileExists(const std::wstring& path)
{
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::vector<JumpListItem> GetJumpListItems(HWND hwnd, const std::wstring& exePath, int maxItems,
                                           JumpListSources* sources, const std::wstring* shortcut)
{
    // Read from anything until its own files are known (below).
    if (sources)
        *sources = JumpListSources{};
    // Explorer: Quick Access, as Winzoo did.
    if (!exePath.empty()) {
        const wchar_t* fn = PathFindFileNameW(exePath.c_str());
        if (fn && _wcsicmp(fn, L"explorer.exe") == 0)
            return GetExplorerPinnedItems(maxItems);
    }

    // The AppID: the window's own, else its packaged app's, else -- a pinned
    // shortcut -- the shortcut's.
    std::wstring appId = GetAumidFromWindow(hwnd);
    if (appId.empty())
        appId = GetAumidFromProcess(hwnd);
    // A classic app that set none: the one Explorer makes up for its window
    // (the shell's app resolver), which names its jump list's files. Before,
    // such an app's files were searched for (Winzoo's scan, ~50 ms, and able
    // to take another app's): tools\jumplist-implicit-scan.py found seven
    // classic apps' lists on this machine under exactly these names.
    if (appId.empty())
        appId = ResolveAppIdOfWindow(hwnd);
    // A Store app pinned from the apps menu ("shell:AppsFolder\<AppID>", no
    // window open): the AppID is in its path. It was guessed as a program's
    // path instead, named no file, and Winzoo's search found a list that
    // merely named it -- Snipping Tool's showed one "task", its own AppID.
    static constexpr wchar_t kAppsFolder[] = L"shell:AppsFolder\\";
    constexpr size_t         kAppsFolderLen = _countof(kAppsFolder) - 1;
    if (appId.empty() && exePath.size() > kAppsFolderLen && _wcsnicmp(exePath.c_str(), kAppsFolder, kAppsFolderLen) == 0)
        appId = exePath.substr(kAppsFolderLen);
    const bool isLink = exePath.size() > 4 && _wcsicmp(exePath.c_str() + exePath.size() - 4, L".lnk") == 0;
    if (appId.empty() && isLink)
        appId = GetAumidFromShortcut(exePath);
    if (appId.empty() && isLink)
        appId = ResolveAppIdOfPath(exePath);   // a classic app's shortcut: the resolver's for it
    // What follows is known; a program's path alone (a pinned .exe with no
    // window) is spelled the resolver's way here, which is a guess: when no
    // file has that name, the search is still made.
    bool sure = !appId.empty();
    // A pin that is no program (a document, a folder, a script; no window to
    // ask): it has no jump list of its own, and none is searched for -- it
    // was taken for a program, its path guessed into an AppID that named no
    // file, and every destination file searched for its name (109 ms for a
    // pinned .txt in shell.log). Read from no file: kept.
    const bool isExe = exePath.size() > 4 && _wcsicmp(exePath.c_str() + exePath.size() - 4, L".exe") == 0;
    if (appId.empty() && !hwnd && !exePath.empty() && !isLink && !isExe) {
        if (sources)
            *sources = JumpListSources{ false, {} };
        return {};
    }
    if (appId.empty() && !exePath.empty() && !isLink)
        appId = ImplicitAppIdOfExe(exePath);
    if (appId.empty())
        return ScanForJumpListItems(hwnd, exePath, maxItems, shortcut);

    std::vector<JumpListItem> results;
    const std::wstring recent = GetRecentDestDir();
    const std::wstring name   = DestinationName(appId);
    // Its tasks first (what Winzoo showed first); else its recent items, from
    // the document lists API or, failing that, its own file.
    const std::wstring custom   = recent + L"\\CustomDestinations\\" + name + L".customDestinations-ms";
    const std::wstring autoFile = recent + L"\\AutomaticDestinations\\" + name + L".automaticDestinations-ms";
    // Each asked of the disk once (they were asked two and three times over).
    const bool customThere = !recent.empty() && FileExists(custom);
    const bool autoThere   = !recent.empty() && FileExists(autoFile);
    // A guessed AppID that names a file was the right one.
    if (!sure)
        sure = customThere || autoThere;
    // Its own two files: its tasks, and its recent items (which the document
    // lists API reads too).
    if (sources && !recent.empty())
        *sources = JumpListSources{ false, { custom, autoFile } };
    // Its recent-items file, opened and parsed once for everything below.
    AutoFile autoDest;
    if (customThere) {
        // Its sections as Windows' taskbar shows them: the app's own and
        // Windows' Recent or Frequent in the file's order, at most maxItems
        // items between them, then its tasks, all of them (up to 20).
        std::vector<CustomSection> sections;
        if (ReadCustomSections(custom, appId, sections)) {
            std::vector<JumpListItem> tasks;
            int                       room = maxItems;
            // Each section numbered (from 1; the tasks after all of them), so
            // the menu heads each one even where two share a name -- an app's
            // own section called "Tasks" ran into its tasks.
            int                       number = 0;
            const int                 tasksNumber = static_cast<int>(sections.size()) + 1;
            for (auto& sec : sections) {
                ++number;
                if (sec.tasks) {
                    for (auto& item : sec.items)
                        if (tasks.size() < 20) {
                            item.section = tasksNumber;
                            tasks.push_back(std::move(item));
                        }
                    continue;
                }
                if (room <= 0)
                    continue;   // full: nothing read for it (asked for 0, the API may give all)
                std::vector<JumpListItem> items;
                if (sec.known) {
                    items = TryDocumentListsApi(appId, room, sec.known == 2 ? 0 : 1);
                    if (items.empty() && sec.known == 2 && autoThere && OpenAutoFile(autoFile, autoDest))
                        items = ReadAutoDestinations(autoDest, room);
                } else {
                    items = std::move(sec.items);
                }
                for (auto& item : items) {
                    if (room <= 0)
                        break;
                    item.section = number;
                    results.push_back(std::move(item));
                    --room;
                }
            }
            for (auto& t : tasks)
                results.push_back(std::move(t));
        } else {
            results = ReadCustomDestinations(custom, maxItems);
        }
    }
    if (results.empty())
        results = TryDocumentListsApi(appId, maxItems);
    if (results.empty() && autoThere && OpenAutoFile(autoFile, autoDest))
        results = ReadAutoDestinations(autoDest, maxItems);
    // What the user pinned in its jump list, first, as Windows shows it; not
    // again among its recent or frequent items.
    if (autoThere && OpenAutoFile(autoFile, autoDest)) {
        std::vector<JumpListItem> pinned = ReadPinnedDestinations(autoDest, maxItems);
        if (!pinned.empty()) {
            results.erase(std::remove_if(results.begin(), results.end(),
                                         [&](const JumpListItem& r) {
                                             if (r.category == L"Tasks" || r.path.empty())
                                                 return false;
                                             for (const auto& p : pinned)
                                                 if (_wcsicmp(p.path.c_str(), r.path.c_str()) == 0)
                                                     return true;
                                             return false;
                                         }),
                          results.end());
            results.insert(results.begin(), std::make_move_iterator(pinned.begin()),
                           std::make_move_iterator(pinned.end()));
        }
    }
    // An app with an AppID and no file has no jump list: no scan (it found
    // another app's). A guessed one that named nothing: the search.
    if (results.empty() && !sure) {
        if (sources)
            *sources = JumpListSources{};   // searched through every file
        return ScanForJumpListItems(hwnd, exePath, maxItems, shortcut);
    }
    for (auto& item : results)
        if (item.category.empty())
            item.category = L"Tasks";
    return results;
}

} // namespace engine
} // namespace wz
