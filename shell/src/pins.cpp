#include "src/pins.h"
#include "src/frame_thread.h"
#include "src/work.h"
#include "src/tr.h"

#include "src/apps.h"
#include "src/bar_window.h"   // bar_monitor
#include "src/link.h"
#include "src/tasks.h"
#include "src/win_keys.h"

#include "src/engine/app_scanner.h"   // shortcut_program
#include "src/engine/path_util.h"
#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/model_sync.h"
#include "src/settings.h"
#include "src/store.h"

#include "winzee/ipc.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <shellapi.h>
#include <shlobj.h>   // SHParseDisplayName, ILGetSize
#include <shobjidl.h>
#include <objbase.h>
#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>   // InitPropVariantFromString
#include <shlwapi.h>       // SHLoadIndirectString

#include <dwmapi.h>        // DWMWA_EXTENDED_FRAME_BOUNDS (a half's visible edges)
#include <appmodel.h>      // GetApplicationUserModelId (of_launch)

#pragma comment(lib, "propsys.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "dwmapi.lib")

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iterator>   // std::size
#include <map>
#include <memory>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace wz {
namespace pins {

// The module in parts, a topic each (src/pins/): one translation unit still --
// each part is included here, in this order, inside the namespace, and sees
// what the parts before it declare.
#include "src/pins/placing.inl"
#include "src/pins/launching.inl"
#include "src/pins/tokens.inl"
#include "src/pins/recycle_bin.inl"
#include "src/pins/rows.inl"
#include "src/pins/launch.inl"
#include "src/pins/open_with.inl"
#include "src/pins/pinning.inl"
#include "src/pins/editing.inl"
#include "src/pins/options.inl"
#include "src/pins/groups.inl"

} // namespace pins
} // namespace wz
