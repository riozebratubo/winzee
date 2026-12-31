#include "src/tasks.h"
#include "src/frame_thread.h"

#include "src/app.h"   // dp_px
#include "src/link.h"
#include "src/bar_window.h"
#include "src/clock.h"
#include "src/end_task_setting.h"
#include "src/thumbs.h"
#include "src/tray.h"

#include "src/pins.h"

#include "src/engine/path_util.h"   // IsQuickLocalPath (the saved order's gone apps)
#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/model_sync.h"
#include "src/saved_order.h"
#include "src/settings.h"
#include "src/store.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include <objbase.h>
#include <appmodel.h>   // GetApplicationUserModelId (End task)
#include <shellapi.h>
#include <shobjidl.h>
#include <propsys.h>
#include <propkey.h>

namespace wz {
namespace tasks {

// The module in parts, a topic each (src/tasks/): one translation unit still --
// each part is included here, in this order, inside the namespace, and sees
// what the parts before it declare.
#include "src/tasks/rows.inl"
#include "src/tasks/order.inl"
#include "src/tasks/stacks.inl"
#include "src/tasks/away.inl"
#include "src/tasks/saved_order.inl"
#include "src/tasks/refresh.inl"
#include "src/tasks/places.inl"
#include "src/tasks/keys.inl"
#include "src/tasks/stack_actions.inl"
#include "src/tasks/window_actions.inl"

} // namespace tasks
} // namespace wz
