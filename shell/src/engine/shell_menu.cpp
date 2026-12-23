// See shell_menu.h. Filo's shellmenu.cpp (run, owner_proc, menu_for), for one item.
#include "src/engine/shell_menu.h"
#include "src/work.h"

#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <thread>

namespace wz {
namespace engine {

namespace {

const wchar_t* const kClass = L"WinzeeShellMenuOwner";
const UINT           kFirst = 1, kLast = 0x7FFF;

// The menu being shown, for the owner window's messages: an extension that
// draws its own entries or fills a submenu when it opens ("Send to", "Open
// with") is told through these. One menu a thread.
thread_local IContextMenu2* t_menu2 = nullptr;
thread_local IContextMenu3* t_menu3 = nullptr;

LRESULT CALLBACK owner_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_MENUCHAR:
        if (t_menu3)
        {
            LRESULT r = 0;
            if (SUCCEEDED(t_menu3->HandleMenuMsg2(msg, wp, lp, &r)))
                return r;
        }
        break;
    case WM_INITMENUPOPUP:
    case WM_DRAWITEM:
    case WM_MEASUREITEM:
        if (t_menu3)
        {
            LRESULT r = 0;
            if (SUCCEEDED(t_menu3->HandleMenuMsg2(msg, wp, lp, &r)))
                return msg == WM_INITMENUPOPUP ? 0 : TRUE;
        }
        else if (t_menu2)
        {
            if (SUCCEEDED(t_menu2->HandleMenuMsg(msg, wp, lp)))
                return msg == WM_INITMENUPOPUP ? 0 : TRUE;
        }
        break;
    }
    return ::DefWindowProcW(w, msg, wp, lp);
}

HWND make_owner(POINT at)
{
    WNDCLASSW wc{};
    wc.lpfnWndProc   = &owner_proc;
    wc.hInstance     = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    ::RegisterClassW(&wc);   // again on a later menu: fails, and the class is there
    return ::CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"", WS_POPUP, at.x, at.y, 0, 0, nullptr, nullptr, wc.hInstance,
                             nullptr);
}

// The item's menu object: by its ID list, through its own folder.
IContextMenu* menu_for(const std::wstring& item, HWND owner)
{
    IContextMenu*    cm = nullptr;
    PIDLIST_ABSOLUTE id = nullptr;
    if (FAILED(::SHParseDisplayName(item.c_str(), nullptr, &id, 0, nullptr)) || !id)
        return nullptr;
    IShellFolder*    parent = nullptr;
    PCUITEMID_CHILD  child  = nullptr;
    if (SUCCEEDED(::SHBindToParent(id, IID_PPV_ARGS(&parent), &child)) && parent)
    {
        parent->GetUIObjectOf(owner, 1, &child, IID_IContextMenu, nullptr, (void**)&cm);
        parent->Release();
    }
    ::CoTaskMemFree(id);
    return cm;
}

// Whether a window of this thread other than `but` is on screen: a dialog or
// a sheet a command opened, owned by the thread's window.
bool thread_has_windows(HWND but)
{
    struct Ask
    {
        HWND but;
        bool any;
    } ask{ but, false };
    ::EnumThreadWindows(
        ::GetCurrentThreadId(),
        [](HWND w, LPARAM lp) -> BOOL {
            Ask& a = *(Ask*)lp;
            if (w != a.but && ::IsWindowVisible(w))
            {
                a.any = true;
                return FALSE;
            }
            return TRUE;
        },
        (LPARAM)&ask);
    return ask.any;
}

void pump_once()
{
    MSG msg;
    while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
    {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
}

// The command at `offset` of the menu run, and what it started served: a
// window it opened that does not hold the call (Share, an extension's own
// dialog) is owned by `owner` and lives on this thread -- until it is closed.
// `mods`: CMIC_MASK_SHIFT_DOWN / CONTROL_DOWN, held as the entry was picked.
bool invoke(IContextMenu* cm, HWND owner, UINT offset, POINT at, DWORD mods = 0)
{
    CMINVOKECOMMANDINFOEX info{};
    info.cbSize   = sizeof info;
    info.fMask    = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE | mods;
    info.hwnd     = owner;
    info.lpVerb   = MAKEINTRESOURCEA(offset);
    info.lpVerbW  = MAKEINTRESOURCEW(offset);
    info.nShow    = SW_SHOWNORMAL;
    info.ptInvoke = at;
    const bool ran = SUCCEEDED(cm->InvokeCommand((CMINVOKECOMMANDINFO*)&info));
    if (!ran)
    {
        pump_once();   // nothing started: no window of its own to wait 300 ms for
        return false;
    }
    const ULONGLONG start = ::GetTickCount64();
    // What it started gets 300 ms to put its window up: asleep until a message
    // comes or the time is up (it woke every 10 ms to look before).
    for (ULONGLONG spent = 0; spent < 300; spent = ::GetTickCount64() - start)
    {
        pump_once();
        ::MsgWaitForMultipleObjects(0, nullptr, FALSE, (DWORD)(300 - spent), QS_ALLINPUT);
    }
    while (thread_has_windows(owner) && ::GetTickCount64() - start < 30ull * 60 * 1000)
    {
        pump_once();
        ::MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
    }
    pump_once();
    return ran;
}

void run_menu(const std::wstring& item, POINT at, bool extended)
{
    const HRESULT co    = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const HWND    owner = make_owner(at);
    if (IContextMenu* cm = owner ? menu_for(item, owner) : nullptr)
    {
        if (const HMENU menu = ::CreatePopupMenu())
        {
            const UINT flags = CMF_NORMAL | (extended ? CMF_EXTENDEDVERBS : 0);
            if (SUCCEEDED(cm->QueryContextMenu(menu, 0, kFirst, kLast, flags)) && ::GetMenuItemCount(menu) > 0)
            {
                cm->QueryInterface(IID_PPV_ARGS(&t_menu3));
                if (!t_menu3)
                    cm->QueryInterface(IID_PPV_ARGS(&t_menu2));
                // A menu closes on a click elsewhere only if its owner is in front.
                ::SetForegroundWindow(owner);
                const UINT cmd = (UINT)::TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, owner, nullptr);
                // Shift or Ctrl held as it was picked, told as Explorer tells
                // it: entries act on them (Shift with Delete: past the Bin).
                const DWORD mods = (::GetKeyState(VK_SHIFT) < 0 ? CMIC_MASK_SHIFT_DOWN : 0) |
                                   (::GetKeyState(VK_CONTROL) < 0 ? CMIC_MASK_CONTROL_DOWN : 0);
                // TrackPopupMenu's documented companion for a window brought
                // in front just for the menu: a message to it, so the menu's
                // loop has truly let go (else a later menu from this owner
                // may close at once, or need two clicks).
                ::PostMessageW(owner, WM_NULL, 0, 0);
                if (t_menu3)
                    t_menu3->Release();
                if (t_menu2)
                    t_menu2->Release();
                t_menu3 = nullptr;
                t_menu2 = nullptr;
                if (cmd >= kFirst)
                    invoke(cm, owner, cmd - kFirst, at, mods);
            }
            ::DestroyMenu(menu);
        }
        cm->Release();
    }
    if (owner)
        ::DestroyWindow(owner);
    if (SUCCEEDED(co))
        ::CoUninitialize();
}

} // namespace

void shell_context_menu(std::wstring item, POINT at, bool extended)
{
    work::run("shell menu", [item = std::move(item), at, extended] { run_menu(item, at, extended); }, work::Lasting);
}

bool shell_invoke_verb(const std::wstring& item, const wchar_t* verb)
{
    const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    POINT         at{};
    ::GetCursorPos(&at);
    const HWND owner = make_owner(at);
    bool       ran   = false;
    if (IContextMenu* cm = owner ? menu_for(item, owner) : nullptr)
    {
        if (const HMENU menu = ::CreatePopupMenu())
        {
            // Every entry, the ones Shift adds too: looked through for the verb.
            if (SUCCEEDED(cm->QueryContextMenu(menu, 0, kFirst, kLast, CMF_NORMAL | CMF_EXTENDEDVERBS)))
            {
                const int count = ::GetMenuItemCount(menu);
                for (int i = 0; i < count && !ran; ++i)
                {
                    const UINT id = ::GetMenuItemID(menu, i);
                    if (id == (UINT)-1 || id < kFirst || id > kLast)
                        continue;   // a separator, a submenu
                    // Its verb's name: wide, else -- many extensions answer
                    // only the ANSI ask -- narrow.
                    wchar_t name[128] = {};
                    if (FAILED(cm->GetCommandString(id - kFirst, GCS_VERBW, nullptr, (LPSTR)name, 127)) || !name[0])
                    {
                        char narrow[128] = {};
                        if (FAILED(cm->GetCommandString(id - kFirst, GCS_VERBA, nullptr, narrow, 127)) || !narrow[0])
                            continue;
                        name[0] = L'\0';
                        if (!::MultiByteToWideChar(CP_ACP, 0, narrow, -1, name, 128))
                            continue;
                    }
                    if (_wcsicmp(name, verb) == 0)
                    {
                        ::SetForegroundWindow(owner);   // what it opens may come in front
                        ran = invoke(cm, owner, id - kFirst, at);
                    }
                }
            }
            ::DestroyMenu(menu);
        }
        cm->Release();
    }
    if (owner)
        ::DestroyWindow(owner);
    if (SUCCEEDED(co))
        ::CoUninitialize();
    return ran;
}

} // namespace engine
} // namespace wz
