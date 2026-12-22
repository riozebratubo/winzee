// Jump lists in the task buttons' and the pinned apps' menus
// (as Winzoo's): the app's tasks, pinned and recent items, through the
// engine's copy of Winzoo's JumpList.cpp. Read when the menu opens (frame
// thread); each row carries what opening it takes (api_jumps.dil JumpRow),
// so nothing is kept from the read.
#pragma once

#include "api_jumps.dil.h"

#include <string>
#include <vector>

namespace wz {
namespace jumps {

// The jump list of a task button's window (its key) or of a pinned app (its
// path), as its menu shows it: no rows when it has none.
ui::JumpList for_window(const std::string& task_key);
ui::JumpList for_path(const std::string& path);

// The same lists read ahead, on a worker, while the mouse is on a task
// button or a pin: the menu a right click then opens finds them read (the
// first read of an app's list took ~50 ms on the frame thread, the bar
// stalled meanwhile). Nothing is read when the cache has it already.
void prefetch_window(const std::string& task_key);
void prefetch_path(const std::string& path);

// Opens a row of a list read (a heading: nothing), from the bar on `screen`:
// a folder as a pinned folder opens (pins::launch_folder: a new window of the
// shell's Explorer, on that bar's monitor), a packaged app's task by
// activating the app, anything else with its arguments and folder, as Winzoo
// does.
void open(const ui::JumpRow& row, const std::string& screen);

} // namespace jumps
} // namespace wz
