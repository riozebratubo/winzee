// The link between winzee.dll (in Explorer) and winzee_shell.exe.
// Shared by both sides; plain Win32, no DIL and no C++ library types.
//
// Each side has a message-only window (HWND_MESSAGE) of its own class, found by
// the other with FindWindowExW(HWND_MESSAGE, nullptr, class, nullptr). A
// message is a WM_COPYDATA whose dwData is kIpcMagic and whose data starts
// with an IpcHeader; the record of its `kind` follows.
//
// Rules:
// - The DLL never blocks an Explorer thread: it sends only from its own link
//   thread, with SendMessageTimeout(SMTO_ABORTIFHUNG).
// - The shell says Hello whenever it starts and whenever the DLL says
//   DllHello (a new Explorer). The DLL answers Hello with Welcome and a
//   snapshot of everything it knows (tray icons, progress), so an
//   event lost while the other side was away costs nothing.
// - A record only grows at its end; a reader takes what it knows of a longer
//   one and fills a shorter one with zeros. kIpcVersion changes only when an
//   old reader would misread a new record.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstring>

namespace wz {

inline constexpr wchar_t kIpcDllClass[]   = L"WinzeeExplorerLink";
inline constexpr wchar_t kIpcShellClass[] = L"WinzeeShellLink";

inline constexpr ULONG_PTR kIpcMagic   = 0x57A1EE01;   // COPYDATASTRUCT::dwData
inline constexpr uint16_t  kIpcVersion = 1;

// The name of the event that asks the shell to end cleanly (its bars give
// their strip back first). Also in shell/src/app.h.
inline constexpr wchar_t kShellQuitEvent[] = L"Local\\winzee_shell_quit";

enum class IpcKind : uint16_t {
    // shell -> DLL
    Hello      = 1,   // IpcHello: the shell is up (or the DLL said DllHello)
    BarsUp     = 2,   // IpcBarsUp: the shell's bars are docked; hide Windows'
    Bye        = 3,   // IpcBye: the shell is ending on purpose
    OpenFolder = 4,   // IpcOpenFolder: open a folder window, from inside Explorer
    TrayRects  = 5,   // IpcTrayRects: where winzee shows each tray icon (Shell_NotifyIconGetRect)
    TaskRects  = 6,   // IpcTaskRects: where winzee shows each window's button (HSHELL_GETMINRECT)
    FlyoutEdge = 7,   // IpcFlyoutEdge: the edge Windows' flyouts should open by (winzee's bar's)
    WindowGone = 8,   // IpcWindowGone: a window was destroyed; its tray icons and task info go
    PassWinKey = 9,   // IpcPassWinKey: the Win shortcut the shell is about to send is Windows' own
    Shortcuts  = 10,  // IpcShortcuts: which of winzee's keyboard shortcuts are on

    // DLL -> shell
    DllHello      = 100,   // (no record): a new winzee.dll is up; say Hello again
    Welcome       = 101,   // IpcWelcome: the answer to Hello
    TaskbarHidden = 102,   // IpcTaskbarState: Windows' taskbar hidden or shown again
    TrayIcon      = 103,   // IpcTrayIcon: one notification-area icon as it is now, or gone
    ShowApps      = 104,   // IpcShowApps: the Win key alone (or Ctrl+Esc): open or close the apps menu
    ShowSettings  = 105,   // (no record): open winzee's settings window (winzee_install --settings)
    TaskInfo      = 106,   // IpcTaskInfo: what an app told the taskbar about a window (ITaskbarList3)
    WinKey        = 107,   // IpcWinKey: Win+1..9, Win+0, Win+T, Win+B or (own calendar) Win+N, taken from Explorer for winzee's bar
    NetworkIcon   = 108,   // IpcNetworkIcon: Windows' own network icon, read inside Explorer
    TaskTab       = 109,   // IpcTaskTab: an app's ITaskbarList::AddTab or DeleteTab for a window
    DllNote       = 110,   // IpcDllNote: a line for the shell's log (shell.log): what winzee.dll
                           // caught that is worth keeping (its own log is OutputDebugString only)
    ThumbButtons  = 111,   // IpcThumbButtons: a window's thumbnail toolbar (ITaskbarList3::ThumbBar*)
};

#pragma pack(push, 4)

struct IpcHeader {
    uint16_t version = kIpcVersion;
    uint16_t kind    = 0;
    uint32_t seq     = 0;   // the sender's count, for logs
};

struct IpcHello {
    uint32_t pid = 0;   // the shell's process id
};

// A line of winzee.dll's for shell.log (UTF-16, no newline). An older shell
// ignores the kind.
struct IpcDllNote {
    wchar_t text[200] = {};
};

struct IpcBarsUp {
    uint32_t bars = 0;   // how many bars are docked (one per monitor)
};

struct IpcBye {
    uint32_t relaunch = 0;   // 1: "Restart winzee" -- start a new shell; 0: winzee is off until Explorer restarts
};

// Where Quick Settings and the Notification Center should open while
// winzee's bars stand in for Windows' taskbar (src/core/location.cpp): the
// primary bar's edge, or kIpcNoEdge for Windows' own. Sent after each Hello
// and whenever the bar moves.
inline constexpr uint32_t kIpcNoEdge = 0xFFFFFFFF;

// Keyboard input winzee sends itself (SendInput's dwExtraInfo), from
// winzee.dll or winzee_shell: winzee.dll's Win key hook lets it through
// untouched -- the shell's Win+N for Windows' own Notification Center, while
// winzee's own calendar has Win+N.
inline constexpr ULONG_PTR kIpcInjectedInput = 0x577A4B59;   // 'WzKY'
struct IpcFlyoutEdge {
    uint32_t edge = kIpcNoEdge;   // ABE_TOP, ABE_BOTTOM, ...
    // 0: Windows' Notification Center (Win+N) opens by winzee's bar too
    // (src/core/notification_center.h); 1: the user chose winzee's own
    // calendar (setting useOwnCalendar) and Windows' is left alone. An older
    // shell's shorter record reads 0.
    uint32_t ownCalendar = 0;
};

struct IpcWelcome {
    uint32_t pid           = 0;   // Explorer's process id
    uint32_t taskbarHidden = 0;   // Windows' taskbar is hidden already (a shell that came back)
    uint32_t hideEnabled   = 0;   // HKCU\Software\Winzee\HideTaskbar is on
    // 1: this DLL reads Windows' network icon and sends it (IpcNetworkIcon)
    // after this Welcome and on each change -- the shell need not read its
    // own. 0 (or a DLL from before the field: its shorter record reads as
    // 0): the shell reads its own (shell/src/network.cpp).
    uint32_t networkIcon   = 0;
};

struct IpcTaskbarState {
    uint32_t hidden = 0;
};

// Windows' own network icon as Explorer's instance of
// WindowsUdk.UI.Shell.NetworkIcon has it (winzee/network_icon.h): sent on
// each change and after each Welcome. Glyphs are Segoe Fluent Icons code
// points (a few chars each); `valid` 0: the class is not there.
struct IpcNetworkIcon {
    uint32_t valid = 0;
    wchar_t  background[8] = {};
    wchar_t  middle[8]     = {};
    wchar_t  foreground[8] = {};
    wchar_t  tooltip[256]  = {};
};

// The apps menu asked for from the keyboard: open on the monitor holding this
// point (desktop pixels) -- where the window in front is -- or closed when open.
struct IpcShowApps {
    int32_t x = 0;
    int32_t y = 0;
};

// What an app told Explorer's task band about one of its windows, through
// ITaskbarList3 (src/core/taskband.cpp): always the whole of it. Sent on
// each change and, for every window, after a Welcome.
//
// `progressValue` is the task band message's lParam as it came (its scale
// is the DLL log's to tell: winzee_install's Trace); `overlay` an HICON the
// DLL copied and owns, valid only while the WM_COPYDATA is handled (as
// IpcTrayIcon's), 0 for none.
struct IpcTaskInfo {
    uint32_t gone          = 0;    // 1: the window is gone; forget it
    uint32_t hwnd          = 0;
    uint32_t progressState = 0;    // TBPF_*: 0 none, 1 indeterminate, 2 normal, 4 error, 8 paused
    uint32_t progressValue = 0;
    uint32_t overlayGen    = 0;    // bumped when the overlay changed
    uint64_t overlay       = 0;
};

// A window's thumbnail toolbar as it is now (ITaskbarList3::ThumbBarAddButtons,
// ThumbBarUpdateButtons, ThumbBarSetImageList; up to 7 buttons). Each
// button's picture is an HICON of winzee.dll's, valid only until the
// WM_COPYDATA carrying it returns (the shell copies what it keeps), 0 none.
// A click is the app's WM_COMMAND, MAKEWPARAM(id, THBN_CLICKED), sent by the
// shell. `count` 0: the window has none (any more).
inline constexpr uint32_t kIpcMaxThumbButtons = 7;
struct IpcThumbButton {
    uint32_t id    = 0;
    uint32_t flags = 0;    // THBF_*: disabled, dismiss on click, no background, hidden, non-interactive
    uint64_t icon  = 0;    // HICON
    wchar_t  tip[100] = {};   // its tooltip, cut to fit (IpcSend carries 2048 bytes)
};
struct IpcThumbButtons {
    uint32_t       hwnd  = 0;
    uint32_t       count = 0;
    IpcThumbButton buttons[kIpcMaxThumbButtons];
};

// A folder window opened by the DLL, in the shell's Explorer: launching
// explorer.exe instead starts a second explorer.exe that hands the window over
// and quits. `path` is a folder or a shell name ("shell:MyComputerFolder").
// Always a new window (Folder's "opennewwindow" verb): "open" only brings
// back a window already showing that folder.
//
// With `place` 1 the window it makes goes on the monitor `monitor` (left,
// top, right, bottom; `work` its work area): winzee.dll's CreateWindowExW
// hook, in the same Explorer, makes the next folder window there
// (src/core/hooks.cpp). An older shell's shorter record reads place 0.
struct IpcOpenFolder {
    wchar_t  path[512] = {};
    uint32_t place      = 0;
    int32_t  monitor[4] = {};
    int32_t  work[4]    = {};
};

// A window the shell saw destroyed (its WinEvents), that a tray icon or an
// ITaskbarList3 record of the DLL's names: the DLL forgets them and says so
// (IpcTrayIcon / IpcTaskInfo with `gone`). The DLL looks for dead windows
// itself only before each snapshot.
struct IpcWindowGone {
    uint32_t hwnd = 0;
};

// ITaskbarList::AddTab / DeleteTab, as an app called it for one of its
// windows (src/core/taskband.cpp): "this window has a button" or "it has
// none". Windows' own taskbar hears it the same way -- the task band is sent
// the shell hook's "window created" (AddTab) or "window destroyed"
// (DeleteTab) -- and DeleteTab also leaves the window the property
// kTaskListDeletedProp, which the shell reads for itself (window_tracker.cpp):
// this record only makes the change immediate.
struct IpcTaskTab {
    uint32_t hwnd  = 0;
    uint32_t added = 0;   // 1 AddTab, 0 DeleteTab
};
// The window property ITaskbarList::DeleteTab sets and AddTab removes:
// Windows' taskbar gives a window that has it no button.
inline constexpr wchar_t kTaskListDeletedProp[] = L"ITaskList_Deleted";

// The shell is about to send a Win shortcut meant for Windows itself (Win+N
// for Windows' Notification Center while winzee's own calendar has the key):
// winzee.dll lets the next one through to Explorer instead of taking it for
// winzee's bar. The key arrives in Explorer as a WM_HOTKEY, which does not
// say who pressed it; this record, sent first, does.
struct IpcPassWinKey {
    uint32_t vk = 0;
};

// Which of winzee's keyboard shortcuts are on (the settings' Shortcuts page):
// one that is off is left to Windows, as without winzee. Sent after each
// Hello and whenever one changes; until the first, all are on. An older
// winzee.dll ignores the kind (and keeps them all).
inline constexpr uint32_t kIpcKeyWinAlone  = 0x01;   // the Win key alone: winzee's apps menu
inline constexpr uint32_t kIpcKeyCtrlEsc   = 0x02;   // Ctrl+Esc: winzee's apps menu
inline constexpr uint32_t kIpcKeyWinDigits = 0x04;   // Win+1..9, 0 (Shift, Ctrl, Alt too): the primary bar's items
inline constexpr uint32_t kIpcKeyWinT      = 0x08;   // Win+T, Win+Shift+T: along the task buttons
inline constexpr uint32_t kIpcKeyWinB      = 0x10;   // Win+B: the notification area takes the keyboard
inline constexpr uint32_t kIpcKeysAll      = 0x1F;
struct IpcShortcuts {
    uint32_t on = kIpcKeysAll;   // kIpcKey* bits
};

// A window handle as the records carry it, and back. Only a handle's low 32
// bits mean anything (shared with 32-bit processes); back to a HWND they are
// sign-extended, as LongToHandle does -- zero-extended, a handle with its
// 32nd bit set would differ from the one Windows hands out.
inline uint32_t IpcHwnd(HWND h)
{
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(h));
}
inline HWND IpcHwnd(uint32_t v)
{
    return reinterpret_cast<HWND>(static_cast<intptr_t>(static_cast<int32_t>(v)));
}

// A screen coordinate as the rectangle tables below carry it: 16 bits, as
// the answers they feed are (Shell_NotifyIconGetRect's corner is a MAKELONG).
// Kept within them: a desktop wider than that wrapped round to the far side.
inline int16_t IpcCoord(long v)
{
    return static_cast<int16_t>(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

// Where winzee's bar shows each notification-area icon, in screen pixels:
// the whole table, sent whenever a place changed. winzee.dll answers
// Shell_NotifyIconGetRect (Shell_TrayWnd's WM_COPYDATA 3) from it, so an app
// opens its flyout by its icon on winzee's bar, not by Explorer's hidden one.
struct IpcTrayRect {
    uint32_t hwnd    = 0;
    uint32_t uid     = 0;
    uint32_t hasGuid = 0;
    GUID     guid    = {};
    int16_t  left = 0, top = 0, right = 0, bottom = 0;
};
inline constexpr uint32_t kIpcMaxTrayRects = 48;   // 36 bytes each: the table fits a record (2048)
struct IpcTrayRects {
    uint32_t    count = 0;
    IpcTrayRect rects[kIpcMaxTrayRects];
};

// Where winzee's bar shows each window's button, in screen pixels: the whole
// table, sent when a place changed. winzee.dll answers HSHELL_GETMINRECT
// from it, so a window minimizes into its button on winzee's bar (Windows
// animates toward the rectangle the taskbar gives), not Explorer's hidden one.
struct IpcTaskRect {
    uint32_t hwnd = 0;
    int16_t  left = 0, top = 0, right = 0, bottom = 0;
};
inline constexpr uint32_t kIpcMaxTaskRects = 160;   // 12 bytes each: fits a record
struct IpcTaskRects {
    uint32_t    count = 0;
    IpcTaskRect rects[kIpcMaxTaskRects];
};

// A Win key shortcut winzee.dll took from Explorer: `vk` '1'..'9', '0' (the
// tenth) or 'T' (the bar's buttons by keyboard: each one moves along them);
// 'B' (the notification area takes the keyboard); 'N' (winzee's calendar);
// VK_LWIN when Win is let go after a Win+T (switch to the one it is on).
// `mods`: the other modifiers held with it (kIpcMod*), as Windows' own
// taskbar reads them: Shift+digit a new instance, Ctrl+digit the app's next
// window, Alt+digit its jump list; Shift+T backwards.
inline constexpr uint32_t kIpcModShift = 1;
inline constexpr uint32_t kIpcModCtrl  = 2;
inline constexpr uint32_t kIpcModAlt   = 4;
// With VK_LWIN: the Win+T walk ended without Win's release reaching the
// hook (Win+L: it went to the lock screen) -- the outline goes, and no
// window is switched to. An older shell reads a plain release.
inline constexpr uint32_t kIpcWinKeyCancel = 0x100;
struct IpcWinKey {
    uint32_t vk   = 0;
    uint32_t mods = 0;
};

// A notification-area icon (Shell_NotifyIcon), as the DLL has merged every
// NIM_ADD / NIM_MODIFY / NIM_SETVERSION for it so far: always the whole of
// it, so the shell only replaces. Sent on each change and, for every icon,
// after a Welcome (the snapshot).
//
// `icon` is an HICON the DLL copied (CopyIcon) and owns: valid while the
// WM_COPYDATA carrying it is being handled, and not after -- the shell turns
// it into pixels there and then. 0 when the icon has none.
struct IpcTrayIcon {
    uint32_t gone      = 0;    // 1: NIM_DELETE (or its window died); the rest names it
    uint32_t hwnd      = 0;    // owner window (handles are 32-bit across processes)
    uint32_t uid       = 0;
    uint32_t hasGuid   = 0;    // NIF_GUID: guid is its identity, not hwnd+uid
    GUID     guid      = {};
    uint32_t callback  = 0;    // uCallbackMessage; 0: none
    uint32_t version   = 0;    // NIM_SETVERSION's (0, 3 or 4)
    uint32_t state     = 0;    // NIS_HIDDEN, NIS_SHAREDICON
    uint64_t icon      = 0;    // see above
    uint32_t iconGen   = 0;    // bumped when the icon changed
    wchar_t  tip[128]  = {};
    wchar_t  exe[260]  = {};   // the owner's image path, when Windows said it
    // Its tooltip as the app asked for it (kIpcTip*): known, and NIF_SHOWTIP.
    // A NOTIFYICON_VERSION_4 icon without NIF_SHOWTIP has no standard
    // tooltip: the app draws its own on NIN_POPUPOPEN. 0 from a DLL before
    // this field: not known, the tooltip shown as before.
    uint32_t tipFlags  = 0;
};
inline constexpr uint32_t kIpcTipKnown    = 1;
inline constexpr uint32_t kIpcTipShowTip  = 2;

#pragma pack(pop)

// The most a record's body may be (IpcSend's buffer). Every record is checked
// against it here: one grown past it would only fail at run time, each send
// refused with nothing said.
inline constexpr uint32_t kIpcMaxBody = 2048;
static_assert(sizeof(IpcDllNote) <= kIpcMaxBody && sizeof(IpcNetworkIcon) <= kIpcMaxBody &&
              sizeof(IpcThumbButtons) <= kIpcMaxBody && sizeof(IpcOpenFolder) <= kIpcMaxBody &&
              sizeof(IpcTrayRects) <= kIpcMaxBody && sizeof(IpcTaskRects) <= kIpcMaxBody &&
              sizeof(IpcTrayIcon) <= kIpcMaxBody,
              "an IPC record no longer fits IpcSend's buffer");

// Sends one record. `timeoutMs`: SendMessageTimeout's; a hung receiver fails
// it at once (SMTO_ABORTIFHUNG). False when the window is gone, hung or slow
// -- or when it refused the record: each side answers TRUE for a record it
// took and FALSE for one it did not (not ours, or from a window it does not
// take records from), and that FALSE read as delivered (the
// last error is then ERROR_ACCESS_DENIED). Never answer a record by sending
// from inside WM_COPYDATA: post to yourself and send after it returns.
inline bool IpcSend(HWND to, HWND from, IpcKind kind, uint32_t seq, const void* body, uint32_t size,
                    UINT timeoutMs = 2000)
{
    if (!to)
        return false;
    BYTE      buf[sizeof(IpcHeader) + kIpcMaxBody];
    IpcHeader h;
    h.kind = static_cast<uint16_t>(kind);
    h.seq  = seq;
    if (size > sizeof(buf) - sizeof(h))
        return false;
    memcpy(buf, &h, sizeof h);
    if (size)
        memcpy(buf + sizeof h, body, size);
    COPYDATASTRUCT cds{};
    cds.dwData = kIpcMagic;
    cds.cbData = static_cast<DWORD>(sizeof h + size);
    cds.lpData = buf;
    DWORD_PTR answer = 0;
    if (!SendMessageTimeoutW(to, WM_COPYDATA, reinterpret_cast<WPARAM>(from), reinterpret_cast<LPARAM>(&cds),
                             SMTO_ABORTIFHUNG, timeoutMs, &answer))
        return false;
    if (!answer) {
        SetLastError(ERROR_ACCESS_DENIED);   // delivered, and refused
        return false;
    }
    return true;
}

// Reads a WM_COPYDATA: false when it is not one of ours.
inline bool IpcRead(LPARAM lp, IpcHeader& h, const BYTE*& body, uint32_t& size)
{
    auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lp);
    if (!cds || cds->dwData != kIpcMagic || cds->cbData < sizeof(IpcHeader) || !cds->lpData)
        return false;
    memcpy(&h, cds->lpData, sizeof h);
    if (h.version != kIpcVersion)
        return false;
    body = static_cast<const BYTE*>(cds->lpData) + sizeof h;
    size = cds->cbData - static_cast<DWORD>(sizeof h);
    return true;
}

// A record of type T from a body: what is there, the rest zero -- not the
// record's own defaults (T t{} alone gives those: kIpcNoEdge, kIpcKeysAll),
// which are for the side that fills one in to send.
template <class T>
inline T IpcBody(const BYTE* body, uint32_t size)
{
    T t;
    memset(&t, 0, sizeof t);
    memcpy(&t, body, size < sizeof t ? size : sizeof t);
    return t;
}

// HKCU\Software\Winzee values the link reads.
// REG_SZ. The full path of winzee_shell.exe (winzee_install --install writes it).
inline constexpr wchar_t kRegShellPath[] = L"ShellPath";
// DWORD. 0 = the DLL does not start the shell (one started by hand -- build-all
// -Part shell -Run, a debugger -- still connects). Default 1.
inline constexpr wchar_t kRegLaunchShell[] = L"LaunchShell";
// DWORD. How the Win key alone and Ctrl+Esc reach winzee's apps menu.
// 0 (default): the keyboard hook takes them (link.cpp KeyHook: Win's release
// sent again behind a mask key). 1: Windows handles the keys itself and the
// "open Start" it then posts to Explorer's desktop window (WM_SYSCOMMAND
// SC_TASKLIST) is taken there (taskbar.cpp) -- no key held back or injected.
// Read once, when winzee.dll loads.
inline constexpr wchar_t kRegStartFromDesktop[] = L"StartFromDesktop";
// DWORD. How Windows' taskbar is kept out of sight while winzee's bars are up.
// 1 (the default): cloaked (DwmSetWindowAttribute DWMWA_CLOAK) --
// Explorer still takes its bar for shown, so there is no show to refuse and
// no watchdog; a cloak Explorer took off is put back when Windows says so
// (EVENT_OBJECT_UNCLOAKED). 0: hidden (ShowWindow), every later show refused,
// a slow watchdog behind that. Read once, when winzee.dll loads.
inline constexpr wchar_t kRegCloakTaskbar[] = L"CloakTaskbar";
// DWORD, bits (kHookOff*). winzee.dll's hooks that lean on how one build of
// Windows is made, each switched off by its bit: for a Windows update that
// changed what a hook assumes, without uninstalling Winzee. 0 (the default):
// all on. The hook on CreateWindowExW has no bit: winzee does not run
// without it. Read once, when winzee.dll loads; what is on, off or missing is
// said in shell.log at each start of the shell.
inline constexpr wchar_t kRegHooksOff[] = L"HooksOff";
inline constexpr DWORD   kHookOffRegGetValue  = 0x1;   // TaskbarLocation answered the user's own to Explorer
inline constexpr DWORD   kHookOffWindowRegion = 0x2;   // the Notification Center mirrored under a top bar
inline constexpr DWORD   kHookOffMessageBox   = 0x4;   // Explorer's auto-hide collision message dropped
inline constexpr DWORD   kHookOffSubtractRect = 0x8;   // Explorer's hidden taskbar takes no room

} // namespace wz
