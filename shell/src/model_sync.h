// Brings a DIL VecModel to a wanted list of rows one change at a time --
// removals, insertions, moves, changed rows -- matched by each row's `key`.
// A view over it then keeps what it has: its scroll position (a folder opened
// in the apps menu inserts its rows; assign() made the list again, back at the
// top), a delegate's hover or press. Frame thread.
//
// Rows need a `key` member and operator==. Keys must be unique in `want`.
//
// `same` names what makes two rows the same row: its key, unless the caller
// says otherwise (a stack's task button, whose key is its first window's and
// changes as that one closes: tasks.cpp). Two rows the same but for their
// keys are one row, changed -- its delegate kept. Unique in `want` too.
//
// sync_rows_as takes the identities already made, one per row of the model
// and of `want`: for rows whose identity is not the row's alone (a pin's
// token, which a list may hold twice, and its occurrence: pins/rows.inl).
#pragma once

#include "dil/runtime/dil_model.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace wz {

struct RowKey
{
    template <class Row>
    const std::string& operator()(const Row& r) const
    {
        return r.key;
    }
};

// `ids`: the model's rows' identities, in its order; `want_ids`: want's.
template <class Row>
void sync_rows_as(dil::VecModel<Row>& model, const std::vector<Row>& want, std::vector<std::string> ids,
                  const std::vector<std::string>& want_ids)
{
    // A wholly new list (a search typed, nothing in common): one assign() is
    // one notice and far fewer than hundreds of row changes.
    {
        const std::unordered_set<std::string> have_keys(ids.begin(), ids.end());
        size_t                                common = 0;
        for (const auto& w : want_ids)
            common += have_keys.count(w);
        // An empty model too (the apps list's first fill, a search after one
        // that found nothing): it went on to insert every row, a notice each.
        // Nearly new as well: less than a quarter of the shorter list in
        // common (a search typed on, one hit of sixty kept) cost a notice for
        // almost every row of both -- assigned too. By the
        // shorter list: a folder opened or closed, a category's switch, keep
        // every row of the short side, and go row by row as before.
        if (common * 4 < std::min(model.rows().size(), want.size()) || common == 0)
        {
            if (!model.rows().empty() || !want.empty())
                model.assign(want);
            return;
        }
    }
    // Rows that went, removed from the end backwards. So is a second row the
    // same by `same` as one before it (it is the caller's to keep them apart,
    // but a list not kept up for a while -- a bar whose monitor was away --
    // may hold rows that are the same by now): only the first is matched.
    {
        const std::unordered_set<std::string> want_keys(want_ids.begin(), want_ids.end());
        std::unordered_map<std::string, int>  first;   // identity -> its first row
        for (int i = 0; i < (int)ids.size(); ++i)
            first.emplace(ids[(size_t)i], i);
        for (int i = (int)ids.size() - 1; i >= 0; --i)
        {
            const std::string& id = ids[(size_t)i];
            if (!want_keys.count(id) || first[id] != i)
            {
                model.remove(i);
                ids.erase(ids.begin() + i);
            }
        }
    }
    // What the model holds now, by identity, in its order (`ids`, kept in
    // step with the model below), and each wanted row's place in it (-1: new).
    std::unordered_map<std::string, int> place;
    for (int i = 0; i < (int)ids.size(); ++i)
        place.emplace(ids[(size_t)i], i);
    std::vector<int> old(want.size(), -1);
    for (size_t j = 0; j < want.size(); ++j)
        if (auto p = place.find(want_ids[j]); p != place.end())
            old[j] = p->second;
    // The rows that stay where they are: the longest run of wanted rows whose
    // old places rise (patience sorting, O(n log n)). Every other row is
    // moved once, to its place -- the fewest moves there can be. Each row out
    // of place was moved before, one at a time, so a button dragged from the
    // front to the end moved every button it passed.
    std::vector<char> stays(want.size(), 0);
    {
        std::vector<int> tails;            // want index ending the best run of each length
        std::vector<int> prev(want.size(), -1);
        for (int j = 0; j < (int)want.size(); ++j)
        {
            if (old[(size_t)j] < 0)
                continue;
            int lo = 0, hi = (int)tails.size();
            while (lo < hi)
            {
                const int mid = (lo + hi) / 2;
                if (old[(size_t)tails[(size_t)mid]] < old[(size_t)j])
                    lo = mid + 1;
                else
                    hi = mid;
            }
            prev[(size_t)j] = lo > 0 ? tails[(size_t)lo - 1] : -1;
            if (lo == (int)tails.size())
                tails.push_back(j);
            else
                tails[(size_t)lo] = j;
        }
        for (int j = tails.empty() ? -1 : tails.back(); j >= 0; j = prev[(size_t)j])
            stays[(size_t)j] = 1;
    }
    // Then each wanted row, in order, right after the one before it: a row
    // that stays is found further on; one that moves is moved there; a new
    // one is inserted there. The rows that stay are always after the last one
    // placed, so the model ends as `want`.
    int last = -1;   // the place of the last wanted row dealt with
    for (size_t j = 0; j < want.size(); ++j)
    {
        const std::string& id = want_ids[j];
        int                at = -1;
        if (stays[j])
        {
            for (int i = last + 1; i < (int)ids.size(); ++i)
                if (ids[(size_t)i] == id)
                {
                    at = i;
                    break;
                }
        }
        else if (old[j] >= 0)
        {
            for (int i = 0; i < (int)ids.size(); ++i)
                if (ids[(size_t)i] == id)
                {
                    at = i;
                    break;
                }
            if (at >= 0)
            {
                const int to = at <= last ? last : last + 1;   // its own place gone, the ones after shift down
                if (to != at)
                {
                    model.move(at, to);
                    ids.erase(ids.begin() + at);
                    ids.insert(ids.begin() + to, id);
                }
                at = to;
            }
        }
        if (at < 0)
        {
            at = last + 1;
            model.insert(at, want[j]);
            ids.insert(ids.begin() + at, id);
        }
        else if (!(model.rows()[(size_t)at] == want[j]))
            model.set(at, want[j]);
        last = at;
    }
    // Anything left past the wanted rows (none, unless `want` repeated an
    // identity, which the caller must not do).
    for (int i = (int)model.rows().size() - 1; i >= (int)want.size(); --i)
        model.remove(i);
}

template <class Row, class Same = RowKey>
void sync_rows(dil::VecModel<Row>& model, const std::vector<Row>& want, Same same = {})
{
    // Each row's identity made once (`same` may look it up: a stack's anchor).
    std::vector<std::string> ids, want_ids;
    ids.reserve(model.rows().size());
    for (const auto& r : model.rows())
        ids.push_back(same(r));
    want_ids.reserve(want.size());
    for (const auto& w : want)
        want_ids.push_back(same(w));
    sync_rows_as(model, want, std::move(ids), want_ids);
}

} // namespace wz
