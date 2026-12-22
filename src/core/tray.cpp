// See tray.h. The record's layout is Windows 11's (24H2/25H2): a 32-bit
// NOTIFYICONDATA after a signature and the NIM_* message, then the owner's
// image path.

#include "tray.h"
#include "link.h"
#include "winzee/ipc.h"

#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <map>
#include <tuple>
#include <vector>

namespace winzee::tray {
namespace {

constexpr ULONG_PTR kTrayCopyData  = 1;
constexpr DWORD     kTraySignature = 0x34753423;   // the record's first DWORD (wire::kSignature is where)

namespace wire {
constexpr size_t kSignature   = 0x000;
constexpr size_t kMessage     = 0x004;
constexpr size_t kOwnerWnd    = 0x00C;
constexpr size_t kUID         = 0x010;
constexpr size_t kFlags       = 0x014;
constexpr size_t kCallbackMsg = 0x018;
constexpr size_t kIcon        = 0x01C;
constexpr size_t kTip         = 0x020;   // WCHAR[128]
constexpr size_t kState       = 0x120;
constexpr size_t kStateMask   = 0x124;
constexpr size_t kVersion     = 0x328;
constexpr size_t kGuid        = 0x3B0;
constexpr size_t kExePath     = 0x3C4;   // WCHAR[260]
constexpr size_t kMinSize     = kIcon + sizeof(DWORD);
} // namespace wire

DWORD ReadDword(const BYTE* p, size_t at) { DWORD v; memcpy(&v, p + at, sizeof v); return v; }

// What OnCopyData posts: one Shell_NotifyIcon call, the icon already copied.
struct Posted {
    DWORD   message   = 0;
    DWORD   hwnd      = 0;
    DWORD   uid       = 0;
    DWORD   flags     = 0;
    DWORD   callback  = 0;
    HICON   icon      = nullptr;   // ours (CopyIcon), when NIF_ICON
    DWORD   state     = 0;
    DWORD   stateMask = 0;
    DWORD   version   = 0;
    GUID    guid      = {};
    wchar_t tip[128]  = {};
    wchar_t exe[260]  = {};
    bool    hasTip    = false;
    bool    hasExe    = false;
    bool    accepted  = false;     // Explorer answered TRUE
};

struct Icon {
    wz::IpcTrayIcon rec;   // as sent, `icon` the handle below
    HICON           icon = nullptr;
    ULONGLONG       sentAt  = 0;       // GetTickCount64 of its last send (tried)
    bool            pending = false;   // a change not sent yet (Flush)
    int             fails   = 0;       // sends in a row that did not reach the shell
};

// The least time between two sends of one icon's changes (Apply).
constexpr ULONGLONG kGapMs = 100;

// A send that did not reach the shell (busy past the send's timeout, or
// hung) is tried again, a while later each time (link::RetryGap). Dropped
// before, an add was lost until its app changed the icon, a removal left a
// ghost until its window died.
using link::RetryGap;

ULONGLONG GapOf(const Icon& ic) { return ic.fails ? RetryGap(ic.fails) : kGapMs; }

// Identity: the GUID when it has one, else its window and uID.
using Key = std::tuple<int, DWORD, DWORD, GUID>;
struct KeyLess {
    bool operator()(const Key& a, const Key& b) const
    {
        if (std::get<0>(a) != std::get<0>(b)) return std::get<0>(a) < std::get<0>(b);
        if (std::get<0>(a))
            return memcmp(&std::get<3>(a), &std::get<3>(b), sizeof(GUID)) < 0;
        if (std::get<1>(a) != std::get<1>(b)) return std::get<1>(a) < std::get<1>(b);
        return std::get<2>(a) < std::get<2>(b);
    }
};

std::map<Key, Icon, KeyLess> g_icons;   // link thread only

// NIM_SETVERSION for an icon winzee has not seen (added before it came):
// its version kept for when the icon comes -- a later modify, taken as its
// add. Dropped, that icon stayed at version 0, and its version 4 app was
// told of clicks in the old layout: the point where the icon's id belongs,
// its menu opened at the wrong place. Only what Explorer
// accepted (it has that icon); a few -- past that, all let go and kept anew.
// Link thread only.
std::map<Key, DWORD, KeyLess> g_versions;
constexpr size_t              kVersionsKept = 64;

Key KeyOf(bool hasGuid, DWORD hwnd, DWORD uid, const GUID& guid)
{
    return hasGuid ? Key{ 1, 0, 0, guid } : Key{ 0, hwnd, uid, GUID{} };
}

bool Send(const wz::IpcTrayIcon& rec)
{
    return link::SendToShell(wz::IpcKind::TrayIcon, &rec, sizeof rec);
}

// The icon as it is now, to the shell. Not reached: still pending, tried
// again by Flush after its retry gap.
bool SendNow(Icon& ic)
{
    ic.rec.icon = reinterpret_cast<uint64_t>(ic.icon);
    ic.sentAt   = GetTickCount64();
    if (Send(ic.rec)) {
        ic.pending = false;
        ic.fails   = 0;
        return true;
    }
    ic.pending = true;
    ++ic.fails;
    return false;
}

// Removals the shell has not heard of yet (their sends failed), tried again
// by Flush. The icon itself is gone from g_icons already.
struct Gone {
    Key             key;
    wz::IpcTrayIcon rec;
    ULONGLONG       sentAt = 0;
    int             fails  = 0;
};
std::vector<Gone> g_gone;   // link thread only

bool SameKey(const Key& a, const Key& b) { return !KeyLess{}(a, b) && !KeyLess{}(b, a); }

// The icon is here again (an add or modify): a removal still owed for it is
// not sent -- it would take the new one away.
void DropOwedRemoval(const Key& key)
{
    g_gone.erase(std::remove_if(g_gone.begin(), g_gone.end(), [&](const Gone& g) { return SameKey(g.key, key); }),
                 g_gone.end());
}

void Forget(std::map<Key, Icon, KeyLess>::iterator it, bool tell)
{
    if (tell) {
        wz::IpcTrayIcon gone = it->second.rec;
        gone.gone = 1;
        gone.icon = 0;
        if (!Send(gone))
            g_gone.push_back(Gone{ it->first, gone, GetTickCount64(), 1 });
    }
    if (it->second.icon)
        DestroyIcon(it->second.icon);
    g_icons.erase(it);
}

} // namespace

void OnCopyData(const COPYDATASTRUCT* cds, LRESULT result)
{
    // An add is taken whatever Explorer answered: an app re-adding its icon
    // after TaskbarCreated (link.cpp broadcasts it when winzee came late) gets
    // FALSE from an Explorer that has it already, and winzee still needs it.
    // The answer still goes along (Apply): a modify of an icon winzee never
    // saw counts only when Explorer has that icon.
    if (!cds || cds->dwData != kTrayCopyData || !cds->lpData || cds->cbData < wire::kMinSize)
        return;
    const BYTE*  p    = static_cast<const BYTE*>(cds->lpData);
    const size_t size = cds->cbData;
    if (ReadDword(p, wire::kSignature) != kTraySignature)
        return;

    auto* m      = new Posted;
    m->message   = ReadDword(p, wire::kMessage);
    m->hwnd      = ReadDword(p, wire::kOwnerWnd);
    m->uid       = ReadDword(p, wire::kUID);
    m->flags     = ReadDword(p, wire::kFlags);
    m->callback  = ReadDword(p, wire::kCallbackMsg);
    m->accepted  = result != 0;
    if ((m->flags & NIF_ICON) && m->message != NIM_DELETE) {
        if (HICON h = reinterpret_cast<HICON>(static_cast<ULONG_PTR>(ReadDword(p, wire::kIcon))))
            if (!(m->icon = CopyIcon(h)))
                m->flags &= ~NIF_ICON;   // it has one, not copied: the picture before stays, not none
    }
    if (size >= wire::kTip + sizeof m->tip) {
        memcpy(m->tip, p + wire::kTip, sizeof m->tip);
        m->tip[127] = 0;
        m->hasTip   = true;
    }
    if (size >= wire::kStateMask + sizeof(DWORD)) {
        m->state     = ReadDword(p, wire::kState);
        m->stateMask = ReadDword(p, wire::kStateMask);
    }
    if (size >= wire::kVersion + sizeof(DWORD))
        m->version = ReadDword(p, wire::kVersion);
    if (size >= wire::kGuid + sizeof(GUID))
        memcpy(&m->guid, p + wire::kGuid, sizeof(GUID));
    if (size >= wire::kExePath + sizeof m->exe) {
        memcpy(m->exe, p + wire::kExePath, sizeof m->exe);
        m->exe[259] = 0;
        m->hasExe   = m->exe[0] != 0;
    }
    if (!link::PostTray(reinterpret_cast<LPARAM>(m))) {
        if (m->icon)
            DestroyIcon(m->icon);
        delete m;
    }
}

bool Apply(LPARAM posted)
{
    Posted* m = reinterpret_cast<Posted*>(posted);
    if (!m)
        return false;
    bool later = false;
    const bool hasGuid = (m->flags & NIF_GUID) != 0;
    const Key  key     = KeyOf(hasGuid, m->hwnd, m->uid, m->guid);
    auto       it      = g_icons.find(key);

    switch (m->message) {
    case NIM_DELETE:
        g_versions.erase(key);
        if (it != g_icons.end())
            Forget(it, true);
        later = !g_gone.empty();
        break;

    case NIM_ADD:
    case NIM_MODIFY:
    case NIM_SETVERSION: {
        if (it == g_icons.end()) {
            // A modify of an icon added before winzee was here: taken as its
            // add, with what it says (its picture may come with a later one)
            // -- when Explorer has that icon. One it answered FALSE is not
            // there at all (an app modifying an icon after deleting it), and
            // taken, it stayed a ghost on winzee's bar until its window died.
            if (m->message == NIM_SETVERSION) {
                // Not shown for this alone (it says nothing of its picture
                // or its message): its version waits for the icon.
                if (m->accepted) {
                    if (g_versions.size() >= kVersionsKept && !g_versions.count(key))
                        g_versions.clear();
                    g_versions[key] = m->version;
                }
                break;
            }
            if (m->message == NIM_MODIFY && !m->accepted)
                break;
            Icon fresh;
            fresh.rec.hwnd    = m->hwnd;
            fresh.rec.uid     = m->uid;
            fresh.rec.hasGuid = hasGuid ? 1u : 0u;
            fresh.rec.guid    = m->guid;
            // The version it set before winzee knew it. Only for a modify:
            // an add is a fresh icon, at version 0 until it says otherwise.
            if (auto v = g_versions.find(key); v != g_versions.end()) {
                if (m->message == NIM_MODIFY)
                    fresh.rec.version = v->second;
                g_versions.erase(v);
            }
            it = g_icons.emplace(key, fresh).first;
            DropOwedRemoval(key);   // here again: a removal still owed would take it away
        }
        Icon&                 ic     = it->second;
        const wz::IpcTrayIcon before = ic.rec;
        // An add of an icon already here (its app adding it again after
        // TaskbarCreated, or after its window was made again): a fresh icon,
        // as Explorer takes it -- what the last one said and this one leaves
        // out (hidden, its tip, its version) does not carry over. Its
        // picture stays until this add's own (every add brings one), and the
        // generation counts on, so the shell reads the new one.
        if (m->message == NIM_ADD) {
            const uint32_t gen = ic.rec.iconGen;
            ic.rec             = wz::IpcTrayIcon{};
            ic.rec.hwnd        = m->hwnd;
            ic.rec.uid         = m->uid;
            ic.rec.hasGuid     = hasGuid ? 1u : 0u;
            ic.rec.guid        = m->guid;
            ic.rec.iconGen     = gen;
        }
        if (m->message == NIM_SETVERSION) {
            ic.rec.version = m->version;
        } else {
            if (m->flags & NIF_MESSAGE)
                ic.rec.callback = m->callback;
            if ((m->flags & NIF_TIP) && m->hasTip)
                memcpy(ic.rec.tip, m->tip, sizeof ic.rec.tip);
            // NIF_SHOWTIP as the add, or a call that sets the tip, says it
            // (an icon-only modify often leaves its flags out).
            if (m->message == NIM_ADD || (m->flags & NIF_TIP))
                ic.rec.tipFlags = wz::kIpcTipKnown | ((m->flags & NIF_SHOWTIP) ? wz::kIpcTipShowTip : 0u);
            if (m->flags & NIF_STATE)
                ic.rec.state = (ic.rec.state & ~m->stateMask) | (m->state & m->stateMask);
            if (m->flags & NIF_ICON) {
                if (ic.icon)
                    DestroyIcon(ic.icon);
                ic.icon = m->icon;   // the copy is the table's now
                m->icon = nullptr;
                // One count for every icon, never started over (as
                // taskband.cpp's overlays): an icon deleted and added again
                // began at 1 again, and with its "gone" not delivered (the
                // shell busy, DropOwedRemoval) the shell took the new picture
                // for the one it held.
                static uint32_t s_pictures = GetTickCount();
                ic.rec.iconGen = ++s_pictures;
            }
            // A guid icon's owner window may change: the newest is the one to call.
            if (hasGuid)
                ic.rec.hwnd = m->hwnd, ic.rec.uid = m->uid;
        }
        if (m->hasExe)
            memcpy(ic.rec.exe, m->exe, sizeof ic.rec.exe);
        // A modify that changed nothing (the same tooltip set again, every
        // second with many apps): nothing to send, as the task band's records
        // -- each was a synchronous record to the shell, for nothing. One not
        // sent yet still goes with Flush. (Not an icon just made above:
        // sentAt 0, it was never sent.)
        if (m->message == NIM_MODIFY && !(m->flags & NIF_ICON) && ic.sentAt &&
            memcmp(&before, &ic.rec, sizeof before) == 0) {
            later = ic.pending;
            break;
        }
        // A modify soon after the last send: held, and sent by Flush with
        // whatever the icon is by then. An add (a new icon, or one its app
        // added again) and a version go at once.
        // One whose last send failed waits out its retry gap the same way.
        if ((m->message == NIM_MODIFY || ic.fails) && GetTickCount64() - ic.sentAt < GapOf(ic))
            later = ic.pending = true;
        else
            later = !SendNow(ic);
        break;
    }
    default:
        break;   // NIM_SETFOCUS: nothing for winzee
    }
    if (m->icon)
        DestroyIcon(m->icon);
    delete m;
    return later;
}

bool Flush()
{
    const ULONGLONG now  = GetTickCount64();
    bool            more = false;
    // Removals owed first: an icon's place may be taken by a new one after.
    for (auto it = g_gone.begin(); it != g_gone.end();) {
        if (now - it->sentAt < RetryGap(it->fails)) {
            more = true;
            ++it;
        } else if (Send(it->rec)) {
            it = g_gone.erase(it);
        } else {
            // The shell is not answering: the rest waits for the next flush,
            // not each out its own timeout (2 s) on the link thread, with
            // the Win key's menu and the taskbar's news behind them.
            it->sentAt = now;
            ++it->fails;
            return true;
        }
    }
    for (auto& [key, ic] : g_icons) {
        if (!ic.pending)
            continue;
        if (now - ic.sentAt < GapOf(ic))
            more = true;
        else if (!SendNow(ic))
            return true;
    }
    return more;
}

void SendAll()
{
    // A held change goes with it. Once one fails the others are left pending
    // (Flush), not each tried against a shell that is not answering.
    bool reached = true;
    for (auto& [key, ic] : g_icons) {
        if (reached)
            reached = SendNow(ic);
        else
            ic.pending = true;
    }
}

bool Pending()
{
    if (!g_gone.empty())
        return true;
    for (const auto& [key, ic] : g_icons)
        if (ic.pending)
            return true;
    return false;
}

namespace {
// The bar's places, written on the link thread, read on the tray's.
std::mutex        g_rectsLock;
wz::IpcTrayRects  g_rects;

// Shell_NotifyIconGetRect's request (WINNOTIFYICONIDENTIFIER, as ManagedShell
// reads it): which corner it wants (1 top-left, 2 bottom-right), and the icon.
struct IconIdentifier {
    DWORD magic;
    DWORD message;
    DWORD cbSize;
    DWORD padding;
    DWORD hwnd;
    UINT  uid;
    GUID  guid;
};
} // namespace

void SetRects(const wz::IpcTrayRects& rects)
{
    std::lock_guard<std::mutex> lock(g_rectsLock);
    g_rects       = rects;
    g_rects.count = rects.count < wz::kIpcMaxTrayRects ? rects.count : wz::kIpcMaxTrayRects;
}

bool AnswerIconRect(const COPYDATASTRUCT* cds, LRESULT& result)
{
    if (!cds || cds->dwData != 3 || !cds->lpData || cds->cbData < sizeof(IconIdentifier))
        return false;
    const auto* q       = static_cast<const IconIdentifier*>(cds->lpData);
    static const GUID kNone{};
    const bool byGuid   = memcmp(&q->guid, &kNone, sizeof(GUID)) != 0;
    std::lock_guard<std::mutex> lock(g_rectsLock);
    for (uint32_t i = 0; i < g_rects.count; ++i) {
        const wz::IpcTrayRect& r = g_rects.rects[i];
        const bool same = byGuid ? (r.hasGuid && memcmp(&r.guid, &q->guid, sizeof(GUID)) == 0)
                                 : (!r.hasGuid && r.hwnd == q->hwnd && r.uid == q->uid);
        if (!same)
            continue;
        // Message 1: the top-left corner. Message 2: the size -- Windows adds
        // it to the corner (ManagedShell sends the bottom-right corner;
        // measured with tools\trayrectprobe: right came out as
        // left + what was sent).
        if (q->message == 1)
            result = MAKELONG(r.left, r.top);
        else if (q->message == 2)
            result = MAKELONG(r.right - r.left, r.bottom - r.top);
        else
            return false;
        return true;
    }
    return false;
}

void DropDead()
{
    for (auto it = g_icons.begin(); it != g_icons.end();) {
        auto next = std::next(it);
        if (!IsWindow(wz::IpcHwnd(it->second.rec.hwnd)))
            Forget(it, true);
        it = next;
    }
}

void DropWindow(DWORD hwnd)
{
    if (IsWindow(wz::IpcHwnd(hwnd)))
        return;   // a handle given out again since: its icons are the new window's
    for (auto it = g_icons.begin(); it != g_icons.end();) {
        auto next = std::next(it);
        if (it->second.rec.hwnd == hwnd)
            Forget(it, true);
        it = next;
    }
}

} // namespace winzee::tray
