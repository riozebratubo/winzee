// The Size setting's value (shell/src/ui_scale.h): percent by 5 within its
// range, and the tens of percent it was once kept in. No Windows, no DIL
// runtime.

#include "dil/test/dil_test.h"

#include "src/ui_scale.h"

using wz::settings::ui_scale_value;

namespace {

// The setting's range, as ui/globals.dil declares it.
constexpr int kMin = 50, kMax = 250;

int size_of(int v) { return ui_scale_value(v, kMin, kMax); }

} // namespace

DIL_TEST(UiScale, a_step_of_five_is_kept_as_it_is)
{
    for (int v = kMin; v <= kMax; v += 5)
        COMPARE(size_of(v), v);
}

DIL_TEST(UiScale, anything_between_goes_to_the_nearest_step)
{
    COMPARE(size_of(101), 100);
    COMPARE(size_of(102), 100);
    COMPARE(size_of(103), 105);
    COMPARE(size_of(104), 105);
    COMPARE(size_of(247), 245);
    COMPARE(size_of(248), 250);
    COMPARE(size_of(52), 50);
}

DIL_TEST(UiScale, the_old_tens_of_percent_are_read_as_percent)
{
    // What winzee.db or a backup from before holds: 5..25, 10 for 100 %.
    COMPARE(size_of(5), 50);
    COMPARE(size_of(10), 100);
    COMPARE(size_of(12), 120);
    COMPARE(size_of(25), 250);
}

DIL_TEST(UiScale, out_of_range_is_brought_to_the_nearest_end)
{
    COMPARE(size_of(0), kMin);
    COMPARE(size_of(-40), kMin);
    COMPARE(size_of(4), kMin);     // under the old tens: no size at all
    COMPARE(size_of(26), kMin);    // just past them: a percent, too small
    COMPARE(size_of(49), kMin);
    COMPARE(size_of(251), kMax);
    COMPARE(size_of(100000), kMax);
    COMPARE(size_of(2147483647), kMax);   // no overflow on the way to a step
    COMPARE(size_of(-2147483647 - 1), kMin);
}

DIL_TEST(UiScale, a_value_read_back_is_the_value_written)
{
    // What is stored is what this gives: read again, it must not move.
    for (int v = -10; v <= 400; ++v)
        COMPARE(size_of(size_of(v)), size_of(v));
}

DIL_TEST(UiScale, a_range_not_on_a_step_keeps_its_ends)
{
    // Rounded to a step, a value may not leave the range it was clamped to.
    COMPARE(ui_scale_value(1000, 50, 248), 248);
    COMPARE(ui_scale_value(0, 52, 250), 52);
}
