// What the apps menu lists: winzoo's AppScanner -- every
// .lnk and .url under the user's and all users' Start Menu\Programs, with the folders
// they are in, the same relative path from both roots counted once -- plus
// the packaged apps (Store / UWP / MSIX) from shell:AppsFolder, which have no
// shortcut there. Any thread (a worker: it walks folders and asks the shell);
// COM must be up on it.
#pragma once

#include "winzee.qry.h"   // wz::db::App

#include <cstdint>
#include <string>
#include <vector>

struct IShellLinkW;

namespace wz {
namespace engine {

// The program a loaded shortcut starts. For an MSI "advertised" shortcut
// (Windows Installer's, SLDF_HAS_DARWINID) GetPath gives only its icon's
// file under C:\Windows\Installer\{product}: the program is asked of Windows
// Installer (the component's path), "" when it is not installed locally.
// Any thread with COM.
std::wstring shortcut_program(IShellLinkW* link, const std::wstring& lnk);

// Every app, `scan` set to `pass`. Sorted by folder, then name.
//
// `previous`: the list as the last scan left it. A shortcut there whose path
// and write time are the same is taken from it, not opened and read again
// (IShellLink, Windows Installer for an advertised one). With `packages`
// false the packaged apps are taken from it too, not asked of the Apps folder:
// they change only with a package installed or removed, which the caller
// watches (apps.cpp). Every change in a Start Menu folder read every shortcut
// and every packaged app again before.
//
// `packages_missed`: set when the Apps folder was asked and gave none, or
// stopped part way (Explorer restarting): the last scan's are in the list, and
// the caller asks again at its next scan.
std::vector<wz::db::App> scan_apps(int64_t pass, const std::vector<wz::db::App>& previous = {}, bool packages = true,
                                   bool* packages_missed = nullptr);

} // namespace engine
} // namespace wz
