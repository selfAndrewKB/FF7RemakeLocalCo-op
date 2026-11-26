#pragma once

// The stretches of the story the game plays with player 1's character alone: players 2 and 3 leave at the start, nobody
// joins during it, and they join again on their own pads at its end (players/session, players/solo_stretch.h). Each is
// named by a level state that is active exactly while the stretch runs, and the area it is in (the walk that finds it runs
// only there).
//   - Chapter 16's vent crawl on the 64th floor: the game sends Cloud and Tifa into the duct and parks Barret in the
//     restroom (his state scg140_40_AI_Barret_duct, from the vent's examine trigger to the end of the scene at the vent's
//     exit). A further player still in when the crawl starts leaves Cloud off the duct's splines.
// Lookups compare without case, as the game compares names (world/state_marks_rules.h).
//
// Pure (host-tested in tests/solo_stretch_rules_test.cpp).

#include "world/state_marks_rules.h"

#include <string_view>

namespace lss::players::solo_stretch_rules {

using Stretch = world::state_marks_rules::Mark;

inline constexpr Stretch kStretches[] = {
    {L"140-SBIL0", L"scg140_40_AI_Barret_duct", L"the 64th floor's vent crawl (Cloud and Tifa alone; the script parks Barret)"},
};

}  // namespace lss::players::solo_stretch_rules
