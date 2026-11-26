#pragma once

// The stretches of the story the game plays with player 1's character alone: players 2 and 3 leave at the start, nobody
// joins during it, and they join again on their own pads at its end (players/session, players/solo_stretch.h). Each is
// named by a level state that is active exactly while the stretch runs, and the area it is in (the walk that finds it runs
// only there).
//   - Chapter 16's vent crawl on the 64th floor: the game sends Cloud and Tifa into the duct and parks Barret in the
//     restroom (his state scg140_40_AI_Barret_duct, from the vent's examine trigger to the end of the scene at the vent's
//     exit). A further player still in when the crawl starts leaves Cloud off the duct's splines.
// Lookups compare without case, as the game compares names.
//
// Pure (host-tested in tests/solo_stretch_rules_test.cpp).

#include "players/field_hold.h"

#include <string_view>

namespace lss::players::solo_stretch_rules {

struct Stretch
{
    std::wstring_view area;   // the location the state belongs to
    std::wstring_view state;  // active exactly while the stretch runs
    std::wstring_view what;   // for the log
};

inline constexpr Stretch kStretches[] = {
    {L"140-SBIL0", L"scg140_40_AI_Barret_duct", L"the 64th floor's vent crawl (Cloud and Tifa alone; the script parks Barret)"},
};

/// The stretch the level state `state` marks, or null.
constexpr const Stretch* ByState(std::wstring_view state) noexcept
{
    for (const Stretch& stretch : kStretches)
    {
        if (field_hold::SameIgnoringCase(stretch.state, state))
        {
            return &stretch;
        }
    }
    return nullptr;
}

/// Some stretch belongs to the location `area`: only there is the level's active list walked for one.
constexpr bool InArea(std::wstring_view area) noexcept
{
    for (const Stretch& stretch : kStretches)
    {
        if (field_hold::SameIgnoringCase(stretch.area, area))
        {
            return true;
        }
    }
    return false;
}

}  // namespace lss::players::solo_stretch_rules
