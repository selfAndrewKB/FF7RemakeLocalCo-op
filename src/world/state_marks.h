#pragma once

// Which entry of a table of level states (world/state_marks_rules.h) is active now: its state among the state manager's
// active slots. Shared by players/solo_stretch (the story stretches played with player 1's character alone) and
// views/rail_scene (the rail cameras that take the whole screen).
//
// Read at most every `everyMs`, and only while the field's location has an entry: one walk of the active list, stopping
// at the first slot in a listed state (world/state_slots). The states are compared by name bits, each looked up once the
// engine has the name (it has none before its level's tables load). A walk cut short, or a state manager not read,
// keeps the last answer. Each table keeps its own Watch.
// Logged: Debug when a listed name is first found. Game thread.

#include "engine_facts.h"
#include "platform/guarded.h"
#include "platform/log.h"
#include "platform/name_text.h"
#include "platform/steady_ms.h"
#include "players/field_hold.h"
#include "players/field_root.h"
#include "world/state_marks_rules.h"
#include "world/state_slots.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace lss::world::state_marks {

using state_marks_rules::Mark;

/// What one table's reads keep between ticks. Game thread.
template <std::size_t N>
struct Watch
{
    std::array<std::int64_t, N> names{};    // each entry's state name bits, 0 until the engine has the name
    int                         current = -1;  // the entry found by the last read, or -1
    std::int64_t                checkedAt = 0;
};

/// Looks up the names the engine did not have yet; true when any entry of `location` has its name. `who` names the
/// table in the log.
template <std::size_t N>
bool LookUpNames(const Mark (&table)[N], Watch<N>& watch, std::wstring_view location, std::wstring_view who) noexcept
try
{
    bool any = false;
    for (std::size_t i = 0; i < N; ++i)
    {
        if (!players::field_hold::SameIgnoringCase(table[i].area, location))
        {
            continue;
        }
        if (watch.names[i] == 0)
        {
            watch.names[i] = static_cast<std::int64_t>(platform::FindName(std::wstring(table[i].state).c_str()));
            if (watch.names[i] != 0)
            {
                platform::LogDebug(L"{}: the engine has the name {} ({})", who, table[i].state, table[i].what);
            }
        }
        any = any || watch.names[i] != 0;
    }
    return any;
}
catch (...)
{
    return false;
}

/// The entry the last read found, or null.
template <std::size_t N>
const Mark* Kept(const Mark (&table)[N], const Watch<N>& watch) noexcept
{
    return watch.current >= 0 ? &table[watch.current] : nullptr;
}

/// Game thread. The entry of `table` active now in `location` (the field's location text, game_state's), or null.
template <std::size_t N>
const Mark* Current(const Mark (&table)[N], Watch<N>& watch, std::wstring_view location, std::int64_t everyMs,
                    std::wstring_view who) noexcept
{
    if (!state_marks_rules::InArea(table, location))
    {
        watch.current = -1;
        return nullptr;
    }
    const std::int64_t now = platform::NowMs();
    if (now - watch.checkedAt < everyMs)
    {
        return Kept(table, watch);
    }
    watch.checkedAt        = now;
    const std::uint8_t* sm = players::field_root::StateManager();
    if (sm == nullptr)
    {
        return Kept(table, watch);
    }
    if (!LookUpNames(table, watch, location, who))
    {
        watch.current = -1;  // the level's names are not in yet: no entry of it can be active
        return nullptr;
    }
    int                     found = -1;
    const state_slots::Walk walk  = state_slots::ForEach(sm, [&](const std::uint8_t* slot) noexcept {
        std::int64_t state = 0;
        if (!platform::Read(slot + facts::kStateSlotState, state) || state == 0)
        {
            return false;
        }
        for (std::size_t i = 0; i < N; ++i)
        {
            if (watch.names[i] == state)
            {
                found = static_cast<int>(i);
                return true;
            }
        }
        return false;
    });
    if (walk != state_slots::Walk::Cut)
    {
        watch.current = found;
    }
    return Kept(table, watch);
}

}  // namespace lss::world::state_marks
