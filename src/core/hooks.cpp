// Hook installation — the heart of winzee's Explorer integration.
//
// MinHook's inline hooks, each said more of where it stands below:
//   CreateWindowExW       Explorer's taskbars and task band taken as they are
//                         made; a folder window made on the monitor asked for
//   NtUserSetWindowRgn[Ex] the Notification Center's region, mirrored by a top bar
//   RegGetValueW          TaskbarLocation, answered the user's own to Explorer
//   ShellMessageBoxW      Explorer's "a toolbar is already hidden on this side"
//                         collision, not shown while winzee hides its bars
//   SubtractRect          Explorer's hidden taskbar takes no room in its work
//                         areas, even when it lost its auto-hide

#include "hooks.h"
#include "link.h"
#include "location.h"
#include "notification_center.h"
#include "taskbar.h"
#include "taskband.h"
#include "winzee/ipc.h"
#include "winzee/taskbar_location.h"
#include <MinHook.h>
#include <commctrl.h>
#include <dwmapi.h>   // DWMWA_CLOAKED (HiddenTaskbarUnder)
#include <intrin.h>   // _ReturnAddress
#include <atomic>
#include <cstdio>
#include <mutex>
#include <utility>

namespace winzee {

// Typedefs for hooked functions.
using CreateWindowExW_t = HWND(WINAPI*)(
    DWORD dwExStyle, LPCWSTR lpClassName, LPCWSTR lpWindowName, DWORD dwStyle,
    int X, int Y, int nWidth, int nHeight,
    HWND hWndParent, HMENU hMenu, HINSTANCE hInstance, LPVOID lpParam);

static CreateWindowExW_t Original_CreateWindowExW = nullptr;

// winzee_shell's "the next folder window goes on this monitor" (ipc.h
// IpcOpenFolder's place): a folder window made while it is fresh opens there -- made
// there, and kept there while Explorer puts it where its last folder window
// was (that happens after it is made, before it is shown). Not opened
// elsewhere and moved: nobody sees it anywhere else. The request is spent by
// the first folder window.
struct PlaceTarget {
    RECT      monitor;
    RECT      work;
    ULONGLONG shownAt = 0;   // when it was first shown; held a little longer
};

// Explorer puts its folder window back where its last one was once more just
// after showing it: the hold lasts this long past the show.
constexpr ULONGLONG kHoldAfterShowMs = 700;

constexpr UINT_PTR kPlaceSubclassId = 0x577A504C;   // 'WzPL'

// How far a window's frame may hang past the work area and still be in place:
// a maximized one's, and the invisible resize borders (7 px or so) of one
// flush with an edge.
constexpr int kFrameOverhang = 16;

// Where Windows puts a minimized window, both ways (PlaceProc).
constexpr int kParked = -32000;

// (x, y) taken from the monitor it is on to the same place on the target's,
// the window kept on the target's work area. `w`, `h`: its size, 0 not known.
static void TakeAcross(const PlaceTarget& t, int& x, int& y, int w, int h)
{
    // The monitor most of it is on, not the one its corner is on: a window
    // flush with the left edge of a monitor has its corner 7 px onto the
    // neighbour (its invisible border). By the corner, such a window already
    // on the target was taken for the neighbour's and moved across once more,
    // to the target's far side. Size not known: a
    // square past the overhang stands for it.
    const int   cx = w > 0 ? w : kFrameOverhang * 4, cy = h > 0 ? h : kFrameOverhang * 4;
    const RECT  at{ x, y, x + cx, y + cy };
    MONITORINFO mi{ sizeof mi };
    if (GetMonitorInfoW(MonitorFromRect(&at, MONITOR_DEFAULTTONEAREST), &mi) &&
        !EqualRect(&mi.rcMonitor, &t.monitor)) {
        x = x - mi.rcMonitor.left + t.monitor.left;
        y = y - mi.rcMonitor.top + t.monitor.top;
    }
    // Each edge allows the same overhang: without it on the right and the
    // bottom, a window flush there was pushed in by its border.
    if (w > 0 && x + w > t.work.right + kFrameOverhang) x = t.work.right - w;
    if (h > 0 && y + h > t.work.bottom + kFrameOverhang) y = t.work.bottom - h;
    if (x < t.work.left - kFrameOverhang) x = t.work.left;
    if (y < t.work.top - kFrameOverhang) y = t.work.top;
}

// Until the window is first shown, every place Explorer gives it is taken
// across to the target monitor; then the subclass goes.
static LRESULT CALLBACK PlaceProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref)
{
    auto* t = reinterpret_cast<PlaceTarget*>(ref);
    // Shown by a way that carried no SWP_SHOWWINDOW here (WM_WINDOWPOSCHANGED
    // below is what usually says so): the hold starts all the same. Never
    // started, this subclass stayed for the life of the window and took its
    // every move back to the asked monitor -- a folder window nobody could
    // drag to another one.
    if (!t->shownAt && IsWindowVisible(hwnd))
        t->shownAt = GetTickCount64();
    if (t->shownAt && GetTickCount64() - t->shownAt > kHoldAfterShowMs) {
        // Held long enough: the window is the user's now.
        RemoveWindowSubclass(hwnd, PlaceProc, kPlaceSubclassId);
        delete t;
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (msg == WM_WINDOWPOSCHANGING) {
        auto* pos = reinterpret_cast<WINDOWPOS*>(lp);
        // Being minimized: -32000,-32000 is where Windows puts a window away.
        // Taken across, it was left as a small title bar on the monitor.
        if (!(pos->flags & SWP_NOMOVE) && pos->x <= kParked && pos->y <= kParked)
            return DefSubclassProc(hwnd, msg, wp, lp);
        if ((pos->flags & SWP_SHOWWINDOW) && (pos->flags & SWP_NOMOVE)) {
            // Shown where it already is -- which Explorer may have set while
            // it was hidden (SetWindowPlacement sends nothing then): this show
            // carries the place on the target monitor instead.
            RECT r{};
            GetWindowRect(hwnd, &r);
            int x = r.left, y = r.top;
            TakeAcross(*t, x, y, r.right - r.left, r.bottom - r.top);
            if (x != r.left || y != r.top) {
                pos->x = x;
                pos->y = y;
                pos->flags &= ~SWP_NOMOVE;
                wchar_t line[120];
                swprintf_s(line, L"[winzee] hooks: the show moved across from (%ld,%ld) to (%d,%d)\n", r.left, r.top, x, y);
                OutputDebugStringW(line);
            }
        } else if (!(pos->flags & SWP_NOMOVE)) {
            const int w = (pos->flags & SWP_NOSIZE) ? 0 : pos->cx;
            const int h = (pos->flags & SWP_NOSIZE) ? 0 : pos->cy;
            const int ox = pos->x, oy = pos->y;
            TakeAcross(*t, pos->x, pos->y, w, h);
            if (t->shownAt && (ox != pos->x || oy != pos->y)) {
                wchar_t line[120];
                swprintf_s(line, L"[winzee] hooks: kept the folder window there after its show (%d,%d)\n", ox, oy);
                OutputDebugStringW(line);
            }
        }
    } else if (msg == WM_WINDOWPOSCHANGED) {
        auto* pos = reinterpret_cast<WINDOWPOS*>(lp);
        if ((pos->flags & SWP_SHOWWINDOW) && !t->shownAt) {
            t->shownAt = GetTickCount64();
            OutputDebugStringW(L"[winzee] hooks: the folder window was shown on the asked monitor\n");
        }
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, PlaceProc, kPlaceSubclassId);
        delete t;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// The request: where the next folder window goes, and until when it counts.
// Written by the link thread (an OpenFolder record that asks for a place),
// taken by whichever thread makes the folder window -- both in this Explorer:
// the loader keeps winzee out of every other explorer.exe, and the shell has
// winzee.dll open its folders here (link.cpp OpenFolder). No shared memory.
static std::mutex  g_placeLock;
static PlaceTarget g_placeNext{};
static ULONGLONG   g_placeUntil = 0;   // GetTickCount64(); 0: none
static uint64_t    g_placeStamp = 0;   // which request it is (FolderOpenReturned)

// While the open is under way (ShellExecuteEx, not yet returned): this long
// at most. Once it has returned, the window is due within kPlaceAfterOpenMs.
constexpr ULONGLONG kPlaceOpenMs      = 5000;
constexpr ULONGLONG kPlaceAfterOpenMs = 1500;

uint64_t RequestFolderPlace(const RECT& monitor, const RECT& work)
{
    std::lock_guard<std::mutex> lock(g_placeLock);
    g_placeNext  = PlaceTarget{ monitor, work };
    g_placeUntil = GetTickCount64() + kPlaceOpenMs;
    return ++g_placeStamp;
}

void FolderOpenReturned(uint64_t stamp)
{
    // The window this open made takes the request within kPlaceAfterOpenMs;
    // none made (a tab of an open window, a failure): the request runs out
    // by itself, not left for a folder the user opens next. Only this open's
    // own request: a newer one, for a later launch, keeps its time.
    std::lock_guard<std::mutex> lock(g_placeLock);
    if (!stamp || stamp != g_placeStamp || !g_placeUntil)
        return;
    const ULONGLONG until = GetTickCount64() + kPlaceAfterOpenMs;
    if (until < g_placeUntil)
        g_placeUntil = until;
}

// A fresh request for a folder window: spent, and its target returned (the
// caller owns it); null otherwise.
static PlaceTarget* TakePlaceRequest(LPCWSTR cls, HWND parent)
{
    if (parent || !cls || IS_INTRESOURCE(cls) || wcscmp(cls, L"CabinetWClass") != 0)
        return nullptr;
    std::lock_guard<std::mutex> lock(g_placeLock);
    if (!g_placeUntil)
        return nullptr;
    const bool fresh = GetTickCount64() <= g_placeUntil;
    g_placeUntil     = 0;   // spent, or run out
    if (!fresh) {
        OutputDebugStringW(L"[winzee] hooks: a folder placement request had run out unused\n");
        return nullptr;
    }
    return new PlaceTarget{ g_placeNext.monitor, g_placeNext.work };
}

static HWND WINAPI Hooked_CreateWindowExW(
    DWORD dwExStyle, LPCWSTR lpClassName, LPCWSTR lpWindowName, DWORD dwStyle,
    int X, int Y, int nWidth, int nHeight,
    HWND hWndParent, HMENU hMenu, HINSTANCE hInstance, LPVOID lpParam)
{
    PlaceTarget* place = TakePlaceRequest(lpClassName, hWndParent);
    if (place) {
        if (X == CW_USEDEFAULT) {
            // Windows would cascade it on the primary: on the target's work area instead.
            X = place->work.left + 48;
            Y = place->work.top + 48;
        } else {
            // A default width: Windows ignores the height too (CreateWindowEx).
            const bool sized = nWidth != CW_USEDEFAULT;
            TakeAcross(*place, X, Y, sized ? nWidth : 0, sized ? nHeight : 0);
        }
    }
    HWND hwnd = Original_CreateWindowExW(
        dwExStyle, lpClassName, lpWindowName, dwStyle,
        X, Y, nWidth, nHeight, hWndParent, hMenu, hInstance, lpParam);

    if (place) {
        if (hwnd && !IsWindowVisible(hwnd) &&
            SetWindowSubclass(hwnd, PlaceProc, kPlaceSubclassId, reinterpret_cast<DWORD_PTR>(place))) {
            wchar_t line[120];
            swprintf_s(line, L"[winzee] hooks: a folder window made on the asked monitor, at (%d,%d)\n", X, Y);
            OutputDebugStringW(line);
        } else {
            delete place;
        }
    }

    // Explorer's taskbars (Shell_TrayWnd, one Shell_SecondaryTrayWnd per extra
    // monitor) are top-level. Only those are worth a class-name lookup; the
    // class is read from the window rather than lpClassName, which may be an atom.
    if (hwnd && !hWndParent)
        taskbar::OnWindowCreated(hwnd);
    // The task band (ITaskbarList3's progress and overlays, taskband.h): a
    // child of the primary taskbar, taken as it is made -- not looked for on
    // a timer. Its class by name (an atom is read from the window).
    else if (hwnd && lpClassName) {
        bool band = false;
        if (!IS_INTRESOURCE(lpClassName)) {
            band = wcscmp(lpClassName, L"MSTaskSwWClass") == 0;
        } else {
            wchar_t cls[32];
            band = GetClassNameW(hwnd, cls, _countof(cls)) && wcscmp(cls, L"MSTaskSwWClass") == 0;
        }
        if (band)
            taskband::OnWindowCreated(hwnd);
    }

    return hwnd;
}

// ---- The Notification Center's window region, mirrored by a top bar
//
// The Notification Center (Win+N) is a window of ShellExperienceHost as tall
// as the screen below the bar; Explorer's shell (twinui.pcshell.dll, its
// experience managers) gives it a window region covering only the band its
// content takes at the bottom ((0,135)-(450,1028) of a 1028-high window) -- nothing
// outside it is drawn or clicked. With winzee's bar at
// the top, winzee_xaml.dll lays the content out from the top (src/xaml), so
// each such region is set mirrored: the same band, from the top. Found here,
// in Explorer: no region call was made inside ShellExperienceHost itself.
//
// win32u's NtUserSetWindowRgn (what SetWindowRgn calls), and its Ex form
// (undocumented: its first two arguments taken as the same window and
// region, the rest passed on). Four arguments are all it can have, as it is
// called: user32's SetWindowRgnEx hands it its own rcx, rdx, r8 and r9
// untouched and writes nothing to the stack for it (only the 0x20 home space
// is reserved; build 26300).
using NtUserSetWindowRgn_t   = int(WINAPI*)(HWND, HRGN, BOOL);
using NtUserSetWindowRgnEx_t = INT_PTR(WINAPI*)(HWND, HRGN, void*, void*);
static NtUserSetWindowRgn_t   Original_NtUserSetWindowRgn   = nullptr;
static NtUserSetWindowRgnEx_t Original_NtUserSetWindowRgnEx = nullptr;

// Whether `hwnd` is a window of ShellExperienceHost (its process looked up
// once per process id). Each answer kept holds its process open: while it is
// held Windows cannot give that id to another process, and once the process
// has ended (ShellExperienceHost restarted) the answer is dropped -- the id
// alone was trusted before, and a new process given an old id inherited
// that id's answer.
struct KnownProcess {
    DWORD  pid    = 0;
    HANDLE handle = nullptr;
};
static std::mutex   g_sehLock;
static KnownProcess g_seh;
// The processes found not to be it: a few, taken in turn -- with one, region
// calls alternating between two other processes opened a process every time.
constexpr size_t    kNotSehKept = 8;
static KnownProcess g_notSeh[kNotSehKept];
static size_t       g_notSehNext = 0;

// The answer kept in `k` still stands for `pid`.
static bool StillKnown(KnownProcess& k, DWORD pid)
{
    if (!k.pid || k.pid != pid)
        return false;
    if (k.handle && WaitForSingleObject(k.handle, 0) == WAIT_TIMEOUT)
        return true;
    if (k.handle)
        CloseHandle(k.handle);
    k = KnownProcess{};
    return false;
}

static void Remember(KnownProcess& k, DWORD pid, HANDLE handle)
{
    if (k.handle)
        CloseHandle(k.handle);
    k.pid    = pid;
    k.handle = handle;
}

// `pid`: the window's process, as read here (0 when it has none): the caller
// goes on with it instead of asking the window again.
static bool IsShellExperienceHostWindow(HWND hwnd, DWORD& pid)
{
    pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || pid == GetCurrentProcessId())
        return false;
    std::lock_guard<std::mutex> lock(g_sehLock);
    for (KnownProcess& k : g_notSeh)
        if (StillKnown(k, pid))
            return false;
    if (StillKnown(g_seh, pid))
        return true;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!p)
        return false;   // not kept: asked again next time
    bool    is = false;
    wchar_t path[MAX_PATH];
    DWORD   n = MAX_PATH;
    if (QueryFullProcessImageNameW(p, 0, path, &n)) {
        const wchar_t* name = wcsrchr(path, L'\\');
        is = _wcsicmp(name ? name + 1 : path, L"ShellExperienceHost.exe") == 0;
    }
    if (is) {
        Remember(g_seh, pid, p);
    } else {
        Remember(g_notSeh[g_notSehNext], pid, p);   // the oldest let go (its handle closed)
        g_notSehNext = (g_notSehNext + 1) % kNotSehKept;
    }
    return is;
}

// `rgn` mirrored, as a new region the caller of this deletes after the call,
// when it is the Notification Center's bottom band and the flyouts follow
// winzee's bar at the top; else `rgn` itself (the caller's, left alone).
static HRGN RegionToSet(HWND hwnd, HRGN rgn)
{
    DWORD pid = 0;
    if (!rgn || !notification_center::Wanted() || !IsShellExperienceHostWindow(hwnd, pid))
        return rgn;
    if (!notification_center::ShouldMirror(pid))
        return rgn;   // winzee_xaml.dll not in it (yet): Windows' own, whole
    RECT box{}, wr{};
    if (GetRgnBox(rgn, &box) == ERROR || !GetWindowRect(hwnd, &wr))
        return rgn;
    const LONG h = wr.bottom - wr.top;
    if (box.top <= 0 || box.bottom != h)
        return rgn;   // not a band at the window's bottom
    HRGN mirrored = CreateRectRgn(box.left, h - box.bottom, box.right, h - box.top);
    if (!mirrored)
        return rgn;
    wchar_t line[160];
    swprintf_s(line, L"[winzee] hooks: Notification Center region (%ld,%ld)-(%ld,%ld) mirrored to the top\n",
               box.left, box.top, box.right, box.bottom);
    OutputDebugStringW(line);
    return mirrored;
}

// Who owns the region: the kernel copies it, and the caller deletes its own
// after the call -- user32's SetWindowRgn (RealSetWindowRgn) and
// SetWindowRgnEx both call DeleteObject on it once NtUserSetWindowRgn[Ex]
// returns. So the caller's region is never
// touched here, and the mirrored one, ours, is deleted after the call. (Done
// the other way round -- the caller's deleted here -- every mirrored region
// was deleted twice: GDI reuses freed handles, so the second delete could
// destroy any object of Explorer's; folder windows stopped opening.)
static int WINAPI Hooked_NtUserSetWindowRgn(HWND hwnd, HRGN rgn, BOOL redraw)
{
    HRGN      to = RegionToSet(hwnd, rgn);
    const int r  = Original_NtUserSetWindowRgn(hwnd, to, redraw);
    if (to != rgn)
        DeleteObject(to);
    return r;
}

static INT_PTR WINAPI Hooked_NtUserSetWindowRgnEx(HWND hwnd, HRGN rgn, void* a3, void* a4)
{
    HRGN          to = RegionToSet(hwnd, rgn);
    const INT_PTR r  = Original_NtUserSetWindowRgnEx(hwnd, to, a3, a4);
    if (to != rgn)
        DeleteObject(to);
    return r;
}

// ---- TaskbarLocation (include/winzee/taskbar_location.h, location.h)
//
// While winzee has set Windows' taskbar location to its bar's edge (for
// Quick Settings, in its own process), Explorer is answered the user's own
// value: its taskbars stay put. Moved, they fought winzee's bars over the
// edge -- ~160 ABM_QUERYPOS/ABM_SETPOS a second for ~55 s, every screen
// flickering. taskbar.dll reads the value with
// RegGetValueW, so that is where it is answered.
using RegGetValueW_t = decltype(&RegGetValueW);
static RegGetValueW_t     Original_RegGetValueW = nullptr;
static std::atomic<DWORD> g_locationAnswer{ wz::kLocationNotSaved };

static bool IsTaskbarLocation(LPCWSTR sub, LPCWSTR value)
{
    if (!value || _wcsicmp(value, wz::kTaskbarLocationValue) != 0)
        return false;
    if (!sub || !*sub)
        return true;   // read from an open Explorer\Advanced key
    static constexpr wchar_t kTail[] = L"Explorer\\Advanced";
    const size_t n = wcslen(sub), t = _countof(kTail) - 1;
    return n >= t && _wcsicmp(sub + n - t, kTail) == 0;
}

static LONG WINAPI Hooked_RegGetValueW(HKEY hkey, LPCWSTR sub, LPCWSTR value, DWORD flags, LPDWORD type,
                                       PVOID data, LPDWORD cb)
{
    const DWORD answer = g_locationAnswer.load();
    if (answer == wz::kLocationNotSaved || !(flags & RRF_RT_REG_DWORD) || !IsTaskbarLocation(sub, value))
        return Original_RegGetValueW(hkey, sub, value, flags, type, data, cb);
    if (answer == wz::kLocationAbsent) {
        if ((flags & RRF_ZEROONFAILURE) && data && cb)
            memset(data, 0, *cb);
        return ERROR_FILE_NOT_FOUND;
    }
    if (type)
        *type = REG_DWORD;
    if (!data) {
        if (cb)
            *cb = sizeof(DWORD);
        return ERROR_SUCCESS;
    }
    if (!cb || *cb < sizeof(DWORD)) {
        if (cb)
            *cb = sizeof(DWORD);
        return ERROR_MORE_DATA;
    }
    *static_cast<DWORD*>(data) = answer;
    *cb = sizeof(DWORD);
    return ERROR_SUCCESS;
}

void SetTaskbarLocationAnswer(DWORD saved)
{
    g_locationAnswer.store(saved);
}

// ---- The auto-hide collision dialog
//
// Winzee keeps Explorer's taskbars on auto-hide (taskbar_state.h), and Explorer
// allows one auto-hide bar per edge of a monitor. Waking from sleep the
// monitors come back in steps -- one at 1024x768, then two with the second to
// the right, a third that goes again, then the second moved to the left
// (shell.log, every resume of one day) -- and Explorer moves its own bars
// across them: one of its secondary bars ends up holding the bottom edge the
// primary bar asks for, and Explorer tells the user so with a message box,
// "A toolbar is already hidden on this side of your screen" (IDS 705 in both
// taskbar.dll.mui and explorer.exe.mui, shown by ShellMessageBoxW, which both
// import). After it the primary bar was off auto-hide (ABM_GETSTATE 0) while a
// secondary bar held DISPLAY2's bottom.
// The bars it speaks of are the ones winzee hides, so while it hides them the
// message is dropped -- that one alone, from those two modules; with the bars
// shown Explorer says it as before. The auto-hide it lost is asked for again
// once the bars have moved (taskbar.cpp CheckAutoHide).
constexpr UINT kIdsAlreadyAutoHideBar = 705;

// ShellMessageBoxW is variadic. A hook cannot forward `...`, so it takes eight
// more pointer-sized arguments and passes them on: under the x64 and ARM64
// conventions these are registers and the caller's own stack slots, read but
// never written, and the original reads only those its format asks for.
using ShellMessageBoxW_t = int(__cdecl*)(HINSTANCE, HWND, LPCWSTR, LPCWSTR, UINT, void*, void*, void*, void*,
                                         void*, void*, void*, void*);
static ShellMessageBoxW_t Original_ShellMessageBoxW = nullptr;

static bool IsAutoHideCollision(HINSTANCE inst, LPCWSTR text)
{
    if (!IS_INTRESOURCE(text) || LOWORD(reinterpret_cast<ULONG_PTR>(text)) != kIdsAlreadyAutoHideBar)
        return false;
    return inst && (inst == GetModuleHandleW(L"taskbar.dll") || inst == GetModuleHandleW(nullptr));
}

static int __cdecl Hooked_ShellMessageBoxW(HINSTANCE inst, HWND owner, LPCWSTR text, LPCWSTR title, UINT style,
                                           void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, void* a7,
                                           void* a8)
{
    if (taskbar::Wanted() && IsAutoHideCollision(inst, text)) {
        static LONG dropped = 0;
        const LONG  n       = InterlockedIncrement(&dropped);
        OutputDebugStringW(L"[winzee] hooks: Explorer's auto-hide collision message dropped\n");
        link::PostNote(L"taskbar: Explorer's \"a toolbar is already hidden on this side\" message dropped "
                       L"(owner %p, %ld so far)",
                       owner, n);
        // ...and the primary bar may have lost its auto-hide with it: looked
        // at again once the bars move (taskbar.h AutoHideCollision).
        taskbar::AutoHideCollision();
        return IDOK;
    }
    return Original_ShellMessageBoxW(inst, owner, text, title, style, a1, a2, a3, a4, a5, a6, a7, a8);
}

// ---- Explorer's hidden taskbar takes no room
//
// Winzee keeps Explorer's taskbars on auto-hide while it hides them, which is
// Explorer's own way to give their strip back (taskbar_state.h). A wake can
// cost the primary bar its auto-hide -- its bars collide over an edge as the
// monitors come back (above) -- and Explorer then reserves the strip again,
// silently: maximized and snapped windows stopped short of an empty strip
// until winzee was restarted.
//
// Explorer takes a taskbar's strip out of an area in four places, each with
// SubtractRect, and they are every SubtractRect call explorer.exe makes
// (public symbols, build 26300): CTray::RecomputeWorkArea (the work area, and
// the "autohide-immune" one), CTray::_AppBarQueryPos (an appbar on a
// secondary taskbar's monitor moved off it) and
// CTray::_UpdateDesktopWorkAreaCache (the desktop icons' area). While winzee
// hides the bars, such a call subtracts nothing: Explorer works the areas out
// as if its bar auto-hid -- itself, and broadcasts them as it always does. It
// is the one owner of the work area: DIL's own silent fix is not used any
// more. Told apart by the caller (explorer.exe's code, not a shell extension
// in it) and by the rect taken away (on one of Explorer's own taskbars).
//
// Not covered: an appbar on the *primary* taskbar's monitor is kept off it by
// CTray::RemoveTrayFromAppBarDisplayArea, which asks the taskbar's own UI
// (taskbar.dll) whether it auto-hides -- no hook point that holds across
// builds. A bottom winzee bar there is pushed up while auto-hide is lost,
// until CheckAutoHide (taskbar.cpp) gets it back.
using SubtractRect_t = BOOL(WINAPI*)(LPRECT, const RECT*, const RECT*);
static SubtractRect_t Original_SubtractRect = nullptr;

// Whether `addr` lies in explorer.exe's own image.
static bool InExplorerImage(const void* addr)
{
    static const auto range = [] {
        const auto* base = reinterpret_cast<const BYTE*>(GetModuleHandleW(nullptr));
        const auto* dos  = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt   = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        return std::pair<const BYTE*, const BYTE*>(base, base + nt->OptionalHeader.SizeOfImage);
    }();
    const auto* p = static_cast<const BYTE*>(addr);
    return p >= range.first && p < range.second;
}

// The one of Explorer's taskbars (this process's) that `rc` is on, while it is
// out of sight: cloaked or hidden by winzee. Null otherwise -- also for a bar
// winzee wants hidden but has not hidden yet: the first hide waits for
// Explorer to lay its bar out (taskbar.cpp kFirstHideMs), and meanwhile the
// bar is still there to be seen, its strip still its own (left
// out from the shell's BarsUp on, 1.6 s before the bar went).
static HWND HiddenTaskbarUnder(const RECT& rc)
{
    for (const wchar_t* cls : { L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd" }) {
        HWND after = nullptr;
        while (HWND bar = FindWindowExW(nullptr, after, cls, nullptr)) {
            after     = bar;
            DWORD pid = 0;
            RECT  br{}, both{};
            if (!GetWindowThreadProcessId(bar, &pid) || pid != GetCurrentProcessId() || !GetWindowRect(bar, &br) ||
                !IntersectRect(&both, &br, &rc))
                continue;
            DWORD cloaked = 0;
            const bool out = !IsWindowVisible(bar) ||
                             (SUCCEEDED(DwmGetWindowAttribute(bar, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked);
            return out ? bar : nullptr;
        }
    }
    return nullptr;
}

// How many more of the hook's actions are told to shell.log: a few as Explorer
// starts, and the first few after each display change (SubtractRectNotesAgain)
// -- a wake's are the ones worth seeing; with one budget for the whole run,
// the start used it up.
static LONG g_subtractNotesLeft = 5;
static LONG g_subtractKept      = 0;

void SubtractRectNotesAgain()
{
    InterlockedExchange(&g_subtractNotesLeft, 3);
}

static BOOL WINAPI Hooked_SubtractRect(LPRECT dst, const RECT* src1, const RECT* src2)
{
    HWND bar = nullptr;
    if (dst && src1 && src2 && taskbar::Wanted() && InExplorerImage(_ReturnAddress()) && !IsRectEmpty(src2) &&
        (bar = HiddenTaskbarUnder(*src2)) != nullptr) {
        const LONG n = InterlockedIncrement(&g_subtractKept);
        if (InterlockedDecrement(&g_subtractNotesLeft) >= 0)
            link::PostNote(L"taskbar %p: Explorer took its hidden strip (%ld,%ld)-(%ld,%ld) out of an area: left in "
                           L"(%ld so far)",
                           bar, src2->left, src2->top, src2->right, src2->bottom, n);
        // In place (an area made smaller): left as it is. Into another rect
        // (_AppBarQueryPos: whether the appbar overlaps the bar, to move it
        // off): "nothing left" -- it is not moved.
        if (dst == src1)
            return !IsRectEmpty(dst);
        *dst = *src1;
        return FALSE;
    }
    return Original_SubtractRect(dst, src1, src2);
}

// One hook made and queued. All of them are switched on together
// (MH_ApplyQueued, InstallHooks): each MH_EnableHook stops every thread of
// Explorer while it patches, and that was done five times over as Explorer
// started -- once is enough.
template <typename Detour, typename Original>
static bool QueueApiHook(const wchar_t* module, const char* name, Detour detour, Original* original)
{
    LPVOID target = nullptr;
    return MH_CreateHookApiEx(module, name, reinterpret_cast<LPVOID>(detour), reinterpret_cast<LPVOID*>(original),
                              &target) == MH_OK &&
           MH_QueueEnableHook(target) == MH_OK;
}

// ---- What the hooks lean on, said
//
// Four of the hooks assume how one build of Windows is made: an undocumented
// function's arguments (NtUserSetWindowRgnEx), a variadic one forwarded
// (ShellMessageBoxW), a string's number in Explorer's resources (705), which
// of Explorer's calls to SubtractRect are the taskbar's. A hook that cannot be
// made is passed over; one whose target changed shape under it is not seen at
// all. So each start says, in shell.log, the build of Windows it runs on and
// the build these were last checked on, and each of the four can be switched
// off by a bit of HKCU\Software\Winzee\HooksOff (ipc.h) -- the way out when
// a Windows update breaks one, short of uninstalling.
constexpr DWORD kCheckedBuild = 26300;   // the build of Windows these hooks were last checked on

static wchar_t g_hooksNote[200] = L"";

// Windows' build number and its update revision (UBR), as winver shows them.
static void WindowsBuild(DWORD& build, DWORD& revision)
{
    build = revision = 0;
    using RtlGetVersion_t = LONG(WINAPI*)(OSVERSIONINFOW*);
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (auto get = reinterpret_cast<RtlGetVersion_t>(GetProcAddress(ntdll, "RtlGetVersion"))) {
            OSVERSIONINFOW v{ sizeof v };
            if (get(&v) == 0)
                build = v.dwBuildNumber;
        }
    DWORD size = sizeof revision;
    // (Read before the RegGetValueW hook is in.)
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", RRF_RT_REG_DWORD,
                 nullptr, &revision, &size);
}

const wchar_t* HooksNote()
{
    return g_hooksNote;
}

HRESULT InstallHooks()
{
    MH_STATUS status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED)
        return E_FAIL;

    DWORD build = 0, revision = 0;
    WindowsBuild(build, revision);
    const DWORD off = wz::ReadRegDword(wz::kRegHooksOff, 0);
    // Each hook's state for the note: '+' on, '-' switched off, '!' not made.
    wchar_t state[5] = L"----";
    auto hook = [&](int at, DWORD bit, bool made) { state[at] = (off & bit) ? L'-' : made ? L'+' : L'!'; };

    // Saved from before (winzee or Explorer ended without putting it back):
    // this Explorer is answered the user's own from its first read.
    g_locationAnswer.store(wz::SavedTaskbarLocation());
    const bool reg = !(off & wz::kHookOffRegGetValue) &&
                     QueueApiHook(L"kernelbase.dll", "RegGetValueW", &Hooked_RegGetValueW, &Original_RegGetValueW);
    hook(0, wz::kHookOffRegGetValue, reg);
    if (!reg)
        OutputDebugStringW(L"[winzee] hooks: no RegGetValueW hook: Quick Settings stays where Windows puts it\n");
    // Each by itself: with one of the two, the calls that go through it are
    // still mirrored.
    const bool rgnOn = !(off & wz::kHookOffWindowRegion);
    const bool rgn   = rgnOn && QueueApiHook(L"win32u.dll", "NtUserSetWindowRgn", &Hooked_NtUserSetWindowRgn,
                                             &Original_NtUserSetWindowRgn);
    const bool rgnEx = rgnOn && QueueApiHook(L"win32u.dll", "NtUserSetWindowRgnEx", &Hooked_NtUserSetWindowRgnEx,
                                             &Original_NtUserSetWindowRgnEx);
    hook(1, wz::kHookOffWindowRegion, rgn && rgnEx);
    if (!rgn || !rgnEx)
        OutputDebugStringW(rgn || rgnEx
                               ? L"[winzee] hooks: one of the two region hooks is missing: the Notification Center "
                                 L"may stay at the bottom\n"
                               : L"[winzee] hooks: no region hooks: the Notification Center stays at the bottom\n");
    const bool box = !(off & wz::kHookOffMessageBox) &&
                     QueueApiHook(L"shlwapi.dll", "ShellMessageBoxW", &Hooked_ShellMessageBoxW, &Original_ShellMessageBoxW);
    hook(2, wz::kHookOffMessageBox, box);
    if (!box)
        OutputDebugStringW(L"[winzee] hooks: no ShellMessageBoxW hook: Explorer's auto-hide collision message "
                           L"may show after a resume\n");
    const bool sub = !(off & wz::kHookOffSubtractRect) &&
                     QueueApiHook(L"user32.dll", "SubtractRect", &Hooked_SubtractRect, &Original_SubtractRect);
    hook(3, wz::kHookOffSubtractRect, sub);
    if (!sub)
        OutputDebugStringW(L"[winzee] hooks: no SubtractRect hook: a taskbar that loses its auto-hide reserves its "
                           L"strip again\n");

    // Cut to fit, never past the buffer: swprintf_s on a text too long ends
    // the process -- Explorer -- by its invalid-parameter handler.
    _snwprintf_s(g_hooksNote, _countof(g_hooksNote), _TRUNCATE,
                 L"hooks: Windows build %lu.%lu (checked on %lu%s): RegGetValue %c, region %c, message box %c, "
                 L"SubtractRect %c (+ on, - HooksOff 0x%lX, ! not made)",
                 build, revision, kCheckedBuild, build > kCheckedBuild ? L", this one is newer" : L"", state[0], state[1],
                 state[2], state[3], off);

    // The one winzee cannot do without: Explorer's taskbars are taken as they
    // are made. Without it nothing is switched on at all.
    if (MH_CreateHook(reinterpret_cast<LPVOID>(&CreateWindowExW), reinterpret_cast<LPVOID>(&Hooked_CreateWindowExW),
                      reinterpret_cast<LPVOID*>(&Original_CreateWindowExW)) != MH_OK ||
        MH_QueueEnableHook(reinterpret_cast<LPVOID>(&CreateWindowExW)) != MH_OK)
        return E_FAIL;

    return MH_ApplyQueued() == MH_OK ? S_OK : E_FAIL;
}

void RemoveHooks()
{
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
}

} // namespace winzee
