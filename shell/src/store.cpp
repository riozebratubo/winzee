#include "src/store.h"

#include "winzee.qry.h"

#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <cmath>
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

// Whether a list's old rows went, before its new ones are written. Refused
// (winzee.db busy for a moment) with the next statements getting through, the
// new rows were written beside the old: pins at places already taken were
// dropped, and the tray's lists became a mix of both. Said, and the list left
// as it was. `t`, the caller's transaction, is ended
// here then: it holds nothing.
template <typename Result>
bool cleared(dil::sql::Transaction& t, const char* what, Result r)
{
    if (r.success)
        return true;
    warn(what, r.summary());
    (void)t.commit();
    return false;
}

// A list's row that was not written (a full disk): said. The list was saved
// without it, and nothing told why it came back short.
template <typename Result>
void said_if_not(const char* what, Result r)
{
    if (!r.success)
        warn(what, r.summary());
}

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

bool open()
{
    if (g_db.is_open())
        return true;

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

    std::string path = g_folder + "\\winzee.db";
    if (!g_db.open(path.c_str()))
    {
        warn("open", g_db.error());
        return false;
    }
    auto m = qry::winzee::migrate(g_db);
    if (!m.success)
    {
        warn("migrate", m.summary());
        g_db.close();
        return false;
    }
    return true;
}

bool is_open() { return g_db.is_open(); }

unsigned read_failures() { return g_read_failures; }

dil::sql::Database& db() { return g_db; }

std::string folder() { return g_folder; }

std::string meta(const char* k)
{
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
    if (!is_open() || !may_write(std::string("meta ") + k))
        return;
    auto r = qry::Meta::SetMeta().set_k(k).set_v(v).run(g_db);
    if (!r.success)
        warn("set_meta", r.summary());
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
    if (!is_open() || !may_write(pins_name((int)list, monitor)))
        return;
    g_pins.erase(std::make_pair((int)list, monitor));
    g_pin_monitors.erase((int)list);
    dil::sql::Transaction t(g_db);
    if (!cleared(t, "set_pins", qry::Pins::ClearPins().set_list((int)list).set_monitor(monitor).run(g_db)))
        return;
    int pos = 0;
    for (const auto& p : paths)
        said_if_not("set_pins",
                    qry::Pins::AddPin().set_list((int)list).set_monitor(monitor).set_pos(pos++).set_path(p).run(g_db));
    if (!t.commit())
        warn("set_pins", g_db.error());
}

bool has_user_data()
{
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
    if (!is_open() || path.empty())
        return {};
    const auto& all = open_ins();
    auto        it  = all.find(path);
    return it == all.end() ? std::string() : it->second;
}

void set_pin_open_in(const std::string& path, const std::string& dir)
{
    if (!is_open() || path.empty())
        return;
    g_open_in.reset();
    dil::sql::Transaction t(g_db);
    auto r = qry::PinOptions::SetPinOpenIn().set_path(path).set_open_in(dir).run(g_db);
    if (!r.success)
        warn("set_pin_open_in", r.summary());
    if (dir.empty())
        qry::PinOptions::DropEmptyPinOptions().run(g_db);
    if (!t.commit())
        warn("set_pin_open_in", g_db.error());
}

std::map<std::string, std::string> pin_open_ins()
{
    if (!is_open())
        return {};
    return open_ins();
}

void set_pin_open_ins(const std::map<std::string, std::string>& all)
{
    if (!is_open())
        return;
    g_open_in.reset();
    dil::sql::Transaction t(g_db);
    if (!cleared(t, "set_pin_open_ins", qry::PinOptions::ClearPinOpenIns().run(g_db)))
        return;
    // Each row's write looked at, as the lists' (said_if_not): a backup's
    // import said "Imported" with rows refused, and nothing told which.
    // The same for the layouts, picks and launches below.
    for (const auto& [path, dir] : all)
        if (!path.empty() && !dir.empty())
            said_if_not("set_pin_open_ins", qry::PinOptions::SetPinOpenIn().set_path(path).set_open_in(dir).run(g_db));
    qry::PinOptions::DropEmptyPinOptions().run(g_db);
    if (!t.commit())
        warn("set_pin_open_ins", g_db.error());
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
    if (!is_open() || path.empty())
        return {};
    const auto& all = places();
    auto        it  = all.find(path);
    return it == all.end() ? std::string() : it->second;
}

void set_pin_place(const std::string& path, const std::string& place)
{
    if (!is_open() || path.empty())
        return;
    g_place.reset();
    dil::sql::Transaction t(g_db);
    auto r = qry::PinOptions::SetPinPlace().set_path(path).set_place(place).run(g_db);
    if (!r.success)
        warn("set_pin_place", r.summary());
    if (place.empty())
        qry::PinOptions::DropEmptyPinOptions().run(g_db);
    if (!t.commit())
        warn("set_pin_place", g_db.error());
}

std::map<std::string, std::string> pin_places()
{
    if (!is_open())
        return {};
    return places();
}

void set_pin_places(const std::map<std::string, std::string>& all)
{
    if (!is_open())
        return;
    g_place.reset();
    dil::sql::Transaction t(g_db);
    if (!cleared(t, "set_pin_places", qry::PinOptions::ClearPinPlaces().run(g_db)))
        return;
    for (const auto& [path, place] : all)
        if (!path.empty() && !place.empty())
            said_if_not("set_pin_places", qry::PinOptions::SetPinPlace().set_path(path).set_place(place).run(g_db));
    qry::PinOptions::DropEmptyPinOptions().run(g_db);
    if (!t.commit())
        warn("set_pin_places", g_db.error());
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
    if (!is_open() || path.empty())
        return {};
    const auto& all = names();
    auto        it  = all.find(path);
    return it == all.end() ? std::string() : it->second;
}

void set_pin_name(const std::string& path, const std::string& name)
{
    if (!is_open() || path.empty())
        return;
    g_pin_names.reset();
    dil::sql::Transaction t(g_db);
    auto r = qry::PinOptions::SetPinName().set_path(path).set_name(name).run(g_db);
    if (!r.success)
        warn("set_pin_name", r.summary());
    if (name.empty())
        qry::PinOptions::DropEmptyPinOptions().run(g_db);
    if (!t.commit())
        warn("set_pin_name", g_db.error());
}

std::map<std::string, std::string> pin_names()
{
    if (!is_open())
        return {};
    return names();
}

void set_pin_names(const std::map<std::string, std::string>& all)
{
    if (!is_open())
        return;
    g_pin_names.reset();
    dil::sql::Transaction t(g_db);
    if (!cleared(t, "set_pin_names", qry::PinOptions::ClearPinNames().run(g_db)))
        return;
    for (const auto& [path, name] : all)
        if (!path.empty() && !name.empty())
            said_if_not("set_pin_names", qry::PinOptions::SetPinName().set_path(path).set_name(name).run(g_db));
    qry::PinOptions::DropEmptyPinOptions().run(g_db);
    if (!t.commit())
        warn("set_pin_names", g_db.error());
}

void note_launch(const std::string& path)
{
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
    if (!is_open())
        return;
    dil::sql::Transaction t(g_db);
    if (!cleared(t, "set_picks", qry::Picks::ClearPicks().run(g_db)))
        return;
    for (const auto& p : all)
        if (!p.query.empty() && !p.path.empty() && p.query.find('\n') == std::string::npos && p.score > 0)
            said_if_not("set_picks", qry::Picks::NotePick()
                                         .set_k(p.query + "\n" + p.path)
                                         .set_at(p.last)
                                         .set_score(p.score)
                                         .set_known(1)
                                         .run(g_db));
    if (!t.commit())
        warn("set_picks", g_db.error());
}

std::vector<Launch> launches()
{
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
    if (!is_open())
        return;
    dil::sql::Transaction t(g_db);
    if (!cleared(t, "set_launches", qry::Launches::ClearLaunches().run(g_db)))
        return;
    for (const auto& l : all)
        if (!l.path.empty() && l.count > 0)
            said_if_not("set_launches",
                        qry::Launches::PutLaunch().set_path(l.path).set_count(l.count).set_at(l.last).set_score(l.score).run(g_db));
    if (!t.commit())
        warn("set_launches", g_db.error());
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
    if (!is_open())
        return {};
    return cached_list(g_tray_order, "tray_order", qry::TrayOrder::TrayOrderAll());
}

void set_tray_order(const std::vector<std::string>& keys)
{
    if (!is_open() || !may_write("tray_order"))
        return;
    g_tray_order.reset();
    dil::sql::Transaction t(g_db);
    if (!cleared(t, "set_tray_order", qry::TrayOrder::ClearTrayOrder().run(g_db)))
        return;
    int pos = 0;
    for (const auto& k : keys)
        said_if_not("set_tray_order", qry::TrayOrder::AddTrayOrder().set_pos(pos++).set_key(k).run(g_db));
    if (!t.commit())
        warn("set_tray_order", g_db.error());
}

std::vector<std::string> task_order()
{
    if (!is_open())
        return {};
    return cached_list(g_task_order, "task_order", qry::TaskOrder::TaskOrderAll());
}

void set_task_order(const std::vector<std::string>& keys)
{
    if (!is_open() || !may_write("task_order"))
        return;
    g_task_order.reset();
    dil::sql::Transaction t(g_db);
    if (!cleared(t, "set_task_order", qry::TaskOrder::ClearTaskOrder().run(g_db)))
        return;
    int pos = 0;
    for (const auto& k : keys)
        said_if_not("set_task_order", qry::TaskOrder::AddTaskOrder().set_pos(pos++).set_key(k).run(g_db));
    if (!t.commit())
        warn("set_task_order", g_db.error());
}

std::vector<std::string> tray_hidden()
{
    if (!is_open())
        return {};
    return cached_list(g_tray_hidden, "tray_hidden", qry::TrayHidden::TrayHiddenAll());
}

void set_tray_hidden(const std::vector<std::string>& keys)
{
    if (!is_open() || !may_write("tray_hidden"))
        return;
    g_tray_hidden.reset();
    dil::sql::Transaction t(g_db);
    if (!cleared(t, "set_tray_hidden", qry::TrayHidden::ClearTrayHidden().run(g_db)))
        return;
    for (const auto& k : keys)
        said_if_not("set_tray_hidden", qry::TrayHidden::AddTrayHidden().set_key(k).run(g_db));
    if (!t.commit())
        warn("set_tray_hidden", g_db.error());
}

std::vector<std::string> tray_removed()
{
    if (!is_open())
        return {};
    return cached_list(g_tray_removed, "tray_removed", qry::TrayRemoved::TrayRemovedAll());
}

void set_tray_removed(const std::vector<std::string>& keys)
{
    if (!is_open() || !may_write("tray_removed"))
        return;
    g_tray_removed.reset();
    dil::sql::Transaction t(g_db);
    if (!cleared(t, "set_tray_removed", qry::TrayRemoved::ClearTrayRemoved().run(g_db)))
        return;
    for (const auto& k : keys)
        said_if_not("set_tray_removed", qry::TrayRemoved::AddTrayRemoved().set_key(k).run(g_db));
    if (!t.commit())
        warn("set_tray_removed", g_db.error());
}

} // namespace store
} // namespace wz
