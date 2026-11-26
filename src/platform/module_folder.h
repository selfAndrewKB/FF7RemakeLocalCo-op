#pragma once

// Where this mod's files are: the mod's own folder (Mods/LocalSplitScreen), the parent of the dlls folder the loaded
// DLL sits in. The settings file, the log files, the bug reports and the setup app are all in or under it. Also which
// loaded module an address lies in (a function the game's pad table points at).

#include <cstdint>
#include <filesystem>
#include <string>

namespace lss::platform {

/// The mod's folder (the loaded DLL's folder's parent), or empty if the DLL's path cannot be read. Any thread.
std::filesystem::path ModFolder();

/// The file name (no folder) of the loaded module that holds `address`, or empty if none does. Any thread.
std::wstring ModuleNameAt(std::uintptr_t address) noexcept;

}  // namespace lss::platform
