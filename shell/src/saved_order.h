// A saved order brought up to what is shown now, after the user moved
// something: the task buttons' apps (tasks.cpp) and the tray's icons
// (tray.cpp).
//
// `now`: what is there, in its new order, each once. Those take, in that order,
// the places the saved list gave to any of them; one the list did not name goes
// at its end. What is saved but not there now (an app not running) keeps its
// own place, for when it comes back.
//
// Each key once in what it gives back: a list saved with one twice (by hand,
// or a write of an older winzee) gave a shown one two places -- the second
// kept its old name, which the first place now held too, and the list kept
// both for good. `now` once each as well.
#pragma once

#include <string>
#include <unordered_set>
#include <vector>

namespace wz {

inline std::vector<std::string> keep_places(const std::vector<std::string>& saved, const std::vector<std::string>& now)
{
    const std::unordered_set<std::string> here(now.begin(), now.end());
    std::unordered_set<std::string>       seen;
    std::vector<std::string>              out;
    std::vector<size_t>                   slots;   // the places of out that `now` fills, in order
    out.reserve(saved.size() + now.size());
    for (const std::string& k : saved)
    {
        if (!seen.insert(k).second)
            continue;   // named before: its first place only
        if (here.count(k))
            slots.push_back(out.size());
        out.push_back(k);
    }
    std::vector<std::string> shown;   // `now`, each once
    shown.reserve(now.size());
    {
        std::unordered_set<std::string> once;
        for (const std::string& k : now)
            if (once.insert(k).second)
                shown.push_back(k);
    }
    for (const std::string& k : shown)
        if (seen.insert(k).second)
        {
            slots.push_back(out.size());
            out.push_back(k);
        }
    for (size_t k = 0; k < shown.size() && k < slots.size(); ++k)
        out[slots[k]] = shown[k];
    return out;
}

} // namespace wz
