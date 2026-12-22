// Backup (the settings window's Backup page): Winzee's whole setup -- every
// setting, the pinned lists of the bars and the apps menu, the tray's order --
// written to a JSON file and read back, through Windows' Save and Open
// dialogs. Frame thread; the dialogs run on a thread of their own.
//
//   { "winzee": 1,
//     "settings":  { "<key>": true | 12 | "#RRGGBB" | "text", ... },
//     "pins":      { "bar":  { "<monitor or \"\">": ["<token>", ...], ... },
//                    "menu": { ... } },
//     "trayOrder":   ["exeName|uID", ...],
//     "trayHidden":  ["exeName|uID", ...],    // in the overflow
//     "trayRemoved": ["exeName|uID", ...] }   // switched off: shown nowhere
//
// An import replaces: settings the file leaves out go back to their default,
// the pinned lists it holds replace those of the same name (others are
// emptied). Keys this Winzee does not know are skipped.
#pragma once

#include <string>

namespace wz {
namespace backup {

// Asks where (a Save dialog), then writes. What happened goes to
// SettingsUi.backupStatus.
void export_ask();
// Asks which file (an Open dialog), then reads it in.
void import_ask();

// The work itself, frame thread: "" when it went well, else why not.
std::string export_to(const std::wstring& path);
std::string import_from(const std::wstring& path);

} // namespace backup
} // namespace wz
