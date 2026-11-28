#include "platform/log_file.h"

#include "platform/local_time.h"
#include "platform/log_file_rules.h"
#include "platform/module_folder.h"

#include <cstdint>
#include <format>
#include <iterator>
#include <string>
#include <system_error>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace lss::platform::log_file {

namespace {

namespace rules = log_file_rules;

// Under the log's write lock (platform/log.cpp): the file, whether making it was tried, the note pending, and the line's
// encoding buffer. Never destroyed, as the lock is not: another thread may still log while the process exits.
struct State
{
    HANDLE                      file  = INVALID_HANDLE_VALUE;
    bool                        tried = false;
    std::optional<std::wstring> note;
    std::string                 bytes;
};

State& Now()
{
    static State* const state = new State;  // intentionally leaked
    return *state;
}

/// The names of the folder's regular files, or none if it cannot be read.
std::vector<std::wstring> NamesIn(const std::filesystem::path& folder)
{
    std::vector<std::wstring> names;
    std::error_code           error;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
    {
        std::error_code kind;
        if (it->is_regular_file(kind) && !kind)
        {
            names.push_back(it->path().filename().wstring());
        }
    }
    return names;
}

/// Appends "now" in local time as UE4SS stamps a line: "[YYYY-MM-DD HH:MM:SS.fffffff] ".
void AppendStamp(std::string& out)
{
    const auto now = local_time::Now();
    std::format_to(std::back_inserter(out), "[{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:07}] ", now.year, now.month, now.day,
                   now.hour, now.minute, now.second, now.ticks);
}

/// The session's start as a name stamp: YYYYMMDDHHMMSS in local time. A clock set back between sessions (the end of
/// daylight saving time too) makes a newer file sort as older, so it may be the one a later session deletes; nothing
/// worse.
std::uint64_t NameStamp()
{
    const auto now = local_time::Now();
    return ((static_cast<std::uint64_t>(now.year) * 100 + now.month) * 100 + now.day) * 1'000'000 +
           (static_cast<std::uint64_t>(now.hour) * 100 + now.minute) * 100 + now.second;
}

/// One line to the file, stamped; a failed write closes the file and says so in the note.
void WriteLine(State& s, std::wstring_view line)
{
    s.bytes.clear();
    AppendStamp(s.bytes);
    const int wide = static_cast<int>(line.size());
    const int size = wide == 0 ? 0 : WideCharToMultiByte(CP_UTF8, 0, line.data(), wide, nullptr, 0, nullptr, nullptr);
    const auto at  = s.bytes.size();
    s.bytes.resize(at + static_cast<std::size_t>(size));
    if (size > 0 && WideCharToMultiByte(CP_UTF8, 0, line.data(), wide, s.bytes.data() + at, size, nullptr, nullptr) != size)
    {
        s.bytes.resize(at);
        s.bytes += "(a line could not be encoded)";
    }
    s.bytes += '\n';
    DWORD written = 0;
    if (!WriteFile(s.file, s.bytes.data(), static_cast<DWORD>(s.bytes.size()), &written, nullptr) || written != s.bytes.size())
    {
        // A full disk or a lost drive: the file stops, said once in UE4SS.log; the log goes on there.
        const DWORD error = GetLastError();
        CloseHandle(s.file);
        s.file = INVALID_HANDLE_VALUE;
        s.note = std::format(L"log file: STOPPED (a write failed: error {}); the log goes on in UE4SS.log alone", error);
    }
}

/// Makes the session's file: the folder, the older files beyond the newest kKeep - 1 deleted, then a new name (the
/// same second's next number if a file already has it). Sets the note either way.
void Open(State& s)
{
    s.tried           = true;
    const auto folder = Folder();
    if (folder.empty())
    {
        s.note = L"log file: NOT made (the mod's folder is unknown); the log is UE4SS.log alone";
        return;
    }
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error)
    {
        s.note = std::format(L"log file: NOT made (the folder {} could not be made: error {}); the log is UE4SS.log alone",
                             folder.wstring(), error.value());
        return;
    }
    int deleted = 0;
    int failed  = 0;
    for (const auto& name : rules::ToDelete(NamesIn(folder), kKeep - 1))
    {
        std::error_code gone;
        (std::filesystem::remove(folder / name, gone) && !gone) ? ++deleted : ++failed;
    }
    const auto stamp = NameStamp();
    DWORD      last  = 0;
    for (std::uint32_t second = 1; second <= rules::kMaxSecond; ++second)
    {
        const auto path = folder / rules::NameOf(stamp, second);
        s.file          = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (s.file != INVALID_HANDLE_VALUE)
        {
            std::wstring older;
            if (deleted + failed > 0)
            {
                older = std::format(L"; {} older deleted", deleted);
                if (failed > 0)
                {
                    older += std::format(L", {} could not be", failed);
                }
            }
            s.note = std::format(L"log file: {} (this session's log; the newest {} are kept{})", path.wstring(), kKeep,
                                 older);
            return;
        }
        last = GetLastError();
        if (last != ERROR_FILE_EXISTS)
        {
            break;
        }
    }
    s.note = std::format(L"log file: NOT made (error {} in {}); the log is UE4SS.log alone", last, folder.wstring());
}

}  // namespace

void Write(std::wstring_view line) noexcept
{
    try
    {
        State& s = Now();
        if (!s.tried)
        {
            Open(s);
            if (s.file != INVALID_HANDLE_VALUE)
            {
                WriteLine(s, std::format(L"times in this log are this computer's local time, {} at its start",
                                         local_time::UtcOffsetText()));
            }
        }
        if (s.file != INVALID_HANDLE_VALUE)
        {
            WriteLine(s, line);
        }
    }
    catch (...)
    {
        // A lost line is the lesser failure (platform/log.cpp).
    }
}

std::optional<std::wstring> TakeNote() noexcept
{
    std::optional<std::wstring> note;
    note.swap(Now().note);
    return note;
}

std::filesystem::path Folder()
{
    const auto mod = ModFolder();
    return mod.empty() ? mod : mod / L"logs";
}

std::vector<std::filesystem::path> NewestFirst()
{
    const auto                         folder = Folder();
    std::vector<std::filesystem::path> paths;
    for (const auto& name : rules::NewestFirst(NamesIn(folder)))
    {
        paths.push_back(folder / name);
    }
    return paths;
}

}  // namespace lss::platform::log_file
