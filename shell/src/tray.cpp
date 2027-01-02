#include "src/tray.h"
#include "src/frame_thread.h"
#include "src/tr.h"

#include "src/app.h"   // dp_px
#include "src/clock.h"
#include "src/bar_window.h"
#include "src/link.h"
#include "src/engine/path_util.h"   // GetWindowProcessPath
#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/model_sync.h"
#include "src/network.h"
#include "src/saved_order.h"
#include "src/settings.h"
#include "src/store.h"
#include "src/sysicons.h"
#include "src/tasks.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <objbase.h>   // StringFromGUID2
#include <shellapi.h>
#include <shlobj.h>   // SHGetKnownFolderPath

#include <algorithm>
#include <climits>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace wz {
namespace tray {

namespace {

struct Pixels
{
    std::vector<uint8_t> rgba;
    int                  w = 0, h = 0;
};

struct Item
{
    std::string key;        // identity: "g:<guid>" or "<hwnd>:<uid>"
    std::string orderKey;   // winzoo's "exe.exe|uID", for the saved order
    IpcTrayIcon rec;        // the latest, `icon` meaningless here
    int         slot = 0;   // its pixels' place in g_pixels
    uint32_t    seen = 0;   // arrival, for icons the saved order does not name
    // Windows' own network icon, drawn by winzee (src/network.h): glyphs, no
    // pixels, and its own clicks.
    bool        network = false;
    // The battery icon, winzee's own too (src/sysicons.h): Windows sends none.
    bool        battery = false;
    // Windows Security's state and "updates waiting", winzee's own too
    // (src/sysicons.h): each there only while Windows' own icon for it is not.
    bool        security = false;
    bool        updates  = false;
    // Not Explorer's: no app behind it to tell of clicks or the pointer.
    bool        own() const { return network || battery || security || updates; }
    // Its picture came (an HICON turned into pixels); without one, and with
    // trayIconFallbackExe, its program's icon (`exe`) is drawn instead.
    bool        hasPixels = false;
    std::string exe;
    // Its picture's number, the shell's own: moved only when the pixels are
    // other ones. winzee.dll's iconGen moves with every call that names an
    // icon, and many apps name the same one each second with a new tooltip:
    // the row took a new source and loaded the same picture again.
    uint32_t    picGen = 0;
};

// The network icon: Windows' own network icon's GUID (ManagedShell's
// NETWORK_GUID), so apps asking where it is (Shell_NotifyIconGetRect) are
// told where winzee shows it; and its place in the saved order.
const GUID        kNetworkGuid     = { 0x7820ae74, 0x23e3, 0x4229, { 0x82, 0xc1, 0xe4, 0x1c, 0xb6, 0x7d, 0x5b, 0x9c } };
const std::string kNetworkOrderKey = "winzee|network";
// The battery icon: Windows' own power icon's GUID, likewise.
const GUID        kBatteryGuid     = { 0x7820ae75, 0x23e3, 0x4229, { 0x82, 0xc1, 0xe4, 0x1c, 0xb6, 0x7d, 0x5b, 0x9c } };
const std::string kBatteryOrderKey = "winzee|battery";
// Their keys (Item::key), of winzee's own: they were "g:<guid>", the key an
// icon of Explorer's with that GUID gets (key_of) -- such a record would have
// been taken for winzee's item, and its "gone" would have removed it.
// The GUIDs stay in `rec`, for the places told to
// winzee.dll; the saved lists go by orderKey.
const std::string kNetworkKey      = "w:network";
const std::string kBatteryKey      = "w:battery";
// Windows Security's state and "updates waiting": no GUID of Windows' to
// answer for (their places are not told to winzee.dll).
const std::string kSecurityKey      = "w:security";
const std::string kSecurityOrderKey = "winzee|security";
const std::string kUpdatesKey       = "w:updates";
const std::string kUpdatesOrderKey  = "winzee|updates";

bool is_system_volume(const IpcTrayIcon& r);   // below
// Windows' volume icon drawn by winzee (ownVolumeIcon), while there is a
// playback device to read.
bool draws_volume(const Item& it)
{
    return !it.own() && is_system_volume(it.rec) && ui::Cfg::ownVolumeIcon() && sysicons::volume().valid;
}

// The pictures, read by the provider on DIL's worker.
std::mutex                g_pixels_lock;
std::map<int, Pixels>     g_pixels;
int                       g_next_slot = 0;

std::vector<Item>                        g_items;   // frame thread
// The icons' owner windows (owns_icon), made again once g_items changed:
// only apply() and reset() add, drop or change an owner (the battery and
// network items are winzee's own).
std::unordered_set<uint32_t>             g_owners;
bool                                     g_owners_dirty = true;
uint32_t                                 g_arrivals = 0;
// Icons whose "gone" record came but is not applied yet (on_record, apply).
std::unordered_set<std::string>          g_going;
std::unique_ptr<dil::VecModel<ui::TrayRow>> g_rows;     // the tray's icons, as a bar with the tray shows them
std::unique_ptr<dil::VecModel<ui::TrayRow>> g_over;     // the overflow, behind the chevron

// Each bar's own rows (rows_for, overflow_for), by its Screen.name: the
// tray's on a bar that has it, none on any other. A bar's binding holds the
// model it was first handed, so which bar has the tray is not which model it
// got but what its model holds (fill_screens): handed the tray's one model or
// an empty one, a bar kept it when trayIconsOn, trayIconsMonitor or Windows'
// primary monitor changed -- the tray moved only at the next start.
struct ScreenRows
{
    std::unique_ptr<dil::VecModel<ui::TrayRow>> rows, over;
};
std::map<std::string, ScreenRows> g_screens;

std::string tray_screen();                             // below
void        forget_places_on(const std::string& screen);   // below, with the places

void fill_screens()
{
    if (!g_rows)
        return;
    const bool                            every = ui::Cfg::trayIconsOn().value == 2;
    const std::string                     one   = every ? std::string() : tray_screen();
    static const std::vector<ui::TrayRow> kNone;
    for (auto& [screen, s] : g_screens)
    {
        const bool here = every || screen == one;
        sync_rows(*s.rows, here ? g_rows->rows() : kNone);
        sync_rows(*s.over, here ? g_over->rows() : kNone);
        // A bar the tray left: its icons' places there are no place of theirs.
        if (!here)
            forget_places_on(screen);
    }
}
std::unique_ptr<dil::VecModel<ui::TrayPickRow>> g_pick; // the settings window's list

std::string key_of(const IpcTrayIcon& r)
{
    if (r.hasGuid)
    {
        wchar_t g[64] = {};
        ::StringFromGUID2(r.guid, g, 64);
        return "g:" + store::narrow(g);
    }
    return std::to_string(r.hwnd) + ":" + std::to_string(r.uid);
}

// The icon's program: as Windows said it, else its window's process (a path
// of any length, path_util.h: a program deep in a long folder had none here,
// and so no saved place of its own).
std::wstring exe_of(const IpcTrayIcon& r)
{
    return r.exe[0] ? std::wstring(r.exe) : GetWindowProcessPath(IpcHwnd(r.hwnd));
}

std::string order_key_of(const IpcTrayIcon& r, const std::wstring& exe)
{
    size_t slash = exe.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? exe : exe.substr(slash + 1);
    // An icon known by its GUID by the GUID: such icons often all have uid
    // 0, and one app's several (Explorer's own) shared one key -- hidden,
    // removed or moved together.
    if (r.hasGuid)
    {
        wchar_t g[64] = {};
        ::StringFromGUID2(r.guid, g, 64);
        return store::narrow(name) + "|" + store::narrow(g);
    }
    return store::narrow(name) + "|" + std::to_string(r.uid);
}

// Winzoo's (and an early winzee's) key for a GUID icon, "exe|uid":
// the first such icon to come takes over that key's places in the saved
// lists -- its order, overflow and removal -- once.
void adopt_legacy_key(const IpcTrayIcon& r, const std::string& fresh)
{
    if (!r.hasGuid)
        return;
    const std::string legacy = fresh.substr(0, fresh.find('|') + 1) + std::to_string(r.uid);
    auto adopt = [&](std::vector<std::string> list, auto set) {
        if (std::find(list.begin(), list.end(), fresh) != list.end())
            return;
        auto it = std::find(list.begin(), list.end(), legacy);
        if (it == list.end())
            return;
        *it = fresh;
        set(list);
    };
    adopt(store::tray_order(), [](const std::vector<std::string>& l) { store::set_tray_order(l); });
    adopt(store::tray_hidden(), [](const std::vector<std::string>& l) { store::set_tray_hidden(l); });
    adopt(store::tray_removed(), [](const std::vector<std::string>& l) { store::set_tray_removed(l); });
}

std::string source_of(const Item& it)
{
    return "image://wztray/" + std::to_string(it.slot) + "/" + std::to_string(it.picGen);
}

// Whether the bar shows its tooltip: as Explorer, not for a
// NOTIFYICON_VERSION_4 icon that left NIF_SHOWTIP out -- that app draws its
// own pop-up on NIN_POPUPOPEN (hover()), and both showed.
bool shows_standard_tip(const IpcTrayIcon& r)
{
    return !(r.tipFlags & kIpcTipKnown) || r.version < 4 || (r.tipFlags & kIpcTipShowTip);
}

bool provide(const char* id, int, int, std::vector<uint8_t>& rgba, int& width, int& height)
{
    int                         slot = atoi(id);
    std::lock_guard<std::mutex> lock(g_pixels_lock);
    auto                        it = g_pixels.find(slot);
    if (it == g_pixels.end() || it->second.rgba.empty())
        return false;
    rgba   = it->second.rgba;
    width  = it->second.w;
    height = it->second.h;
    return true;
}

// An icon's row on the bar (or in the overflow), as it is now.
ui::TrayRow tray_row(const Item& it, bool fallback_exe)
{
    ui::TrayRow r;
    r.key  = it.key;
    r.tip  = shows_standard_tip(it.rec) ? store::narrow(it.rec.tip) : std::string();
    r.icon = source_of(it);
    // No picture from the app (Winzoo's trayIconFallbackExe): its program's.
    if (!it.own() && !it.hasPixels && fallback_exe && !it.exe.empty())
        r.icon = engine::file_icon_source(it.exe);
    if (it.network)
    {
        const network::State& ns = network::state();
        r.kind        = ui::TrayKind::NetworkIcon;
        r.icon        = "";
        r.tip         = ns.tooltip;
        r.glyph       = ns.foreground;
        r.glyphMiddle = ns.middle;
        r.glyphBack   = ns.background;
    }
    else if (it.battery)
    {
        r.kind  = ui::TrayKind::BatteryIcon;
        r.icon  = "";
        r.tip   = sysicons::battery_tip();
        r.glyph = sysicons::battery_glyph();
    }
    else if (it.security)
    {
        // A shield, its state a dot in its corner: green, yellow, red.
        r.kind  = ui::TrayKind::SecurityIcon;
        r.icon  = "";
        r.tip   = sysicons::security_tip();
        r.glyph = sysicons::security_glyph();
        r.badge = sysicons::security().level == 0 ? ui::TrayBadge::Good
                : sysicons::security().level == 1 ? ui::TrayBadge::Warning : ui::TrayBadge::Alert;
    }
    else if (it.updates)
    {
        r.kind  = ui::TrayKind::UpdatesIcon;
        r.icon  = "";
        r.tip   = sysicons::updates_tip();
        r.glyph = sysicons::updates_glyph();
        r.badge = ui::TrayBadge::Warning;
    }
    else if (draws_volume(it))
    {
        // Explorer's icon still: its clicks, menu and place. Only the
        // picture and the tooltip are winzee's.
        r.kind      = ui::TrayKind::VolumeIcon;
        r.icon      = "";
        r.tip       = sysicons::volume_tip();
        r.glyph     = sysicons::volume_glyph();
        r.glyphBack = sysicons::volume_back_glyph();
    }
    return r;
}

// Its row in the settings window's list: what it is, and where it goes.
ui::TrayPickRow pick_row(const Item& it, bool fallback_exe, bool removed, bool in_overflow)
{
    ui::TrayPickRow p;
    p.key           = it.key;
    std::string tip = store::narrow(it.rec.tip);
    tip             = tip.substr(0, tip.find_first_of("\r\n"));
    if (tip.empty())
    {
        // Its program as the icon has it (Item::exe: its window's process when
        // Windows named none), not the record's alone: an icon with no tooltip
        // whose record named no program was "(unnamed)" here, though its
        // program was known.
        const std::string& exe = it.exe;
        size_t             sl  = exe.find_last_of("\\/");
        tip             = sl == std::string::npos ? exe : exe.substr(sl + 1);
    }
    p.name = tip.empty() ? tr("(unnamed)") : tip;
    p.icon = source_of(it);
    if (!it.own() && !it.hasPixels && fallback_exe && !it.exe.empty())
        p.icon = engine::file_icon_source(it.exe);
    if (it.network)
    {
        p.name = tr("Network");
        p.icon = "";
    }
    else if (it.battery)
    {
        p.name = tr("Battery");
        p.icon = "";
    }
    else if (it.security)
    {
        p.name = tr("Windows Security");
        p.icon = "";
    }
    else if (it.updates)
    {
        p.name = tr("Windows Update");
        p.icon = "";
    }
    p.removed    = removed;
    p.inOverflow = in_overflow;
    return p;
}

void refresh()
{
    if (!g_rows)
        return;
    // winzoo's saved order first, the rest as they came. Each icon's rank
    // looked up once (a map), not searched for in every comparison.
    std::unordered_map<std::string, size_t> order;
    {
        const std::vector<std::string> saved = store::tray_order();
        for (size_t k = 0; k < saved.size(); ++k)
            order.emplace(saved[k], k);   // the first place a key has
    }
    std::vector<std::pair<size_t, const Item*>> ranked;
    for (const auto& it : g_items)
        if (!(it.rec.state & NIS_HIDDEN))
        {
            auto f = order.find(it.orderKey);
            ranked.emplace_back(f == order.end() ? order.size() : f->second, &it);
        }
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : a.second->seen < b.second->seen;
    });
    std::vector<const Item*> shown;
    shown.reserve(ranked.size());
    for (const auto& r : ranked)
        shown.push_back(r.second);
    // The overflow: the icons put there, unless every icon is shown
    // (showOverflowTrayIcons: no chevron at all).
    const std::vector<std::string> chosen_list = store::tray_hidden();
    const std::unordered_set<std::string> chosen(chosen_list.begin(), chosen_list.end());
    const bool no_overflow = ui::Cfg::showOverflowTrayIcons();
    const std::vector<std::string> removed_list = store::tray_removed();
    const std::unordered_set<std::string> removed(removed_list.begin(), removed_list.end());
    auto is_removed = [&](const Item* it) { return removed.count(it->orderKey) != 0; };
    const bool fallback_exe = ui::Cfg::trayIconFallbackExe();
    std::vector<ui::TrayRow> bar, over;
    for (const Item* it : shown)
    {
        if (is_removed(it))
            continue;   // switched off in the settings window: shown nowhere
        const bool in_over = !no_overflow && chosen.count(it->orderKey) != 0;
        (in_over ? over : bar).push_back(tray_row(*it, fallback_exe));
    }
    sync_rows(*g_rows, bar);
    sync_rows(*g_over, over);
    fill_screens();   // each bar's own rows

    // The settings window's list: what the icons are, whether they are shown
    // at all, and which are in the overflow (with every icon on the bar, it
    // still says which ones the overflow would take).
    std::vector<ui::TrayPickRow> pick;
    for (const Item* it : shown)
        pick.push_back(pick_row(*it, fallback_exe, is_removed(it), chosen.count(it->orderKey) != 0));
    // In the bar's order, whatever their place: a row that moved as its
    // choice changed would slip out from under the pointer.
    sync_rows(*g_pick, pick);
}

// Records come in bursts (a Welcome's snapshot: one per icon): the rows made
// once, a frame after the last. The user's own moves call refresh() at once.
bool g_refresh_due = false;
// Icons whose picture or tooltip alone changed (patch_soon), by key.
std::unordered_set<std::string> g_patch_keys;
bool                            g_patch_due = false;

void refresh_soon()
{
    if (g_refresh_due)
        return;
    g_refresh_due = true;
    g_patch_keys.clear();   // the whole refresh covers them
    dil::after(16, [] {
        g_refresh_due = false;
        refresh();
    });
}

// The row `r` (by its key) in `model`, set to `r` when it differs; nothing
// when the model has no such row (the icon is not shown there).
template <class Row>
void patch_in(dil::VecModel<Row>& model, const Row& r)
{
    const auto& rows = model.rows();
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].key == r.key)
        {
            if (!(rows[i] == r))
                model.set((int)i, r);
            return;
        }
}

// The icons in g_patch_keys: their rows set where they are -- the bar's, the
// overflow's, each bar's own copies and the settings list. Which list an
// icon is in, and where, is refresh()'s, which a change of those runs.
void patch_rows()
{
    std::unordered_set<std::string> keys;
    keys.swap(g_patch_keys);
    if (g_refresh_due || !g_rows)
        return;
    const bool fallback_exe = ui::Cfg::trayIconFallbackExe();
    for (const auto& key : keys)
    {
        const auto it = std::find_if(g_items.begin(), g_items.end(), [&](const Item& i) { return i.key == key; });
        if (it == g_items.end())
            continue;
        const ui::TrayRow r = tray_row(*it, fallback_exe);
        patch_in(*g_rows, r);
        patch_in(*g_over, r);
        for (auto& [screen, s] : g_screens)
        {
            patch_in(*s.rows, r);
            patch_in(*s.over, r);
        }
        // The settings list keeps where the row goes (removed, overflow).
        for (const auto& p : g_pick->rows())
            if (p.key == key)
            {
                patch_in(*g_pick, pick_row(*it, fallback_exe, p.removed, p.inOverflow));
                break;
            }
    }
}

// One icon's picture or tooltip changed, nothing else: its rows only, a
// frame later -- not the whole tray made again for an animated icon or a
// tooltip that counts the seconds.
void patch_soon(const std::string& key)
{
    if (g_refresh_due)
        return;
    g_patch_keys.insert(key);
    if (g_patch_due)
        return;
    g_patch_due = true;
    dil::after(16, [] {
        g_patch_due = false;
        patch_rows();
    });
}

// Two running copies of one program with the same icon id (two instances)
// had the same "exe|uid" key: hiding, removing or moving one did it to both.
// A second one comes as "exe|uid#2" (the lowest free number): its own
// place, kept for whichever copy is second next time.
std::string unique_order_key(const std::string& base, const Item* self)
{
    auto taken = [&](const std::string& k) {
        return std::any_of(g_items.begin(), g_items.end(),
                           [&](const Item& i) { return &i != self && i.orderKey == k; });
    };
    if (!taken(base))
        return base;
    for (int n = 2;; ++n)
        if (std::string k = base + "#" + std::to_string(n); !taken(k))
            return k;
}

const Item* item_of(const std::string& key)
{
    auto it = std::find_if(g_items.begin(), g_items.end(), [&](const Item& i) { return i.key == key; });
    return it == g_items.end() ? nullptr : &*it;
}

// The saved order rewritten: the bar's icons as they stand now (with `key`
// moved to `to`), then the overflow's, in the places the old order gave them;
// an icon not here now keeps its own for next time (saved_order.h). It was put
// behind every icon that is here: any drag sent the icon of each app not
// running to the end of the row.
void save_order(const std::string& key, int to)
{
    std::vector<std::string> bar;
    for (const auto& r : g_rows->rows())
        if (r.key != key)
            if (const Item* i = item_of(r.key))
                bar.push_back(i->orderKey);
    if (const Item* moved = item_of(key); moved && to >= 0)
        bar.insert(bar.begin() + std::min<size_t>((size_t)to, bar.size()), moved->orderKey);
    std::vector<std::string> order = bar;
    for (const auto& r : g_over->rows())
        if (const Item* i = item_of(r.key); i && std::find(order.begin(), order.end(), i->orderKey) == order.end())
            order.push_back(i->orderKey);
    store::set_tray_order(keep_places(store::tray_order(), order));
}

// Windows Security's icon: its program is System32's SecurityHealthSystray.exe
// (the folder checked too, not the name alone).
bool is_security_health(const Item& it)
{
    // Its path made once: asked for every icon at each change of a status icon.
    static const std::string want = [] {
        wchar_t    sys[MAX_PATH] = {};
        const UINT n             = ::GetSystemDirectoryW(sys, MAX_PATH);
        return n && n < MAX_PATH ? store::narrow(std::wstring(sys) + L"\\SecurityHealthSystray.exe") : std::string();
    }();
    return !want.empty() && store::same_path(it.exe, want);
}

// ---- A new icon starts where Windows' own Settings put it
//
// Windows keeps each tray icon it has seen in its registry key
// HKCU\Control Panel\NotifyIconSettings\<id>: its program (ExecutablePath, a known folder's
// GUID in front: "{6D809377-...}\Steam\steam.exe"), its UID or ItemGUID, and
// IsPromoted = 1 when the user put it on the taskbar in Settings > Other
// system tray icons (Windows 11 starts every other one in the overflow).
// The first time Winzee ever sees an icon -- its key in none of its lists,
// and not decided before (meta "tray.placed") -- it goes to the overflow
// when Windows has it there, else on the bar. Decided once: the user's own
// moves are never undone. The first run with this (no "tray.placed" yet)
// decides nothing: every icon there is is kept where it already shows.

constexpr const char* kPlacedMeta = "tray.placed";
bool                  g_placed_read = false;
bool                  g_seeding     = false;   // first run: record, do not move
std::unordered_set<std::string> g_placed;

void read_placed()
{
    if (g_placed_read)
        return;
    g_placed_read           = true;
    // (Not readable: as a first run, nothing is moved -- and nothing saved
    // either, store::set_meta refusing it: what was decided stands.)
    const std::string saved = store::meta(kPlacedMeta);
    g_seeding               = saved.empty();
    size_t at = 0;
    while (at < saved.size())
    {
        size_t end = saved.find('\n', at);
        if (end == std::string::npos)
            end = saved.size();
        if (end > at)
            g_placed.insert(saved.substr(at, end - at));
        at = end + 1;
    }
}

// Written once per burst of new icons: a Welcome's snapshot brings every icon
// at once, and each wrote the whole set again.
bool g_placed_due = false;

void save_placed()
{
    if (g_placed_due)
        return;
    g_placed_due = true;
    // Half a second: the snapshot's records are applied one post each. Lost
    // at a quit before it: decided again next time, the same way.
    dil::after(500, [] {
        g_placed_due = false;
        std::string out = "\n";   // never empty: the first run is over
        for (const auto& k : g_placed)
            out += k + "\n";
        store::set_meta(kPlacedMeta, out);
    });
}

// "{GUID}\rest" with the known folder's path; anything else as it is.
std::wstring expand_known_folder(const std::wstring& p)
{
    if (p.size() < 39 || p[0] != L'{' || p[37] != L'}')
        return p;
    GUID id{};
    if (FAILED(::CLSIDFromString(p.substr(0, 38).c_str(), &id)))
        return p;
    PWSTR dir = nullptr;
    if (FAILED(::SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &dir)) || !dir)
        return p;
    std::wstring out = std::wstring(dir) + p.substr(38);
    ::CoTaskMemFree(dir);
    return out;
}

// Windows' choice for the icon: 1 on the taskbar, 0 in the overflow, -1 no
// entry for it (never seen by Windows: left on the bar, as before).
int windows_promoted(const IpcTrayIcon& r, const std::wstring& exe)
{
    if (exe.empty())
        return -1;
    HKEY root = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &root) != ERROR_SUCCESS)
        return -1;
    int result = -1;
    wchar_t want_guid[64] = {};
    if (r.hasGuid)
        ::StringFromGUID2(r.guid, want_guid, 64);
    for (DWORD i = 0; result < 0; ++i)
    {
        // A key's name is at most 255 characters. One that did not fit (64
        // before) answered ERROR_MORE_DATA, which ended the walk: every icon
        // Windows lists after it was taken for one it never saw, and stayed
        // on the bar. Such a name is passed over now;
        // the list's end, or any other failure, ends the walk.
        wchar_t     name[256];
        DWORD       len = _countof(name);
        const LONG  got = ::RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr);
        if (got == ERROR_MORE_DATA)
            continue;
        if (got != ERROR_SUCCESS)
            break;
        wchar_t path[MAX_PATH * 2] = {};
        DWORD   sz                 = sizeof path;
        if (::RegGetValueW(root, name, L"ExecutablePath", RRF_RT_REG_SZ, nullptr, path, &sz) != ERROR_SUCCESS ||
            _wcsicmp(expand_known_folder(path).c_str(), exe.c_str()) != 0)
            continue;
        bool same = false;
        if (r.hasGuid)
        {
            wchar_t g[64] = {};
            sz            = sizeof g;
            same = ::RegGetValueW(root, name, L"ItemGUID", RRF_RT_REG_SZ, nullptr, g, &sz) == ERROR_SUCCESS &&
                   _wcsicmp(g, want_guid) == 0;
        }
        else
        {
            DWORD uid = 0;
            sz        = sizeof uid;
            same      = ::RegGetValueW(root, name, L"UID", RRF_RT_REG_DWORD, nullptr, &uid, &sz) == ERROR_SUCCESS &&
                   uid == r.uid;
        }
        if (!same)
            continue;
        DWORD promoted = 0;
        sz             = sizeof promoted;
        result = ::RegGetValueW(root, name, L"IsPromoted", RRF_RT_REG_DWORD, nullptr, &promoted, &sz) == ERROR_SUCCESS &&
                         promoted == 1
                     ? 1
                     : 0;
    }
    ::RegCloseKey(root);
    return result;
}

void place_new(const std::string& order_key, const IpcTrayIcon& r, const std::wstring& exe)
{
    read_placed();
    if (g_placed.count(order_key))
        return;
    auto in = [&](const std::vector<std::string>& l) { return std::find(l.begin(), l.end(), order_key) != l.end(); };
    const bool known = in(store::tray_order()) || in(store::tray_hidden()) || in(store::tray_removed());
    g_placed.insert(order_key);
    if (!known && !g_seeding && windows_promoted(r, exe) == 0)
    {
        auto hidden = store::tray_hidden();
        hidden.push_back(order_key);
        store::set_tray_hidden(hidden);
        dil::log_info("winzee", "tray: %s is new: in the overflow, as Windows has it", order_key.c_str());
    }
    save_placed();
}

void update_status_icons();   // below: winzee's Security and updates icons

// `undrawn`: its picture is another one, and could not be read (on_record).
void apply(const IpcTrayIcon& rec, std::shared_ptr<Pixels> px, bool undrawn)
{
    // The owners' set (owns_icon) changes only with an icon added or gone, or
    // one whose window is another now -- not with each tooltip or picture,
    // after which the next window destroyed anywhere rebuilt it.
    const std::string key = key_of(rec);
    auto it = std::find_if(g_items.begin(), g_items.end(), [&](const Item& i) { return i.key == key; });
    if (it == g_items.end() || it->rec.hwnd != rec.hwnd)
        g_owners_dirty = true;
    if (rec.gone)
    {
        g_going.erase(key);   // applied: a later add's picture is held again
        if (it != g_items.end())
        {
            g_owners_dirty = true;
            {
                std::lock_guard<std::mutex> lock(g_pixels_lock);
                g_pixels.erase(it->slot);
            }
            g_items.erase(it);
            // Windows' own Security or update icon gone: winzee's stands in.
            update_status_icons();
        }
        refresh_soon();
        return;
    }
    // What decides the rows' lists and order, as it was: changed, the tray is
    // made again (refresh); else only this icon's rows change (patch_soon).
    const bool        known       = it != g_items.end();
    const bool        hid_before  = known && (it->rec.state & NIS_HIDDEN) != 0;
    const std::string order_before = known ? it->orderKey : std::string();
    if (it == g_items.end())
    {
        Item fresh;
        fresh.key  = key;
        fresh.seen = ++g_arrivals;
        {
            std::lock_guard<std::mutex> lock(g_pixels_lock);
            fresh.slot = g_next_slot++;
            g_pixels[fresh.slot] = Pixels{};
        }
        const std::wstring exe = exe_of(rec);
        fresh.exe              = store::narrow(exe);
        fresh.orderKey         = unique_order_key(order_key_of(rec, exe), nullptr);
        adopt_legacy_key(rec, fresh.orderKey);
        place_new(fresh.orderKey, rec, exe);
        g_items.push_back(std::move(fresh));
        it = g_items.end() - 1;
    }
    else if (rec.exe[0] && wcscmp(rec.exe, it->rec.exe) != 0)
    {
        // Its program named now (a process looked up once, not per update).
        it->exe = store::narrow(rec.exe);
        std::string now = unique_order_key(order_key_of(rec, rec.exe), &*it);
        // Known by another key from here on: that one's places, as a new
        // icon's -- what winzoo saved, and where Windows has it (asked
        // before its program was known, Windows' entry was never found).
        if (now != it->orderKey)
        {
            it->orderKey = std::move(now);
            adopt_legacy_key(rec, it->orderKey);
            place_new(it->orderKey, rec, rec.exe);
        }
    }
    const uint32_t gen_held = it->rec.iconGen;
    it->rec = rec;
    // The picture held stays, under its own number: the next record, a tooltip
    // alone, has the new one read again. Under the new number the old picture
    // passed for it until the app changed its icon.
    if (undrawn)
        it->rec.iconGen = gen_held;
    if (px)
    {
        it->hasPixels = !px->rgba.empty();
        std::lock_guard<std::mutex> lock(g_pixels_lock);
        Pixels&                     held = g_pixels[it->slot];
        // The same pixels again: the picture held stays, and its number.
        if (held.w != px->w || held.h != px->h || held.rgba != px->rgba)
        {
            held = std::move(*px);
            ++it->picGen;
        }
    }
    else if (!rec.icon && it->hasPixels)
    {
        // Its app took the picture away (NIF_ICON with none): the old one
        // went on being drawn. Now none -- or its
        // program's, with trayIconFallbackExe.
        it->hasPixels = false;
        ++it->picGen;
        std::lock_guard<std::mutex> lock(g_pixels_lock);
        g_pixels[it->slot] = Pixels{};
    }
    const bool listed_anew = !known || hid_before != ((it->rec.state & NIS_HIDDEN) != 0) || order_before != it->orderKey;
    if (listed_anew)
        refresh_soon();
    else
        patch_soon(key);
    // A new icon, or one whose program is named now: Windows' own Security or
    // update icon come, winzee's steps aside. (Last: it may change g_items.)
    if (listed_anew)
        update_status_icons();
}

std::string primary_name() { return store::narrow(engine::monitor_name(::MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY))); }

// The one bar with the tray (trayIconsOn 0 or 1): the monitor trayIconsMonitor
// names while it is plugged in, else the primary.
std::string tray_screen()
{
    if (ui::Cfg::trayIconsOn().value == 1)
    {
        // Plugged in: the tracker's own look-up (its answers kept until the
        // displays change), not a walk of the monitors of its own here.
        const std::string want = ui::Cfg::trayIconsMonitor();
        if (!want.empty() && engine::monitor_by_name(store::widen(want)))
            return want;
    }
    return primary_name();
}

// Windows' own icons ({7820AE7x-23E3-4229-82C1-E41CB67D5B9C}), as ManagedShell
// tells them apart. On Windows 11 a click on the volume
// icon opens no flyout of its own: Quick Settings (Win+A) is what Windows'
// taskbar shows for it.
bool is_system_volume(const IpcTrayIcon& r)
{
    static const GUID kVolume = { 0x7820ae73, 0x23e3, 0x4229, { 0x82, 0xc1, 0xe4, 0x1c, 0xb6, 0x7d, 0x5b, 0x9c } };
    return r.hasGuid && memcmp(&r.guid, &kVolume, sizeof(GUID)) == 0;
}

// The battery icon's item: there while showBatteryIcon is on and the
// computer has a battery; its row made again with each change of it.
void update_battery()
{
    auto       it   = std::find_if(g_items.begin(), g_items.end(), [](const Item& i) { return i.battery; });
    const bool want = ui::Cfg::showBatteryIcon() && sysicons::battery().present;
    if (want && it != g_items.end())
    {
        patch_soon(it->key);   // there already: its glyph and tooltip only
        return;
    }
    // Not wanted and not there (a computer with no battery, the icon switched
    // off): nothing to do. This runs at every change sysicons tells of -- each
    // step of the volume too -- and it made the whole tray again each time.
    if (!want && it == g_items.end())
        return;
    if (!want)
        g_items.erase(it);
    else
    {
        Item item;
        item.key         = kBatteryKey;
        item.orderKey    = kBatteryOrderKey;
        item.battery     = true;
        item.seen        = ++g_arrivals;
        item.slot        = -1;   // no pixels: a glyph
        item.rec.hasGuid = 1;
        item.rec.guid    = kBatteryGuid;
        g_items.push_back(std::move(item));
    }
    refresh_soon();
}

// An icon of Explorer's by its program's file name ("MusNotifyIcon.exe"),
// whatever folder it runs from.
bool program_is(const Item& it, const char* name)
{
    const size_t slash = it.exe.find_last_of("\\/");
    return _stricmp(it.exe.c_str() + (slash == std::string::npos ? 0 : slash + 1), name) == 0;
}

// One of winzee's own status items kept as `want` says: added, taken away,
// or -- there already -- its row made again (its glyph, badge and tooltip).
void keep_status_item(bool want, bool Item::*which, const std::string& key, const std::string& order_key)
{
    auto it = std::find_if(g_items.begin(), g_items.end(), [&](const Item& i) { return i.*which; });
    if (want && it != g_items.end())
    {
        patch_soon(it->key);
        return;
    }
    if (!want && it == g_items.end())
        return;
    if (!want)
        g_items.erase(it);
    else
    {
        Item item;
        item.key      = key;
        item.orderKey = order_key;
        item.*which   = true;
        item.seen     = ++g_arrivals;
        item.slot     = -1;   // no pixels: a glyph
        g_items.push_back(std::move(item));
    }
    refresh_soon();
}

// Windows Security's shield: with showSecurityIcon, once the Security Center
// has answered, and while Windows' own Security icon is not in the tray (its
// program not running, or not started yet).
void update_security()
{
    const bool theirs = std::any_of(g_items.begin(), g_items.end(),
                                    [](const Item& i) {
                                        // Shown: one its app keeps hidden (NIS_HIDDEN) is on no bar.
                                        return !i.own() && !(i.rec.state & NIS_HIDDEN) && is_security_health(i);
                                    });
    keep_status_item(ui::Cfg::showSecurityIcon() && sysicons::security().known && !theirs, &Item::security,
                     kSecurityKey, kSecurityOrderKey);
}

// "Updates waiting": with showUpdatesIcon, while Windows Update waits for a
// restart, and while Windows' own update icon is not in the tray: the older
// MusNotifyIcon.exe's, or the Update Orchestrator's MoNotificationUx.exe's
// (GUID {7820AE81-...}; the one Windows 11 shows, seen).
void update_updates()
{
    const bool theirs = std::any_of(g_items.begin(), g_items.end(),
                                    [](const Item& i) {
                                        return !i.own() && !(i.rec.state & NIS_HIDDEN) &&
                                               (program_is(i, "MusNotifyIcon.exe") ||
                                                program_is(i, "MoNotificationUx.exe"));
                                    });
    keep_status_item(ui::Cfg::showUpdatesIcon() && sysicons::updates_waiting() && !theirs, &Item::updates, kUpdatesKey,
                     kUpdatesOrderKey);
}

void update_status_icons()
{
    update_security();
    update_updates();
}

} // namespace

namespace {

// The network icon's item: there while showNetworkIcon is on and Windows'
// network icon is followed (src/network.h), its rows made again with each
// change of Windows' icon.
void update_network()
{
    const std::string key  = kNetworkKey;
    auto              it   = std::find_if(g_items.begin(), g_items.end(), [&](const Item& i) { return i.network; });
    const bool        want = ui::Cfg::showNetworkIcon() && network::state().valid;
    if (want && it != g_items.end())
    {
        patch_soon(it->key);   // there already: its glyphs and tooltip only
        return;
    }
    // Not wanted and not there (the icon switched off): nothing to do -- the
    // whole tray was made again at each change of Windows' network icon.
    if (!want && it == g_items.end())
        return;
    if (!want)
        g_items.erase(it);
    else
    {
        Item item;
        item.key             = key;
        item.orderKey        = kNetworkOrderKey;
        item.network         = true;
        item.seen            = ++g_arrivals;
        item.slot            = -1;   // no pixels: glyphs
        item.rec.hasGuid     = 1;
        item.rec.guid        = kNetworkGuid;
        g_items.push_back(std::move(item));
    }
    refresh_soon();
}

} // namespace

void start()
{
    dil::add_image_sized_provider("wztray", &provide);
    g_rows = std::make_unique<dil::VecModel<ui::TrayRow>>();
    g_over = std::make_unique<dil::VecModel<ui::TrayRow>>();
    g_pick = std::make_unique<dil::VecModel<ui::TrayPickRow>>();
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "showOverflowTrayIcons" || key == "trayIconFallbackExe")
            refresh();
        if (key.empty() || key == "showNetworkIcon")
            update_network();
        if (key.empty() || key == "showBatteryIcon")
            update_battery();
        if (key.empty() || key == "showSecurityIcon" || key == "showUpdatesIcon")
            update_status_icons();
        // "" too: a backup read in sets them all at once (settings::Batch).
        if (key.empty() || key == "ownVolumeIcon")
            refresh();
        if (key.empty() || key == "trayIconsOn" || key == "trayIconsMonitor")
            fill_screens();   // another bar has the tray now
    });
    // Windows' own network icon, followed live (each change: the rows again).
    network::start([] { update_network(); });
    // The volume and the battery, each by its own events (src/sysicons.h):
    // the rows again with the new glyph and tooltip.
    sysicons::start([] {
        update_battery();
        update_status_icons();   // Windows Security's state, updates waiting
        // Windows' volume icon, drawn by winzee: its glyph and tooltip.
        for (const Item& i : g_items)
            if (!i.own() && is_system_volume(i.rec))
                patch_soon(i.key);
    });
}

void on_record(const IpcTrayIcon& in)
{
    // Its strings ended within their fields, whatever came (as the network
    // icon's and the DLL's notes are read): every reader below takes them as
    // NUL-terminated.
    IpcTrayIcon rec = in;
    rec.tip[_countof(rec.tip) - 1] = L'\0';
    rec.exe[_countof(rec.exe) - 1] = L'\0';
    // The HICON is the DLL's, and valid only until this WM_COPYDATA returns.
    // Drawn only when it is another picture than the one held (iconGen, which
    // the DLL bumps with each new one): every record carries the icon, and a
    // tooltip that changes every second had it drawn again each time.
    std::shared_ptr<Pixels> px;
    const std::string       key = key_of(rec);
    // An icon deleted and added again at once (an app refreshing it, a GUID
    // icon's app restarting): both records come before the first is applied
    // (apply is posted), and winzee.dll counted a new icon's pictures from 1
    // again (one count for all of them now) -- the add found the
    // old item still there with that same number, took its picture for held,
    // and the delete then took the item and its pixels: the icon came back
    // blank until its app next changed it. An icon whose removal is on its
    // way holds no picture.
    if (rec.gone)
        g_going.insert(key);
    const Item* known = rec.gone || g_going.count(key) ? nullptr : item_of(key);
    const bool  same  = known && known->hasPixels && known->rec.iconGen == rec.iconGen;
    if (!rec.gone && rec.icon && !same)
    {
        px = std::make_shared<Pixels>();
        if (!engine::icon_to_rgba((HICON)(uintptr_t)rec.icon, 64, px->rgba, px->w, px->h))
            px.reset();
    }
    const bool undrawn = !rec.gone && rec.icon && !same && !px;
    dil::post([rec, px, undrawn] { apply(rec, px, undrawn); });
}

bool owns_icon(uint32_t hwnd)
{
    // Asked for every window destroyed system-wide (tasks.cpp's on_destroyed):
    // a set of the owners, made again only after the icons changed (apply,
    // reset), not a walk of every icon each time.
    if (g_owners_dirty)
    {
        g_owners.clear();
        for (const Item& i : g_items)
            if (!i.own())
                g_owners.insert(i.rec.hwnd);
        g_owners_dirty = false;
    }
    return g_owners.count(hwnd) != 0;
}

void reset()
{
    g_items.clear();
    g_owners_dirty = true;
    {
        std::lock_guard<std::mutex> lock(g_pixels_lock);
        g_pixels.clear();
    }
    update_network();   // winzee's own, not Explorer's: back at once
    update_battery();
    update_status_icons();
    refresh();
}

namespace {

// The bar on `screen`'s own rows, made (and filled) the first time it asks.
ScreenRows& screen_rows(const std::string& screen)
{
    WZ_FRAME_THREAD();
    auto it = g_screens.find(screen);
    if (it == g_screens.end())
    {
        ScreenRows s;
        s.rows = std::make_unique<dil::VecModel<ui::TrayRow>>();
        s.over = std::make_unique<dil::VecModel<ui::TrayRow>>();
        it     = g_screens.emplace(screen, std::move(s)).first;
        fill_screens();
    }
    return it->second;
}

} // namespace

dil::Model<ui::TrayRow>* rows_for(const std::string& screen) { return screen_rows(screen).rows.get(); }

dil::Model<ui::TrayPickRow>* pick_rows() { return g_pick.get(); }

dil::Model<ui::TrayRow>* overflow_for(const std::string& screen) { return screen_rows(screen).over.get(); }

void screens_changed() { fill_screens(); }

void move(const std::string& key, int to)
{
    if (!item_of(key))
        return;
    save_order(key, to);
    refresh();
}

void hide(const std::string& key)
{
    const Item* i = item_of(key);
    if (!i)
        return;
    auto hidden = store::tray_hidden();
    if (std::find(hidden.begin(), hidden.end(), i->orderKey) == hidden.end())
        hidden.push_back(i->orderKey);
    store::set_tray_hidden(hidden);
    refresh();
}

void show(const std::string& key, int to)
{
    const Item* i = item_of(key);
    if (!i)
        return;
    auto hidden = store::tray_hidden();
    hidden.erase(std::remove(hidden.begin(), hidden.end(), i->orderKey), hidden.end());
    store::set_tray_hidden(hidden);
    refresh();               // on the bar now, at its old place...
    if (to >= 0)
        move(key, to);       // ...or where it was dropped
}

void set_place(const std::string& key, int place)
{
    const Item* i = item_of(key);
    if (!i || place < 0 || place > 2)
        return;
    auto put = [&](std::vector<std::string> list, bool in) {
        list.erase(std::remove(list.begin(), list.end(), i->orderKey), list.end());
        if (in)
            list.push_back(i->orderKey);
        return list;
    };
    store::set_tray_hidden(put(store::tray_hidden(), place == 1));
    store::set_tray_removed(put(store::tray_removed(), place == 2));
    refresh();
}

void click(const std::string& key, int button, bool doubled)
{
    auto it = std::find_if(g_items.begin(), g_items.end(), [&](const Item& i) { return i.key == key; });
    if (it == g_items.end())
        return;
    // The network icon: a click opens Windows' list of networks (as Windows'
    // own); its right-click menu is the bar's (traybutton.dil).
    if (it->network)
    {
        // A second click closes the list it opened (or any flyout in front).
        if (button == 1 && !doubled && !clock::dismiss_windows_flyout())
            network::open_networks();
        return;
    }
    // The battery icon: Quick Settings, as Windows' own (a second click
    // closes it); a right click, Windows' power settings.
    if (it->battery)
    {
        if (button == 1 && !doubled && !clock::dismiss_windows_flyout())
            clock::open_quick_settings();
        else if (button == 2)
            sysicons::open_power_settings();
        return;
    }
    // Windows Security's shield and "updates waiting": a click (either
    // button) opens Windows Security, or Windows Update's page.
    if (it->security || it->updates)
    {
        if (!doubled && button != 3)
            it->security ? sysicons::open_security() : sysicons::open_windows_update();
        return;
    }
    const IpcTrayIcon& r    = it->rec;
    HWND               hwnd = IpcHwnd(r.hwnd);
    if (button == 1 && !doubled && is_system_volume(r))
    {
        clock::open_quick_settings();
        return;
    }
    // Windows Security's icon (System32's SecurityHealthSystray.exe) opens
    // its app only for a click Explorer sends -- both HeMiDock and OpenTaskbar
    // found it ignores the rest. A left click opens Windows Security the
    // documented way; its right-click menu is still its own. (Not seen on
    // this machine: the icon was not running when this was written.)
    if (button == 1 && !doubled && is_security_health(*it))
    {
        sysicons::open_security();   // as a click on winzee's own shield opens it
        return;
    }
    // Its window is gone and nothing said so: found under the pointer, as
    // Explorer finds its dead icons. winzee.dll drops it (and tells us).
    if (!::IsWindow(hwnd))
    {
        link::window_gone(r.hwnd);
        return;
    }
    if (!r.callback)
        return;

    // The app may bring a window or its menu to the front: the shell had
    // the click, so it can let it.
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    ::AllowSetForegroundWindow(pid);

    POINT pt{};
    ::GetCursorPos(&pt);
    auto post = [&](UINT msg) {
        if (r.version >= 4)   // NOTIFYICON_VERSION_4: the point in wParam, the event and id in lParam
            ::PostMessageW(hwnd, r.callback, MAKEWPARAM(pt.x, pt.y), MAKELPARAM(msg, r.uid));
        else
            ::PostMessageW(hwnd, r.callback, r.uid, msg);
    };
    // As Explorer sends them (and ManagedShell, which matches it).
    if (button == 1)
    {
        if (doubled)
        {
            // The second click's press comes as the double-click, its release
            // as an ordinary one (Windows' own order: down, up, dblclk, up).
            post(WM_LBUTTONDBLCLK);
            post(WM_LBUTTONUP);
        }
        else
        {
            post(WM_LBUTTONDOWN);
            post(WM_LBUTTONUP);
            if (r.version >= 3)
                post(NIN_SELECT);
        }
    }
    else if (button == 2)
    {
        post(WM_RBUTTONDOWN);
        post(WM_RBUTTONUP);
        if (r.version >= 3)
            post(WM_CONTEXTMENU);
    }
    else if (button == 3)
    {
        post(WM_MBUTTONDOWN);
        post(WM_MBUTTONUP);
    }
}

namespace {

// The icon the pointer is on, and whether its app was told NIN_POPUPOPEN.
std::string g_hovered;
bool        g_popupOpen = false;
int         g_hoverGen  = 0;

// Windows' mouse hover time (SPI_GETMOUSEHOVERTIME, ms; 400 by default): how
// long the pointer rests on an icon before its pop-up is asked for.
int mouse_hover_ms()
{
    UINT ms = 0;
    return ::SystemParametersInfoW(SPI_GETMOUSEHOVERTIME, 0, &ms, 0) && ms > 0 ? (int)ms : 400;
}

void post_hover(const IpcTrayIcon& r, UINT msg)
{
    HWND hwnd = IpcHwnd(r.hwnd);
    if (!r.callback || !::IsWindow(hwnd))
        return;
    POINT pt{};
    ::GetCursorPos(&pt);
    if (r.version >= 4)
        ::PostMessageW(hwnd, r.callback, MAKEWPARAM(pt.x, pt.y), MAKELPARAM(msg, r.uid));
    else
        ::PostMessageW(hwnd, r.callback, r.uid, msg);
}

} // namespace

void hover(const std::string& key, bool on)
{
    // Left: a pop-up the app opened is closed, as Explorer tells it.
    if (!on)
    {
        if (key != g_hovered)
            return;
        if (g_popupOpen)
            if (const Item* i = item_of(key); i && !i->own())
                post_hover(i->rec, NIN_POPUPCLOSE);
        g_hovered.clear();
        g_popupOpen = false;
        ++g_hoverGen;
        return;
    }
    // Straight from another icon, its leaving not told yet: that one's pop-up
    // is closed first -- told after, its leaving named an icon no longer the
    // hovered one, and the pop-up stayed up.
    if (!g_hovered.empty() && g_hovered != key)
        hover(std::string(g_hovered), false);
    const Item* i = item_of(key);
    if (!i || i->own())
        return;
    // A dead icon under the pointer goes, as on Windows' taskbar (see click()).
    if (!::IsWindow(IpcHwnd(i->rec.hwnd)))
    {
        link::window_gone(i->rec.hwnd);
        return;
    }
    g_hovered   = key;
    g_popupOpen = false;
    const int gen = ++g_hoverGen;
    // The pointer on it: WM_MOUSEMOVE, which apps answer by updating their
    // tooltip or icon (a battery's, a sync state's).
    post_hover(i->rec, WM_MOUSEMOVE);
    // Resting on it a moment (Windows' hover time), a version 4 icon with no
    // standard tooltip is asked for its own pop-up.
    if (i->rec.version >= 4 && !shows_standard_tip(i->rec))
    {
        dil::after(mouse_hover_ms(), [gen, key] {
            if (gen != g_hoverGen || g_hovered != key)
                return;
            if (const Item* it = item_of(key))
            {
                post_hover(it->rec, NIN_POPUPOPEN);
                g_popupOpen = true;
            }
        });
    }
}

void hover_move(const std::string& key)
{
    // As Explorer does: WM_MOUSEMOVE as the pointer moves over the icon, not
    // only as it arrives -- apps that follow the hover themselves (their own
    // pop-up, a tooltip kept up to date) need the moves. One per place: the
    // .dil may report a move that did not change the screen pixel.
    if (key.empty() || key != g_hovered)
        return;
    static POINT last{ LONG_MIN, LONG_MIN };
    POINT        pt{};
    ::GetCursorPos(&pt);
    if (pt.x == last.x && pt.y == last.y)
        return;
    last = pt;
    if (const Item* i = item_of(key); i && !i->own())
        post_hover(i->rec, WM_MOUSEMOVE);
}

void wheel(const std::string& key, int notches)
{
    const Item* i = item_of(key);
    if (!i || i->own() || !notches || !is_system_volume(i->rec))
        return;
    // The default playback device's master volume, through the endpoint
    // sysicons already follows: a step a notch, the same step the keyboard's
    // volume keys make.
    sysicons::step_volume(notches);
}

namespace {

// Each icon's place on its bar (dp, within the bar window).
struct Place
{
    std::string screen;
    double      x = 0, y = 0, w = 0, h = 0;
    double      ratio = 1;   // px per dp, as DIL draws that bar
};
// key -> screen -> place: the tray may be on more than one bar.
std::map<std::string, std::map<std::string, Place>> g_places;
bool                         g_places_due = false;

void send_places()
{
    g_places_due = false;
    IpcTrayRects out;
    // Looked up once per send: the rows the bar shows, the icons by key, and
    // each bar's window (an EnumWindows each).
    std::unordered_set<std::string> shown;
    for (const auto& r : g_rows->rows())
        shown.insert(r.key);
    std::unordered_map<std::string, const Item*> items;
    for (const auto& i : g_items)
        items.emplace(i.key, &i);
    struct BarAt { HWND h = nullptr; RECT rc{}; };
    std::map<std::string, BarAt> bars;
    auto bar_at = [&bars](const std::string& screen) -> const BarAt& {
        auto f = bars.find(screen);
        if (f == bars.end())
        {
            BarAt b;
            b.h = bar_window(screen);
            if (b.h && !::GetWindowRect(b.h, &b.rc))
                b.h = nullptr;
            f = bars.emplace(screen, b).first;
        }
        return f->second;
    };
    const std::string primary = primary_name();
    // WINZEE_TRACE_TRAY: read once, not for every icon of every send.
    static const bool trace = getenv("WINZEE_TRACE_TRAY") != nullptr;
    for (auto pit = g_places.begin(); pit != g_places.end();)
    {
        const std::string& key      = pit->first;
        const auto&        byScreen = pit->second;
        auto               found    = items.find(key);
        if (byScreen.empty() || found == items.end())
        {
            pit = g_places.erase(pit);   // an icon that is gone: its places with it
            continue;
        }
        ++pit;
        if (out.count >= kIpcMaxTrayRects)
            continue;
        // Shown on several bars: the primary's, as Windows' own main taskbar.
        auto         prim = byScreen.find(primary);
        const Place& p    = prim != byScreen.end() ? prim->second : byScreen.begin()->second;
        // Only icons a bar shows now (the tray turned off, in the overflow: skipped).
        if (!shown.count(key))
            continue;
        const Item*  it = found->second;
        // Winzee's own icons that stand for none of Windows' (its Security
        // and updates icons: no GUID, no window): nobody asks where they are.
        if (!it->rec.hasGuid && !it->rec.hwnd)
            continue;
        const BarAt& b  = bar_at(p.screen);
        if (!b.h)
            continue;
        const RECT&  br = b.rc;
        const double s  = p.ratio > 0 ? p.ratio : app::dp_px(b.h);
        IpcTrayRect& r = out.rects[out.count++];
        r.hwnd    = it->rec.hwnd;
        r.uid     = it->rec.uid;
        r.hasGuid = it->rec.hasGuid;
        r.guid    = it->rec.guid;
        r.left    = IpcCoord(br.left + std::lround(p.x * s));
        r.top     = IpcCoord(br.top + std::lround(p.y * s));
        r.right   = IpcCoord(br.left + std::lround((p.x + p.w) * s));
        r.bottom  = IpcCoord(br.top + std::lround((p.y + p.h) * s));
        if (trace)
            dil::log_info("winzee", "tray: place %s on %s: bar (%ld,%ld) scale %.2f, dp (%.1f,%.1f) %.1fx%.1f -> (%d,%d)-(%d,%d)",
                          key.c_str(), p.screen.c_str(), br.left, br.top, s, p.x, p.y, p.w, p.h, r.left, r.top, r.right,
                          r.bottom);
    }
    if (trace)
        dil::log_info("winzee", "tray: %u icon place(s) sent", out.count);
    // Not reached (winzee.dll's thread busy or hung): sent again a while later.
    if (!link::send_tray_rects(out) && !g_places_due)
    {
        g_places_due = true;
        dil::after(1000, &send_places);
    }
}

// Places change in bursts (a row laid out again): sent once it has settled.
void places_changed()
{
    if (g_places_due)
        return;
    g_places_due = true;
    dil::after(100, &send_places);
}

void forget_places_on(const std::string& screen)
{
    bool any = false;
    for (auto it = g_places.begin(); it != g_places.end();)
    {
        any |= it->second.erase(screen) != 0;
        it = it->second.empty() ? g_places.erase(it) : std::next(it);
    }
    if (any)
        places_changed();
}

} // namespace

void placed(const std::string& key, const std::string& screen, double x, double y, double w, double h, double ratio)
{
    Place& p = g_places[key][screen];
    if (p.screen == screen && p.x == x && p.y == y && p.w == w && p.h == h && p.ratio == ratio)
        return;
    p = Place{ screen, x, y, w, h, ratio };
    places_changed();
}

void send_places_again()
{
    if (!g_places.empty())
        places_changed();
}

// ---- The keyboard in the notification area (Win+B)
//
// The icons could be reached by the mouse alone. Windows'
// own taskbar takes the keyboard into its tray with Win+B, and tells an icon's
// app of a key as NIN_KEYSELECT (Enter, Space) or WM_CONTEXTMENU (the menu
// key, Shift+F10) at the icon's place. The bar does the moving (bar.dil); the
// keyboard leaves at Escape, a Tab, or once another app's window is in front.

namespace {

// Each bar's overflow chevron, where the bar shows it (chevron_placed): the
// place a key on an icon behind it is told at.
std::map<std::string, Place> g_chevrons;

std::string   g_kb_screen;            // the bar that has the keyboard, "" none
HWND          g_kb_prior = nullptr;   // the window in front before: Escape goes back to it
HWINEVENTHOOK g_kb_front = nullptr;   // the foreground, followed while the tray has the keyboard
int           g_kb_asks  = 0;

// Another app's window came in front (the one an icon opened, a click
// elsewhere): the tray has the keyboard no more. Own windows are skipped
// (WINEVENT_SKIPOWNPROCESS): the bar itself, a menu of the bar's.
void CALLBACK kb_front_changed(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD)
{
    keyboard_done(false);
}

// The icon's middle on the screen, where the bar shows it -- the point
// Explorer hands an app with a key (its menu opens there); the pointer's when
// its place is not known.
POINT icon_point(const std::string& key)
{
    POINT pt{};
    ::GetCursorPos(&pt);
    // An icon behind the chevron has no place on the bar: the chevron's, which
    // the keyboard opened it from -- its app's menu came up at the pointer,
    // wherever that was. Its bar place only while the bar
    // shows it (as send_places): an icon moved into the overflow keeps the
    // place it had (a button that goes says nothing), and its menu opened there.
    const auto&  shown = g_rows->rows();
    const bool   onBar = std::any_of(shown.begin(), shown.end(), [&](const ui::TrayRow& r) { return r.key == key; });
    const Place* at    = nullptr;
    if (auto k = g_places.find(key); onBar && k != g_places.end() && !k->second.empty())
    {
        auto s = k->second.find(g_kb_screen);
        at     = s != k->second.end() ? &s->second : &k->second.begin()->second;
    }
    else if (auto c = g_chevrons.find(g_kb_screen); c != g_chevrons.end())
        at = &c->second;
    if (!at)
        return pt;
    const Place& p   = *at;
    HWND         bar = bar_window(p.screen);
    RECT         br{};
    if (!bar || !::GetWindowRect(bar, &br))
        return pt;
    const double r = p.ratio > 0 ? p.ratio : app::dp_px(bar);
    return { br.left + (LONG)std::lround((p.x + p.w / 2) * r), br.top + (LONG)std::lround((p.y + p.h / 2) * r) };
}

// A key told to an app's icon as Explorer tells it (NOTIFYICON_VERSION 3 and
// 4 only): false when it is none such, and the caller clicks it instead.
bool post_key(const std::string& key, UINT msg)
{
    const Item* i = item_of(key);
    if (!i || i->own() || i->rec.version < 3 || !i->rec.callback || is_system_volume(i->rec) ||
        is_security_health(*i))
        return false;
    HWND hwnd = IpcHwnd(i->rec.hwnd);
    if (!::IsWindow(hwnd))
        return false;   // click() finds it gone and drops it
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    ::AllowSetForegroundWindow(pid);
    const POINT pt = icon_point(key);
    if (i->rec.version >= 4)
        ::PostMessageW(hwnd, i->rec.callback, MAKEWPARAM(pt.x, pt.y), MAKELPARAM(msg, i->rec.uid));
    else
        ::PostMessageW(hwnd, i->rec.callback, i->rec.uid, msg);
    return true;
}

} // namespace

void keyboard_enter()
{
    // The notification area switched off (showTrayIcons): its rows are still
    // filled, only not shown -- the bar took the foreground for a row nobody
    // sees, and the window in front lost the keyboard.
    if (!ui::Cfg::showTrayIcons())
    {
        dil::log_info("winzee", "tray: Win+B: the notification area is switched off");
        return;
    }
    const std::string screen = tray_screen();
    // Icons on the bar, or only behind the chevron (the bar's keys reach
    // them through it, bar.dil).
    const ScreenRows& sr      = screen_rows(screen);
    const bool        chevron = !ui::Cfg::showOverflowTrayIcons() && !sr.over->rows().empty();
    if (!bar_window(screen) || (sr.rows->rows().empty() && !chevron))
    {
        dil::log_info("winzee", "tray: Win+B: no tray icons on the bar on %s", screen.c_str());
        return;
    }
    // The window in front, for Escape -- not one of the shell's own.
    HWND  fg  = ::GetForegroundWindow();
    DWORD pid = 0;
    ::GetWindowThreadProcessId(fg, &pid);
    if (g_kb_screen.empty())
        g_kb_prior = pid != ::GetCurrentProcessId() ? fg : nullptr;
    g_kb_screen = screen;
    if (!g_kb_front)
        g_kb_front = ::SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, &kb_front_changed, 0, 0,
                                       WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    ui::Tray::set_keyboardScreen(screen);
    ui::Tray::set_keyboardAsks(++g_kb_asks);   // the bar takes the keyboard (again)
}

void chevron_placed(const std::string& screen, double x, double y, double w, double h, double ratio)
{
    if (w <= 0 || h <= 0)
        g_chevrons.erase(screen);   // not shown
    else
        g_chevrons[screen] = Place{ screen, x, y, w, h, ratio };
}

void key_select(const std::string& key)
{
    if (!post_key(key, NIN_KEYSELECT))
        click(key, 1, false);
}

void key_menu(const std::string& key)
{
    const Item* i = item_of(key);
    if (i && i->network)
    {
        // Its menu is the bar's own (traybutton.dil): the icon's on the bar,
        // or -- behind the chevron -- the one in the overflow, which stays up
        // for it (bar.dil). Asked of the bar's icon alone, the overflow's did
        // nothing.
        const auto& over   = g_over->rows();
        const bool  behind = std::any_of(over.begin(), over.end(), [&](const ui::TrayRow& r) { return r.key == key; });
        ui::Tray::networkMenuAsked(g_kb_screen, behind);
        return;
    }
    if (!post_key(key, WM_CONTEXTMENU))
        click(key, 2, false);
}

void keyboard_done(bool back)
{
    if (g_kb_front)
    {
        ::UnhookWinEvent(g_kb_front);
        g_kb_front = nullptr;
    }
    if (g_kb_screen.empty())
        return;
    g_kb_screen.clear();
    ui::Tray::set_keyboardScreen("");
    HWND prior = g_kb_prior;
    g_kb_prior = nullptr;
    // The shell is in front (the bar has the keyboard): it may give it back.
    if (back && prior && ::IsWindow(prior))
        ::SetForegroundWindow(prior);
}

} // namespace tray
} // namespace wz
