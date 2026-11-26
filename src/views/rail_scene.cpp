#include "views/rail_scene.h"

#include "world/state_marks.h"

#include <cstdint>
#include <iterator>

namespace lss::views::rail_scene {

namespace {

// The rail's state comes in with player 1's step into its box, a walk before the gathering holds the players: a
// quarter-second read has it by then.
constexpr std::int64_t kCheckMs = 250;

// Game thread.
world::state_marks::Watch<std::size(rail_scene_rules::kRails)> g_watch;

}  // namespace

const rail_scene_rules::Rail* Current(std::wstring_view location) noexcept
{
    return world::state_marks::Current(rail_scene_rules::kRails, g_watch, location, kCheckMs, L"rail scene");
}

}  // namespace lss::views::rail_scene
