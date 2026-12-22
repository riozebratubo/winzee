// Winzee's installer: what is installed, and installing, upgrading and
// removing it. Frame thread; the work itself runs on a thread of its own and
// reports through the SetupState global (ui/globals.dil).
//
// Installed means: Winzee's files in Program Files\Winzee (unpacked from this
// installer when package\pack_setup.py packed them into it, src/pack.h, else
// copied from the folder it runs from),winzee_loader.dll registered as Explorer's
// drive folder extension (winzee/registry.h), winzee_shell.exe's path given
// to winzee.dll (HKCU\Software\Winzee\ShellPath, the desktop user's), and an
// entry in Apps & features (HKLM ...\Uninstall\Winzee) holding the version.
#pragma once

namespace wz {
namespace setup {

// Before Application::run(): reads what is installed into SetupState.
void start();

// Install, upgrade or reinstall, from this installer's folder: winzee taken
// out of Explorer (its shell closed, Windows' taskbar put back, unregistered),
// the files replaced, registered again, Explorer restarted.
void install();

// Winzee out of Explorer and its files deleted; with remove_data also the
// desktop user's settings, pins and logs (%LOCALAPPDATA%\winzee, winzee_shell,
// HKCU\Software\Winzee).
void uninstall(bool remove_data);

void open_folder();
void close();

} // namespace setup
} // namespace wz
