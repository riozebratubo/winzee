// A saved order brought up to what is shown now (shell/src/saved_order.h):
// the task buttons' apps and the tray's icons after a drag.

#include "dil/test/dil_test.h"

#include "src/saved_order.h"

#include <algorithm>
#include <string>
#include <vector>

using List = std::vector<std::string>;
using wz::keep_places;

DIL_TEST(SavedOrder, shown_ones_swap_within_the_places_they_held)
{
    // a and c are shown, now as c then a: they take a's and c's places in
    // that order; b and d (not running) keep theirs.
    COMPARE(keep_places({ "a", "b", "c", "d" }, { "c", "a" }), (List{ "c", "b", "a", "d" }));
}

DIL_TEST(SavedOrder, nothing_moved_is_nothing_changed)
{
    COMPARE(keep_places({ "a", "b", "c" }, { "a", "c" }), (List{ "a", "b", "c" }));
    COMPARE(keep_places({ "a", "b", "c" }, {}), (List{ "a", "b", "c" }));
}

DIL_TEST(SavedOrder, a_new_one_goes_to_the_end_then_takes_its_turn)
{
    // x was never saved: a place is made for it at the end, and the shown
    // ones fill their places in the new order -- x first.
    COMPARE(keep_places({ "a", "b" }, { "x", "a" }), (List{ "x", "b", "a" }));
    COMPARE(keep_places({}, { "b", "a" }), (List{ "b", "a" }));
}

DIL_TEST(SavedOrder, each_key_once_whatever_came_in)
{
    // A list saved with one twice keeps its first place only...
    COMPARE(keep_places({ "a", "a", "b" }, { "b", "a" }), (List{ "b", "a" }));
    // ...and one shown twice counts once.
    COMPARE(keep_places({}, { "a", "a", "b" }), (List{ "a", "b" }));
    COMPARE(keep_places({ "a", "b" }, { "b", "b", "a" }), (List{ "b", "a" }));
}

DIL_TEST(SavedOrder, the_result_holds_every_key_of_both)
{
    const List saved = { "p", "q", "r", "s", "t" };
    const List now   = { "t", "z", "q" };
    const List out   = keep_places(saved, now);
    COMPARE(out.size(), (size_t)6);
    for (const auto& k : saved)
        VERIFY(std::find(out.begin(), out.end(), k) != out.end());
    for (const auto& k : now)
        VERIFY(std::find(out.begin(), out.end(), k) != out.end());
    // Those not shown are where they were.
    COMPARE(out[0], std::string("p"));
    COMPARE(out[2], std::string("r"));
    COMPARE(out[3], std::string("s"));
    // The shown ones, in their new order, over the places q and t held and the new one's.
    COMPARE(out[1], std::string("t"));
    COMPARE(out[4], std::string("z"));
    COMPARE(out[5], std::string("q"));
}
