// "Frame thread only", checked.
//
// Most of the shell's state -- winzee.db's one connection and what store.cpp
// keeps read of it, the settings, the bars' rows -- belongs to the frame
// thread: workers (work.h) hand their results back with dil::post.
// WZ_FRAME_THREAD() at the top of a function says so in code, not only in a
// comment: called from another thread, it writes one line to shell.log, naming the
// function, the first time that happens there. It only reports -- the call
// goes on as before -- so a place wrongly marked costs a log line, not a
// crash.
//
//     std::vector<std::string> pins(PinList list, const std::string& monitor)
//     {
//         WZ_FRAME_THREAD();
//         ...
//
// The frame thread is DIL's (dil::sig::on_frame_thread): the one that begins
// frames. Before the first frame every thread counts as it, so what runs in
// app::start() passes.
#pragma once

#include "dil/runtime/dil_log.h"
#include "dil/runtime/dil_signal.h"

#include <atomic>

namespace wz {

// `said`: the call site's own flag, so each site is reported once.
inline void frame_thread_expected(const char* function, std::atomic<bool>& said)
{
    if (dil::sig::on_frame_thread() || said.exchange(true))
        return;
    dil::log_warning("winzee", "threads: %s was called off the frame thread (it is frame-thread only)", function);
}

} // namespace wz

#define WZ_FRAME_THREAD()                                   \
    do                                                      \
    {                                                       \
        static std::atomic<bool> wz_said_off_thread{ false }; \
        ::wz::frame_thread_expected(__func__, wz_said_off_thread); \
    } while (0)
