// See location.h.

#include "location.h"
#include "hooks.h"
#include "notification_center.h"
#include "taskbar.h"
#include "winzee/taskbar_location.h"

#include <shellapi.h>   // ABE_*

#include <atomic>
#include <cstdio>

namespace winzee::location {
namespace {

std::atomic<DWORD> g_edge{ kNoEdge };
std::atomic<bool>  g_hidden{ false };

void Log(const wchar_t* text, DWORD value)
{
    wchar_t line[160];
    swprintf_s(line, L"[winzee] location: %s %lu\n", text, value);
    OutputDebugStringW(line);
}

// The rule: winzee's edge while Explorer's taskbar is hidden for winzee's
// bars, the user's own otherwise.
void Apply()
{
    const DWORD edge = g_edge.load();
    if (edge != kNoEdge && g_hidden.load() && taskbar::Enabled()) {
        // Explorer is answered the user's own before the value changes: its
        // reading on the change notice already gets it (hooks.cpp).
        const DWORD saved = wz::SaveTaskbarLocation();
        if (saved == wz::kLocationNotSaved) {
            // Not kept, so not changed: nothing could put the user's own back.
            Log(L"the user's own taskbar location could not be saved: left as it is, edge", edge);
        } else {
            SetTaskbarLocationAnswer(saved);
            if (wz::QueryHkcuDword(wz::kAdvancedKey, wz::kTaskbarLocationValue, wz::kLocationAbsent) != edge) {
                wz::WriteTaskbarLocation(edge);
                Log(L"Quick Settings follows winzee's bar, edge", edge);
            }
        }
    } else if (wz::SavedTaskbarLocation() != wz::kLocationNotSaved) {
        const DWORD saved = wz::SavedTaskbarLocation();
        wz::RestoreTaskbarLocation();
        SetTaskbarLocationAnswer(wz::kLocationNotSaved);
        Log(L"the user's own taskbar location put back", saved);
    }
    // The Notification Center follows the same rule (attached when wanted).
    notification_center::Update();
}

} // namespace

bool FlyoutsAtTop()
{
    return g_edge.load() == ABE_TOP && g_hidden.load() && taskbar::Enabled();
}

void SetEdge(DWORD edge)
{
    g_edge.store(edge);
    Apply();
}

void TaskbarHidden(bool hidden)
{
    g_hidden.store(hidden);
    Apply();
}

} // namespace winzee::location
