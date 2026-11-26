#pragma once

// Whether a story rail camera runs now (views/rail_scene_rules.h): its camera manager's state among the state manager's
// active slots (world/state_marks.h), read every quarter second and only in a rail's area. views/whole_screen reads it
// into its signals each tick and collapses the views while a scene also holds the players.
// Logged: Debug when a rail's state name is first found; whole_screen logs the reason's changes at Info.

#include "views/rail_scene_rules.h"

#include <string_view>

namespace lss::views::rail_scene {

/// Game thread. The rail running now, or null; `location` the field's location text (game_state's).
const rail_scene_rules::Rail* Current(std::wstring_view location) noexcept;

}  // namespace lss::views::rail_scene
