// Shut down, restart and sleep: the privilege, Windows Update's part, Modern
// Standby.
//
// A part of src/apps.cpp, included there inside namespace wz::apps: not a
// translation unit of its own. It sees what the parts before it declare
// (src/apps.cpp lists them in order).

// SeShutdownPrivilege enabled in the process's token: ExitWindowsEx's
// restart and shut down, InitiateShutdown and SetSuspendState (Sleep) all
// need it. Not held (a token without it) or not enabled is said in
// shell.log: the call that follows then fails with error 1314, and that
// alone did not say why. AdjustTokenPrivileges succeeds without enabling
// it; ERROR_NOT_ALL_ASSIGNED is what says so.
void shutdown_privilege()
{
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
    {
        dil::log_warning("winzee", "apps: no token to enable the shutdown privilege in (%lu)", ::GetLastError());
        return;
    }
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount           = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    // (Spelled out: SE_SHUTDOWN_NAME is a TEXT() string, and the shell builds
    // without UNICODE.)
    if (!::LookupPrivilegeValueW(nullptr, L"SeShutdownPrivilege", &tp.Privileges[0].Luid))
        dil::log_warning("winzee", "apps: the shutdown privilege is not known (%lu)", ::GetLastError());
    else if (!::AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr) ||
             ::GetLastError() == ERROR_NOT_ALL_ASSIGNED)
        dil::log_warning("winzee", "apps: the shutdown privilege could not be enabled (%lu)", ::GetLastError());
    ::CloseHandle(token);
}

// ---- "Update and shut down" / "Update and restart", as Windows' Start does
// them (HeMiDock's findings).

#ifndef SHUTDOWN_INSTALL_UPDATES
#define SHUTDOWN_INSTALL_UPDATES 0x00000040
#endif
#ifndef SHUTDOWN_ARSO
#define SHUTDOWN_ARSO 0x00002000
#endif

constexpr wchar_t kOrchestrator[] = L"SOFTWARE\\Microsoft\\WindowsUpdate\\Orchestrator";

// ---- A method of an undocumented interface, called by its place in the
// vtable (announce_to_updates, below). The interface's IID answering
// QueryInterface is all that says the layout is the one known: should a
// build of Windows keep the IID and move the method, the call went wherever
// that slot then pointed -- in the shell's own process. Two guards: the slot
// must hold the address of committed, executable code (slot_code), and the
// call runs under a structured exception handler, so a method of another
// shape that faults ends as "not told" and the shutdown goes on with the
// flags as they were. (Each call in a function of its own: one with __try
// can hold no C++ object.)
bool readable(const void* p, size_t bytes)
{
    MEMORY_BASIC_INFORMATION mbi{};
    if (::VirtualQuery(p, &mbi, sizeof mbi) != sizeof mbi || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    const auto* end = static_cast<const BYTE*>(mbi.BaseAddress) + mbi.RegionSize;
    return static_cast<const BYTE*>(p) + bytes <= end;
}

void* slot_code(IUnknown* o, int slot)
{
    if (!o || !readable(o, sizeof(void*)))
        return nullptr;
    void** vt = *reinterpret_cast<void***>(o);
    if (!vt || !readable(vt + 3 + slot, sizeof(void*)))
        return nullptr;
    void*                    fn = vt[3 + slot];
    MEMORY_BASIC_INFORMATION mbi{};
    constexpr DWORD          kExec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!fn || ::VirtualQuery(fn, &mbi, sizeof mbi) != sizeof mbi || mbi.State != MEM_COMMIT || !(mbi.Protect & kExec))
        return nullptr;
    return fn;
}

HRESULT call_create(IUnknown* o, int slot, IUnknown** out)
{
    using Fn = HRESULT(STDMETHODCALLTYPE*)(IUnknown*, IUnknown**);
    void* fn = slot_code(o, slot);
    if (!fn)
        return E_NOINTERFACE;
    __try
    {
        return reinterpret_cast<Fn>(fn)(o, out);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        *out = nullptr;
        return E_UNEXPECTED;
    }
}

HRESULT call_set_flags(IUnknown* o, int slot, DWORD flags, DWORD* changed)
{
    using Fn = HRESULT(STDMETHODCALLTYPE*)(IUnknown*, DWORD, DWORD*);
    void* fn = slot_code(o, slot);
    if (!fn)
        return E_NOINTERFACE;
    __try
    {
        return reinterpret_cast<Fn>(fn)(o, flags, changed);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return E_UNEXPECTED;
    }
}

// With Windows Update's enhanced shutdown on (its Orchestrator key's
// EnhancedShutdownEnabled), Windows installs the prepared updates at a
// shutdown only when the shutdown was told to its update orchestrator first,
// as Windows' own shutdown does (shutdownux's UsoCommitHelper). Its
// interface is not documented: the class, the interfaces and the method's
// place are Open-Shell's (and HeMiDock's), for Windows 10 and 11 -- each
// tried in turn. It may hand back other flags, which are used then. Without
// the setting, or when any step fails: the flags as they are. COM is up.
DWORD announce_to_updates(DWORD flags)
{
    // On: the value there and not 0. Its presence alone was taken -- a
    // value of 0 (off) still had the orchestrator told.
    DWORD enhanced = 0, size = sizeof enhanced;
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, kOrchestrator, L"EnhancedShutdownEnabled", RRF_RT_REG_DWORD, nullptr,
                       &enhanced, &size) != ERROR_SUCCESS ||
        enhanced == 0)
        return flags;
    static const CLSID kSession = { 0xB91D5831, 0xB1BD, 0x4608, { 0x81, 0x98, 0xD7, 0x2E, 0x15, 0x50, 0x20, 0xF7 } };
    static const IID   kSessionIid = { 0x07F3AFAC, 0x7C8A, 0x4CE7, { 0xA5, 0xE0, 0x3D, 0x24, 0xEE, 0x8A, 0x77, 0xE0 } };
    struct Ux
    {
        IID iid;
        int slot;   // SetAndModifyShutdownFlags' place after IUnknown's three
    };
    static const Ux kUx[] = {
        { { 0x833EE9A0, 0x2999, 0x432C, { 0x8E, 0xF2, 0x87, 0xA8, 0xEC, 0x2D, 0x74, 0x8D } }, 30 },   // Windows 10
        { { 0xB96BA95F, 0x9479, 0x4656, { 0xB7, 0xA1, 0x6F, 0x3A, 0x69, 0x09, 0x19, 0x10 } }, 31 },   // Windows 11
    };

    DWORD     out  = flags;
    IUnknown* orch = nullptr;
    if (FAILED(::CoCreateInstance(kSession, nullptr, CLSCTX_LOCAL_SERVER, kSessionIid, reinterpret_cast<void**>(&orch))) ||
        !orch)
    {
        dil::log_warning("winzee", "apps: the update orchestrator could not be reached");
        return flags;
    }
    IUnknown* manager = nullptr;
    if (SUCCEEDED(call_create(orch, 3, &manager)) && manager)
    {
        bool told = false;
        for (const auto& ux : kUx)
        {
            IUnknown* m = nullptr;
            if (FAILED(manager->QueryInterface(ux.iid, reinterpret_cast<void**>(&m))) || !m)
                continue;
            DWORD changed = flags;
            if (SUCCEEDED(call_set_flags(m, ux.slot, flags, &changed)))
            {
                out  = changed;
                told = true;
            }
            m->Release();
            break;
        }
        if (!told)
            dil::log_warning("winzee", "apps: the update orchestrator took no shutdown flags");
        manager->Release();
    }
    orch->Release();
    return out;
}

// Off the frame thread: the orchestrator is another process.
void shut_down_installing_updates(bool restart)
{
    // The question asked when other people are signed in (below), translated
    // here on the frame thread as the rest of the shell's texts.
    const std::wstring ask   = store::widen(restart
        ? tr("Other people are still signed in to this PC. Restarting now could make them lose unsaved work.\n\nRestart anyway?")
        : tr("Other people are still signed in to this PC. Shutting down now could make them lose unsaved work.\n\nShut down anyway?"));
    const std::wstring title = store::widen(restart ? tr("Update and restart") : tr("Update and shut down"));
    work::run("apps: update and shut down", [restart, ask, title] {
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        shutdown_privilege();
        // As Windows does it: the updates installed and (a restart) the user
        // signed in again to finish them (ARSO, which the user's own "Use my
        // sign-in info" setting governs). Other users' sessions are not ended
        // without a word: SHUTDOWN_FORCE_OTHERS went with every pick, and
        // whoever else was signed in lost their work unasked. Windows refuses
        // the shutdown while they are there; asked then, as Windows' own
        // Start asks, and only a "yes" ends them.
        DWORD flags = (restart ? SHUTDOWN_RESTART : SHUTDOWN_POWEROFF) | SHUTDOWN_INSTALL_UPDATES | SHUTDOWN_ARSO;
        flags = announce_to_updates(flags) & ~(DWORD)SHUTDOWN_FORCE_OTHERS;
        dil::log_info("winzee", "apps: %s with the updates (flags 0x%lx)", restart ? "restarting" : "shutting down",
                      (unsigned long)flags);
        DWORD r = ::InitiateShutdownW(nullptr, nullptr, 0, flags, SHTDN_REASON_FLAG_PLANNED);
        if (r == ERROR_SHUTDOWN_USERS_LOGGED_ON)
        {
            if (::MessageBoxW(nullptr, ask.c_str(), title.c_str(),
                              MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND | MB_TOPMOST) == IDYES)
                r = ::InitiateShutdownW(nullptr, nullptr, 0, flags | SHUTDOWN_FORCE_OTHERS, SHTDN_REASON_FLAG_PLANNED);
            else
            {
                dil::log_info("winzee", "apps: other users are signed in: not %s", restart ? "restarted" : "shut down");
                r = ERROR_SUCCESS;
            }
        }
        if (r != ERROR_SUCCESS)
            dil::log_warning("winzee", "apps: InitiateShutdown failed (%lu)", (unsigned long)r);
        if (SUCCEEDED(co))
            ::CoUninitialize();
    }, work::Lasting);
}

// ---- Sleep on a Modern Standby machine (AoAc)
//
// Such a machine has no S1-S3 sleep for SetSuspendState to enter: it goes to
// standby as its displays go off. Two things Windows' own Sleep does are done
// here as well:
// - the session locked first, when the user's settings ask for sign-in on
//   waking -- the displays merely going off did not lock it;
// - the displays turned off through a window of winzee's own, not by posting
//   WM_SYSCOMMAND to every top-level window on the desktop.

// winnt.h's NO_SUBGROUP_GUID and GUID_LOCK_CONSOLE_ON_WAKE (CONSOLELOCK),
// spelled out: the header defines them only with INITGUID.
const GUID kNoSubgroup        = { 0xfea3413e, 0x7e05, 0x4911, { 0x9a, 0x71, 0x70, 0x03, 0x31, 0xf1, 0xc2, 0x94 } };
const GUID kLockConsoleOnWake = { 0x0e796bdb, 0x100d, 0x47d6, { 0xa2, 0xd5, 0xf7, 0xd2, 0xda, 0xa5, 0x1f, 0x51 } };

// Whether waking from sleep asks for sign-in at once: Sign-in options' "If
// you've been away" (DelayLockInterval, seconds; absent or 0 "every time",
// a delay or "never" otherwise -- Windows' own timer then decides), then the
// power plan's "require a password on wakeup" for the power source in use.
bool lock_before_sleep()
{
    DWORD delay = 0, size = sizeof delay;
    if (::RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"DelayLockInterval", RRF_RT_REG_DWORD, nullptr,
                       &delay, &size) == ERROR_SUCCESS &&
        delay != 0)
        return false;
    GUID* scheme = nullptr;
    if (::PowerGetActiveScheme(nullptr, &scheme) != ERROR_SUCCESS || !scheme)
        return true;   // not known: as Windows' default, sign-in required
    SYSTEM_POWER_STATUS ps{};
    const bool on_battery = ::GetSystemPowerStatus(&ps) && ps.ACLineStatus == 0;
    DWORD      value      = 1;
    const DWORD r = on_battery ? ::PowerReadDCValueIndex(nullptr, scheme, &kNoSubgroup, &kLockConsoleOnWake, &value)
                               : ::PowerReadACValueIndex(nullptr, scheme, &kNoSubgroup, &kLockConsoleOnWake, &value);
    ::LocalFree(scheme);
    return r != ERROR_SUCCESS || value != 0;
}

// The displays off, by a hidden window of this thread's: DefWindowProc does
// SC_MONITORPOWER for any window, sent here and answered at once.
void displays_off()
{
    WNDCLASSW wc{};
    wc.lpfnWndProc   = &::DefWindowProcW;
    wc.hInstance     = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = L"winzee.sleep";
    ::RegisterClassW(&wc);   // there already (a second Sleep): fine
    HWND w = ::CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                               wc.hInstance, nullptr);
    if (!w)
    {
        dil::log_warning("winzee", "apps: no window to turn the displays off with (%lu)", ::GetLastError());
        return;
    }
    ::SendMessageW(w, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
    ::DestroyWindow(w);
}

} // namespace
