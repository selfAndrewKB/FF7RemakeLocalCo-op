#pragma once

// A table of level states that mark a stretch of play, each with the location it belongs to, and the lookups over any
// such table (players/solo_stretch_rules.h's story stretches, views/rail_scene_rules.h's rail cameras). Names compare
// without case, as the game compares them.
//
// Pure (host-tested in tests/solo_stretch_rules_test.cpp and tests/rail_scene_rules_test.cpp).

#include "players/field_hold.h"

#include <cstddef>
#include <string_view>

namespace lss::world::state_marks_rules {

/// One entry of a table.
struct Mark
{
    std::wstring_view area;   // the location the state belongs to
    std::wstring_view state;  // active exactly while the stretch runs
    std::wstring_view what;   // for the log
};

/// The entry of `table` whose state is `state`, or null.
template <std::size_t N>
constexpr const Mark* ByState(const Mark (&table)[N], std::wstring_view state) noexcept
{
    for (const Mark& entry : table)
    {
        if (players::field_hold::SameIgnoringCase(entry.state, state))
        {
            return &entry;
        }
    }
    return nullptr;
}

/// Some entry of `table` belongs to the location `area`: only there is the level's active list walked for one.
template <std::size_t N>
constexpr bool InArea(const Mark (&table)[N], std::wstring_view area) noexcept
{
    for (const Mark& entry : table)
    {
        if (players::field_hold::SameIgnoringCase(entry.area, area))
        {
            return true;
        }
    }
    return false;
}

}  // namespace lss::world::state_marks_rules
