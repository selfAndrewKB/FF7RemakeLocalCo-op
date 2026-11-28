#pragma once

// A Windows shortcut (.lnk) to a folder, made by the shell's own link object, so a player can reach a folder the mod
// writes deep inside the game's (the bug reports) from where they look first. Any thread: the call enters a COM
// apartment for itself when the thread has none, and leaves it.

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace lss::platform::folder_shortcut {

/// Makes `link` (a .lnk path), or replaces one already there, pointing at the folder `target` with `description` as
/// its tooltip. 0 when it is saved; otherwise the failing call's HRESULT.
std::int32_t Make(const std::filesystem::path& link, const std::filesystem::path& target, std::wstring_view description) noexcept;

}  // namespace lss::platform::folder_shortcut
