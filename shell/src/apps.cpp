#include "src/apps.h"
#include "src/app.h"          // dp_px
#include "src/work.h"
#include "src/bar_window.h"   // when_own_window_shown
#include "src/tr.h"
#include "src/system_tools.h"

#include "src/engine/app_scanner.h"
#include "src/engine/fuzzy.h"
#include "src/engine/shell_menu.h"
#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/model_sync.h"
#include "src/pins.h"
#include "src/settings.h"
#include "src/store.h"
#include "src/tasks.h"
#include "src/tray.h"   // keyboard_done (the menu opening)

#include "winzee.qry.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <dwmapi.h>
#include <objbase.h>
#include <powrprof.h>
#include <shellapi.h>
#include <shldisp.h>   // IShellDispatch (Run...)
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <utility>

#pragma comment(lib, "powrprof.lib")
#pragma comment(lib, "dwmapi.lib")

namespace wz {
namespace apps {

// The module in parts, a topic each (src/apps/): one translation unit still --
// each part is included here, in this order, inside the namespace, and sees
// what the parts before it declare.
#include "src/apps/tools.inl"
#include "src/apps/usage.inl"
#include "src/apps/rows.inl"
#include "src/apps/scan.inl"
#include "src/apps/window.inl"
#include "src/apps/watch.inl"
#include "src/apps/power.inl"
#include "src/apps/menu.inl"
#include "src/apps/row_menu.inl"
#include "src/apps/actions.inl"

} // namespace apps
} // namespace wz
