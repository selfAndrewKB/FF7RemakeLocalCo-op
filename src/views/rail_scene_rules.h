#pragma once

// The story rail cameras: a level's fixed camera that frames a story moment, under which the game gathers the party
// before a scene. While a scene holds the players under one (the gathering: every player's view already shows player
// 1's camera), the views collapse to player 1's view alone (one window) or mirror it (a monitor row), as the scene that
// follows does (views/whole_screen.h, Reason::RailScene). The walk under the rail stays split, as every other rail does.
// A rail camera writes the field camera's slot 14 and holds no field control lock, so the event camera's rule never
// sees it (research/RE-rail-camera-collapse.md). Each is named by the level state its camera manager is in exactly while
// its rail runs, and the area it is in (the walk that finds it runs only there):
//   - Chapter 17's heliport: President Shinra hanging off the ledge. Player 1 walking into the camera's box starts it;
//     walking out ends it, and so does the end of the scene the ledge starts (the rail runs under that scene).
// Lookups compare without case, as the game compares names (world/state_marks_rules.h).
//
// Pure (host-tested in tests/rail_scene_rules_test.cpp).

#include "world/state_marks_rules.h"

#include <string_view>

namespace lss::views::rail_scene_rules {

using Rail = world::state_marks_rules::Mark;  // the state: the camera manager's while the rail runs

inline constexpr Rail kRails[] = {
    {L"140-SBIL0", L"scg140_80_CameraManager_HPPresident", L"the heliport's rail camera on President Shinra at the ledge"},
};

}  // namespace lss::views::rail_scene_rules
