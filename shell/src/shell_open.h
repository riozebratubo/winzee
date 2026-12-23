// A page or a place of Windows' own opened by its name ("ms-settings:...",
// "windowsdefender:", "ncpa.cpl"), off the frame thread: ShellExecute can wait
// on a cold shell, and the bars with it. What opens may take the foreground
// (the shell had the click). One helper for the clock's, the network icon's
// and the status icons' picks: each had this thread written out for itself.
// Not for starting an app from a bar (pins::launch: its monitor,
// its window placed, the launch counted).
#pragma once

#include "src/work.h"

#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <objbase.h>
#include <shellapi.h>

#include <string>
#include <utility>

namespace wz {

inline void shell_open(std::wstring target)
{
    ::AllowSetForegroundWindow(ASFW_ANY);
    work::run("open", [target = std::move(target)] {
        const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        // Said when it fails, as the other launches: a pick that did nothing
        // (a page this Windows does not have) left no trace.
        const INT_PTR r = (INT_PTR)::ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (r <= 32)
            dil::log_warning("winzee", "open: %ls not opened (%d)", target.c_str(), (int)r);
        if (SUCCEEDED(co))
            ::CoUninitialize();
    });
}

} // namespace wz
