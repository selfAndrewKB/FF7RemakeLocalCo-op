#pragma once

// Whether a talk target's talk state starts a talk the story plays once: a lookup in world/story_talk_table.h (written by
// tools/story_talks.py from the game's field tables). Names compare without ASCII case, as the game's names do (the
// level names are ASCII; no locale is consulted). Pure; host-tested (tests/story_talk_rules_test.cpp).

#include "world/story_talk_table.h"

#include <cstddef>
#include <string_view>

namespace lss::world::story_talk_rules {

constexpr wchar_t AsciiLower(wchar_t c) noexcept
{
    return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

constexpr bool SameName(std::wstring_view a, std::wstring_view b) noexcept
{
    if (a.size() != b.size())
    {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        if (AsciiLower(a[i]) != AsciiLower(b[i]))
        {
            return false;
        }
    }
    return true;
}

/// `object` (a talk target's level object name) in `state` (its talk attribute's current state) starts a story talk.
inline bool Listed(std::wstring_view object, std::wstring_view state) noexcept
{
    for (const story_talk_table::Entry& entry : story_talk_table::kEntries)
    {
        if (SameName(object, entry.object) && SameName(state, entry.state))
        {
            return true;
        }
    }
    return false;
}

}  // namespace lss::world::story_talk_rules
