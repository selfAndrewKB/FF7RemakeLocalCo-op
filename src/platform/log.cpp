#include "platform/log.h"

#include "platform/log_file.h"

#include <DynamicOutput/DynamicOutput.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace lss::platform {

namespace {

// UE4SS's output devices are not synchronised, and the mod logs from the game thread, the render thread and the
// console's socket thread: one line at a time. An SRW lock, released in __finally, because this build does not unwind
// C++ objects for a structured exception (/EHsc): a fault inside the send caught further up must not leave the lock
// held. It has no destructor, so a thread may still log while the process exits.
SRWLOCK            g_writeLock = SRWLOCK_INIT;
std::atomic<DWORD> g_writer{0};  // the thread inside the send

/// One line to the session's own log file (platform/log_file.h) and to UE4SS.log, then, once, what became of that file.
/// The file first: it never throws, so a failing UE4SS send cannot take the line from it. Under the lock.
void SendBoth(std::wstring_view line)  // not noexcept: the sink's exceptions pass to WriteLine
{
    log_file::Write(line);
    const auto note = log_file::TakeNote();
    if (note)
    {
        log_file::Write(*note);
    }
    RC::Output::send<RC::LogLevel::Warning>(STR("[LocalSplitScreen] {}\n"), line);
    if (note)
    {
        RC::Output::send<RC::LogLevel::Warning>(STR("[LocalSplitScreen] {}\n"), *note);
    }
}

/// Sends one line under the lock. A line logged from inside the send on the same thread (re-entry) is dropped: the lock
/// is not recursive.
void SendLocked(std::wstring_view line)  // not noexcept: the sink's exceptions pass to WriteLine
{
    const DWORD self = GetCurrentThreadId();
    if (g_writer.load(std::memory_order_relaxed) == self)
    {
        return;
    }
    AcquireSRWLockExclusive(&g_writeLock);
    g_writer.store(self, std::memory_order_relaxed);
    __try
    {
        SendBoth(line);
    }
    __finally
    {
        g_writer.store(0, std::memory_order_relaxed);
        ReleaseSRWLockExclusive(&g_writeLock);
    }
}

}  // namespace

namespace detail {
std::atomic<std::uint8_t> g_level{static_cast<std::uint8_t>(Level::Debug)};  // Debug by default; per-frame lines are Trace
}

void SetLevel(Level level) noexcept
{
    detail::g_level.store(static_cast<std::uint8_t>(level), std::memory_order_relaxed);
}

Level CurrentLevel() noexcept
{
    return static_cast<Level>(detail::g_level.load(std::memory_order_relaxed));
}

const wchar_t* LevelName(Level level) noexcept
{
    switch (level)
    {
    case Level::Error: return L"error";
    case Level::Warning: return L"warning";
    case Level::Info: return L"info";
    case Level::Debug: return L"debug";
    case Level::Trace: return L"trace";
    }
    return L"?";
}

void WriteLine(std::wstring_view line) noexcept
{
    // UE4SS formats with "{}" placeholders, so the text is passed as an argument, never as the
    // format string: a '{' in a message would otherwise be read as a placeholder.
    // Warning level is the one UE4SS writes to its log file in shipping builds.
    // The sink allocates and formats, so it can throw. This function is noexcept, and an escaping
    // exception would end the game over a log line; a lost line is the lesser failure.
    try
    {
        SendLocked(line);
    }
    catch (...)
    {
    }
}

}  // namespace lss::platform
