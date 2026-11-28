#pragma once

// The mod's own log files: every line the mod logs, as UE4SS.log carries it, also goes to a file of the session's own,
// Mods/LocalSplitScreen/logs/LocalSplitScreen-YYYYMMDD-HHMMSS.log (the session's start in local time;
// platform/log_file_rules.h), so a session's log outlives the next launch: UE4SS overwrites UE4SS.log at every start,
// before any mod loads. The file is made at the session's first line; the folder then keeps the newest ten, the older
// ones deleted (only names of that pattern are ever touched). Each line goes to the file at once, nothing held in the
// process, so a crash loses no line already logged. Lines carry UE4SS's timestamp form in local time, as UE4SS stamps
// UE4SS.log, and the file's first line gives the local zone's distance from UTC (platform/local_time.h). If the file
// cannot be made, the log is UE4SS.log alone (said there once).

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lss::platform::log_file {

inline constexpr std::size_t kKeep = 10;

/// Writes one line of the log (its text without UE4SS's prefix); the first one makes the file. Only under the log's write
/// lock (platform/log.cpp), so lines never interleave.
void Write(std::wstring_view line) noexcept;

/// What making the file came to, once, after the first line (a line for the log); nothing before or after. Under the
/// log's write lock.
std::optional<std::wstring> TakeNote() noexcept;

/// The folder the log files are in (empty if the mod's folder is unknown).
std::filesystem::path Folder();

/// The log files in the folder, newest first, as full paths (the current session's first). Any thread.
std::vector<std::filesystem::path> NewestFirst();

}  // namespace lss::platform::log_file
