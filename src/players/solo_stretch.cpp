#include "players/solo_stretch.h"

#include "world/state_marks.h"

#include <cstdint>
#include <iterator>

namespace lss::players::solo_stretch {

namespace {

// A stretch's marking state comes in a cutscene of several seconds before the part that needs player 1 alone, so a
// quarter-second read is early enough.
constexpr std::int64_t kCheckMs = 250;

// Game thread.
world::state_marks::Watch<std::size(solo_stretch_rules::kStretches)> g_watch;

}  // namespace

const solo_stretch_rules::Stretch* Current(std::wstring_view location) noexcept
{
    return world::state_marks::Current(solo_stretch_rules::kStretches, g_watch, location, kCheckMs, L"solo stretch");
}

}  // namespace lss::players::solo_stretch
