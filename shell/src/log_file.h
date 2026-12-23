// The shell's log kept: every dil::log line (DIL's own and winzee's) also
// written to %LOCALAPPDATA%\winzee\shell.log, with the time, and to
// OutputDebugString beside winzee.dll's "[winzee]" lines. The shell started
// by winzee.dll has no console, so the file is the only record of a problem
// seen once.
//
// The file is started afresh past 2 MB, the old one kept as shell.log.1.
#pragma once

namespace wz {
namespace log_file {

// Before anything logs (app::start's first step).
void start();

} // namespace log_file
} // namespace wz
