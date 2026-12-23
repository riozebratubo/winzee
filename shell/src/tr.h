// User-visible text written in C++, translated through the same catalogs as
// the .dil's dTr (dil/runtime/dil_i18n.h): tr("Network") is what
// dTr("Network") is in a .dil, the source text itself while no catalog
// matches -- as today, with none shipped.
//
// dilc --extract-strings reads only the .dil files. These are marked for
// xgettext instead, whose .pot merges into the same .po:
//   xgettext -C --from-code=UTF-8 -k -ktr -ktr_args -kWZ_TR_NOOP -o cpp.pot shell/src/*.cpp shell/src/*/*.inl
// (the .inl files are the parts of pins.cpp, tasks.cpp and apps.cpp).
//   msgcat ui.pot cpp.pot -o winzee.pot
#pragma once

#include "dil/runtime/dil_i18n.h"

#include <initializer_list>
#include <string>

namespace wz {

inline std::string tr(const char* source)
{
    return dil::i18n::tr("", "", source, -1);
}

// With its "%1", "%2".. (up to %9) filled in, as Qt's arg(): a translation
// may put them in another order. tr_args("Battery: %1%", { "80" }).
inline std::string tr_args(const char* source, std::initializer_list<std::string> args)
{
    const std::string t = tr(source);
    std::string       out;
    out.reserve(t.size() + 16);
    for (size_t i = 0; i < t.size(); ++i)
    {
        if (t[i] == '%' && i + 1 < t.size() && t[i + 1] >= '1' && t[i + 1] <= '9' &&
            (size_t)(t[i + 1] - '1') < args.size())
        {
            out += *(args.begin() + (t[i + 1] - '1'));
            ++i;
        }
        else
            out += t[i];
    }
    return out;
}

} // namespace wz

// A source text marked for extraction where it is only stored, translated
// later by tr() (a table's entry, a choice made before it is shown).
#define WZ_TR_NOOP(text) text
