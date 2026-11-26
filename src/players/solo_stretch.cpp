#include "players/solo_stretch.h"

#include "engine_facts.h"
#include "platform/guarded.h"
#include "platform/log.h"
#include "platform/name_text.h"
#include "platform/steady_ms.h"
#include "players/field_root.h"
#include "world/state_slots.h"

#include <array>
#include <cstdint>
#include <iterator>
#include <string>

namespace lss::players::solo_stretch {

namespace {

// A stretch's marking state comes in a cutscene of several seconds before the part that needs player 1 alone, so a
// quarter-second read is early enough.
constexpr std::int64_t kCheckMs = 250;

constexpr std::size_t kCount = std::size(solo_stretch_rules::kStretches);

// Game thread.
std::array<std::int64_t, kCount>  g_names{};  // each stretch's state name bits, 0 until the engine has the name
const solo_stretch_rules::Stretch* g_current = nullptr;
std::int64_t                       g_checkedAt = 0;

/// Looks up the names the engine did not have yet; true when any stretch of `location` has its name.
bool LookUpNames(std::wstring_view location) noexcept
try
{
    bool any = false;
    for (std::size_t i = 0; i < kCount; ++i)
    {
        const solo_stretch_rules::Stretch& stretch = solo_stretch_rules::kStretches[i];
        if (!players::field_hold::SameIgnoringCase(stretch.area, location))
        {
            continue;
        }
        if (g_names[i] == 0)
        {
            g_names[i] = static_cast<std::int64_t>(platform::FindName(std::wstring(stretch.state).c_str()));
            if (g_names[i] != 0)
            {
                platform::LogDebug(L"solo stretch: the engine has the name {} ({})", stretch.state, stretch.what);
            }
        }
        any = any || g_names[i] != 0;
    }
    return any;
}
catch (...)
{
    return false;
}

}  // namespace

const solo_stretch_rules::Stretch* Current(std::wstring_view location) noexcept
{
    if (!solo_stretch_rules::InArea(location))
    {
        g_current = nullptr;
        return nullptr;
    }
    const std::int64_t now = platform::NowMs();
    if (now - g_checkedAt < kCheckMs)
    {
        return g_current;
    }
    g_checkedAt              = now;
    const std::uint8_t* sm   = field_root::StateManager();
    if (sm == nullptr)
    {
        return g_current;
    }
    if (!LookUpNames(location))
    {
        g_current = nullptr;  // the level's names are not in yet: no stretch of it can run
        return nullptr;
    }
    const solo_stretch_rules::Stretch* found = nullptr;
    const world::state_slots::Walk     walk  = world::state_slots::ForEach(sm, [&](const std::uint8_t* slot) noexcept {
        std::int64_t state = 0;
        if (!platform::Read(slot + facts::kStateSlotState, state) || state == 0)
        {
            return false;
        }
        for (std::size_t i = 0; i < kCount; ++i)
        {
            if (g_names[i] == state)
            {
                found = &solo_stretch_rules::kStretches[i];
                return true;
            }
        }
        return false;
    });
    if (walk != world::state_slots::Walk::Cut)
    {
        g_current = found;
    }
    return g_current;
}

}  // namespace lss::players::solo_stretch
