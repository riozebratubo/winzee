// The Size setting's value (Cfg.uiScale, ui/globals.dil): percent, by 5,
// within the setting's range. settings.cpp's clamp() runs every value set,
// loaded from winzee.db or read from a backup through it.
//
// It was once kept in tens of percent (5..25, 12 for 120 %), and a stored
// value or a backup may still be: a number in that span is taken as tens.
// (No percent is that low -- the range starts at 50 -- so none is misread.)
//
// Nothing of Windows' or DIL's: tests/ui_scale_test.cpp checks it as it is.
#pragma once

#include <algorithm>

namespace wz {
namespace settings {

inline int ui_scale_value(int v, int lo, int hi)
{
    if (v >= 5 && v <= 25)
        v *= 10;
    v = std::clamp(v, lo, hi);
    v = (v + 2) / 5 * 5;   // the nearest step of 5
    return std::clamp(v, lo, hi);
}

} // namespace settings
} // namespace wz
