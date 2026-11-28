#include "platform/bug_report.h"

#include "control/registry.h"
#include "platform/folder_shortcut.h"
#include "platform/local_time.h"
#include "platform/log.h"
#include "platform/log_file.h"
#include "platform/module_folder.h"
#include "platform/module_pin.h"
#include "platform/settings.h"

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES  // as miniz.c is built: no zlib names as macros here
#include <miniz.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <ShlObj.h>

namespace lss::platform::bug_report {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kLogs = 5;  // the newest log files a report holds
constexpr std::wstring_view kShortcutName = L"Local Co-op Bug Reports";  // the reports folder's shortcut beside the exe
// The files that are text, by extension (lower case): their paths and names are replaced; any other goes in as it is.
constexpr std::array<std::wstring_view, 5> kTextExtensions{L".log", L".txt", L".xml", L".ini", L".runtime-xml"};

// Set at install (literals), read by the report's thread.
const wchar_t*    g_version    = L"?";
const wchar_t*    g_gameFolder = L"";
std::atomic<bool> g_busy{false};

// The finished report's outcome, until taken. Never destroyed: the report's thread may finish while the process exits.
SRWLOCK g_outcomeLock = SRWLOCK_INIT;
std::optional<std::wstring>& Outcome()
{
    static auto* const outcome = new std::optional<std::wstring>;  // intentionally leaked
    return *outcome;
}

std::string Utf8(std::wstring_view text)
{
    if (text.empty())
    {
        return {};
    }
    const int   wide = static_cast<int>(text.size());
    const int   size = WideCharToMultiByte(CP_UTF8, 0, text.data(), wide, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(std::max(size, 0)), '\0');
    if (size > 0)
    {
        WideCharToMultiByte(CP_UTF8, 0, text.data(), wide, out.data(), size, nullptr, nullptr);
    }
    return out;
}

std::wstring Wide(std::string_view text)
{
    if (text.empty())
    {
        return {};
    }
    const int    bytes = static_cast<int>(text.size());
    const int    size  = MultiByteToWideChar(CP_UTF8, 0, text.data(), bytes, nullptr, 0);
    std::wstring out(static_cast<std::size_t>(std::max(size, 0)), L'\0');
    if (size > 0)
    {
        MultiByteToWideChar(CP_UTF8, 0, text.data(), bytes, out.data(), size);
    }
    return out;
}

char Lower(char c) noexcept
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

/// A file's or folder's creation or last-write time (UTC, 100 ns since 1601), or 0 if it cannot be read.
std::uint64_t TimeOf(const fs::path& path, bool creation) noexcept
{
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
    {
        return 0;
    }
    const FILETIME& time = creation ? data.ftCreationTime : data.ftLastWriteTime;
    return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

/// The newest entry of `folder` (by last write) whose name starts with `prefix` and ends with `suffix`: regular files,
/// or folders when `folders`; empty if none, or if the folder cannot be read.
fs::path Newest(const fs::path& folder, bool folders, std::wstring_view prefix, std::wstring_view suffix,
                std::uint64_t& written)
{
    fs::path        newest;
    std::error_code error;
    written = 0;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
    {
        std::error_code kind;
        const bool      matches = folders ? it->is_directory(kind) : it->is_regular_file(kind);
        const auto      name    = it->path().filename().wstring();
        if (kind || !matches || !name.starts_with(prefix) || !name.ends_with(suffix))
        {
            continue;
        }
        if (const auto time = TimeOf(it->path(), false); time > written)
        {
            written = time;
            newest  = it->path();
        }
    }
    return newest;
}

/// A known folder's path, or empty.
fs::path KnownFolder(const KNOWNFOLDERID& id)
{
    PWSTR    path = nullptr;
    fs::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path)) && path != nullptr)
    {
        folder = path;
    }
    CoTaskMemFree(path);
    return folder;
}

/// The whole file as it was when opened (a log still growing is read up to its size then), or nothing if it cannot be
/// read. Opened sharing everything: the current session's log is open for writing.
std::optional<std::string> ReadAll(const fs::path& path)
{
    std::error_code error;
    const auto      size = fs::file_size(path, error);
    std::ifstream   in(path, std::ios::binary);
    if (error || !in)
    {
        return std::nullopt;
    }
    std::string text(static_cast<std::size_t>(size), '\0');
    in.read(text.data(), static_cast<std::streamsize>(size));
    text.resize(static_cast<std::size_t>(in.gcount()));
    return text;
}

/// A piece of text to find (lower case, matched without regard to ASCII case) and what replaces it.
using Replacement = std::pair<std::string, std::string>;

/// `text` with every replacement made, in one pass.
std::string Replaced(const std::string& text, const std::vector<Replacement>& replacements)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t at = 0; at < text.size();)
    {
        const Replacement* hit = nullptr;
        for (const Replacement& replacement : replacements)
        {
            const std::string& from = replacement.first;
            if (text.size() - at >= from.size() &&
                std::equal(from.begin(), from.end(), text.begin() + static_cast<std::ptrdiff_t>(at),
                           [](char a, char b) { return a == Lower(b); }))
            {
                hit = &replacement;
                break;
            }
        }
        if (hit != nullptr)
        {
            out += hit->second;
            at += hit->first.size();
        }
        else
        {
            out += text[at++];
        }
    }
    return out;
}

bool IsText(const fs::path& path)
{
    std::wstring extension = path.extension().wstring();  // "CrashContext.runtime-xml" gives ".runtime-xml"
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](wchar_t c) { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c; });
    return std::find(kTextExtensions.begin(), kTextExtensions.end(), extension) != kTextExtensions.end();
}

/// What text files carry about the player, and what replaces it: the profile folder and, outside it, the Documents
/// folder (both slash styles), and the user's and the computer's names where a crash report's fields hold them alone.
std::vector<Replacement> Replacements()
{
    std::vector<Replacement> out;
    const auto addPath = [&out](const fs::path& folder, const char* as) {
        if (folder.native().size() < 4)
        {
            return;  // no folder, or a drive's root
        }
        std::string back = Utf8(folder.wstring());
        std::transform(back.begin(), back.end(), back.begin(), Lower);
        std::string forward = back;
        std::replace(forward.begin(), forward.end(), '\\', '/');
        out.emplace_back(back, as);
        out.emplace_back(forward, as);
    };
    const fs::path profile   = KnownFolder(FOLDERID_Profile);
    const fs::path documents = KnownFolder(FOLDERID_Documents);
    addPath(profile, "%USERPROFILE%");
    const auto relative = documents.lexically_relative(profile);
    if (!documents.empty() && (relative.empty() || *relative.begin() == L".."))
    {
        addPath(documents, "%DOCUMENTS%");
    }
    const auto addField = [&out](const wchar_t* value, const char* as) {
        if (std::wcslen(value) >= 2)
        {
            std::string lower = Utf8(value);
            std::transform(lower.begin(), lower.end(), lower.begin(), Lower);
            out.emplace_back(">" + lower + "<", std::string(">") + as + "<");
        }
    };
    wchar_t name[256]{};
    DWORD   length = static_cast<DWORD>(std::size(name));
    if (GetUserNameW(name, &length))
    {
        addField(name, "%USERNAME%");
    }
    length = static_cast<DWORD>(std::size(name));
    if (GetComputerNameW(name, &length))
    {
        addField(name, "%COMPUTERNAME%");
    }
    return out;
}

struct Report
{
    mz_zip_archive           zip{};
    std::vector<Replacement> replacements;
    std::wstring             contents;  // the summary's list
    int                      added  = 0;
    int                      missed = 0;
};

/// The zip closed and its .part deleted unless the report was finished: a throw on the way never leaves it open.
struct ZipGuard
{
    mz_zip_archive* zip = nullptr;
    fs::path        part;
    bool            finished = false;
    ~ZipGuard()
    {
        if (!finished && zip != nullptr)
        {
            mz_zip_writer_end(zip);
            DeleteFileW(part.c_str());
        }
    }
};

std::wstring ZipError(mz_zip_archive& zip)
{
    return Wide(mz_zip_get_error_string(mz_zip_get_last_error(&zip)));
}

/// A file under `name` in the zip: a text file with the replacements made, any other as it is.
void Add(Report& report, const fs::path& path, const std::string& name)
{
    const std::wstring shown = Wide(name);
    if (!IsText(path))
    {
        std::error_code sizeError;
        const auto      size = fs::file_size(path, sizeError);
        if (mz_zip_writer_add_file(&report.zip, name.c_str(), Utf8(path.wstring()).c_str(), nullptr, 0,
                                   MZ_DEFAULT_COMPRESSION))
        {
            report.contents += std::format(L"  {} ({} KB, as it is)\n", shown, sizeError ? 0 : size / 1024);
            ++report.added;
            return;
        }
        report.contents += std::format(L"  {} (could not be added: {})\n", shown, ZipError(report.zip));
        ++report.missed;
        return;
    }
    const auto text = ReadAll(path);
    if (!text)
    {
        report.contents += std::format(L"  {} (not found)\n", shown);
        ++report.missed;
        return;
    }
    const std::string replaced = Replaced(*text, report.replacements);
    if (mz_zip_writer_add_mem(&report.zip, name.c_str(), replaced.data(), replaced.size(), MZ_DEFAULT_COMPRESSION))
    {
        report.contents += std::format(L"  {}\n", shown);
        ++report.added;
        return;
    }
    report.contents += std::format(L"  {} (could not be added: {})\n", shown, ZipError(report.zip));
    ++report.missed;
}

/// "YYYY.MM.DD_HH-MM-SS" now, in local time, as the log files are named.
std::wstring NowStamp()
{
    const auto now = local_time::Now();
    return std::format(L"{:04}.{:02}.{:02}_{:02}-{:02}-{:02}", now.year, now.month, now.day, now.hour, now.minute,
                       now.second);
}

/// Makes the report; the outcome for the player.
std::wstring Make()
{
    const fs::path mod = ModFolder();
    if (mod.empty())
    {
        return L"Bug report NOT saved: the mod's folder is unknown";
    }
    const fs::path  ue4ss   = mod.parent_path().parent_path();
    const fs::path  reports = mod / L"reports";
    std::error_code error;
    fs::create_directories(reports, error);
    if (error)
    {
        return std::format(L"Bug report NOT saved: the folder {} could not be made (error {})", reports.wstring(),
                           error.value());
    }
    // A report the game's exit cut short leaves its .part behind: only that pattern's files are removed.
    for (fs::directory_iterator it(reports, error), end; !error && it != end; it.increment(error))
    {
        const auto name = it->path().filename().wstring();
        if (name.starts_with(L"report-") && name.ends_with(L".zip.part"))
        {
            std::error_code gone;
            fs::remove(it->path(), gone);
        }
    }
    const std::wstring stamp = NowStamp();
    fs::path           final = reports / (L"report-" + stamp + L".zip");
    for (int n = 2; n < 100 && fs::exists(final, error); ++n)
    {
        final = reports / std::format(L"report-{}-{}.zip", stamp, n);
    }
    const fs::path part = fs::path(final).concat(L".part");

    Report report;
    report.replacements = Replacements();
    if (!mz_zip_writer_init_file(&report.zip, Utf8(part.wstring()).c_str(), 0))
    {
        return std::format(L"Bug report NOT saved: {} could not be written ({})", part.wstring(), ZipError(report.zip));
    }
    ZipGuard guard{&report.zip, part};

    // The logs, newest first; the earliest time among them dates the crash dumps a report may hold.
    std::uint64_t since = 0;
    const auto    logs  = log_file::NewestFirst();
    for (std::size_t i = 0; i < logs.size() && i < kLogs; ++i)
    {
        Add(report, logs[i], "logs/" + Utf8(logs[i].filename().wstring()));
        for (const bool creation : {true, false})
        {
            if (const auto time = TimeOf(logs[i], creation); time != 0 && (since == 0 || time < since))
            {
                since = time;
            }
        }
    }
    Add(report, mod / settings::kFileName, "settings/" + Utf8(settings::kFileName));
    Add(report, ue4ss / L"UE4SS-settings.ini", "settings/UE4SS-settings.ini");
    Add(report, ue4ss / L"Mods" / L"mods.txt", "settings/mods.txt");

    if (since == 0)
    {
        report.contents += L"  (no crash dumps looked for: no log file here could be dated)\n";
    }
    else
    {
        bool          dumps   = false;
        std::uint64_t written = 0;
        const auto    dump    = Newest(ue4ss, false, L"crash_", L".dmp", written);
        if (!dump.empty() && written >= since)
        {
            Add(report, dump, "crash/ue4ss/" + Utf8(dump.filename().wstring()));
            dumps = true;
        }
        // The game's crash reports, in the Documents folder (none looked for if Windows names no such folder).
        const fs::path documents = KnownFolder(FOLDERID_Documents);
        const auto     crash     = documents.empty()
                                       ? fs::path{}
                                       : Newest(documents / L"My Games" / g_gameFolder / L"Saved" / L"Crashes", true, L"", L"", written);
        if (!crash.empty() && written >= since)
        {
            for (fs::directory_iterator it(crash, error), end; !error && it != end; it.increment(error))
            {
                std::error_code kind;
                if (it->is_regular_file(kind) && !kind)
                {
                    Add(report, it->path(),
                        "crash/game/" + Utf8(crash.filename().wstring()) + "/" + Utf8(it->path().filename().wstring()));
                    dumps = true;
                }
            }
        }
        if (!dumps)
        {
            report.contents += L"  (no crash dump written since the earliest log here began)\n";
        }
    }

    const std::string summary =
        Utf8(std::format(L"LocalSplitScreen v{} bug report, made {} local time ({})\n\nHolds:\n{}", g_version, stamp,
                         local_time::UtcOffsetText(), report.contents));
    bool finished = mz_zip_writer_add_mem(&report.zip, "summary.txt", summary.data(), summary.size(),
                                          MZ_DEFAULT_COMPRESSION) &&
                    mz_zip_writer_finalize_archive(&report.zip);
    guard.finished = true;
    finished       = mz_zip_writer_end(&report.zip) && finished;  // its file closed here: a full disk shows too
    if (!finished)
    {
        DeleteFileW(part.c_str());
        return L"Bug report NOT saved: the zip could not be finished (the disk may be full)";
    }
    if (!MoveFileExW(part.c_str(), final.c_str(), 0))
    {
        const DWORD moveError = GetLastError();
        DeleteFileW(part.c_str());
        return std::format(L"Bug report NOT saved: {} could not be named (error {})", final.wstring(), moveError);
    }
    Log(L"bug report: {} ({} file(s){})", final.wstring(), report.added,
        report.missed == 0 ? std::wstring{} : std::format(L"; {} not found or not added", report.missed));
    // The reports folder is four folders below the game's exe: a shortcut beside the exe, made again at each report (a
    // deleted or moved one comes back).
    const fs::path     link    = ue4ss.parent_path() / (std::wstring(kShortcutName) + L".lnk");
    const std::int32_t failure = folder_shortcut::Make(link, reports, L"The co-op mod's saved bug reports");
    if (failure != 0)
    {
        LogWarning(L"bug report: the shortcut {} could not be made (HRESULT 0x{:08X}); the zip is saved", link.wstring(),
                   static_cast<std::uint32_t>(failure));
        return L"Bug report saved: " + final.wstring();
    }
    Log(L"bug report: the shortcut {} points at {}", link.wstring(), reports.wstring());
    return std::format(L"Bug report saved: {} (the \"{}\" shortcut beside the game's exe opens its folder)", final.wstring(),
                       kShortcutName);
}

/// The player's next line in the save-data notice (replacing one not yet shown).
void SetOutcome(std::wstring outcome) noexcept
{
    AcquireSRWLockExclusive(&g_outcomeLock);
    Outcome().emplace(std::move(outcome));  // a move: no allocation, nothing thrown
    ReleaseSRWLockExclusive(&g_outcomeLock);
}

DWORD WINAPI Run(void*)
{
    std::wstring outcome;
    bool         raised = false;
    try
    {
        outcome = Make();
    }
    catch (...)
    {
        raised = true;
    }
    try
    {
        if (raised)
        {
            outcome = L"Bug report NOT saved: it raised an exception";
        }
        if (outcome.starts_with(L"Bug report NOT"))
        {
            Log(L"bug report: {}", outcome);
        }
    }
    catch (...)
    {
        // Out of memory even for the message: the outcome stays unsaid, the game goes on.
    }
    SetOutcome(std::move(outcome));
    g_busy.store(false);
    return 0;
}

}  // namespace

void Install(const wchar_t* version, const wchar_t* gameFolderName) noexcept
{
    g_version    = version;
    g_gameFolder = gameFolderName;
    try
    {
        // The Co-op page's row (settings::kBugReport, an action): its "save" makes a report; it always reads "ready".
        control::RegisterOption(
            settings::kBugReport,
            [](const std::wstring& word) {
                if (word != L"save")
                {
                    return control::Outcome{};
                }
                return Save() ? control::Outcome{} : control::Outcome{false, L"a report is still being made"};
            },
            [] { return std::wstring(settings::kBugReport.fallback); });
        control::Register({.name  = L"bug-report.state",
                           .shape = control::Shape::Word,
                           .words = {L"idle", L"busy"},
                           .help  = L"(read only) busy while a bug report is being made, else idle",
                           .get   = [] { return control::Value{std::wstring(g_busy.load() ? L"busy" : L"idle")}; }});
    }
    catch (...)
    {
        Log(L"bug report: the Co-op page's row could not be registered (out of memory?); the page cannot save one");
    }
}

bool Save() noexcept
{
    if (g_busy.exchange(true))
    {
        Log(L"bug report: one is still being made; this press waits for it");
        try
        {
            // Only over nothing pending: a report finishing now has set where its zip went, which must not be lost.
            std::wstring waiting = L"A bug report is still being saved";
            AcquireSRWLockExclusive(&g_outcomeLock);
            if (!Outcome())
            {
                Outcome().emplace(std::move(waiting));  // a move: nothing thrown under the lock
            }
            ReleaseSRWLockExclusive(&g_outcomeLock);
        }
        catch (...)
        {
        }
        return false;
    }
    // The report's thread runs the mod's code: the mod stays loaded from here on.
    if (!PinThisModule())
    {
        g_busy.store(false);
        Log(L"bug report: NOT started (the mod could not be kept loaded for its thread)");
        try
        {
            SetOutcome(L"Bug report NOT saved: it could not start");
        }
        catch (...)
        {
        }
        return false;
    }
    Log(L"bug report: started");
    try
    {
        SetOutcome(L"Saving a bug report...");  // before the thread: its outcome always comes after and replaces this
    }
    catch (...)
    {
    }
    if (HANDLE thread = CreateThread(nullptr, 0, &Run, nullptr, 0, nullptr); thread != nullptr)
    {
        CloseHandle(thread);
        return true;
    }
    g_busy.store(false);
    Log(L"bug report: NOT started (no thread)");
    try
    {
        SetOutcome(L"Bug report NOT saved: it could not start");
    }
    catch (...)
    {
    }
    return false;
}

std::optional<std::wstring> TakeOutcome() noexcept
{
    std::optional<std::wstring> outcome;
    AcquireSRWLockExclusive(&g_outcomeLock);
    outcome.swap(Outcome());
    ReleaseSRWLockExclusive(&g_outcomeLock);
    return outcome;
}

}  // namespace lss::platform::bug_report
