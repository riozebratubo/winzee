// The one-time import of winzoo's settings: HKCU\Software\Winzoo,
// as winzoo's Registry.cpp writes it, into winzee.db -- the settings, the
// pinned lists (shared and per monitor, the bar's and the apps menu's) and the
// tray icons' order. Once per winzee.db: meta "winzoo.imported" remembers it
// ("registry" when it ran, "none" when there was no winzoo to read).
//
// winzoo's JSON export (SettingsFile.cpp) is read by the settings window's
// Import.
#pragma once

namespace wz {
namespace winzoo_import {

// After store::open() and settings::load(). Nothing when already done.
void run_once();

} // namespace winzoo_import
} // namespace wz
