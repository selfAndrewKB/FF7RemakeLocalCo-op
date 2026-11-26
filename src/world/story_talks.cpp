#include "world/story_talks.h"

#include "control/registry.h"
#include "engine_facts.h"
#include "platform/guarded.h"
#include "platform/log.h"
#include "platform/name_text.h"
#include "world/state_slots.h"
#include "world/story_talk_rules.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

namespace lss::world::story_talks {

namespace {

/// The verdict kept for an NPC, with the talk state it was judged in.
struct Verdict
{
    std::int64_t state = 0;
    bool         held  = false;
};

// Game thread. Level objects keep their names for the session, so the map only grows with the NPCs the pick meets.
std::unordered_map<std::uint64_t, Verdict> g_verdicts;

std::wstring Reading()
{
    std::vector<std::wstring> held, free;
    for (const auto& [object, verdict] : g_verdicts)
    {
        (verdict.held ? held : free)
            .push_back(std::format(L"{} ({})", platform::NameText(object),
                                   verdict.state == 0 ? std::wstring(L"none") : platform::NameText(static_cast<std::uint64_t>(verdict.state))));
    }
    const auto join = [](std::vector<std::wstring>& list, const wchar_t* none) {
        std::sort(list.begin(), list.end());
        std::wstring text;
        for (const std::wstring& item : list)
        {
            text += (text.empty() ? L"" : L", ") + item;
        }
        return text.empty() ? std::wstring(none) : text;
    };
    return std::format(L"{} story talks listed; player 1's as last judged: {}; every player's: {}",
                       std::size(story_talk_table::kEntries), join(held, L"none"), join(free, L"none met"));
}

}  // namespace

bool Install(const platform::GameImage&) noexcept
{
    control::Register({.name  = L"world.story-talks",
                       .shape = control::Shape::Text,
                       .help  = L"(read only) the NPCs a further player's pick met: each one's talk state, and whether it is "
                                L"a talk the story plays once (player 1's)",
                       .get   = [] {
                           try
                           {
                               return control::Value{Reading()};
                           }
                           catch (...)
                           {
                               return control::Value{std::wstring(L"unreadable (an exception)")};
                           }
                       }});
    platform::Log(L"story talks: installed ({} talks the story plays once are player 1's while an NPC waits in them)",
                  std::size(story_talk_table::kEntries));
    return true;
}

bool Held(std::uint64_t object) noexcept
try
{
    const state_slots::FoundSlot found = state_slots::ObjectSlot(object, facts::kStateAttributeTalk);
    std::int64_t                 state = 0;
    const auto                   known = g_verdicts.find(object);
    // Unread while the object's states load: the last verdict stands (a talk the story waits on stays player 1's).
    if (found.why == state_slots::Lookup::NotLoaded ||
        (found.slot != nullptr && !platform::Read(found.slot + facts::kStateSlotState, state)))
    {
        return known != g_verdicts.end() && known->second.held;
    }
    if (known != g_verdicts.end() && known->second.state == state)
    {
        return known->second.held;
    }
    // No talk slot, or a slot in no state: no talk to hold.
    const std::wstring stateName = state == 0 ? std::wstring(L"none") : platform::NameText(static_cast<std::uint64_t>(state));
    const bool         held      = state != 0 && story_talk_rules::Listed(platform::NameText(object), stateName);
    const bool         first     = known == g_verdicts.end();
    const bool         changed   = !first && known->second.held != held;
    g_verdicts[object]           = Verdict{.state = state, .held = held};
    if (held && (first || changed))
    {
        platform::Log(L"story talks: {} is player 1's: its talk {} is one the story plays once", platform::NameText(object), stateName);
    }
    else if (changed)
    {
        platform::Log(L"story talks: {} is every player's: its talk is now {}", platform::NameText(object), stateName);
    }
    else if (first && platform::Enabled(platform::Level::Debug))
    {
        platform::LogDebug(L"story talks: {} is every player's: its talk {} plays again or is no story step",
                           platform::NameText(object), stateName);
    }
    return held;
}
catch (...)
{
    return false;
}

}  // namespace lss::world::story_talks
