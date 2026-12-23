#include "src/work.h"

#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <string>
#include <utility>

namespace wz {
namespace work {

namespace {

struct Task
{
    const char*           name = "";
    std::function<void()> fn;
    Kind                  kind = Brief;
    int                   slot = -1;   // its place in g_names, -1 none free
};

std::atomic<long> g_brief{ 0 };     // Brief work running
std::atomic<long> g_lasting{ 0 };   // Lasting work running
std::atomic<bool> g_ending{ false };

// The names of the work running now, for finish()'s line in shell.log: a few
// places, each taken by a compare-and-swap (no lock a worker could hold as
// the process ends). Work that finds none free runs all the same, unnamed.
constexpr int            kNames = 32;
std::atomic<const char*> g_names[kNames];

int take_slot(const char* name)
{
    for (int i = 0; i < kNames; ++i)
    {
        const char* none = nullptr;
        if (g_names[i].compare_exchange_strong(none, name))
            return i;
    }
    return -1;
}

DWORD WINAPI entry(void* param)
{
    Task* t = static_cast<Task*>(param);
    t->fn();
    t->fn = nullptr;   // what it captured, let go on this thread, before it is counted out
    if (t->slot >= 0)
        g_names[t->slot].store(nullptr);
    (t->kind == Brief ? g_brief : g_lasting).fetch_sub(1);
    delete t;
    return 0;
}

} // namespace

bool run(const char* name, std::function<void()> task, Kind kind)
{
    if (!task)
        return false;
    if (g_ending.load())
    {
        dil::log_info("winzee", "work: %s not started: the shell is ending", name);
        return false;
    }
    Task* t = new Task;
    t->name = name;
    t->fn   = std::move(task);
    t->kind = kind;
    t->slot = take_slot(name);
    // Counted before it runs: finish() must not see "none" between the start
    // and the thread's first instruction.
    (kind == Brief ? g_brief : g_lasting).fetch_add(1);
    HANDLE h = ::CreateThread(nullptr, 0, &entry, t, 0, nullptr);
    if (!h)
    {
        const DWORD err = ::GetLastError();
        (kind == Brief ? g_brief : g_lasting).fetch_sub(1);
        if (t->slot >= 0)
            g_names[t->slot].store(nullptr);
        delete t;
        dil::log_warning("winzee", "work: %s could not be started (%lu): skipped", name, err);
        return false;
    }
    ::CloseHandle(h);
    return true;
}

int running() { return (int)(g_brief.load() + g_lasting.load()); }

bool ending() { return g_ending.load(); }

void finish(unsigned wait_ms)
{
    g_ending.store(true);
    const ULONGLONG until = ::GetTickCount64() + wait_ms;
    while (g_brief.load() > 0 && ::GetTickCount64() < until)
        ::Sleep(10);
    const long brief = g_brief.load(), lasting = g_lasting.load();
    if (brief <= 0 && lasting <= 0)
        return;
    std::string names;
    for (const auto& n : g_names)
        if (const char* name = n.load())
            names += (names.empty() ? "" : ", ") + std::string(name);
    if (brief > 0)
        dil::log_warning("winzee", "work: %ld piece(s) of work still running after %u ms as the shell ends (%s)", brief,
                         wait_ms, names.c_str());
    else
        dil::log_info("winzee", "work: %ld lasting piece(s) of work left running as the shell ends (%s)", lasting,
                      names.c_str());
}

} // namespace work
} // namespace wz
