#include "src/store.h"
#include "src/frame_thread.h"

#include "winzee.qry.h"

#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <string.h>   // _stricmp (same_path)

#include <cmath>
#include <ctime>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace wz {
namespace store {

namespace {

dil::sql::Database g_db;
std::string        g_folder;
unsigned           g_read_failures = 0;   // read_failures()
OpenProblem        g_open_problem  = OpenProblem::None;

void warn(const char* what, const std::string& detail)
{
    dil::log_warning("winzee", "store: %s: %s", what, detail.c_str());
}

// Whether a read for one of the caches below worked. A failed one (the
// database busy, or damaged) is said and not kept: kept, its empty answer
// stood for the list until the next write -- and a write made from it (a
// pin added to a list read as empty) put that empty list in place of the
// user's own.
template <typename Result>
bool read_ok(const char* what, Result& r)   // (summary() may not be const)
{
    if (r.success)
        return true;
    ++g_read_failures;
    warn(what, r.summary());
    return false;
}

// The lists whose last read failed, by name. What a caller was handed then
// was empty, and its write -- the list it read with a pin added -- would still
// put that one pin in place of the user's whole list, not caching it aside.
// Such a write is refused; the next read that works
// (each refresh reads) lets writes through again.
std::set<std::string> g_unread;

template <typename Result>
bool read_list_ok(const std::string& list, Result& r)
{
    if (read_ok(list.c_str(), r))
    {
        g_unread.erase(list);
        return true;
    }
    g_unread.insert(list);
    return false;
}

bool may_write(const std::string& list)
{
    if (!g_unread.count(list))
        return true;
    warn("not written: it could not be read", list);
    return false;
}

// A list (or one row) written to winzee.db: its transaction, and whether every
// statement of it worked so far. The first that did not is said, the rest are
// skipped, and nothing is committed -- the transaction is rolled back as this
// goes, so a list is written whole or stays as it was (never the part of it
// that got through a full disk or a busy file, nor new rows beside old ones
// that were not cleared). Inside a settings::Batch this is a savepoint of its
// transaction: only this list is taken back, and write_failures() tells the
// batch.
unsigned g_write_failures = 0;   // write_failures()

class Write
{
public:
    explicit Write(const char* what) : what_(what), t_(g_db)
    {
        if (!t_.ok())
            fail(g_db.error());
    }
    // One statement's result: false once anything failed.
    template <typename Result>
    bool step(Result r)
    {
        if (ok_ && !r.success)
            fail(r.summary());
        return ok_;
    }
    bool ok() const { return ok_; }
    // Commits when everything worked. False: nothing of it was written.
    bool done()
    {
        if (ok_ && !t_.commit())
            fail(g_db.error());
        return ok_;
    }

private:
    void fail(const std::string& why)
    {
        ok_ = false;
        ++g_write_failures;
        warn(what_, why + " (nothing of it written)");
    }
    const char*           what_;
    dil::sql::Transaction t_;
    bool                  ok_ = true;
};

std::string pins_name(int list, const std::string& monitor)
{
    return "pins " + std::to_string(list) + " " + monitor;
}

} // namespace

// Now, in Unix seconds (what the launches and picks are stamped with): one
// place for it -- three functions below each worked it out for themselves,
// and src/apps.cpp once more.
int64_t unix_now()
{
    FILETIME ft{};
    ::GetSystemTimeAsFileTime(&ft);
    return (int64_t)((((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000000ULL) - 11644473600LL;
}

std::string narrow(const std::wstring& w)
{
    if (w.empty())
        return {};
    int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring widen(const std::string& s)
{
    if (s.empty())
        return {};
    int          n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

bool same_path(const std::string& a, const std::string& b)
{
    if (a == b)
        return true;
    // ASCII alone (most paths): no conversion.
    auto ascii = [](const std::string& s) {
        for (unsigned char c : s)
            if (c >= 0x80)
                return false;
        return true;
    };
    if (ascii(a) && ascii(b))
        return _stricmp(a.c_str(), b.c_str()) == 0;
    const std::wstring x = widen(a), y = widen(b);
    return ::CompareStringOrdinal(x.data(), (int)x.size(), y.data(), (int)y.size(), TRUE) == CSTR_EQUAL;
}

bool open()
{
    if (g_db.is_open())
        return true;

    g_open_problem = OpenProblem::Failed;   // until open_at says otherwise
    PWSTR local = nullptr;
    if (FAILED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &local)))
    {
        warn("no LocalAppData", "");
        return false;
    }
    std::wstring dir = std::wstring(local) + L"\\winzee";
    ::CoTaskMemFree(local);
    ::CreateDirectoryW(dir.c_str(), nullptr);   // there already: fine
    g_folder = narrow(dir);

    return open_at(g_folder + "\\winzee.db");
}

namespace {

// The schema this build's statements were checked against: the highest
// Migration of winzee.qry.
constexpr int64_t kSchemaVersion = 13;

// The file is no database any more -- not one merely busy or unwritable
// (SQLITE_CORRUPT, SQLITE_NOTADB; extended codes included).
bool damaged(int code) { return (code & 0xff) == 11 || (code & 0xff) == 26; }

// One try: opened and brought up to date. `code`: SQLite's, on a failure.
bool open_once(const std::string& path, int& code)
{
    code = 0;
    if (!g_db.open(path.c_str()))
    {
        code = g_db.error_code();
        warn("open", g_db.error());
        return false;
    }
    auto m = qry::winzee::migrate(g_db);
    if (!m.success)
    {
        code = g_db.error_code();
        warn("migrate", m.summary());
        g_db.close();
        return false;
    }
    return true;
}

} // namespace

bool open_at(const std::string& path)
{
    if (g_db.is_open())
        return true;
    g_open_problem = OpenProblem::None;
    int code       = 0;
    if (!open_once(path, code))
    {
        g_open_problem = OpenProblem::Failed;
        if (!damaged(code))
            return false;
        // Damaged: set aside under another name (nothing of it is thrown
        // away) and a new one started -- else every start ran with nothing
        // kept, for good, and only the log said so.
        const std::string aside = path + ".damaged-" + std::to_string((long long)time(nullptr));
        if (!::MoveFileExW(widen(path).c_str(), widen(aside).c_str(), 0))
            return false;
        for (const char* ext : { "-wal", "-shm" })   // (not there: fine)
            ::MoveFileExW(widen(path + ext).c_str(), widen(aside + ext).c_str(), 0);
        dil::log_warning("winzee", "store: winzee.db is damaged: kept as %s, a new one started", aside.c_str());
        if (!open_once(path, code))
            return false;
        g_open_problem = OpenProblem::Replaced;
        return true;
    }
    // Written by a later Winzee (a schema this build's statements were never
    // checked against): left alone, not read or written as if it were ours.
    if (g_db.user_version() > kSchemaVersion)
    {
        warn("open", "winzee.db is from a newer Winzee (schema " + std::to_string((long long)g_db.user_version()) + ")");
        g_db.close();
        g_open_problem = OpenProblem::Newer;
        return false;
    }
    return true;
}

OpenProblem open_problem() { return g_open_problem; }

bool is_open() { return g_db.is_open(); }

unsigned read_failures() { return g_read_failures; }

unsigned write_failures() { return g_write_failures; }

dil::sql::Database& db() { return g_db; }

std::string folder() { return g_folder; }

std::string meta(const char* k)
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return {};
    // A failed read is "unset" to the caller, and -- as the lists' (g_unread)
    // -- its write is refused until a read works: the buttons' saved order and
    // the tray icons already placed were each written over by what was made
    // from nothing.
    auto r = qry::Meta::AllMeta().run(g_db);
    if (!read_list_ok(std::string("meta ") + k, r))
        return {};
    auto it = r.values.find(k);
    return it == r.values.end() ? std::string() : it->second;
}

void set_meta(const char* k, const std::string& v)
{
    WZ_FRAME_THREAD();
    if (!is_open() || !may_write(std::string("meta ") + k))
        return;
    auto r = qry::Meta::SetMeta().set_k(k).set_v(v).run(g_db);
    if (!r.success)
    {
        ++g_write_failures;
        warn("set_meta", r.summary());
    }
}

// Each pinned list once read, kept until it is written (set_pins is the only
// writer): the bar's pins are read again on every window change while they
// step aside for running apps.
namespace {
std::map<std::pair<int, std::string>, std::vector<std::string>> g_pins;
// Each list's monitors, as read (list_key asks on every pins refresh); gone
// with any write to that list.
std::map<int, std::vector<std::string>> g_pin_monitors;
} // namespace

std::vector<std::string> pins(PinList list, const std::string& monitor)
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return {};
    const auto key = std::make_pair((int)list, monitor);
    auto       it  = g_pins.find(key);
    if (it == g_pins.end())
    {
        auto r = qry::Pins::PinsOf().set_list((int)list).set_monitor(monitor).run(g_db);
        if (!read_list_ok(pins_name((int)list, monitor), r))
            return r.values;   // not kept: read again next time (read_ok)
        it = g_pins.emplace(key, std::move(r.values)).first;
    }
    return it->second;
}

std::vector<std::string> pin_monitors(PinList list)
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return {};
    auto it = g_pin_monitors.find((int)list);
    if (it == g_pin_monitors.end())
    {
        auto r = qry::Pins::PinMonitors().set_list((int)list).run(g_db);
        if (!read_list_ok("pin_monitors " + std::to_string((int)list), r))   // has_user_data asks g_unread
            return r.values;
        it = g_pin_monitors.emplace((int)list, std::move(r.values)).first;
    }
    return it->second;
}

void set_pins(PinList list, const std::string& monitor, const std::vector<std::string>& paths)
{
    WZ_FRAME_THREAD();
    if (!is_open() || !may_write(pins_name((int)list, monitor)))
        return;
    g_pins.erase(std::make_pair((int)list, monitor));
    g_pin_monitors.erase((int)list);
    Write w("set_pins");
    w.step(qry::Pins::ClearPins().set_list((int)list).set_monitor(monitor).run(g_db));
    int pos = 0;
    for (const auto& p : paths)
        if (!w.ok() ||
            !w.step(qry::Pins::AddPin().set_list((int)list).set_monitor(monitor).set_pos(pos++).set_path(p).run(g_db)))
            break;
    w.done();
}

bool has_user_data()
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return true;
    auto r = qry::Settings::AllSettings().run(g_db);
    if (!read_ok("settings", r) || !r.values.empty())
        return true;
    for (const PinList list : { BarPins, MenuPins })
        if (!pins(list, "").empty() || !pin_monitors(list).empty())
            return true;
    return !g_unread.empty();   // a list that could not be read
}

// The pins' options, read once (every launch of a pin asks) and kept; the
// setters below are their only writers.
namespace {
std::optional<std::map<std::string, std::string>> g_open_in;

const std::map<std::string, std::string>& open_ins()
{
    if (!g_open_in)
    {
        auto r = qry::PinOptions::AllPinOpenIn().run(g_db);
        std::map<std::string, std::string> all;
        for (const auto& [path, dir] : r.values)
            if (!dir.empty())
                all[path] = dir;
        if (!read_ok("pin_open_in", r))
        {
            static std::map<std::string, std::string> unread;   // this answer only (read_ok)
            unread = std::move(all);
            return unread;
        }
        g_open_in = std::move(all);
    }
    return *g_open_in;
}
} // namespace

std::string pin_open_in(const std::string& path)
{
    WZ_FRAME_THREAD();
    if (!is_open() || path.empty())
        return {};
    const auto& all = open_ins();
    auto        it  = all.find(path);
    return it == all.end() ? std::string() : it->second;
}

void set_pin_open_in(const std::string& path, const std::string& dir)
{
    WZ_FRAME_THREAD();
    if (!is_open() || path.empty())
        return;
    g_open_in.reset();
    Write w("set_pin_open_in");
    w.step(qry::PinOptions::SetPinOpenIn().set_path(path).set_open_in(dir).run(g_db));
    if (w.ok() && dir.empty())
        w.step(qry::PinOptions::DropEmptyPinOptions().run(g_db));
    w.done();
}

std::map<std::string, std::string> pin_open_ins()
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return {};
    return open_ins();
}

void set_pin_open_ins(const std::map<std::string, std::string>& all)
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return;
    g_open_in.reset();
    Write w("set_pin_open_ins");
    w.step(qry::PinOptions::ClearPinOpenIns().run(g_db));
    for (const auto& [path, dir] : all)
        if (w.ok() && !path.empty() && !dir.empty())
            w.step(qry::PinOptions::SetPinOpenIn().set_path(path).set_open_in(dir).run(g_db));
    if (w.ok())
        w.step(qry::PinOptions::DropEmptyPinOptions().run(g_db));
    w.done();
}

// The pins' window layouts, kept as the folders are.
namespace {
std::optional<std::map<std::string, std::string>> g_place;

const std::map<std::string, std::string>& places()
{
    if (!g_place)
    {
        auto r = qry::PinOptions::AllPinPlace().run(g_db);
        std::map<std::string, std::string> all;
        for (const auto& [path, place] : r.values)
            if (!place.empty())
                all[path] = place;
        if (!read_ok("pin_place", r))
        {
            static std::map<std::string, std::string> unread;   // this answer only (read_ok)
            unread = std::move(all);
            return unread;
        }
        g_place = std::move(all);
    }
    return *g_place;
}
} // namespace

std::string pin_place(const std::string& path)
{
    WZ_FRAME_THREAD();
    if (!is_open() || path.empty())
        return {};
    const auto& all = places();
    auto        it  = all.find(path);
    return it == all.end() ? std::string() : it->second;
}

void set_pin_place(const std::string& path, const std::string& place)
{
    WZ_FRAME_THREAD();
    if (!is_open() || path.empty())
        return;
    g_place.reset();
    Write w("set_pin_place");
    w.step(qry::PinOptions::SetPinPlace().set_path(path).set_place(place).run(g_db));
    if (w.ok() && place.empty())
        w.step(qry::PinOptions::DropEmptyPinOptions().run(g_db));
    w.done();
}

std::map<std::string, std::string> pin_places()
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return {};
    return places();
}

void set_pin_places(const std::map<std::string, std::string>& all)
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return;
    g_place.reset();
    Write w("set_pin_places");
    w.step(qry::PinOptions::ClearPinPlaces().run(g_db));
    for (const auto& [path, place] : all)
        if (w.ok() && !path.empty() && !place.empty())
            w.step(qry::PinOptions::SetPinPlace().set_path(path).set_place(place).run(g_db));
    if (w.ok())
        w.step(qry::PinOptions::DropEmptyPinOptions().run(g_db));
    w.done();
}

// The pins' display names, kept as the folders are.
namespace {
std::optional<std::map<std::string, std::string>> g_pin_names;

const std::map<std::string, std::string>& names()
{
    if (!g_pin_names)
    {
        auto r = qry::PinOptions::AllPinName().run(g_db);
        std::map<std::string, std::string> all;
        for (const auto& [path, name] : r.values)
            if (!name.empty())
                all[path] = name;
        if (!read_ok("pin_name", r))
        {
            static std::map<std::string, std::string> unread;   // this answer only (read_ok)
            unread = std::move(all);
            return unread;
        }
        g_pin_names = std::move(all);
    }
    return *g_pin_names;
}
} // namespace

std::string pin_name(const std::string& path)
{
    WZ_FRAME_THREAD();
    if (!is_open() || path.empty())
        return {};
    const auto& all = names();
    auto        it  = all.find(path);
    return it == all.end() ? std::string() : it->second;
}

void set_pin_name(const std::string& path, const std::string& name)
{
    WZ_FRAME_THREAD();
    if (!is_open() || path.empty())
        return;
    g_pin_names.reset();
    Write w("set_pin_name");
    w.step(qry::PinOptions::SetPinName().set_path(path).set_name(name).run(g_db));
    if (w.ok() && name.empty())
        w.step(qry::PinOptions::DropEmptyPinOptions().run(g_db));
    w.done();
}

std::map<std::string, std::string> pin_names()
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return {};
    return names();
}

void set_pin_names(const std::map<std::string, std::string>& all)
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return;
    g_pin_names.reset();
    Write w("set_pin_names");
    w.step(qry::PinOptions::ClearPinNames().run(g_db));
    for (const auto& [path, name] : all)
        if (w.ok() && !path.empty() && !name.empty())
            w.step(qry::PinOptions::SetPinName().set_path(path).set_name(name).run(g_db));
    if (w.ok())
        w.step(qry::PinOptions::DropEmptyPinOptions().run(g_db));
    w.done();
}

// The pins' parameters, kept as the folders are.
namespace {
std::optional<std::map<std::string, std::string>> g_pin_params;

const std::map<std::string, std::string>& params_by_path()
{
    if (!g_pin_params)
    {
        auto r = qry::PinOptions::AllPinParams().run(g_db);
        std::map<std::string, std::string> all;
        for (const auto& [path, params] : r.values)
            if (!params.empty())
                all[path] = params;
        if (!read_ok("pin_params", r))
        {
            static std::map<std::string, std::string> unread;   // this answer only (read_ok)
            unread = std::move(all);
            return unread;
        }
        g_pin_params = std::move(all);
    }
    return *g_pin_params;
}
} // namespace

std::string pin_params(const std::string& path)
{
    WZ_FRAME_THREAD();
    if (!is_open() || path.empty())
        return {};
    const auto& all = params_by_path();
    auto        it  = all.find(path);
    return it == all.end() ? std::string() : it->second;
}

void set_pin_params(const std::string& path, const std::string& params)
{
    WZ_FRAME_THREAD();
    if (!is_open() || path.empty())
        return;
    g_pin_params.reset();
    Write w("set_pin_params");
    w.step(qry::PinOptions::SetPinParams().set_path(path).set_params(params).run(g_db));
    if (w.ok() && params.empty())
        w.step(qry::PinOptions::DropEmptyPinOptions().run(g_db));
    w.done();
}

std::map<std::string, std::string> all_pin_params()
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return {};
    return params_by_path();
}

void set_all_pin_params(const std::map<std::string, std::string>& all)
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return;
    g_pin_params.reset();
    Write w("set_all_pin_params");
    w.step(qry::PinOptions::ClearPinParams().run(g_db));
    for (const auto& [path, params] : all)
        if (w.ok() && !path.empty() && !params.empty())
            w.step(qry::PinOptions::SetPinParams().set_path(path).set_params(params).run(g_db));
    if (w.ok())
        w.step(qry::PinOptions::DropEmptyPinOptions().run(g_db));
    w.done();
}

void note_launch(const std::string& path)
{
    WZ_FRAME_THREAD();
    if (!is_open() || path.empty())
        return;
    const int64_t unix_s = unix_now();
    // Its score as of its last launch, decayed to now, and this one added.
    const auto   score = qry::Launches::LaunchScoreOf().set_path(path).run(g_db);
    const auto   last  = qry::Launches::LaunchLastOf().set_path(path).run(g_db);
    // Not known -- never launched, or not read: the statement tells which by
    // the row (NoteLaunch), and never starts a score that is there over.
    const bool   known = score.scalar && last.scalar;
    const double now   = (known ? launch_score_now(*score.scalar, *last.scalar, unix_s) : 0.0) + 1.0;
    auto r = qry::Launches::NoteLaunch().set_path(path).set_at(unix_s).set_score(now).set_known(known ? 1 : 0).run(g_db);
    if (!r.success)
        warn("note_launch", r.summary());
}

double launch_score_now(double score, int64_t last, int64_t now)
{
    if (score <= 0)
        return 0;
    const double days = now > last ? (double)(now - last) / 86400.0 : 0.0;
    return score * std::exp2(-days / kLaunchHalfLifeDays);
}

void drop_old_launches()
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return;
    // Two years: long past where "how lately" still counts for anything
    // (apps.cpp usage_of gives its least after half a year).
    constexpr int64_t kKeptSeconds = 2LL * 365 * 24 * 60 * 60;
    const int64_t     unix_s       = unix_now();
    auto r = qry::Launches::DropLaunchesBefore().set_at(unix_s - kKeptSeconds).run(g_db);
    if (!r.success)
        warn("drop_old_launches", r.summary());
    // The search's picks of that age with them: their score is nothing by then.
    auto p = qry::Picks::DropPicksBefore().set_at(unix_s - kKeptSeconds).run(g_db);
    if (!p.success)
        warn("drop_old_picks", p.summary());
}

void note_pick(const std::string& query, const std::string& path)
{
    WZ_FRAME_THREAD();
    if (!is_open() || query.empty() || path.empty() || query.find('\n') != std::string::npos)
        return;
    const int64_t     unix_s = unix_now();
    const std::string k     = query + "\n" + path;
    const auto        score = qry::Picks::PickScoreOf().set_k(k).run(g_db);
    const auto        last  = qry::Picks::PickLastOf().set_k(k).run(g_db);
    const bool   known = score.scalar && last.scalar;   // (as note_launch)
    const double now   = (known ? launch_score_now(*score.scalar, *last.scalar, unix_s) : 0.0) + 1.0;
    auto r = qry::Picks::NotePick().set_k(k).set_at(unix_s).set_score(now).set_known(known ? 1 : 0).run(g_db);
    if (!r.success)
        warn("note_pick", r.summary());
}

std::vector<Pick> picks()
{
    WZ_FRAME_THREAD();
    std::vector<Pick> out;
    if (!is_open())
        return out;
    auto scored = qry::Picks::PickScores().run(g_db);
    auto timed  = qry::Picks::PickTimes().run(g_db);
    if (!read_ok("picks", scored) || !read_ok("picks", timed))
        return out;
    const auto& times = timed.values;
    for (const auto& [k, score] : scored.values)
    {
        const size_t cut = k.find('\n');
        if (cut == std::string::npos)
            continue;
        Pick p;
        p.query = k.substr(0, cut);
        p.path  = k.substr(cut + 1);
        p.score = score;
        if (auto t = times.find(k); t != times.end())
            p.last = t->second;
        out.push_back(std::move(p));
    }
    return out;
}

void set_picks(const std::vector<Pick>& all)
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return;
    Write w("set_picks");
    w.step(qry::Picks::ClearPicks().run(g_db));
    for (const auto& p : all)
        if (w.ok() && !p.query.empty() && !p.path.empty() && p.query.find('\n') == std::string::npos && p.score > 0)
            w.step(qry::Picks::NotePick()
                       .set_k(p.query + "\n" + p.path)
                       .set_at(p.last)
                       .set_score(p.score)
                       .set_known(1)
                       .run(g_db));
    w.done();
}

std::vector<Launch> launches()
{
    WZ_FRAME_THREAD();
    std::vector<Launch> out;
    if (!is_open())
        return out;
    auto counted = qry::Launches::LaunchCounts().run(g_db);
    auto timed   = qry::Launches::LaunchTimes().run(g_db);
    auto scored  = qry::Launches::LaunchScores().run(g_db);
    if (!read_ok("launches", counted) || !read_ok("launches", timed) || !read_ok("launches", scored))
        return out;
    const auto& times  = timed.values;
    const auto& scores = scored.values;
    for (const auto& [path, count] : counted.values)
    {
        Launch l;
        l.path  = path;
        l.count = count;
        if (auto t = times.find(path); t != times.end())
            l.last = t->second;
        if (auto s = scores.find(path); s != scores.end())
            l.score = s->second;
        out.push_back(std::move(l));
    }
    return out;
}

void set_launches(const std::vector<Launch>& all)
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return;
    Write w("set_launches");
    w.step(qry::Launches::ClearLaunches().run(g_db));
    for (const auto& l : all)
        if (w.ok() && !l.path.empty() && l.count > 0)
            w.step(qry::Launches::PutLaunch().set_path(l.path).set_count(l.count).set_at(l.last).set_score(l.score).run(g_db));
    w.done();
}

// The tray lists are read on every tray change (each icon update): kept here
// once read, and read again after a write -- every writer goes through the
// setters below (the tray, the settings window, backup, the winzoo import).
namespace {
std::optional<std::vector<std::string>> g_tray_order, g_tray_hidden, g_tray_removed, g_task_order;

// `cache` filled from `query`'s answer when it is a good one (read_ok); its
// answer either way.
template <typename Query>
std::vector<std::string> cached_list(std::optional<std::vector<std::string>>& cache, const char* what, Query query)
{
    if (cache)
        return *cache;
    auto r = query.run(g_db);
    if (!read_list_ok(what, r))
        return r.values;
    cache = r.values;
    return std::move(r.values);
}
} // namespace

std::vector<std::string> tray_order()
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return {};
    return cached_list(g_tray_order, "tray_order", qry::TrayOrder::TrayOrderAll());
}

void set_tray_order(const std::vector<std::string>& keys)
{
    WZ_FRAME_THREAD();
    if (!is_open() || !may_write("tray_order"))
        return;
    g_tray_order.reset();
    Write w("set_tray_order");
    w.step(qry::TrayOrder::ClearTrayOrder().run(g_db));
    int pos = 0;
    for (const auto& k : keys)
        if (!w.ok() || !w.step(qry::TrayOrder::AddTrayOrder().set_pos(pos++).set_key(k).run(g_db)))
            break;
    w.done();
}

std::vector<std::string> task_order()
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return {};
    return cached_list(g_task_order, "task_order", qry::TaskOrder::TaskOrderAll());
}

void set_task_order(const std::vector<std::string>& keys)
{
    WZ_FRAME_THREAD();
    if (!is_open() || !may_write("task_order"))
        return;
    g_task_order.reset();
    Write w("set_task_order");
    w.step(qry::TaskOrder::ClearTaskOrder().run(g_db));
    int pos = 0;
    for (const auto& k : keys)
        if (!w.ok() || !w.step(qry::TaskOrder::AddTaskOrder().set_pos(pos++).set_key(k).run(g_db)))
            break;
    w.done();
}

std::vector<std::string> tray_hidden()
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return {};
    return cached_list(g_tray_hidden, "tray_hidden", qry::TrayHidden::TrayHiddenAll());
}

void set_tray_hidden(const std::vector<std::string>& keys)
{
    WZ_FRAME_THREAD();
    if (!is_open() || !may_write("tray_hidden"))
        return;
    g_tray_hidden.reset();
    Write w("set_tray_hidden");
    w.step(qry::TrayHidden::ClearTrayHidden().run(g_db));
    for (const auto& k : keys)
        if (!w.ok() || !w.step(qry::TrayHidden::AddTrayHidden().set_key(k).run(g_db)))
            break;
    w.done();
}

std::vector<std::string> tray_removed()
{
    WZ_FRAME_THREAD();
    if (!is_open())
        return {};
    return cached_list(g_tray_removed, "tray_removed", qry::TrayRemoved::TrayRemovedAll());
}

void set_tray_removed(const std::vector<std::string>& keys)
{
    WZ_FRAME_THREAD();
    if (!is_open() || !may_write("tray_removed"))
        return;
    g_tray_removed.reset();
    Write w("set_tray_removed");
    w.step(qry::TrayRemoved::ClearTrayRemoved().run(g_db));
    for (const auto& k : keys)
        if (!w.ok() || !w.step(qry::TrayRemoved::AddTrayRemoved().set_key(k).run(g_db)))
            break;
    w.done();
}

void close()
{
    g_db.close();
    // Everything kept read of it: the next database opened is read afresh.
    g_pins.clear();
    g_pin_monitors.clear();
    g_open_in.reset();
    g_place.reset();
    g_pin_names.reset();
    g_pin_params.reset();
    g_tray_order.reset();
    g_tray_hidden.reset();
    g_tray_removed.reset();
    g_task_order.reset();
    g_unread.clear();
    g_read_failures  = 0;
    g_write_failures = 0;
}

} // namespace store
} // namespace wz
