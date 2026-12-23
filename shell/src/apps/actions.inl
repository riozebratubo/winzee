// The menu's own picks: Explorer, Settings, the power choices, Run, the
// classic layout's places.
//
// A part of src/apps.cpp, included there inside namespace wz::apps: not a
// translation unit of its own. It sees what the parts before it declare
// (src/apps.cpp lists them in order).

void action(int what)
{
    close();
    // By name (api_apps.dil AppsAction): its numbers were written out again here.
    using A = ui::AppsAction;
    switch ((A)what)
    {
    case A::Explorer: pins::launch(windows_dir_path("explorer.exe"), g_screen); break;
    case A::WindowsSettings: pins::launch("ms-settings:", g_screen); break;
    case A::Run:   // Windows' own Run dialog, through the shell's automation object
        work::run("apps: Run dialog", [] {
            const HRESULT   co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            IShellDispatch* sd = nullptr;
            if (SUCCEEDED(::CoCreateInstance(CLSID_Shell, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sd))) && sd)
            {
                sd->FileRun();
                sd->Release();
            }
            if (SUCCEEDED(co))
                ::CoUninitialize();
        }, work::Lasting);
        break;
    case A::TaskManager: pins::launch(system_dir_path("Taskmgr.exe"), g_screen); break;
    // The classic menu's right column: places, opened as Windows 7's were.
    case A::Documents: pins::launch("shell:Personal", g_screen); break;
    case A::Pictures: pins::launch("shell:My Pictures", g_screen); break;
    case A::Music: pins::launch("shell:My Music", g_screen); break;
    case A::Downloads: pins::launch("shell:Downloads", g_screen); break;
    case A::RecentItems: pins::launch("shell:Recent", g_screen); break;
    case A::ThisPC: pins::launch("shell:MyComputerFolder", g_screen); break;
    case A::ControlPanel: pins::launch(system_dir_path("control.exe"), g_screen); break;
    // Said when Windows refuses (each of these, and Restart and Shut down
    // below): a pick that did nothing left no trace in shell.log.
    case A::Lock:
        if (!::LockWorkStation())
            dil::log_warning("winzee", "apps: Lock refused (%lu)", ::GetLastError());
        break;
    case A::SignOut:
        if (!::ExitWindowsEx(EWX_LOGOFF, SHTDN_REASON_FLAG_PLANNED))
            dil::log_warning("winzee", "apps: Sign out refused (%lu)", ::GetLastError());
        break;
    case A::Sleep:
        // On a thread of its own: the call returns only once the computer is
        // awake again. On the frame thread the menu's closing was not drawn
        // until then, and winzee.dll's records timed out on the way down.
        // A Modern Standby machine (AoAc): locked when its settings say so,
        // then its displays off (lock_before_sleep, displays_off).
        work::run("apps: sleep", [] {
            SYSTEM_POWER_CAPABILITIES caps{};
            const bool known   = ::GetPwrCapabilities(&caps) != FALSE;
            const bool standby = known && caps.AoAc && !caps.SystemS1 && !caps.SystemS2 && !caps.SystemS3;
            if (standby)
            {
                const bool lock = lock_before_sleep();
                dil::log_info("winzee", "apps: Sleep on a Modern Standby machine: %sthe displays turned off",
                              lock ? "locked, " : "");
                if (lock && !::LockWorkStation())
                    dil::log_warning("winzee", "apps: could not lock before Sleep (%lu)", ::GetLastError());
                displays_off();
                return;
            }
            // SetSuspendState needs the shutdown privilege enabled, as a
            // restart does: only Restart and Shut down enabled it, and a
            // Sleep picked first failed with error 1314.
            shutdown_privilege();
            if (!::SetSuspendState(FALSE, FALSE, FALSE))
                dil::log_warning("winzee", "apps: Sleep refused (%lu)", ::GetLastError());
        }, work::Lasting);
        break;
    case A::UpdateAndShutDown: shut_down_installing_updates(false); break;
    case A::UpdateAndRestart: shut_down_installing_updates(true); break;
    case A::Restart:
        shutdown_privilege();
        if (!::ExitWindowsEx(EWX_REBOOT, SHTDN_REASON_FLAG_PLANNED))
            dil::log_warning("winzee", "apps: Restart refused (%lu)", ::GetLastError());
        break;
    case A::ShutDown: {
        shutdown_privilege();
        // As Windows' Start shuts down: a hybrid shutdown while Fast Startup
        // is on (HiberbootEnabled), so the next start is the fast one; a full
        // one when it is off, or when the hybrid one is refused (no hibernation).
        DWORD      hiber = 0, size = sizeof hiber;
        const bool fast  = ::RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power",
                                          L"HiberbootEnabled", RRF_RT_REG_DWORD, nullptr, &hiber, &size) ==
                              ERROR_SUCCESS &&
                          hiber == 1;
#ifndef EWX_HYBRID_SHUTDOWN
#define EWX_HYBRID_SHUTDOWN 0x00400000
#endif
        if ((!fast || !::ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF | EWX_HYBRID_SHUTDOWN, SHTDN_REASON_FLAG_PLANNED)) &&
            !::ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF, SHTDN_REASON_FLAG_PLANNED))
            dil::log_warning("winzee", "apps: Shut down refused (%lu)", ::GetLastError());
        break;
    }
    default: break;
    }
}
