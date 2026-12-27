// The shell's settings: the properties of the Cfg global (ui/globals.dil,
// `global Cfg reflect`), declared there once with their defaults and ranges,
// under the same keys as winzoo's Settings.h members. Stored in winzee.db's
// `setting` table -- only what differs from the default has a row. A change
// is saved at once and set on Cfg, which the .dil reads as it is and C++ reads
// typed (ui::Cfg::showClock(), ui::Cfg::thickness().value). These functions
// are for code that goes by key: the settings window (settings_ui.cpp, its
// labels and hints), the backup, the winzoo import. Frame thread only.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace wz {
namespace settings {

enum Kind { Bool = 1, Int = 2, Color = 3, Text = 4 };

// Reads the stored values over Cfg's declared defaults, and sets Cfg. After
// store::open() (without a store: the defaults, and nothing is saved).
void load();
// load()'s last read of winzee.db failed: the values in use are the defaults,
// not the user's (a backup made of them would pass for the user's settings).
bool read_failed();

bool        has(const char* key);
Kind        kind(const char* key);
// An int setting's range (one with none: -100000..100000).
void        range(const char* key, int& min, int& max);
bool        b(const char* key);
int         i(const char* key);
// A colour as 0xRRGGBB.
uint32_t    color(const char* key);
// Text as it is; a colour as "#RRGGBB"; a bool/int as its number.
std::string s(const char* key);

// Kept within the setting's range; a colour from "#RRGGBB". An unknown key or
// a wrong kind is ignored (and logged). Saved at once.
void set_bool(const char* key, bool v);
void set_int(const char* key, int v);
void set_color(const char* key, uint32_t rgb);
void set_text(const char* key, const std::string& v);
void reset(const char* key);
void reset_all();
// Whether the setting holds its default (never changed, or reset).
bool is_default(const char* key);

// The theme's colours as the Look global has them (globals.dil), for what
// C++ draws itself: the window previews (thumbs.cpp). 0xRRGGBB each.
struct ThemeColors
{
    bool     dark   = true;
    uint32_t menuBg = 0x242424;
    uint32_t text   = 0xE8E8E8;
    uint32_t textDim = 0x838383;   // halfway from the bar's colour to text
};
const ThemeColors& theme();
// Windows' light or dark mode or its accent colour changed: the theme made
// again when it is "Windows" (theme 11), which follows them.
void system_colors_changed();

// After any value changed, with its key ("" when all may have).
void on_change(std::function<void(const std::string& key)> fn);

// Values set in the last moments, written to winzee.db now (a value is
// written once it has been still a moment): as the shell ends.
void flush();

// The settings read again from winzee.db, over whatever is in use: values set
// but not written are dropped, not owed. For a batch that is not kept (a
// backup's import that failed): what runs is then what is stored, and nothing
// of the batch is written later.
void reload();

// Many settings set together (a backup read in, the winzoo import): while one
// is alive, values are written in one transaction of winzee.db's and set on
// Cfg, and what follows from a change -- the theme, every on_change listener
// -- waits; once the last one ends, it is committed and on_change("") runs
// once: one commit and one refresh of the bars for a backup's 150 settings.
// Nests. Anything else written to winzee.db meanwhile (pins, the tray's
// lists) joins the transaction.
class Batch
{
public:
    Batch();
    ~Batch();
    Batch(const Batch&)            = delete;
    Batch& operator=(const Batch&) = delete;
    // Ends it now instead of at its destruction. False when winzee.db did not
    // take it (the outermost one commits): its pins and lists are as they
    // were, and the settings -- in use already -- are written later.
    bool finish();
    // Whether its transaction began (winzee.db busy at that instant: no).
    // One that did not is no batch to write under: each write would go in on
    // its own, and "nothing of it is kept" keep some of it.
    bool began() const;
    // Gives it up instead: nothing of it is kept. The outermost one rolls its
    // transaction back -- the settings, and whatever else was written to
    // winzee.db under it -- and the settings in use are read again from
    // winzee.db (reload), so what runs is what is stored. An inner one only
    // ends; the outer decides.
    void abandon();

private:
    bool done_ = false;
    bool ok_   = true;
};

// Every key, in the table's order.
std::vector<std::string> keys();

} // namespace settings
} // namespace wz
