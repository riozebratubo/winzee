// winzee_loader.dll — COM bootstrap that Explorer loads as a drive folder
// extension (Drive\shellex\FolderExtensions, include/winzee/registry.h;
// the ShellServiceObject registration is long gone).
//
// DllMain gates on explorer.exe so the DLL silently fails in any other process.
// DllGetClassObject returns a class factory that creates a minimal
// IOleCommandTarget, which is all Explorer asks of the object.
// The real work (loading winzee.dll, calling WzStartup) happens as a side
// effect of the first CreateInstance call.

#include "winzee/common.h"
#include "winzee/ipc.h"   // kRegShellPath, kRegLaunchShell
#include <olectl.h>
#include <docobj.h>
#include <cstdio>   // swprintf_s, _snprintf_s
#include <cstring>  // strlen
#include <cwchar>   // wcscat_s
#include <new>

static HMODULE g_hModule    = nullptr;
static bool    g_isExplorer = false;
// Live objects (factories and command targets) plus LockServer locks: the
// loader may be unloaded (DllCanUnloadNow) only at zero. Counted per object,
// in its constructor and destructor -- not per AddRef/Release, which left the
// count one lower for each factory (its first reference went uncounted) and
// let COM unload the loader under a command target Explorer still held.
static LONG    g_refCount   = 0;
static LONG    g_injectedOnce = 0;   // InjectOnce has run in this process

// A line in the shell's log (%LOCALAPPDATA%\winzee\shell.log, the format
// shell/src/log_file.cpp writes), for what the loader decides while no shell
// runs to say it: the crash guard keeping winzee out was an OutputDebugString
// alone, and winzee simply never came back. ASCII text.
static void ShellLogLine(const char* text)
{
    wchar_t dir[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    if (!n || n >= MAX_PATH - 20)
        return;
    wcscat_s(dir, L"\\winzee");
    CreateDirectoryW(dir, nullptr);   // there already: fine
    wcscat_s(dir, L"\\shell.log");
    HANDLE f = CreateFileW(dir, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    // Bounded by the buffer (wsprintfA goes by its own 1024, not by `line`):
    // a text too long for it is cut, its line still ended.
    char line[400];
    int  len = _snprintf_s(line, sizeof line - 2, _TRUNCATE, "%04u-%02u-%02u %02u:%02u:%02u.%03u WARN winzee: loader: %s",
                           t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, text);
    if (len < 0)
        len = static_cast<int>(strlen(line));
    line[len++] = '\r';
    line[len++] = '\n';
    DWORD wrote = 0;
    WriteFile(f, line, static_cast<DWORD>(len), &wrote, nullptr);
    CloseHandle(f);
}

// Whether `what` has not been said yet by any loader in this Explorer. COM
// unloads this loader when it is unused (DllCanUnloadNow) and loads it again
// as the drive folder extensions are next asked for (This PC opened), which
// resets every static: the crash guard's shell.log line came again at each
// reload. A named mutex of this process's, its handle
// kept open (never closed: it ends with Explorer), outlives the loader.
static bool FirstTimeInThisExplorer(const wchar_t* what)
{
    wchar_t name[96];
    swprintf_s(name, L"Local\\winzee.loader.%s.%lu", what, GetCurrentProcessId());
    HANDLE m = CreateMutexW(nullptr, FALSE, name);
    if (!m)
        return true;   // not known: said rather than lost
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(m);   // the first one's handle keeps it
        return false;
    }
    return true;   // kept open on purpose
}

// ---------------------------------------------------------------------------
// Minimal IOleCommandTarget — does nothing, just keeps the SSO alive.
// ---------------------------------------------------------------------------

class WzCommandTarget : public IOleCommandTarget
{
    LONG m_ref = 1;
public:
    WzCommandTarget() { InterlockedIncrement(&g_refCount); }
    ~WzCommandTarget() { InterlockedDecrement(&g_refCount); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IOleCommandTarget) {
            *ppv = static_cast<IOleCommandTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override  { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override
    {
        LONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP QueryStatus(const GUID*, ULONG, OLECMD[], OLECMDTEXT*) override
    {
        return E_NOTIMPL;
    }
    STDMETHODIMP Exec(const GUID*, DWORD, DWORD, VARIANT*, VARIANT*) override
    {
        return S_OK;
    }
};

// ---------------------------------------------------------------------------
// Class factory — creates the IOleCommandTarget and triggers injection.
// ---------------------------------------------------------------------------

class WzClassFactory : public IClassFactory
{
    LONG m_ref = 1;
    bool m_injected = false;

public:
    WzClassFactory() { InterlockedIncrement(&g_refCount); }
    ~WzClassFactory() { InterlockedDecrement(&g_refCount); }

private:

    void InjectOnce()
    {
        if (m_injected) return;
        m_injected = true;
        // Once per process, not per factory: Explorer makes a new factory each
        // time it enumerates the drive folder extensions (opening This PC...),
        // and each one counting a boot tripped the crash guard on a healthy
        // Explorer.
        if (InterlockedExchange(&g_injectedOnce, 1) != 0) return;
        // This loader may have been unloaded and loaded again (DllCanUnloadNow),
        // which resets the flag above; winzee.dll is never unloaded.
        if (GetModuleHandleW(wz::kCoreDll)) return;

        // Kill switch.
        if (wz::ReadRegDword(wz::kRegDisabled, 0) != 0)
            return;

        // Only for a user Winzee was set up for. The loader is registered for
        // the whole machine (HKLM), the shell per user (ShellPath, written by
        // Setup and winzee_install into that user's HKCU): in the Explorer of
        // any other user of the PC winzee.dll went in all the same -- its
        // hooks, its keyboard hook, a boot counted -- and then found no shell
        // to start. Such a user gets Winzee by running Setup once. A shell
        // run by hand (LaunchShell set to 0, for development) needs no path.
        {
            DWORD      size      = 0;
            const bool has_shell = RegGetValueW(HKEY_CURRENT_USER, wz::kRegRoot, wz::kRegShellPath, RRF_RT_REG_SZ, nullptr,
                                                nullptr, &size) == ERROR_SUCCESS &&
                                   size > sizeof(wchar_t);
            if (!has_shell && wz::ReadRegDword(wz::kRegLaunchShell, 1) != 0) {
                OutputDebugStringW(L"[winzee] loader: no ShellPath for this user (Winzee is not set up for them), "
                                   L"staying out\n");
                return;
            }
        }

        // Only the Explorer that is the shell. Another explorer.exe -- one run
        // to open a folder, which hands it to the shell's and quits, or a
        // separate folder-window process -- loads this extension too: winzee
        // stays out of it (it hooked windows there, and counted a boot each
        // time, creeping toward the crash guard). The shell's desktop or
        // taskbar window already belonging to another process says this is
        // not the shell; with neither there yet, it is the shell starting.
        {
            const DWORD me = GetCurrentProcessId();
            const HWND shellWindows[] = { GetShellWindow(), FindWindowW(L"Shell_TrayWnd", nullptr) };
            for (HWND w : shellWindows) {
                DWORD pid = 0;
                if (w && GetWindowThreadProcessId(w, &pid) && pid != me) {
                    OutputDebugStringW(L"[winzee] loader: not the shell's Explorer, staying out\n");
                    return;
                }
            }
        }

        // Crash guard.
        DWORD boots = wz::ReadRegDword(wz::kRegBootCount, 0);
        if (boots >= wz::kCrashGuardLimit) {
            OutputDebugStringW(L"[winzee] Crash guard tripped — not loading\n");
            if (FirstTimeInThisExplorer(L"guard"))
                ShellLogLine("the crash guard keeps winzee out of Explorer: too many Explorer starts in a row ended "
                             "within a minute. \"winzee_install --reset-guard\" or a reinstall turns it on again.");
            return;
        }
        // One boot per Explorer: only winzee.dll resets the count, so with
        // winzee.dll failing to load, each reload of this loader in the same
        // Explorer (DllCanUnloadNow, then This PC opened) counted another
        // short start and could trip the guard on a healthy Explorer.
        if (FirstTimeInThisExplorer(L"boot"))
            wz::WriteRegDword(wz::kRegBootCount, boots + 1);

        DWORD flags = 0;
        if (!IsWindow(GetShellWindow()))
            flags |= wz::kStartupEarly;

        // Build the path to winzee.dll next to this loader.
        // Not read, cut short, or no room left for the name: nothing loaded
        // (wcscat_s on a full buffer ends Explorer, by its invalid-parameter
        // handler).
        wchar_t     path[MAX_PATH] = {};
        const DWORD got = GetModuleFileNameW(g_hModule, path, MAX_PATH);
        wchar_t* last_sep = got && got < MAX_PATH ? wcsrchr(path, L'\\') : nullptr;
        if (!last_sep || static_cast<size_t>(last_sep + 1 - path) + _countof(wz::kCoreDll) > static_cast<size_t>(MAX_PATH)) {
            OutputDebugStringW(L"[winzee] loader: its own path could not be read: winzee.dll not loaded\n");
            return;
        }
        *(last_sep + 1) = L'\0';
        wcscat_s(path, MAX_PATH, wz::kCoreDll);

        // Its own imports looked for beside it and in Windows' own folders
        // only, not along Explorer's whole search path (its current folder,
        // the PATH): a DLL of a planted name there would have been loaded into
        // the shell. winzee.dll links the CRT statically and imports system
        // DLLs alone (comctl32's side-by-side copy is found by its manifest).
        HMODULE hCore = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!hCore) {
            // In shell.log too, as the crash guard's: no shell is started to
            // say it, and Winzee was simply not there, with no trace of why.
            const DWORD err = GetLastError();
            OutputDebugStringW(L"[winzee] Failed to load winzee.dll\n");
            if (FirstTimeInThisExplorer(L"load")) {
                char text[96];
                sprintf_s(text, "winzee.dll could not be loaded into Explorer (error %lu): Winzee does not start.", err);
                ShellLogLine(text);
            }
            return;
        }

        auto startup = reinterpret_cast<wz::WzStartupFn>(
            GetProcAddress(hCore, wz::kCoreStartupExport));
        const HRESULT hr = startup ? startup(flags) : E_NOINTERFACE;
        if (FAILED(hr) && FirstTimeInThisExplorer(L"startup")) {
            char text[96];
            sprintf_s(text, "winzee.dll did not start in Explorer (0x%08lX): Winzee does not start.",
                      static_cast<unsigned long>(hr));
            ShellLogLine(text);
        }
    }

public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override
    {
        return InterlockedIncrement(&m_ref);
    }
    STDMETHODIMP_(ULONG) Release() override
    {
        LONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP CreateInstance(IUnknown* pOuter, REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (pOuter) return CLASS_E_NOAGGREGATION;

        InjectOnce();

        auto* obj = new(std::nothrow) WzCommandTarget();
        if (!obj) return E_OUTOFMEMORY;
        HRESULT hr = obj->QueryInterface(riid, ppv);
        obj->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL lock) override
    {
        if (lock)
            InterlockedIncrement(&g_refCount);
        else
            InterlockedDecrement(&g_refCount);
        return S_OK;
    }
};

// ---------------------------------------------------------------------------
// DLL entry points
// ---------------------------------------------------------------------------

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        g_isExplorer = (GetModuleHandleW(L"explorer.exe") != nullptr);
        if (!g_isExplorer)
            return FALSE;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv)
{
    // COM's contract, kept inside Explorer: a null out-pointer is an error to
    // the caller, not a write through null that ends the process.
    if (!ppv)
        return E_POINTER;
    *ppv = nullptr;
    if (!g_isExplorer)
        return CLASS_E_CLASSNOTAVAILABLE;

    if (rclsid != wz::CLSID_Winzee)
        return CLASS_E_CLASSNOTAVAILABLE;

    auto* factory = new(std::nothrow) WzClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllCanUnloadNow()
{
    return (g_refCount == 0) ? S_OK : S_FALSE;
}
