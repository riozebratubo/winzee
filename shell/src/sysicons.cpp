// See sysicons.h.
#include "src/sysicons.h"
#include "src/work.h"
#include "src/tr.h"

#include "api_clock.dil.h"
#include "globals.dil.h"
#include "src/shell_open.h"
#include "src/store.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <thread>

namespace wz {
namespace sysicons {

namespace {

std::function<void()> g_changed;

void changed()
{
    if (g_changed)
        g_changed();
}

// One Segoe Fluent Icons glyph as UTF-8.
std::string glyph(wchar_t code) { return store::narrow(std::wstring(1, code)); }

// ---- The volume

Volume                g_volume;
IMMDeviceEnumerator*  g_devices  = nullptr;
IAudioEndpointVolume* g_endpoint = nullptr;
std::wstring          g_device_id;   // the device followed (its endpoint ID), "" none
std::atomic<bool>     g_read_due{ false };     // a level change waiting for the frame thread
std::atomic<bool>     g_rebind_due{ false };   // another default device, the same

void read_volume(bool force = false);
void bind_volume();
bool is_render(const std::wstring& id);

// PKEY_Device_FriendlyName ("Speakers (Realtek(R) Audio)"), spelled out: the
// header that names it needs INITGUID in one translation unit.
const PROPERTYKEY kDeviceFriendlyName = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } },
                                          14 };

// Windows' audio API calls these on its own threads: each only asks the
// frame thread to look (once, however many came).
struct Watch final : IMMNotificationClient, IAudioEndpointVolumeCallback
{
    // Static: no count kept.
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (!out)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient))
            *out = static_cast<IMMNotificationClient*>(this);
        else if (riid == __uuidof(IAudioEndpointVolumeCallback))
            *out = static_cast<IAudioEndpointVolumeCallback*>(this);
        else
        {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        return S_OK;
    }

    // The level or mute changed (this app's or anyone's: the volume keys,
    // Quick Settings, the wheel over winzee's icon).
    HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA) override
    {
        if (!g_read_due.exchange(true))
            dil::post([] {
                g_read_due = false;
                read_volume();
            });
        return S_OK;
    }

    static void rebind()
    {
        if (!g_rebind_due.exchange(true))
            dil::post([] {
                g_rebind_due = false;
                bind_volume();
            });
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
    {
        if (flow == eRender && role == eMultimedia)
            rebind();
        return S_OK;
    }
    // The last playback device unplugged, or the first plugged in. Told of
    // every device, microphones too: which kind it is is asked on the frame
    // thread (g_devices is its), and only a playback one rebinds.
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR id, DWORD) override
    {
        if (!id)
            return S_OK;
        dil::post([id = std::wstring(id)] {
            if (is_render(id))
                rebind();
        });
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    // The device followed renamed (Sound settings' Rename): its name read
    // again. The tip kept the old name until the default device next changed.
    // Only its friendly name, only that device: this
    // is told of every property of every device.
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR id, const PROPERTYKEY key) override
    {
        if (!id || key.pid != kDeviceFriendlyName.pid || key.fmtid != kDeviceFriendlyName.fmtid)
            return S_OK;
        dil::post([id = std::wstring(id)] {
            if (!g_device_id.empty() && _wcsicmp(id.c_str(), g_device_id.c_str()) == 0)
                rebind();
        });
        return S_OK;
    }
};
Watch g_watch;

// `force`: told even when nothing read differs (bind_volume: another device).
void read_volume(bool force)
{
    Volume v;
    v.device = g_volume.device;
    if (g_endpoint)
    {
        float level = 0;
        BOOL  mute  = FALSE;
        if (SUCCEEDED(g_endpoint->GetMasterVolumeLevelScalar(&level)) && SUCCEEDED(g_endpoint->GetMute(&mute)))
        {
            v.valid   = true;
            v.percent = std::clamp((int)std::lround(level * 100.0f), 0, 100);
            v.muted   = mute != FALSE;
        }
    }
    if (!force && v.valid == g_volume.valid && v.percent == g_volume.percent && v.muted == g_volume.muted &&
        v.device == g_volume.device)
        return;
    g_volume = std::move(v);
    changed();
}

// The default playback device, as it is now: its level watched, its name read.
void bind_volume()
{
    if (g_endpoint)
    {
        g_endpoint->UnregisterControlChangeNotify(&g_watch);
        g_endpoint->Release();
        g_endpoint = nullptr;
    }
    g_volume.device.clear();
    g_device_id.clear();
    IMMDevice* device = nullptr;
    if (g_devices && SUCCEEDED(g_devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &device)) && device)
    {
        LPWSTR id = nullptr;
        if (SUCCEEDED(device->GetId(&id)) && id)
        {
            g_device_id = id;
            ::CoTaskMemFree(id);
        }
        if (SUCCEEDED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                       reinterpret_cast<void**>(&g_endpoint))) && g_endpoint)
            g_endpoint->RegisterControlChangeNotify(&g_watch);
        IPropertyStore* props = nullptr;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &props)) && props)
        {
            PROPVARIANT name;
            PropVariantInit(&name);
            if (SUCCEEDED(props->GetValue(kDeviceFriendlyName, &name)) && name.vt == VT_LPWSTR && name.pwszVal)
                g_volume.device = store::narrow(name.pwszVal);
            PropVariantClear(&name);
            props->Release();
        }
        device->Release();
    }
    // Said when the device followed is another than the last one said: every
    // playback device's state change (a wake, the displays' own audio coming
    // and going) binds again, mostly to the same one -- 369 lines of
    // shell.log, nearly all the same device.
    {
        static std::wstring s_said;
        static bool         s_any = false;
        const std::wstring  now   = g_endpoint ? g_device_id : std::wstring();
        if (!s_any || now != s_said)
            dil::log_info("winzee", "volume: following %s", g_endpoint ? g_volume.device.c_str() : "no playback device");
        s_any  = true;
        s_said = now;
    }
    // Read afresh, and told even when the numbers happen to be the same (the
    // name is another). Flipping `valid` to force it missed the last device
    // unplugged at 0%: flipped to false, it then read the same.
    read_volume(true);
}

// A playback device (eRender), not a microphone. Unknown (gone already):
// taken as one, to be read again.
bool is_render(const std::wstring& id)
{
    if (!g_devices)
        return false;
    IMMDevice* device = nullptr;
    if (FAILED(g_devices->GetDevice(id.c_str(), &device)) || !device)
        return true;
    bool       render   = true;
    IMMEndpoint* endpoint = nullptr;
    if (SUCCEEDED(device->QueryInterface(__uuidof(IMMEndpoint), reinterpret_cast<void**>(&endpoint))) && endpoint)
    {
        EDataFlow flow = eRender;
        if (SUCCEEDED(endpoint->GetDataFlow(&flow)))
            render = flow == eRender;
        endpoint->Release();
    }
    device->Release();
    return render;
}

void start_volume()
{
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // the frame thread's, if not yet
    if (FAILED(::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&g_devices))) ||
        !g_devices)
    {
        dil::log_warning("winzee", "volume: no audio device enumerator");
        return;
    }
    g_devices->RegisterEndpointNotificationCallback(&g_watch);
    bind_volume();
}

// ---- The battery

Battery g_battery;
HWND    g_power_wnd = nullptr;

// The power settings whose changes are asked for (winnt.h's GUID_ACDC_POWER_SOURCE,
// GUID_BATTERY_PERCENTAGE_REMAINING and GUID_POWER_SAVING_STATUS, spelled out).
const GUID kAcDcPowerSource   = { 0x5d3e9a59, 0xe9d5, 0x4b00, { 0xa6, 0xbd, 0xff, 0x34, 0xff, 0x51, 0x65, 0x48 } };
const GUID kBatteryPercentage = { 0xa7ad8041, 0xb45a, 0x4cae, { 0x87, 0xa3, 0xee, 0xcb, 0xb4, 0x68, 0xa9, 0xe1 } };
const GUID kPowerSavingStatus = { 0xe00958c0, 0xc213, 0x4ace, { 0xac, 0x77, 0xfe, 0xcc, 0xed, 0x2e, 0xee, 0xa5 } };

void read_battery()
{
    Battery          b;
    SYSTEM_POWER_STATUS st{};
    if (::GetSystemPowerStatus(&st) && !(st.BatteryFlag & 128) && st.BatteryFlag != 255)   // 128: no system battery
    {
        b.present  = true;
        // 255: not known. Charging is its own flag (8): plugged in, a full
        // battery or one held at a charge limit is not charging, and was
        // said to be.
        b.known    = st.BatteryLifePercent != 255;
        b.percent  = b.known ? std::clamp((int)st.BatteryLifePercent, 0, 100) : 0;
        b.plugged  = st.ACLineStatus == 1;
        b.charging = b.plugged && (st.BatteryFlag & 8) != 0;
        b.saver    = (st.SystemStatusFlag & 1) != 0;
    }
    if (b.present == g_battery.present && b.percent == g_battery.percent && b.known == g_battery.known &&
        b.plugged == g_battery.plugged && b.charging == g_battery.charging && b.saver == g_battery.saver)
        return;
    g_battery = b;
    changed();
}

LRESULT CALLBACK power_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    // The settings asked for below, and Windows' own "power status changed":
    // the battery starting or ending its charge moves neither the percentage
    // nor the power source, so "charging" stood until the next percent.
    if (msg == WM_POWERBROADCAST &&
        (wp == PBT_POWERSETTINGCHANGE || wp == PBT_APMPOWERSTATUSCHANGE || wp == PBT_APMRESUMEAUTOMATIC))
    {
        read_battery();
        return TRUE;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

void start_battery()
{
    WNDCLASSW wc{};
    wc.lpfnWndProc   = &power_proc;
    wc.hInstance     = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = L"winzee.power";
    ::RegisterClassW(&wc);
    // A real top-level window, never shown: a message-only one hears no
    // broadcast (PBT_APMPOWERSTATUSCHANGE is one).
    g_power_wnd = ::CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                    wc.hInstance, nullptr);
    if (g_power_wnd)
        for (const GUID* g : { &kAcDcPowerSource, &kBatteryPercentage, &kPowerSavingStatus })
            if (!::RegisterPowerSettingNotification(g_power_wnd, g, DEVICE_NOTIFY_WINDOW_HANDLE))
                dil::log_warning("winzee", "battery: no power notification (%lu)", ::GetLastError());
    read_battery();
    dil::log_info("winzee", "battery: %s", g_battery.present ? "present" : "none");
}

// ---- Do not disturb (WNF)

// WNF_SHEL_QUIETHOURS_ACTIVE_PROFILE_CHANGED: a DWORD, 0 off, 1 priority
// only, 2 alarms only (read on this machine).
constexpr ULONG64 kQuietHoursState = 0x0D83063EA3BF1C75ull;

using WnfCallback  = LONG(NTAPI*)(ULONG64 name, ULONG stamp, void* type, void* context, const void* data, ULONG size);
using WnfSubscribe = LONG(NTAPI*)(void** subscription, ULONG64 name, ULONG stamp, WnfCallback callback, void* context,
                                  void* type, ULONG group, ULONG unknown);

// ---- Why do not disturb turns on
//
// shell.log had it flip between off and profile 2 ("alarms only", what
// Windows' automatic rules set: a full-screen app, a game, a duplicated
// display) 650 times in 10 days, at times every few seconds. Whether a
// window of winzee's, or the cloaked taskbar, makes Windows think a
// full-screen app is up -- muting the user's notifications -- is not known.
// With WZ_DND_DIAGNOSTICS each change is logged with the window in front
// then: its class, its program, whether it is the shell's own, its rect
// against its monitor's (covers: all of it), maximized, and what
// SHQueryUserNotificationState says. Once the cause is known, 0 logs only
// the first state (each change was a line, ~13% of shell.log).
#ifndef WZ_DND_DIAGNOSTICS
#define WZ_DND_DIAGNOSTICS 0
#endif

#if WZ_DND_DIAGNOSTICS
std::string front_facts()
{
    const HWND fg = ::GetForegroundWindow();
    if (!fg)
        return "nothing in front";
    wchar_t cls[96] = {};
    ::GetClassNameW(fg, cls, 96);
    DWORD pid = 0;
    ::GetWindowThreadProcessId(fg, &pid);
    wchar_t exe[MAX_PATH] = L"?";
    if (HANDLE p = pid ? ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr)
    {
        DWORD n = MAX_PATH;
        if (!::QueryFullProcessImageNameW(p, 0, exe, &n))
            wcscpy_s(exe, L"?");
        ::CloseHandle(p);
    }
    RECT        wr{};
    ::GetWindowRect(fg, &wr);
    MONITORINFO mi{ sizeof mi };
    ::GetMonitorInfoW(::MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& m      = mi.rcMonitor;
    const bool  covers = wr.left <= m.left && wr.top <= m.top && wr.right >= m.right && wr.bottom >= m.bottom;
    QUERY_USER_NOTIFICATION_STATE quns{};
    const int   state  = SUCCEEDED(::SHQueryUserNotificationState(&quns)) ? (int)quns : -1;
    char        line[700];
    _snprintf_s(line, _TRUNCATE,
                "in front %p (%ls) of %ls%s, (%ld,%ld)-(%ld,%ld) on monitor (%ld,%ld)-(%ld,%ld)%s%s; "
                "notification state %d",
                (void*)fg, cls, exe, pid == ::GetCurrentProcessId() ? " [winzee's own]" : "", wr.left, wr.top,
                wr.right, wr.bottom, m.left, m.top, m.right, m.bottom, covers ? ", covers it" : "",
                ::IsZoomed(fg) ? ", maximized" : "", state);
    return line;
}
#endif

// On one of ntdll's own threads: with the state as it is when subscribing
// (stamp 0), then on each change.
LONG NTAPI on_quiet_hours(ULONG64, ULONG, void*, void*, const void* data, ULONG size)
{
    DWORD profile = 0;
    if (data && size >= sizeof profile)
        memcpy(&profile, data, sizeof profile);
    dil::post([profile] {
        const bool  on    = profile != 0;
        static bool first = true;   // the first answer is logged whatever it says: the state is followed
        if (ui::Clock::quietHours() != on || first)
        {
#if WZ_DND_DIAGNOSTICS
            dil::log_info("winzee", "do not disturb: %s (profile %lu); %s", on ? "on" : "off", profile,
                          front_facts().c_str());
#else
            if (first)
                dil::log_info("winzee", "do not disturb: %s (profile %lu)", on ? "on" : "off", profile);
#endif
            first = false;
            ui::Clock::set_quietHours(on);
        }
    });
    return 0;
}

void start_quiet_hours()
{
    auto subscribe = reinterpret_cast<WnfSubscribe>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "RtlSubscribeWnfStateChangeNotification"));
    static void* subscription = nullptr;
    const LONG   st = subscribe ? subscribe(&subscription, kQuietHoursState, 0, &on_quiet_hours, nullptr, nullptr, 0, 0)
                                : -1;
    if (st < 0)
        dil::log_info("winzee", "do not disturb: not followed here (0x%08lX)", (unsigned long)st);
}

// ---- Windows Security (the Security Center, wscapi.dll)

Security g_security;
bool     g_security_asking = false;   // a worker is asking
bool     g_security_again  = false;   // ...and it changed meanwhile: asked once more after

// wscapi.h's WSC_SECURITY_PROVIDER flags and WSC_SECURITY_PROVIDER_HEALTH
// (0 good, 1 not monitored, 2 poor, 3 snoozed), spelled out: the DLL is looked
// up, not linked -- a Windows without it shows no icon.
constexpr DWORD kWscFirewall = 0x1, kWscAntivirus = 0x4, kWscUac = 0x20, kWscService = 0x40;
using WscHealth   = HRESULT(WINAPI*)(DWORD providers, int* health);
using WscRegister = HRESULT(WINAPI*)(LPVOID reserved, PHANDLE registration, LPTHREAD_START_ROUTINE callback,
                                     PVOID context);

HMODULE wsc_dll()
{
    static const HMODULE dll = ::LoadLibraryExW(L"wscapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return dll;
}

// Asked on a worker (each answer is a call to the Security Center's service),
// one at a time; the worst of the four is what the icon shows.
void read_security()
{
    if (g_security_asking)
    {
        g_security_again = true;
        return;
    }
    g_security_asking = true;
    const bool ran = work::run("sysicons: security state", [] {
        Security        s;
        const WscHealth health =
            wsc_dll() ? reinterpret_cast<WscHealth>(::GetProcAddress(wsc_dll(), "WscGetSecurityProviderHealth")) : nullptr;
        if (health)
        {
            struct Part
            {
                DWORD       provider;
                const char* name;
            };
            static const Part kParts[] = { { kWscAntivirus, WZ_TR_NOOP("Virus protection") },
                                           { kWscFirewall, WZ_TR_NOOP("Firewall") },
                                           { kWscUac, WZ_TR_NOOP("User Account Control") },
                                           { kWscService, WZ_TR_NOOP("The Security Center service") } };
            for (const Part& p : kParts)
            {
                int h = 0;
                if (health(p.provider, &h) != S_OK)   // S_FALSE: the Security Center is not running
                    continue;
                s.known         = true;
                const int level = h == 2 ? 2 : (h == 1 || h == 3) ? 1 : 0;
                if (level > s.level)
                {
                    s.level = level;
                    s.what  = p.name;
                }
            }
        }
        dil::post([s] {
            g_security_asking = false;
            if (s.known != g_security.known || s.level != g_security.level || s.what != g_security.what)
            {
                dil::log_info("winzee", "security: %s%s",
                              !s.known ? "not known" : s.level == 0 ? "good" : s.level == 1 ? "not watched: " : "needs attention: ",
                              s.level ? s.what.c_str() : "");
                g_security = s;
                changed();
            }
            if (g_security_again)
            {
                g_security_again = false;
                read_security();
            }
        });
    });
    // Not started (no thread to be had): free to be asked again.
    if (!ran)
        g_security_asking = false;
}

// On a thread of Windows' pool, each time the Security Center's word changes.
DWORD WINAPI on_security_changed(LPVOID)
{
    dil::post([] { read_security(); });
    return 0;
}

void start_security()
{
    const WscRegister reg =
        wsc_dll() ? reinterpret_cast<WscRegister>(::GetProcAddress(wsc_dll(), "WscRegisterForChanges")) : nullptr;
    static HANDLE registration = nullptr;
    const HRESULT hr           = reg ? reg(nullptr, &registration, &on_security_changed, nullptr) : E_NOTIMPL;
    if (FAILED(hr))
        dil::log_info("winzee", "security: changes not followed here (0x%08lX)", (unsigned long)hr);
    read_security();
}

// ---- Updates waiting for a restart (Windows Update's own marks)

bool g_updates = false;

// Windows Update has updates a restart will finish installing: its
// Orchestrator's ShutdownFlyoutOptions, or Auto Update\RebootRequired -- what
// the power menus' "Update and restart" goes by (apps.cpp updates_pending,
// which says why not the servicing stack's RebootPending). Read here too,
// not asked of apps.cpp: this file stands on its own.
constexpr wchar_t kOrchestratorKey[] = L"SOFTWARE\\Microsoft\\WindowsUpdate\\Orchestrator";
constexpr wchar_t kAutoUpdateKey[]   = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\WindowsUpdate\\Auto Update";

void read_updates()
{
    bool  waiting = false;
    DWORD options = 0, size = sizeof options;
    if (::RegGetValueW(HKEY_LOCAL_MACHINE, kOrchestratorKey, L"ShutdownFlyoutOptions", RRF_RT_REG_DWORD, nullptr,
                       &options, &size) == ERROR_SUCCESS &&
        options != 0)
        waiting = true;
    HKEY key = nullptr;
    if (!waiting && ::RegOpenKeyExW(HKEY_LOCAL_MACHINE, (std::wstring(kAutoUpdateKey) + L"\\RebootRequired").c_str(), 0,
                                    KEY_READ, &key) == ERROR_SUCCESS)
    {
        ::RegCloseKey(key);
        waiting = true;
    }
    if (waiting == g_updates)
        return;
    g_updates = waiting;
    dil::log_info("winzee", "updates: %s", waiting ? "waiting for a restart" : "none waiting");
    changed();
}

// The two keys' own change notices, waited for on a thread of its own for the
// life of the shell: a value set under the Orchestrator's key, a subkey made
// or removed under Auto Update's (RebootRequired). Each is asked for again
// only once it has fired.
void start_updates()
{
    read_updates();
    work::run("sysicons: watch for updates", [] {
        HKEY   keys[2]   = { nullptr, nullptr };
        HANDLE events[2] = { ::CreateEventW(nullptr, FALSE, FALSE, nullptr), ::CreateEventW(nullptr, FALSE, FALSE, nullptr) };
        bool   armed[2]  = { false, false };
        ::RegOpenKeyExW(HKEY_LOCAL_MACHINE, kOrchestratorKey, 0, KEY_NOTIFY, &keys[0]);
        ::RegOpenKeyExW(HKEY_LOCAL_MACHINE, kAutoUpdateKey, 0, KEY_NOTIFY, &keys[1]);
        const DWORD what[2] = { REG_NOTIFY_CHANGE_LAST_SET, REG_NOTIFY_CHANGE_NAME };
        // The keys and events let go as the watch ends (they were left open).
        auto let_go = [&] {
            for (int i = 0; i < 2; ++i)
            {
                if (keys[i])
                    ::RegCloseKey(keys[i]);
                if (events[i])
                    ::CloseHandle(events[i]);
            }
        };
        // Read once the watch is set (again), never before: a key changed
        // between the read and the watch told nobody, at the start and after
        // each change.
        for (;;)
        {
            HANDLE waits[2];
            int    which[2];
            DWORD  n = 0;
            for (int i = 0; i < 2; ++i)
            {
                if (keys[i] && events[i] && !armed[i])
                    armed[i] = ::RegNotifyChangeKeyValue(keys[i], FALSE, what[i], events[i], TRUE) == ERROR_SUCCESS;
                if (armed[i])
                {
                    which[n]   = i;
                    waits[n++] = events[i];
                }
            }
            if (!n)
            {
                dil::log_info("winzee", "updates: changes not followed here (neither key can be watched)");
                let_go();
                return;
            }
            dil::post([] { read_updates(); });
            const DWORD r = ::WaitForMultipleObjects(n, waits, FALSE, INFINITE);
            if (r >= WAIT_OBJECT_0 + n)
            {
                // Said, as the apps' watch says its own end: "updates waiting"
                // stopped following without a word.
                dil::log_warning("winzee", "updates: the watch stopped (wait %lu, error %lu)", r, ::GetLastError());
                let_go();
                return;
            }
            armed[which[r - WAIT_OBJECT_0]] = false;
        }
    }, work::Lasting);
}

// A page of Windows' own opened, off the frame thread (shell_open.h).
void open_uri(const wchar_t* uri) { shell_open(uri); }

} // namespace

void start(std::function<void()> on_change)
{
    g_changed = std::move(on_change);
    start_volume();
    start_battery();
    start_quiet_hours();
    start_security();
    start_updates();
}

const Security& security() { return g_security; }

std::string security_glyph() { return glyph(0xEA18); }   // Shield

std::string security_tip()
{
    if (g_security.level == 0)
        return tr("Windows Security: no actions needed");
    const std::string what = tr(g_security.what.c_str());
    return g_security.level == 1 ? tr_args("Windows Security: %1 is not watched", { what })
                                 : tr_args("Windows Security: %1 needs attention", { what });
}

void open_security() { open_uri(L"windowsdefender:"); }

bool updates_waiting() { return g_updates; }

std::string updates_glyph() { return glyph(0xE777); }   // UpdateRestore

std::string updates_tip() { return tr("Windows Update: restart to finish installing updates"); }

void open_windows_update() { open_uri(L"ms-settings:windowsupdate"); }

const Volume&  volume() { return g_volume; }
const Battery& battery() { return g_battery; }

// Glyphs checked by eye.
std::string volume_glyph()
{
    if (g_volume.muted)
        return glyph(0xE74F);   // Mute
    const int p = g_volume.percent;
    return glyph(p == 0 ? 0xE992 : p < 34 ? 0xE993 : p < 67 ? 0xE994 : 0xE995);   // Volume0..Volume3
}

void step_volume(int notches)
{
    if (!g_endpoint || !notches)
        return;
    // Up, with the sound muted: on again, as the keyboard's volume key does.
    // The level rose unheard, and the icon (its cross) showed nothing of it.
    if (notches > 0 && g_volume.muted)
        g_endpoint->SetMute(FALSE, nullptr);
    for (int n = std::min(std::abs(notches), 10); n > 0; --n)
        notches > 0 ? g_endpoint->VolumeStepUp(nullptr) : g_endpoint->VolumeStepDown(nullptr);
}

std::string volume_back_glyph()
{
    return g_volume.muted ? std::string() : glyph(0xE995);   // Volume3, faint behind
}

std::string volume_tip()
{
    const std::string name = g_volume.device.empty() ? tr("Volume") : g_volume.device;
    return g_volume.muted ? tr_args("%1: muted", { name })
                          : tr_args("%1: %2%", { name, std::to_string(g_volume.percent) });
}

std::string battery_glyph()
{
    // Not known how full: drawn full, not as an empty battery.
    const int tenth = g_battery.known ? std::clamp((g_battery.percent + 5) / 10, 0, 10) : 10;
    // Battery0..9 E850.., Battery10 E83F; BatteryCharging0..8 E85A.., 9 E83E,
    // 10 EA93; BatterySaver0..8 E863.., 9 EA94, 10 EA95. The charging set
    // (a plug on the battery) for any battery on mains, charging or not.
    if (g_battery.plugged)
        return glyph(tenth <= 8 ? (wchar_t)(0xE85A + tenth) : tenth == 9 ? 0xE83E : 0xEA93);
    if (g_battery.saver)
        return glyph(tenth <= 8 ? (wchar_t)(0xE863 + tenth) : tenth == 9 ? 0xEA94 : 0xEA95);
    return glyph(tenth <= 9 ? (wchar_t)(0xE850 + tenth) : 0xE83F);
}

std::string battery_tip()
{
    if (!g_battery.known)
        return g_battery.plugged ? tr("Battery: plugged in") : tr("Battery");
    const std::string pct = std::to_string(g_battery.percent);
    if (g_battery.charging)
        return tr_args("Battery: %1%, charging", { pct });
    if (g_battery.plugged)
        return tr_args("Battery: %1%, plugged in", { pct });
    if (g_battery.saver)
        return tr_args("Battery: %1%, battery saver on", { pct });
    return tr_args("Battery: %1%", { pct });
}

void open_power_settings() { open_uri(L"ms-settings:powersleep"); }   // off the frame thread, as the others

} // namespace sysicons
} // namespace wz
