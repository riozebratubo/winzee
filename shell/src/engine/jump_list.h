// Winzoo's JumpList.h, copied: see jump_list.cpp.
#pragma once
#include <windows.h>
#include <string>
#include <vector>

namespace wz {
namespace engine {

struct JumpListItem {
    std::wstring displayName;
    std::wstring path;
    std::wstring arguments;
    std::wstring workingDir;
    std::wstring category; // e.g. "Tasks", "Pinned" — used as menu section header
    int          showCmd = SW_SHOWNORMAL;
    bool         isFolder = false; // true for folder items (use ShellExecute "explore")
    // Winzee: the link's "Run as administrator" (SLDF_RUNAS_USER): started
    // elevated (Windows PowerShell's "Run as Administrator" task is its own
    // shortcut with this flag, nothing else).
    bool         runAs = false;
    // A packaged app's task (Snipping Tool's "New screenshot in 3 seconds"):
    // no program to start -- the app activated by this AppUserModelID, with
    // `arguments`. "" for every other item.
    std::wstring appId;
    // Which section of its list it is in (a CustomDestinations file's, from
    // 1), for the menu's headings; 0 when the list has no sections.
    int          section = 0;
};

// Winzee: what a list was read from -- the destination files of its app,
// whether they are there or not -- so a cache of it is read again only when
// one of those changes (jumps.cpp). `all`: it depends on more than its own
// files (Winzoo's search through every file, Explorer's Quick Access): any
// destination file changing may change it.
struct JumpListSources {
    bool                      all = true;
    std::vector<std::wstring> files;
};

// Queries the shell's jump list data for the app identified by the given HWND/exePath.
// Returns at most maxItems results. Returns empty vector on failure.
// `sources` (optional): what it was read from.
// `shortcut` (optional): the Start Menu shortcut that starts `exePath`, as the
// caller already knows it ("" none) -- the fallback search then loads no
// shortcuts to find one (null: it looks through the Start Menu itself).
std::vector<JumpListItem> GetJumpListItems(HWND hwnd, const std::wstring& exePath, int maxItems = 10,
                                           JumpListSources* sources = nullptr, const std::wstring* shortcut = nullptr);

// The AppUserModelID Explorer's taskbar gives `hwnd` (the shell's app
// resolver, undocumented): also for a classic app that set none -- the
// implicit one that names its jump list's files. "" when it cannot be had.
// COM must be initialized on the calling thread.
std::wstring ResolveAppIdOfWindow(HWND hwnd);
// The same for a program or a shortcut by its path (a pinned app with no
// window open).
std::wstring ResolveAppIdOfPath(const std::wstring& path);
// The name Windows gives an AppID's jump list files (a CRC-64 of it, in hex),
// without folder or extension. For tools/jumpprobe.
std::wstring JumpListFileName(const std::wstring& appId);

// Winzoo's lookup, as it was: GetJumpListItems' fallback, and for comparing
// the two (tools/jumpprobe).
std::vector<JumpListItem> ScanForJumpListItems(HWND hwnd, const std::wstring& exePath, int maxItems = 10,
                                               const std::wstring* shortcut = nullptr);

} // namespace engine
} // namespace wz
