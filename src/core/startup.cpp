// WzStartup — called by the loader's DllGetClassObject once we're in Explorer.
//
// This is where winzee comes to life: read settings, install hooks, and begin
// drawing the replacement taskbar. After kStableAfterMs the crash guard's boot
// count is reset to 0, proving this build doesn't crash Explorer.

#include "winzee/common.h"
#include "hooks.h"
#include "link.h"
#include "taskbar.h"

extern HMODULE g_hModule;

static bool g_initialized = false;

extern "C" __declspec(dllexport)
HRESULT WINAPI WzStartup(DWORD flags)
{
    if (g_initialized)
        return S_OK;
    g_initialized = true;

    OutputDebugStringW(L"[winzee] WzStartup: injected into Explorer\n");

    if (flags & wz::kStartupEarly)
        OutputDebugStringW(L"[winzee] WzStartup: early load (shell window not yet created)\n");

    HRESULT hr = winzee::InstallHooks();
    if (FAILED(hr)) {
        OutputDebugStringW(L"[winzee] WzStartup: hook installation failed\n");
        return hr;
    }

    // Take the Windows taskbar over. Bars created from now on are
    // caught by the CreateWindowExW hook; this picks up the ones that already
    // exist. They are hidden only once winzee_shell's bars are up (the link).
    winzee::taskbar::AdoptExisting();

    // Start winzee_shell.exe, keep it alive, talk to it.
    winzee::link::Start();

    // After kStableAfterMs without a crash the link thread resets the boot
    // counter (a thread timer here needed this COM thread to pump messages).

    OutputDebugStringW(L"[winzee] WzStartup: hooks installed, winzee is live\n");
    return S_OK;
}
