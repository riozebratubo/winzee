"""Maczee's sync_rows_as (src/model_sync.h), brought over: a bar's pin rows
kept row by row also when a list holds one token twice (two empty groups of
one name) -- each pin told by its token and which of that token's it is. The
whole list was assigned then, every pin's button made again.
Run once from Winzee's root, with Maczee's checkout beside it:

    python tools/refactor/port_maczee_pin_rows.py [<maczee>]
"""
import io
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from rep import F

maczee = sys.argv[1] if len(sys.argv) > 1 else '../maczee'
s = io.open(os.path.join(maczee, 'src/model_sync.h'), encoding='utf-8', newline='').read().replace('\r\n', '\n')
for old, new, n in (('namespace mz {', 'namespace wz {', 1), ('} // namespace mz', '} // namespace wz', 1),
                    (' -- assigned too (winzee 2026-12-04). By the', ' -- assigned too. By the', 1),
                    ('moved every button it passed (2026-12-03 b).', 'moved every button it passed.', 1),
                    ('token, which a list may hold twice, and its occurrence: pins.cpp).',
                     'token, which a list may hold twice, and its occurrence: pins/rows.inl).', 1)):
    assert s.count(old) == n, (old, s.count(old))
    s = s.replace(old, new)
assert 'mz' not in s.replace('mz::', ''), 'something of Maczee\'s is left'
io.open('shell/src/model_sync.h', 'w', encoding='utf-8', newline='').write(s.replace('\n', '\r\n'))

f = F('shell/src/pins/rows.inl')
f.sub('''    // Row by row, each pin by its token: a pin stepping aside for its running
    // app (or coming back) leaves the others' buttons as they are -- the
    // whole list was assigned, every pin made again at each launch and close.
    // A token twice in a list (two empty groups of one name) is
    // no identity: assigned then, as before.
    auto repeats = [](const std::vector<ui::PinRow>& rows) {
        std::unordered_set<std::string> seen;
        for (const auto& r : rows)
            if (!seen.insert(r.token).second)
                return true;
        return false;
    };
    if (repeats(want) || repeats(bar.rows->rows()))
        bar.rows->assign(std::move(want));
    else
        sync_rows(*bar.rows, want, [](const ui::PinRow& r) -> const std::string& { return r.token; });
}
''', '''    // Row by row, each pin by its token: a pin stepping aside for its running
    // app (or coming back) leaves the others' buttons as they are -- the
    // whole list was assigned, every pin made again at each launch and close.
    // A token twice in a list (two empty groups of one name) is told by which
    // of that token's pins it is (from Maczee): such a list was assigned.
    auto ids = [](const std::vector<ui::PinRow>& rows) {
        std::vector<std::string>             out;
        std::unordered_map<std::string, int> seen;
        out.reserve(rows.size());
        for (const auto& r : rows)
            out.push_back(r.token + '\\x04' + std::to_string(seen[r.token]++));
        return out;
    };
    sync_rows_as(*bar.rows, want, ids(bar.rows->rows()), ids(want));
}
''')
f.save()
print('done')
