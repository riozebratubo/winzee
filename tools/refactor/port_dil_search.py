"""The apps menu's search (engine/fuzzy.cpp) put on DIL's shared engine
(dil/search): the scoring that was here -- held as written, words in any
order, letters in order -- is the engine's, with the menu's rules as its
Options::launcher(). Folding and word starts stay here (the system's own).
tests/search_golden_test.cpp holds every score to what it was.
Run once from the app's root:

    python tools/refactor/port_dil_search.py            (Winzee)
    python tools/refactor/port_dil_search.py --maczee   (from Maczee's root)
"""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from rep import F

MAC = '--maczee' in sys.argv
NS = 'mz' if MAC else 'wz'
f = F('src/engine/fuzzy.cpp' if MAC else 'shell/src/engine/fuzzy.cpp')

# ---- score(): from its first line to the end of the unnamed namespace
start = ('''// The letters-in-order pass's two rows''' if MAC else '''int score(const std::wstring& name, const std::vector<bool>& starts, uint64_t chars, const std::wstring& needle,''')
assert f.s.count(start) == 1, f.s.count(start)
a = f.s.index(start)
b = f.s.index('} // namespace\n', a)
f.s = f.s[:a] + '''// The menu's rules, of DIL's shared engine (dil/search): the name's start
// before a word's start before anywhere, the query's words in any order, one
// letter only at a word's start, and -- when `partial` -- its letters in
// order, a query of up to two beginning at a word's start, always scored
// under a query held as written.
const dil::search::Options kSearch = dil::search::Options::launcher();

int score(const std::wstring& name, const std::vector<bool>& starts, uint64_t chars, const std::wstring& needle,
          bool partial)
{
    dil::search::Folded<wchar_t> n;
    n.text   = name.data();
    n.length = (int)name.size();
    n.starts = &starts;
    n.mask   = chars;
    return dil::search::score(n, needle.data(), (int)needle.size(), partial, kSearch);
}

''' + f.s[b:]

# ---- char_mask(): the engine's
a = f.s.index('uint64_t char_mask(const std::wstring& s)\n{')
b = f.s.index('\n}\n', a) + 3
f.s = f.s[:a] + '''uint64_t char_mask(const std::wstring& s) { return dil::search::letter_mask(s.data(), s.size()); }
''' + f.s[b:]

f.sub('#include "src/engine/fuzzy.h"\n', '#include "src/engine/fuzzy.h"\n\n#include "dil/search/dil_search.h"\n')
assert 'thread_local' not in f.s or MAC, 'the old rows are left'
f.save()
print('done')
