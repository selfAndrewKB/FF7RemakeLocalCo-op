#pragma once

// "Save bug report": one zip a player attaches to a bug report,
// Mods/LocalSplitScreen/reports/report-YYYY.MM.DD_HH-MM-SS.zip (local time), made on a thread of its own. It holds:
// - the newest five of the mod's own log files (platform/log_file.h), the current session's among them;
// - the mod's settings file, UE4SS's settings file and its mod list;
// - the newest UE4SS crash dump (ue4ss/crash_*.dmp) and the newest of the game's own crash reports (a folder in
//   Documents/My Games/<the game>/Saved/Crashes), each only if it was written after the oldest log in the zip began,
//   so a dump always belongs to a session the zip holds; nothing else is searched;
// - a short summary: the mod's version, when the report was made (local time, with the zone's distance from UTC), and
//   what it holds.
// Each saved report also makes (or makes again) a "Local Co-op Bug Reports" shortcut to the reports folder beside the
// game's exe, just outside the ue4ss folder (platform/folder_shortcut.h); a shortcut that cannot be made is logged and
// the report stays saved.
// Text files (logs, settings, a crash report's context) carry the player's profile folder as %USERPROFILE%, a Documents
// folder outside it as %DOCUMENTS%, and the user's and computer's names in a crash report's fields as placeholders;
// any other file (a dump: memory) goes in as it is. The zip is written under a .part name and renamed when complete, so
// a failed one never looks whole. Logged: each report's start, its files and its outcome. The outcome shows in the
// game's save-data notice (hud/save_notice.h).

#include <optional>
#include <string>

namespace lss::platform::bug_report {

/// The mod's version for the summary, and the game's own folder name under Documents/My Games; registers the Co-op page's
/// row (settings::kBugReport), which is also the console's `bug-report save`, and the console's `bug-report.state`.
void Install(const wchar_t* version, const wchar_t* gameFolderName) noexcept;

/// Starts a report on its own thread; false (logged) if one is still being made.
bool Save() noexcept;

/// A finished report's outcome for the player (where the zip is, or why there is none), once. Any thread.
std::optional<std::wstring> TakeOutcome() noexcept;

}  // namespace lss::platform::bug_report
