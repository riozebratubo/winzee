// Windows' notification banners by Winzee's bar (tools/analysis_hemidock.md
// item 5). Windows puts them in the primary monitor's bottom-right corner
// whatever the taskbar's edge: with Winzee's bar at the top they are moved
// to the top-right, under it. Frame thread.
#pragma once

namespace wz {
namespace toasts {

void start();

} // namespace toasts
} // namespace wz
