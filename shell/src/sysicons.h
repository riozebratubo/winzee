// What Windows 11 draws in its own taskbar and winzee's tray draws itself,
// each followed by the event Windows gives for it -- nothing here is looked
// at on a timer:
//   - the volume: the default playback device's level and mute, through
//     Windows' audio API (IAudioEndpointVolumeCallback for the level,
//     IMMNotificationClient for another default device). Windows' own volume
//     icon still comes to the tray (Explorer adds it as a notification icon);
//     with the setting ownVolumeIcon its picture is drawn from this, as glyphs
//     in the theme's colour, as the network icon is.
//   - the battery: Windows sends no notification icon for it. Its charge,
//     whether it is on mains and the battery saver come as power setting
//     notifications (RegisterPowerSettingNotification). No battery: no icon.
//   - do not disturb: no documented event. Windows publishes the state as a
//     WNF state (WNF_SHEL_QUIETHOURS_ACTIVE_PROFILE_CHANGED), which ntdll lets
//     a process subscribe to -- undocumented, and what other tools read. Not
//     there: the mark by the clock never shows.
//   - Windows Security: the health Windows' Security Center
//     reports for virus protection, the firewall, User Account Control and its
//     own service (WscGetSecurityProviderHealth, documented), asked again when
//     it says something changed (WscRegisterForChanges). Windows' own Security
//     icon is a notification icon of a program (SecurityHealthSystray.exe) that
//     may not be running; winzee's shows while that one is not in the tray.
//   - updates waiting: Windows Update's own marks for "a restart
//     will finish installing updates" (apps::updates_pending: the
//     Orchestrator's ShutdownFlyoutOptions, Auto Update\RebootRequired),
//     followed by the registry's own change notices on those two keys.
// Frame thread; the callbacks post to it.
#pragma once

#include <functional>
#include <string>

namespace wz {
namespace sysicons {

struct Volume
{
    bool        valid   = false;   // there is a playback device
    int         percent = 0;       // 0..100
    bool        muted   = false;
    std::string device;            // "Speakers (Realtek(R) Audio)"
};

struct Battery
{
    bool present  = false;
    int  percent  = 0;       // 0..100; 0 too when not known
    bool known    = false;   // Windows knows how full it is
    bool plugged  = false;   // on mains
    bool charging = false;   // ...and charging (not when it is full, or held at a charge limit)
    bool saver    = false;   // battery saver on
};

// Windows Security's state, as the Security Center reports it.
struct Security
{
    bool        known = false;   // the Security Center answered
    // 0: nothing to do. 1: something is not watched, or snoozed. 2: something
    // needs the user (off, out of date).
    int         level = 0;
    std::string what;            // what `level` is about ("Virus protection"), "" at 0
};

// Starts them all. `changed` runs (frame thread) after the volume, the
// battery, Windows Security's state or the waiting updates changed; do not
// disturb goes straight to Clock.quietHours.
void start(std::function<void()> changed);

const Volume&  volume();
// The followed playback device's level, `notches` steps up (negative: down),
// as the volume keys step it (up also turns a muted one on); at most 10 at
// once. Nothing without a device.
void step_volume(int notches);
const Battery& battery();

// The glyphs (Segoe Fluent Icons, UTF-8) and tooltip for each, as it is now.
// Volume: the speaker with its waves (none to three; a cross when muted),
// and behind it, faint, the full waves -- as Windows draws its own.
std::string volume_glyph();
std::string volume_back_glyph();
std::string volume_tip();
// Battery: its charge in tenths, with the bolt on mains or the leaf while
// the battery saver is on.
std::string battery_glyph();
std::string battery_tip();

// Windows' Settings, System > Power & battery.
void open_power_settings();

// Windows Security: its state, a shield (Segoe Fluent Icons) with its
// tooltip, and its app opened ("windowsdefender:").
const Security& security();
std::string     security_glyph();
std::string     security_tip();
void            open_security();

// Updates waiting for a restart: whether, the glyph and tooltip, and Windows
// Update's page opened.
bool        updates_waiting();
std::string updates_glyph();
std::string updates_tip();
void        open_windows_update();

} // namespace sysicons
} // namespace wz
