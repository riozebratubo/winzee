#include "src/log_file.h"

#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <share.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace wz {
namespace log_file {

namespace {

constexpr long long kMaxBytes = 2 * 1024 * 1024;

std::mutex   g_lock;   // any thread may log
FILE*        g_file = nullptr;
std::wstring g_path;
long long    g_size = 0;   // bytes in the file now

// shell.log moved to shell.log.1 (the one before dropped) once it is past
// kMaxBytes. At the start, and while it runs: the shell outlives Explorer
// and can run for weeks, the log growing all that time. Under g_lock.
//
// The move fails while something holds the file without letting it be
// renamed (a log viewer): the size was set to 0 all the same, and the file
// grew another 2 MB before the next try, without end.
// Now a failed move is tried again after kRetryBytes more, and the size
// starts over only when the file did.
constexpr long long kRetryBytes = 256 * 1024;

// Opened in binary: in text mode each '\n' went out as "\r\n", a byte more
// a line than g_size counted, and the log rotated late.
// The lines carry their own "\r\n" (hook).
//
// Others may write too: winzee_loader.dll appends its line there when the
// crash guard keeps winzee out of Explorer -- while this shell, which
// outlives Explorer, usually still runs. Opened deny-write, that open failed
// and the line was lost. Its bytes are not counted in
// g_size: the next start counts them, and rotation is a little late at most.
FILE* open_log(const std::wstring& path)
{
    return _wfsopen(path.c_str(), L"ab", _SH_DENYNO);
}

void rotate_if_full()
{
    if (g_size <= kMaxBytes || g_path.empty())
        return;
    if (g_file)
        fclose(g_file);
    g_file           = nullptr;
    const bool moved = ::MoveFileExW(g_path.c_str(), (g_path + L".1").c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
    g_file           = open_log(g_path);
    g_size           = moved ? 0 : kMaxBytes - kRetryBytes;
}

// Not open (the reopen after a move failed, or another process holds the
// file): tried again, so the log does not stop for the rest of the run --
// at most once a second, not a CreateFile for every line while the file
// stays held. Under g_lock.
constexpr ULONGLONG kReopenGapMs = 1000;
ULONGLONG           g_lastOpenTry = 0;

void open_if_closed()
{
    if (g_file || g_path.empty())
        return;
    const ULONGLONG now = ::GetTickCount64();
    if (g_lastOpenTry && now - g_lastOpenTry < kReopenGapMs)
        return;
    g_lastOpenTry = now;
    g_file        = open_log(g_path);
}

const char* level_name(dil::LogLevel l)
{
    switch (l)
    {
    case dil::LogLevel::Debug: return "debug";
    case dil::LogLevel::Info: return "info";
    case dil::LogLevel::Warning: return "WARN";
    case dil::LogLevel::Error: return "ERROR";
    }
    return "?";
}

bool hook(dil::LogLevel level, const char* tag, const char* text)
{
    SYSTEMTIME t;
    ::GetLocalTime(&t);
    char line[1200];
    const int n = _snprintf_s(line, _TRUNCATE, "%04u-%02u-%02u %02u:%02u:%02u.%03u %s %s: %s\r\n", t.wYear, t.wMonth,
                              t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, level_name(level), tag ? tag : "",
                              text ? text : "");
    if (n < 0)   // cut short: still ended, or the next line ran onto it
        memcpy(line + sizeof line - 3, "\r\n", 3);
    {
        std::lock_guard<std::mutex> lock(g_lock);
        open_if_closed();
        if (g_file)
        {
            fputs(line, g_file);
            fflush(g_file);
            g_size += (long long)strlen(line);
            rotate_if_full();
        }
    }
    char dbg[1200];
    _snprintf_s(dbg, _TRUNCATE, "[winzee] shell: %s", line + 24);   // past the date and time
    ::OutputDebugStringA(dbg);
    return false;   // stderr too, for a shell run from a console
}

} // namespace

void start()
{
    PWSTR local = nullptr;
    if (FAILED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &local)))
        return;
    const std::wstring dir = std::wstring(local) + L"\\winzee";
    ::CoTaskMemFree(local);
    ::CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring path = dir + L"\\shell.log";
    {
        std::lock_guard<std::mutex> lock(g_lock);
        g_path = path;
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a))
            g_size = ((long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
        rotate_if_full();
        // Shared for reading: the log can be looked at while the shell runs.
        if (!g_file)
            g_file = open_log(path);
    }
    dil::set_log_hook(&hook);
    dil::log_info("winzee", "shell started, pid %lu", ::GetCurrentProcessId());
}

} // namespace log_file
} // namespace wz
