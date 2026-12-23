// The settings window's list (as Filo's settings window):
// the settings of the category picked -- or, with something typed in its
// search box, every setting whose label or hint holds it -- drawn from one
// table (settings_ui.cpp) over the stored ones (settings.cpp). A change made
// there is applied at once and saved; the list follows changes made anywhere.
// Frame thread.
#pragma once

#include "api_settings.dil.h"
#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include <string>
#include <vector>

namespace wz {
namespace settings_ui {

void start();

dil::Model<ui::SettingRow>* rows();
std::vector<std::string>    categories();
// The category shown first, and what the window shows for one: its list, or
// one of the pages that are not lists (Backup, Reset, About).
std::string                 first_category();
ui::SettingsPage            page_of(const std::string& category);
void                        show_category(const std::string& name);
void                        search(const std::string& text);

void set_bool(const std::string& key, bool v);
void set_int(const std::string& key, int v);
void set_text(const std::string& key, const std::string& v);
// A colour picked in the window (DIL's 0xAABBGGRR).
void set_color(const std::string& key, uint32_t dil_abgr);
void reset_all();
// One setting back to its default (not one of Windows' own, "win.").
void reset(const std::string& key);

// "16.5" for 165 (a setting kept in tenths), and typed text back to tenths.
std::string tenths_text(int v);
int         parse_tenths(const std::string& text);

// The window was shown (shell.dil): it is put back where it was last left
// (once per run) and followed as it is moved, sized or closed.
void window_shown();

// The shell's version, for the window's title and About.
std::string version();

// The third-party code built into Winzee's binaries and its licences, for
// About: MinHook (winzee.dll, winzee_xaml.dll), SQLite, stb_truetype and the
// Unicode data DIL draws and sorts text with (winzee_shell.exe, setup.exe).
std::string third_party_notices();

} // namespace settings_ui
} // namespace wz
