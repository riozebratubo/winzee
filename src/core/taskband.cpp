// See taskband.h.

#include "taskband.h"
#include "link.h"
#include "winzee/ipc.h"

#include <commctrl.h>
#include <shlwapi.h>   // SHLockShared, SHCreateMemStream
#include <shobjidl.h>  // THUMBBUTTON's flags

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "comctl32.lib")

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <algorithm>
#include <map>
#include <mutex>
#include <vector>

extern HMODULE g_hModule;

namespace winzee::taskband {
namespace {

constexpr UINT_PTR kSubclassId = 0x577A5442;   // 'WzTB'

// The task band's ITaskbarList messages winzee keeps (ManagedShell's list).
constexpr UINT kSetProgressValue = WM_USER + 64;
constexpr UINT kSetProgressState = WM_USER + 65;
constexpr UINT kSetOverlayIcon   = WM_USER + 79;
// The thumbnail toolbar (ITaskbarList3::ThumbBar*), as explorerframe.dll's
// TaskbarList::_ThumbBarUpdateButtons and ThumbBarSetImageList send them:
// wParam the
// app's window, lParam an SHAllocShared block made for Explorer's process,
// sent with SendMessageTimeout and freed (its icon copies destroyed) as soon
// as the send returns -- so it is read here, on the band's thread, before.
//   +76 add, +77 update: DWORD count (1..7), then per button 0x21C bytes:
//       dwMask, iId, iBitmap, HICON (32 bits, the app's CopyIcon),
//       szTip[260], dwFlags.
//   +78 image list: DWORD size, then ImageList_Write's bytes.
constexpr UINT   kThumbBarAdd      = WM_USER + 76;
constexpr UINT   kThumbBarUpdate   = WM_USER + 77;
constexpr UINT   kThumbBarImages   = WM_USER + 78;
constexpr size_t kThumbButtonBytes = 0x21C;

struct ThumbButton {
    DWORD   mask   = 0;
    DWORD   id     = 0;
    DWORD   bitmap = 0;
    HICON   icon   = nullptr;   // ours (CopyIcon), THB_ICON
    DWORD   flags  = 0;
    wchar_t tip[260] = {};
};

std::atomic<HWND> g_band{ nullptr };   // subclassed
UINT              g_adoptMsg = 0;      // "subclass yourself", posted to the band
HHOOK             g_hook     = nullptr;
DWORD             g_hookThread = 0;    // the thread g_hook is on (g_hookLock)
std::mutex        g_hookLock;

// HKCU\Software\Winzee\Trace = 1: every ITaskbarList message the task band
// gets is logged (to learn what each carries; the progress value's scale).
bool Tracing() { static const bool on = wz::ReadRegDword(L"Trace", 0) != 0; return on; }

void Log(const wchar_t* fmt, ...)
{
    static constexpr wchar_t kPrefix[] = L"[winzee] taskband: ";
    constexpr size_t         kPre      = _countof(kPrefix) - 1;
    wchar_t buf[320];
    wcscpy_s(buf, kPrefix);
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnwprintf_s(buf + kPre, _countof(buf) - kPre - 2, _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) n = static_cast<int>(wcslen(buf + kPre));
    buf[kPre + n]     = L'\n';
    buf[kPre + n + 1] = L'\0';
    OutputDebugStringW(buf);
}

// What the subclass posts: one message, the icon already copied.
struct Posted {
    UINT  msg   = 0;
    DWORD hwnd  = 0;
    DWORD value = 0;
    HICON icon  = nullptr;   // ours (CopyIcon), for kSetOverlayIcon
    // The thumbnail toolbar's: the buttons sent (add, update), or the image
    // list read back (ours).
    std::vector<ThumbButton> buttons;
    HIMAGELIST               images = nullptr;
};

// A window's thumbnail toolbar, as its app last set it (link thread).
struct Thumbs {
    std::vector<ThumbButton> buttons;
    HIMAGELIST               images = nullptr;
    bool                     pending = false;   // its last send did not reach the shell
    ULONGLONG                sentAt  = 0;
    int                      fails   = 0;
};
std::map<DWORD, Thumbs> g_thumbs;   // link thread only

// A send that did not reach the shell (busy past the send's timeout, or
// hung) is tried again by Flush, a while later each time (as tray.cpp):
// dropped before, a progress bar's end or a window's "gone" was lost until
// the next Hello.
using link::RetryGap;

// Records the shell is still owed for windows already forgotten here: a
// task's "gone", a toolbar's "none".
struct Owed {
    wz::IpcTaskInfo info{};    // gone = 1 (`toolbar` false)
    DWORD           hwnd    = 0;
    bool            toolbar = false;
    ULONGLONG       sentAt  = 0;
    int             fails   = 0;
};
std::vector<Owed> g_owed;   // link thread only

// The window has a record here again: what is owed for its old one is not sent.
void DropOwed(DWORD hwnd, bool toolbar)
{
    g_owed.erase(std::remove_if(g_owed.begin(), g_owed.end(),
                                [&](const Owed& o) { return o.hwnd == hwnd && o.toolbar == toolbar; }),
                 g_owed.end());
}

void FreeButtons(std::vector<ThumbButton>& b)
{
    for (auto& t : b)
        if (t.icon)
            DestroyIcon(t.icon);
    b.clear();
}

// On the band's thread, inside the app's send: the shared block copied.
bool ReadThumbBar(UINT msg, LPARAM lp, Posted& m)
{
    void* p = SHLockShared(reinterpret_cast<HANDLE>(lp), GetCurrentProcessId());
    if (!p)
        return false;
    // How much of the block can be read: the mapped view's (whole pages), from
    // p on. The sizes inside come from the app: read past the view, a broken
    // one took Explorer down.
    SIZE_T                   avail = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(p, &mbi, sizeof mbi) == sizeof mbi && mbi.State == MEM_COMMIT)
        avail = static_cast<SIZE_T>(static_cast<const BYTE*>(mbi.BaseAddress) + mbi.RegionSize -
                                    static_cast<const BYTE*>(p));
    if (avail < 4) {
        SHUnlockShared(p);
        return false;
    }
    bool ok = false;
    if (msg == kThumbBarImages) {
        const DWORD size = *static_cast<const DWORD*>(p);
        if (size > avail - 4) {
            SHUnlockShared(p);
            return false;
        }
        if (IStream* st = SHCreateMemStream(static_cast<const BYTE*>(p) + 4, size)) {
            m.images = ImageList_Read(st);
            st->Release();
            ok = m.images != nullptr;
        }
    } else {
        const DWORD count = *static_cast<const DWORD*>(p);
        if (count >= 1 && count <= wz::kIpcMaxThumbButtons && 4 + count * kThumbButtonBytes <= avail) {
            const BYTE* b = static_cast<const BYTE*>(p) + 4;
            for (DWORD i = 0; i < count; ++i, b += kThumbButtonBytes) {
                ThumbButton t;
                memcpy(&t.mask, b + 0x0, 4);
                memcpy(&t.id, b + 0x4, 4);
                memcpy(&t.bitmap, b + 0x8, 4);
                DWORD icon = 0;
                memcpy(&icon, b + 0xC, 4);
                memcpy(t.tip, b + 0x10, sizeof t.tip);
                t.tip[259] = 0;
                memcpy(&t.flags, b + 0x218, 4);
                // One that could not be copied: not named, so an update keeps
                // the picture the button has (as tray.cpp's icons).
                if ((t.mask & THB_ICON) && icon &&
                    !(t.icon = CopyIcon(reinterpret_cast<HICON>(static_cast<ULONG_PTR>(icon)))))
                    t.mask &= ~static_cast<DWORD>(THB_ICON);
                m.buttons.push_back(t);
            }
            ok = true;
        }
    }
    SHUnlockShared(p);
    return ok;
}

struct Info {
    wz::IpcTaskInfo rec;
    HICON           overlay = nullptr;
    ULONGLONG       sentAt  = 0;       // GetTickCount64 of its last send (tried)
    bool            pending = false;   // a progress step not sent yet (Flush)
    int             fails   = 0;       // sends in a row that did not reach the shell
};

// A copy reports its progress many times a second, each a synchronous
// WM_COPYDATA to the shell and a row made again there: a window's progress
// steps go at most this often; the latest is always sent (Flush). Everything
// else -- a state, an overlay -- goes at once.
constexpr ULONGLONG kProgressGapMs = 50;
std::map<DWORD, Info> g_windows;   // link thread only

// Winzee's buttons' rectangles: written on the link thread, read on the band's.
std::mutex         g_rectsLock;
wz::IpcTaskRects   g_rects;

// The shell hook message the band gets (RegisterShellHookWindow's).
UINT ShellHookMsg()
{
    static const UINT m = RegisterWindowMessageW(L"SHELLHOOK");
    return m;
}

// HSHELL_GETMINRECT's: the window, and the rectangle to fill.
struct MinRectInfo {
    HWND hwnd;
    RECT rc;
};

LRESULT CALLBACK BandProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR)
{
    // A window minimizing or restoring asks where its button is: winzee's,
    // when winzee shows it (else Explorer's own answer, its hidden bar's).
    if (msg == ShellHookMsg() && (wp & 0x7FFF) == HSHELL_GETMINRECT && lp) {
        auto*                       info = reinterpret_cast<MinRectInfo*>(lp);
        const uint32_t              want = static_cast<uint32_t>(reinterpret_cast<ULONG_PTR>(info->hwnd));
        std::lock_guard<std::mutex> lock(g_rectsLock);
        for (uint32_t i = 0; i < g_rects.count; ++i)
            if (g_rects.rects[i].hwnd == want) {
                const auto& r = g_rects.rects[i];
                info->rc      = RECT{ r.left, r.top, r.right, r.bottom };
                // The first few, to see it working (DebugView); all when tracing.
                static int told = 0;
                if (told < 8 || Tracing()) {
                    ++told;
                    Log(L"minimize rect for %p: %d,%d-%d,%d", info->hwnd, r.left, r.top, r.right, r.bottom);
                }
                return TRUE;
            }
    }
    // ITaskbarList::AddTab / DeleteTab: the app sends the band the shell
    // hook's "window created" / "window destroyed" for its window
    // (explorerframe.dll's TaskbarList::AddTab and DeleteTab).
    // Windows' own such messages are posted; these are sent --
    // from another thread, which is what tells them apart here. Explorer
    // handles it as always; the shell is told (link: IpcTaskTab).
    if (msg == ShellHookMsg() && (wp == HSHELL_WINDOWCREATED || wp == HSHELL_WINDOWDESTROYED) && lp &&
        InSendMessage()) {
        const bool added = wp == HSHELL_WINDOWCREATED;
        if (Tracing())
            Log(L"%s for %p", added ? L"AddTab" : L"DeleteTab", reinterpret_cast<void*>(lp));
        link::PostTaskTab(static_cast<DWORD>(static_cast<ULONG_PTR>(lp)), added);
    }
    if (msg >= WM_USER + 50 && msg <= WM_USER + 95 && Tracing())
        Log(L"WM_USER+%u wParam %p lParam %p", msg - WM_USER, reinterpret_cast<void*>(wp), reinterpret_cast<void*>(lp));

    if ((msg == kThumbBarAdd || msg == kThumbBarUpdate || msg == kThumbBarImages) && wp && lp) {
        auto* m = new Posted;
        m->msg  = msg;
        m->hwnd = static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(reinterpret_cast<HWND>(wp)));
        if (!ReadThumbBar(msg, lp, *m) || !link::PostTaskband(reinterpret_cast<LPARAM>(m))) {
            FreeButtons(m->buttons);
            if (m->images)
                ImageList_Destroy(m->images);
            delete m;
        }
    } else if (msg == kSetProgressValue || msg == kSetProgressState || msg == kSetOverlayIcon) {
        auto* m  = new Posted;
        m->msg   = msg;
        m->hwnd  = static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(reinterpret_cast<HWND>(wp)));
        m->value = static_cast<DWORD>(lp);
        if (msg == kSetOverlayIcon && lp)
            m->icon = CopyIcon(reinterpret_cast<HICON>(lp));   // before the app frees its own
        // A badge that could not be copied is not "no badge": the one before
        // stays.
        const bool uncopied = msg == kSetOverlayIcon && lp && !m->icon;
        if (uncopied || !link::PostTaskband(reinterpret_cast<LPARAM>(m))) {
            if (m->icon)
                DestroyIcon(m->icon);
            delete m;
        }
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, BandProc, kSubclassId);
        g_band = nullptr;   // a new band (Explorer rebuilt it) is found by Watch()
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void Subclass(HWND band)
{
    if (g_band.load() == band)
        return;
    if (SetWindowSubclass(band, BandProc, kSubclassId, 0)) {
        g_band = band;
        Log(L"subclassed %p (thread %lu)", band, GetCurrentThreadId());
    } else {
        Log(L"SetWindowSubclass %p failed (%lu)", band, GetLastError());
    }
}

// On another thread than the caller: a one-shot WH_GETMESSAGE hook on the
// band's thread and a posted message, as taskbar.cpp adopts trays.
LRESULT CALLBACK AdoptHook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && wp == PM_REMOVE) {
        auto* m = reinterpret_cast<MSG*>(lp);
        if (g_adoptMsg && m->message == g_adoptMsg) {
            m->message = WM_NULL;
            Subclass(m->hwnd);
            HHOOK mine = nullptr;
            {
                std::lock_guard<std::mutex> lock(g_hookLock);
                mine   = g_hook;
                g_hook = nullptr;
            }
            LRESULT r = CallNextHookEx(nullptr, code, wp, lp);
            if (mine)
                UnhookWindowsHookEx(mine);
            return r;
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

bool Send(const wz::IpcTaskInfo& rec)
{
    return link::SendToShell(wz::IpcKind::TaskInfo, &rec, sizeof rec);
}

ULONGLONG GapOf(const Info& w) { return w.fails ? RetryGap(w.fails) : kProgressGapMs; }

// No progress and no overlay: once the shell has been told so, the window's
// entry has nothing to keep. It stayed until the window died, and every
// Welcome sent it again.
bool HoldsNothing(const Info& w)
{
    return !w.pending && w.rec.progressState == 0 && w.rec.progressValue == 0 && !w.overlay;
}

// Not reached: still pending, tried again by Flush after its retry gap.
bool SendNow(Info& w)
{
    w.rec.overlay = reinterpret_cast<uint64_t>(w.overlay);
    w.sentAt      = GetTickCount64();
    if (Send(w.rec)) {
        w.pending = false;
        w.fails   = 0;
        return true;
    }
    w.pending = true;
    ++w.fails;
    return false;
}

} // namespace

void OnWindowCreated(HWND band)
{
    // The primary taskbar's only: apps send ITaskbarList3's messages to the
    // band Shell_TrayWnd's TaskbandHWND names, and the shell hook's
    // HSHELL_GETMINRECT goes there too.
    wchar_t cls[32] = {};
    HWND    root    = GetAncestor(band, GA_ROOT);
    if (root && GetClassNameW(root, cls, _countof(cls)) && wcscmp(cls, L"Shell_TrayWnd") == 0)
        Subclass(band);
}

void Watch(HWND tray)
{
    HWND band = static_cast<HWND>(GetPropW(tray, L"TaskbandHWND"));
    if (!band || !IsWindow(band) || g_band.load() == band)
        return;
    const DWORD tid = GetWindowThreadProcessId(band, nullptr);
    if (tid == GetCurrentThreadId()) {
        Subclass(band);
        return;
    }
    if (!g_adoptMsg)
        g_adoptMsg = RegisterWindowMessageW(L"winzee.AdoptTaskband");
    {
        std::lock_guard<std::mutex> lock(g_hookLock);
        // A hook still waiting on another thread (its band went before the
        // adopt message was read, so nothing took it down): that one goes.
        // Kept, this band's message was posted to a thread with no hook and
        // the band was never subclassed.
        if (g_hook && g_hookThread != tid) {
            UnhookWindowsHookEx(g_hook);
            g_hook = nullptr;
        }
        if (!g_hook) {
            g_hook       = SetWindowsHookExW(WH_GETMESSAGE, AdoptHook, g_hModule, tid);
            g_hookThread = tid;
        }
        if (!g_hook) {
            Log(L"no hook on the band's thread %lu (%lu)", tid, GetLastError());
            return;
        }
    }
    PostMessageW(band, g_adoptMsg, 0, 0);
}

namespace {

// A window's toolbar to the shell: each button's picture its own icon, or
// the image list's (made now, destroyed once sent). False: it did not reach
// the shell.
bool SendThumbs(DWORD hwnd, const Thumbs* t)
{
    wz::IpcThumbButtons rec;
    rec.hwnd = hwnd;
    std::vector<HICON> made;
    if (t) {
        for (const auto& b : t->buttons) {
            if (rec.count >= wz::kIpcMaxThumbButtons)
                break;
            wz::IpcThumbButton& o = rec.buttons[rec.count++];
            o.id       = b.id;
            o.flags    = (b.mask & THB_FLAGS) ? b.flags : 0;
            HICON icon = (b.mask & THB_ICON) ? b.icon : nullptr;
            if (!icon && (b.mask & THB_BITMAP) && t->images) {
                icon = ImageList_GetIcon(t->images, static_cast<int>(b.bitmap), ILD_NORMAL);
                if (icon)
                    made.push_back(icon);
            }
            o.icon = reinterpret_cast<uint64_t>(icon);
            if (b.mask & THB_TOOLTIP)
                wcsncpy_s(o.tip, b.tip, _TRUNCATE);
        }
    }
    const bool ok = link::SendToShell(wz::IpcKind::ThumbButtons, &rec, sizeof rec);
    for (HICON i : made)
        DestroyIcon(i);
    return ok;
}

// A window's toolbar sent, kept pending when it did not get through.
void SendThumbsNow(DWORD hwnd, Thumbs& t)
{
    t.sentAt = GetTickCount64();
    if (SendThumbs(hwnd, &t)) {
        t.pending = false;
        t.fails   = 0;
    } else {
        t.pending = true;
        ++t.fails;
    }
}

void ApplyThumbs(Posted& m)
{
    Thumbs& t = g_thumbs[m.hwnd];
    if (m.msg == kThumbBarImages) {
        if (t.images)
            ImageList_Destroy(t.images);
        t.images = m.images;
        m.images = nullptr;
    } else if (m.msg == kThumbBarAdd) {
        // Windows takes a window's first add only (a second is an error to
        // the app): the same here.
        if (t.buttons.empty())
            t.buttons = std::move(m.buttons);
        else
            FreeButtons(m.buttons);
    } else {
        // An update: each button by its id, what its mask names.
        for (auto& u : m.buttons) {
            auto it = std::find_if(t.buttons.begin(), t.buttons.end(),
                                   [&](const ThumbButton& b) { return b.id == u.id; });
            if (it != t.buttons.end()) {
                if (u.mask & THB_ICON) {
                    if (it->icon)
                        DestroyIcon(it->icon);
                    it->icon = u.icon;
                    u.icon   = nullptr;
                }
                if (u.mask & THB_BITMAP)
                    it->bitmap = u.bitmap;
                if (u.mask & THB_TOOLTIP)
                    wcscpy_s(it->tip, u.tip);
                if (u.mask & THB_FLAGS)
                    it->flags = u.flags;
                it->mask |= u.mask;
            } else if ((((u.mask & THB_ICON) && u.icon) || ((u.mask & THB_BITMAP) && t.images)) &&
                       t.buttons.size() < wz::kIpcMaxThumbButtons) {
                // A button winzee never saw added (its add came before
                // winzee.dll was in Explorer): taken as its add when the
                // update brings its picture, as tray.cpp takes a modify of
                // an icon added before it -- dropped, that window had no
                // toolbar until its app made it again. (One with no picture
                // would be an empty button: still passed over. A picture
                // there is: its own icon, or a place in an image list winzee
                // has -- the list set before winzee.dll was in Explorer, as
                // the add was, is not one, and such a button was drawn empty.)
                t.buttons.push_back(u);
                u.icon = nullptr;   // the table's now
            }
            if (u.icon)
                DestroyIcon(u.icon);
        }
        m.buttons.clear();
    }
    if (Tracing())
        Log(L"thumb bar of %08lX: %zu button(s), %s image list", m.hwnd, t.buttons.size(), t.images ? L"an" : L"no");
    DropOwed(m.hwnd, true);
    // While a failed send waits out its retry gap, with Flush as it is then
    // (as the progress records, Apply): a player updating its buttons tried a
    // shell that is not answering each time, 2 s of the link thread for each.
    if (t.fails && GetTickCount64() - t.sentAt < RetryGap(t.fails))
        t.pending = true;
    else
        SendThumbsNow(m.hwnd, t);
}

void ForgetThumbs(DWORD hwnd)
{
    auto it = g_thumbs.find(hwnd);
    if (it == g_thumbs.end())
        return;
    FreeButtons(it->second.buttons);
    if (it->second.images)
        ImageList_Destroy(it->second.images);
    g_thumbs.erase(it);
    if (!SendThumbs(hwnd, nullptr)) {   // none any more
        Owed o;
        o.hwnd    = hwnd;
        o.toolbar = true;
        o.sentAt  = GetTickCount64();
        o.fails   = 1;
        g_owed.push_back(o);
    }
}

} // namespace

bool Apply(LPARAM posted)
{
    Posted* m = reinterpret_cast<Posted*>(posted);
    if (!m)
        return false;
    if (m->msg == kThumbBarAdd || m->msg == kThumbBarUpdate || m->msg == kThumbBarImages) {
        ApplyThumbs(*m);
        delete m;
        return Pending();
    }
    const bool known = g_windows.count(m->hwnd) != 0;
    Info& w        = g_windows[m->hwnd];
    w.rec.hwnd     = m->hwnd;
    w.rec.gone     = 0;
    const DWORD stateWas = w.rec.progressState, valueWas = w.rec.progressValue;
    // "No overlay" for a window that has none (apps say it again and again):
    // nothing to send, as a progress call that changes nothing (below).
    const bool noOverlayAgain = m->msg == kSetOverlayIcon && !m->icon && !w.overlay;
    if (noOverlayAgain) {
        // as it was
    } else if (m->msg == kSetProgressValue) {
        w.rec.progressValue = m->value;
        // ITaskbarList3::SetProgressValue's own rule (its documentation): a
        // value means TBPF_NORMAL unless the state is TBPF_ERROR or
        // TBPF_PAUSED, and it ends TBPF_INDETERMINATE. Only the value was
        // kept: an app that sets values alone showed no bar, and one going
        // from indeterminate to values kept its sweep.
        // Should Explorer's TaskbarList also send the state message, it is
        // the same state again.
        if (w.rec.progressState == TBPF_NOPROGRESS || w.rec.progressState == TBPF_INDETERMINATE)
            w.rec.progressState = TBPF_NORMAL;
    } else if (m->msg == kSetProgressState) {
        w.rec.progressState = m->value;
        if (m->value == 0)   // TBPF_NOPROGRESS
            w.rec.progressValue = 0;
    } else if (m->msg == kSetOverlayIcon) {
        if (w.overlay)
            DestroyIcon(w.overlay);
        w.overlay = m->icon;   // the copy is the table's now (null: none)
        m->icon   = nullptr;
        // One count for every window, never started over: a window with no
        // overlay and no progress left is forgotten here (HoldsNothing), so a
        // count of its own began at 1 again -- an app that clears its badge
        // and sets another gave both pictures the same number, and the shell
        // kept the old one, or none. From the tick count,
        // as the shell outlives this Explorer and its numbers.
        static uint32_t s_overlays = GetTickCount();
        w.rec.overlayGen = ++s_overlays;
    }
    // A progress call that changed nothing (the value or state the shell
    // already has, or is owed: many apps set the same value again and again):
    // nothing to send. It went each time, a record to the shell for nothing.
    // A window not known before that says "none" is nothing too.
    if ((m->msg != kSetOverlayIcon || noOverlayAgain) && w.rec.progressState == stateWas &&
        w.rec.progressValue == valueWas && (known || HoldsNothing(w))) {
        const bool pending = w.pending;
        if (HoldsNothing(w))
            g_windows.erase(m->hwnd);
        delete m;
        return pending;   // a change still held goes with Flush, as before
    }
    // Its window has a record again: what is owed for its old one ("gone") is
    // not sent. Not before the return above: a "none" that sends nothing left
    // the shell with the old window's progress on the new one's button.
    DropOwed(m->hwnd, false);
    bool later = false;
    // A progress step soon after the last send -- or any record while a
    // failed send waits out its retry gap -- goes with Flush, as it is then.
    if ((m->msg == kSetProgressValue || w.fails) && GetTickCount64() - w.sentAt < GapOf(w))
        later = w.pending = true;   // sent by Flush, with whatever value is newest then
    else
        later = !SendNow(w);
    if (!later && HoldsNothing(w))
        g_windows.erase(m->hwnd);   // told: nothing left to keep for it
    if (m->icon)
        DestroyIcon(m->icon);
    delete m;
    return later;
}

bool Flush()
{
    const ULONGLONG now  = GetTickCount64();
    bool            more = false;
    // What is owed for windows already forgotten here, first.
    for (auto it = g_owed.begin(); it != g_owed.end();) {
        if (now - it->sentAt < RetryGap(it->fails)) {
            more = true;
            ++it;
            continue;
        }
        const bool ok = it->toolbar ? SendThumbs(it->hwnd, nullptr) : Send(it->info);
        if (ok) {
            it = g_owed.erase(it);
        } else {
            // The shell is not answering: the rest waits for the next flush,
            // not each out its own timeout (as tray.cpp Flush).
            it->sentAt = now;
            ++it->fails;
            return true;
        }
    }
    for (auto it = g_windows.begin(); it != g_windows.end();) {
        Info& w = it->second;
        if (!w.pending) {
            ++it;
            continue;
        }
        if (now - w.sentAt < GapOf(w)) {
            more = true;
            ++it;
        } else if (!SendNow(w)) {
            return true;
        } else if (HoldsNothing(w)) {
            it = g_windows.erase(it);   // told: nothing left to keep for it
        } else {
            ++it;
        }
    }
    for (auto& [hwnd, t] : g_thumbs) {
        if (!t.pending)
            continue;
        if (now - t.sentAt < RetryGap(t.fails))
            more = true;
        else {
            SendThumbsNow(hwnd, t);
            if (t.pending)
                return true;
        }
    }
    return more;
}

bool Pending()
{
    if (!g_owed.empty())
        return true;
    for (const auto& [hwnd, w] : g_windows)
        if (w.pending)
            return true;
    for (const auto& [hwnd, t] : g_thumbs)
        if (t.pending)
            return true;
    return false;
}

void SetRects(const wz::IpcTaskRects& rects)
{
    std::lock_guard<std::mutex> lock(g_rectsLock);
    g_rects       = rects;
    g_rects.count = rects.count < wz::kIpcMaxTaskRects ? rects.count : wz::kIpcMaxTaskRects;
}

void SendAll()
{
    // Once one fails the others are left pending (Flush), as tray.cpp SendAll.
    bool reached = true;
    for (auto& [hwnd, w] : g_windows) {
        if (reached)
            reached = SendNow(w);
        else
            w.pending = true;
    }
    for (auto& [hwnd, t] : g_thumbs) {
        if (reached) {
            SendThumbsNow(hwnd, t);
            reached = !t.pending;
        } else {
            t.pending = true;
        }
    }
}

namespace {

std::map<DWORD, Info>::iterator Forget(std::map<DWORD, Info>::iterator it)
{
    wz::IpcTaskInfo gone = it->second.rec;
    gone.gone    = 1;
    gone.overlay = 0;
    if (!Send(gone)) {
        Owed o;
        o.info   = gone;
        o.hwnd   = it->first;
        o.sentAt = GetTickCount64();
        o.fails  = 1;
        g_owed.push_back(o);
    }
    if (it->second.overlay)
        DestroyIcon(it->second.overlay);
    return g_windows.erase(it);
}

} // namespace

void DropDead()
{
    std::vector<DWORD> deadThumbs;
    for (const auto& [hwnd, t] : g_thumbs)
        if (!IsWindow(wz::IpcHwnd(hwnd)))
            deadThumbs.push_back(hwnd);
    for (DWORD h : deadThumbs)
        ForgetThumbs(h);
    for (auto it = g_windows.begin(); it != g_windows.end();) {
        if (!IsWindow(wz::IpcHwnd(it->first)))
            it = Forget(it);
        else
            ++it;
    }
}

void DropWindow(DWORD hwnd)
{
    if (IsWindow(wz::IpcHwnd(hwnd)))
        return;   // a handle given out again since: its records are the new window's (as tray.cpp)
    ForgetThumbs(hwnd);
    if (auto it = g_windows.find(hwnd); it != g_windows.end())
        Forget(it);
}

} // namespace winzee::taskband
