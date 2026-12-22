// The shell's windows' calls into its modules: one controller per UI API
// global (ui/api_<module>.dil, `global <Name> controller`), each a class in
// src/api_<module>.cpp deriving from the ui::<Name>Controller dilc writes.
// Frame thread.
#pragma once

namespace wz {
namespace api {

// Every controller registered with its global (ui::<Name>::set_controller):
// at start, before the first frame (app::start). A call into a global with
// none registered does nothing, and is said once in shell.log.
void connect();

// One module's, for connect().
void connect_host();
void connect_tasks();
void connect_jumps();
void connect_pins();
void connect_clock();
void connect_apps();
void connect_settings();
void connect_tray();

} // namespace api
} // namespace wz
