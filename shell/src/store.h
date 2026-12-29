// winzee.db: the shell's one SQLite file, %LOCALAPPDATA%\winzee\winzee.db.
// Every statement is in src/winzee.qry. Frame thread only: the
// connection is opened once, at start, and every module runs its queries on it.
#pragma once

#include "dil/sql/dil_sql.h"

#include <map>
#include <string>
#include <vector>

namespace wz {
namespace store {

// Opens (making the folder and the file when missing) and migrates. False
// when it could not: the shell then runs on the defaults, saving nothing.
bool open();
// The same for a database at `path` (":memory:" for one of its own): what
// open() does once it knows where winzee.db is, and what the tests open
// (tests/store_test.cpp) -- never the user's own file.
bool open_at(const std::string& path);
// How the last open() went: None fine; Failed the file could not be opened
// or brought up to date (nothing is kept this run); Newer it is a later
// Winzee's (left alone, nothing kept); Replaced it was damaged, set aside
// beside itself and a new one started (open() true).
enum class OpenProblem { None, Failed, Newer, Replaced };
OpenProblem open_problem();
// Closed, and everything kept read of it forgotten; the failure counts start
// over. The shell never closes it (it goes with the process): for the tests.
void close();

bool                is_open();
// How many reads of the lists below have failed so far (each answered as an
// empty list): the same before and after reading them, what was read is whole.
unsigned            read_failures();
// How many writes below have failed so far. A list is written whole or not at
// all (one that fails is rolled back and stays as it was): the same before and
// after a run of writes, every one of them is in winzee.db.
unsigned            write_failures();
dil::sql::Database& db();

// The folder winzee.db is in, UTF-8.
std::string folder();

// The shell's own facts (the meta table): "" when unset -- or not readable
// now, and then not written over either, until a read of it works.
std::string meta(const char* k);
void        set_meta(const char* k, const std::string& v);
// Whether winzee.db holds settings or pins of the user's already -- or could
// not be asked (then taken as yes: nothing is written over).
bool        has_user_data();

// Pinned lists: list 0 the bar's, 1 the apps menu's top.
// monitor "" is the list every monitor shares.
enum PinList { BarPins = 0, MenuPins = 1 };
std::vector<std::string> pins(PinList list, const std::string& monitor);
std::vector<std::string> pin_monitors(PinList list);
// The list written whole, in one transaction.
void set_pins(PinList list, const std::string& monitor, const std::vector<std::string>& paths);

// A pinned app's "Open in" folder (its Options window), by the path it is
// pinned as: "" when none was set (it starts in its own folder). Setting ""
// takes the option off. All of them, for the backup, read and written whole.
std::string                        pin_open_in(const std::string& path);
void                               set_pin_open_in(const std::string& path, const std::string& dir);
std::map<std::string, std::string> pin_open_ins();
void                               set_pin_open_ins(const std::map<std::string, std::string>& all);
// Its window layout ("Window" in its Options): "" as the app places it (the
// launch as it always was), "max", "left", "right", "top", "bottom",
// "snap-right", "snap-left" (Windows' snap, that half first). The same
// shape as the folders.
std::string                        pin_place(const std::string& path);
void                               set_pin_place(const std::string& path, const std::string& place);
std::map<std::string, std::string> pin_places();
void                               set_pin_places(const std::map<std::string, std::string>& all);
// Its display name ("Name" in its Options): "" when the user has not changed
// it (pins.cpp default_name_of's then). The same shape again.
std::string                        pin_name(const std::string& path);
void                               set_pin_name(const std::string& path, const std::string& name);
std::map<std::string, std::string> pin_names();
void                               set_pin_names(const std::map<std::string, std::string>& all);
// The parameters it is started with ("Parameters" in its Options), as typed:
// "" none. The same shape again.
std::string                        pin_params(const std::string& path);
void                               set_pin_params(const std::string& path, const std::string& params);
std::map<std::string, std::string> all_pin_params();
void                               set_all_pin_params(const std::map<std::string, std::string>& all);

// The tray icons' order, keys "exeName|uID".
std::vector<std::string> tray_order();
void                     set_tray_order(const std::vector<std::string>& keys);
// The tray icons put in the overflow, by the same keys.
std::vector<std::string> tray_hidden();
void                     set_tray_hidden(const std::vector<std::string>& keys);
// The tray icons switched off (shown nowhere), by the same keys.
std::vector<std::string> tray_removed();
void                     set_tray_removed(const std::vector<std::string>& keys);

// The apps' order on the task buttons (tasks.cpp, keepAppOrder): app keys.
std::vector<std::string> task_order();
void                     set_task_order(const std::vector<std::string>& keys);

// One more start of `path` from winzee, now (the apps menu's search ranks by it).
void note_launch(const std::string& path);
// The launches of what was last started two years ago or more, forgotten
// (once, as the shell starts): the table kept every path ever started.
void drop_old_launches();

// How much a path is used: a score that each launch adds 1 to and that
// halves every kLaunchHalfLifeDays -- kept as it was at the last launch
// (Launch::last), and decayed to `now` here. A burst of recent use counts
// more than old use, smoothly, with no steps at fixed ages.
inline constexpr double kLaunchHalfLifeDays = 14.0;
double launch_score_now(double score, int64_t last, int64_t now);
// Now, in Unix seconds: what the launches and picks are stamped with, and what
// launch_score_now's `now` is. (src/apps.cpp worked it out again for itself.)
int64_t unix_now();

// The whole launch history (a settings backup): each path's count, when it
// was last started (Unix seconds) and its score then; and replaced by another.
struct Launch
{
    std::string path;
    int64_t     count = 0;
    int64_t     last  = 0;
    double      score = 0;
};
std::vector<Launch> launches();
void                set_launches(const std::vector<Launch>& all);

// What was picked for a query typed in the apps menu's search: `query` as the
// search folds it (UTF-8), `path` the app picked. Each pick adds 1 to a score
// that halves as the launches' does (launch_score_now).
void note_pick(const std::string& query, const std::string& path);
struct Pick
{
    std::string query;
    std::string path;
    double      score = 0;   // as it was at `last`
    int64_t     last  = 0;   // Unix seconds
};
std::vector<Pick> picks();
// Every pick replaced by `all` (a backup read in).
void              set_picks(const std::vector<Pick>& all);

// UTF-16 <-> UTF-8, for what Windows hands over.
std::string  narrow(const std::wstring& w);
std::wstring widen(const std::string& s);
// Whether two paths (UTF-8) are the same without regard to case, as Windows'
// file names are: every letter, not ASCII's alone ("C:\Área\App.lnk" is
// "c:\área\app.lnk"). Use this, not _stricmp, which goes byte by byte and
// folds A-Z only.
bool same_path(const std::string& a, const std::string& b);

} // namespace store
} // namespace wz
