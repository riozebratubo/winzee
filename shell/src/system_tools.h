// The system tools the apps menu's search finds besides the apps (Winzoo's
// SystemTools.cpp kSystemTools, appMenuSearchSystem): a name, what starts it
// (ShellExecute finds each in System32 or App Paths), and words it is known by.
#pragma once

#include "src/tr.h"

namespace wz {
namespace apps {

struct SystemTool
{
    const char* name;
    const char* command;
    const char* keywords;
};

inline constexpr SystemTool kSystemTools[] = {
    { WZ_TR_NOOP("Device Manager"),            "devmgmt.msc",   "device manager hardware drivers peripherals" },
    { WZ_TR_NOOP("Disk Management"),           "diskmgmt.msc",  "disk management partition format volume drive" },
    { WZ_TR_NOOP("Computer Management"),       "compmgmt.msc",  "computer management console" },
    { WZ_TR_NOOP("Services"),                  "services.msc",  "services background daemons" },
    { WZ_TR_NOOP("Event Viewer"),              "eventvwr.msc",  "event viewer logs" },
    { WZ_TR_NOOP("Task Scheduler"),            "taskschd.msc",  "task scheduler scheduled jobs" },
    { WZ_TR_NOOP("Performance Monitor"),       "perfmon.msc",   "performance monitor counters" },
    { WZ_TR_NOOP("Group Policy Editor"),       "gpedit.msc",    "group policy editor gpedit local" },
    { WZ_TR_NOOP("Local Users and Groups"),    "lusrmgr.msc",   "local users groups accounts" },
    { WZ_TR_NOOP("Local Security Policy"),     "secpol.msc",    "local security policy" },
    { WZ_TR_NOOP("Windows Defender Firewall (Advanced)"), "wf.msc", "firewall advanced security inbound outbound rules" },
    { WZ_TR_NOOP("Certificate Manager"),       "certmgr.msc",   "certificate manager certificates" },
    { WZ_TR_NOOP("Shared Folders"),            "fsmgmt.msc",    "shared folders shares" },
    { WZ_TR_NOOP("Programs and Features"),     "appwiz.cpl",    "programs features uninstall add remove software" },
    { WZ_TR_NOOP("Network Connections"),       "ncpa.cpl",      "network connections adapter ethernet wifi" },
    { WZ_TR_NOOP("System Properties"),         "sysdm.cpl",     "system properties advanced environment variables performance" },
    { WZ_TR_NOOP("Power Options"),             "powercfg.cpl",  "power options plan battery sleep" },
    { WZ_TR_NOOP("Sound"),                     "mmsys.cpl",     "sound audio playback recording devices" },
    { WZ_TR_NOOP("Mouse Properties"),          "main.cpl",      "mouse pointer buttons cursor" },
    { WZ_TR_NOOP("Date and Time"),             "timedate.cpl",  "date time clock timezone" },
    { WZ_TR_NOOP("Region"),                    "intl.cpl",      "region locale format language" },
    { WZ_TR_NOOP("Internet Options"),          "inetcpl.cpl",   "internet options proxy connections" },
    { WZ_TR_NOOP("Display (legacy)"),          "desk.cpl",      "display resolution screen" },
    { WZ_TR_NOOP("User Accounts"),             "netplwiz",      "user accounts netplwiz autologon" },
    { WZ_TR_NOOP("Registry Editor"),           "regedit",       "registry editor regedit" },
    { WZ_TR_NOOP("System Configuration"),      "msconfig",      "system configuration msconfig boot startup" },
    { WZ_TR_NOOP("System Information"),        "msinfo32",      "system information specs msinfo" },
    { WZ_TR_NOOP("Task Manager"),              "taskmgr",       "task manager processes performance" },
    { WZ_TR_NOOP("Resource Monitor"),          "resmon",        "resource monitor cpu memory disk network" },
    { WZ_TR_NOOP("DirectX Diagnostic Tool"),   "dxdiag",        "directx diagnostic dxdiag gpu" },
    { WZ_TR_NOOP("Disk Cleanup"),              "cleanmgr",      "disk cleanup free space temporary files" },
    { WZ_TR_NOOP("Command Prompt"),            "cmd.exe",       "command prompt cmd console terminal" },
    { WZ_TR_NOOP("Windows PowerShell"),        "powershell.exe","powershell shell terminal" },
    { WZ_TR_NOOP("Control Panel"),             "control.exe",   "control panel" },
    { WZ_TR_NOOP("On-Screen Keyboard"),        "osk",           "on screen keyboard osk accessibility" },
    { WZ_TR_NOOP("Character Map"),             "charmap",       "character map unicode symbols glyphs" },
    { WZ_TR_NOOP("Remote Desktop Connection"), "mstsc",         "remote desktop connection rdp mstsc" },
    { WZ_TR_NOOP("Snipping Tool"),             "snippingtool",  "snipping tool screenshot capture" },
};

} // namespace apps
} // namespace wz
