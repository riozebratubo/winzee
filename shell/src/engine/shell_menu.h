// The Windows shell's own context menu for one item -- every installed
// extension's entries (Open with, Send to, 7-Zip...) -- and a command of it
// run by its name. From Filo's shellmenu.cpp (copied
// until it is a DIL module), cut down to what the apps menu's "More
// options" needs: one item, no folder background, nothing told back.
//
// The menu runs on a thread of its own with a window of its own: the shell's
// windows keep drawing while it is up, and while an extension loads.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

namespace wz {
namespace engine {

// The menu of `item` (a file's path, or a shell name that parses:
// "shell:AppsFolder\<aumid>") at `at` (screen pixels). `extended`: the entries
// Shift adds. Nothing shows when the shell has no menu for it. Any thread.
void shell_context_menu(std::wstring item, POINT at, bool extended);

// One command of `item`'s menu run by its canonical name ("uninstall",
// "runas", "properties"), as picked from the menu: the menu is made, never
// shown, and the entry whose verb it is invoked. False when the item has no
// such command. Blocking (an extension may be slow, a command may show a
// dialog of its own and is waited for): call it on a thread of its own.
bool shell_invoke_verb(const std::wstring& item, const wchar_t* verb);

} // namespace engine
} // namespace wz
