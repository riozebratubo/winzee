// The shell's work off the frame thread: one way to start it.
//
// The frame thread draws the bars and must never wait on the shell or the
// disk, so launches, shortcut reads, icon checks, Windows' own dialogs and
// the like each run on a thread of their own, started by work::run(). Never
// by `std::thread(...).detach()`: a detached thread is nobody's -- not
// counted, not named, still running as the process's statics go -- and one
// that cannot be started ends the shell (the build has no exceptions:
// std::thread's failure is an abort).
//
// work::run() starts the thread and keeps track of it:
//   - named, so shell.log can say which work did not start or did not end;
//   - a thread that cannot be started is said and the work skipped, the
//     shell goes on;
//   - counted, so the shell's end (work::finish, shell/main.cpp) waits a
//     little for what is still running before the process's statics go --
//     most work is over in milliseconds;
//   - none started once the shell is ending.
//
// Not a pool: much of this work is one long wait (a modal dialog open for
// minutes, a launch waiting on a cold shell, a COM call into another
// process), and a few fixed workers would queue everything else behind it.
// One short-lived thread per piece of work is the right shape here, as long
// as somebody owns them.
//
// A piece of work that may last (a dialog of Windows' own the user leaves
// open, a watcher that runs for the shell's life) says so with `Lasting`:
// the end does not wait for it.
#pragma once

#include <functional>

namespace wz {
namespace work {

enum Kind
{
    Brief,     // over soon: the shell's end waits for it (a little)
    Lasting,   // may run for as long as the user or Windows takes: not waited for
};

// Runs `task` on a thread of its own. `name`: a literal, for shell.log
// ("pins: launch"). False when it was not started (the shell is ending, or
// Windows gave no thread: said in shell.log) -- the task is then not run at
// all, and whatever it captured is let go.
bool run(const char* name, std::function<void()> task, Kind kind = Brief);

// How many pieces of work are running now (both kinds).
int running();

// The shell is ending (finish() was called): what a worker hands back to the
// frame thread is no longer wanted.
bool ending();

// The shell's end: no new work starts, and the Brief work still running is
// waited for, `wait_ms` at most. What is left then is said in shell.log by
// name, and the process goes on to end as before.
void finish(unsigned wait_ms = 3000);

} // namespace work
} // namespace wz
