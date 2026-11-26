#pragma once

// The level's states as the state manager keeps them, read for the modules that judge them (players/lead_gate's
// waiters and paths, world/stuck_spots' repair, world/story_boxes' triggers, world/story_talks): the active list walked
// slot by slot, an object's slot for one attribute by the game's own lookup, each slot's object, current state and state
// row, a state row's triggers with the next state each one leads to (same index), and the state rows by name
// (research/RE-stuck-spot-repair.md, RE-lead-arrival-wait.md). Reads only, each one guarded; game thread, where the
// game changes the slots.

#include "engine_facts.h"
#include "platform/guarded.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace lss::platform {
class GameImage;
}

namespace lss::world::state_slots {

/// Finds the game's slot lookup (an object's slot for an attribute, and whether its base slot is loaded). False (logged)
/// when either is not where the facts say: ObjectSlot then answers null.
bool Install(const platform::GameImage& image) noexcept;

/// How ObjectSlot answered.
enum class Lookup : std::uint8_t
{
    Found,
    NoSlot,     // the object's states are loaded, but it has no slot for that attribute
    NotLoaded,  // the object's states are not loaded (or the lookup is not installed, or no state manager)
};

/// An object's slot as ObjectSlot found it, and how.
struct FoundSlot
{
    const std::uint8_t* slot = nullptr;
    Lookup              why  = Lookup::NotLoaded;
};

/// The state manager's slot of `object` (its level object name) for `attribute` (facts::kStateAttribute*), as the game's
/// own reads find it: the object's base slot loaded, then the attribute's index; a null slot with `why` NoSlot or
/// NotLoaded.
FoundSlot ObjectSlot(std::uint64_t object, std::int32_t attribute) noexcept;

/// An active slot: its level object, its current state and that state's row (null when unread).
struct Slot
{
    std::int64_t        object = 0, state = 0;
    const std::uint8_t* row    = nullptr;
};

/// The state manager `sm`'s slot at `index` in its slot array; null when out of range or unread.
inline const std::uint8_t* SlotAt(const std::uint8_t* sm, std::int32_t index) noexcept
{
    const std::uint8_t* slot = nullptr;
    if (index < 0 || static_cast<std::uint32_t>(index) >= facts::kStateManagerSlotCount ||
        !platform::Read(sm + facts::kStateManagerSlots + 8u * static_cast<std::uint32_t>(index), slot))
    {
        return nullptr;
    }
    return slot;
}

/// How a walk of the active list ended: `fn` stopped it, the list ended (its last node's next is null, as the game
/// leaves it, or the walk came back to the list object), or the walk was cut short (a node, an index or a slot pointer
/// unread, or the cap reached): a census that must be whole treats Cut as a failure.
enum class Walk : std::uint8_t
{
    Stopped,
    Ended,
    Cut,
};

/// Walks the state manager `sm`'s active list, calling `fn(slot)` (or `fn(slot, index)`) with each active slot's address
/// and its index in the slot array (the list's node names it) until `fn` returns true or the list ends; capped at the
/// slot array's size.
template <typename Fn>
Walk ForEach(const std::uint8_t* sm, Fn&& fn) noexcept
{
    const std::uint8_t* node = nullptr;
    const std::uint8_t* end  = sm + facts::kStateManagerActiveList;
    if (!platform::Read(sm + facts::kStateManagerActiveHead, node))
    {
        return Walk::Cut;
    }
    bool whole = true;
    for (std::uint32_t n = 0; node != nullptr && node != end; ++n)
    {
        if (n == facts::kStateManagerSlotCount)
        {
            return Walk::Cut;
        }
        std::int32_t        index = -1;
        const std::uint8_t* slot  = nullptr;
        if (platform::Read(node + facts::kStateNodeSlotIndex, index) && (slot = SlotAt(sm, index)) != nullptr)
        {
            bool stop = false;
            if constexpr (std::is_invocable_v<Fn&, const std::uint8_t*, std::uint32_t>)
            {
                stop = fn(slot, static_cast<std::uint32_t>(index));
            }
            else
            {
                stop = fn(slot);
            }
            if (stop)
            {
                return Walk::Stopped;
            }
        }
        else
        {
            whole = false;
        }
        if (!platform::Read(node + facts::kStateNodeNext, node))
        {
            return Walk::Cut;
        }
    }
    return whole ? Walk::Ended : Walk::Cut;
}

/// The state manager's active slots (object, state, row), capped at the slot array's size.
std::vector<Slot> Active(const std::uint8_t* sm) noexcept;

/// An FString's text (`data` pointer, `num` count with the terminator), guarded and capped at `cap` characters.
std::wstring Text(const std::uint8_t* fstring, std::size_t cap) noexcept;

/// The state row named `state` (the game's state-change tables); null if unknown.
const std::uint8_t* StateRow(const std::wstring& state) noexcept;

/// A state row's triggers, the ones the game reads (None entries included: the game stops at the first). May throw
/// (allocation): callers catch.
std::vector<std::int64_t> Triggers(const std::uint8_t* row);

/// The next state a row's trigger at `index` leads to (its NextStateChange entry at the same index, read whole);
/// nullopt when the row's list is shorter or cannot be read; an empty text when that entry is empty.
std::optional<std::wstring> NextStateAt(const std::uint8_t* row, std::size_t index) noexcept;

/// A row's next states, the empty ones skipped, at most one per trigger the game reads.
std::vector<std::wstring> NextStates(const std::uint8_t* row) noexcept;

/// One trigger a state waits on and the next state it leads to (nullopt when the row's next list is shorter or unread).
struct Step
{
    std::int64_t                trigger = 0;
    std::optional<std::wstring> next;
};

/// A state row's steps as the game reads them: its triggers up to the first None, each with its next state. May throw
/// (allocation): callers catch.
std::vector<Step> Steps(const std::uint8_t* row);

/// The acts a state row starts on entry: each of its enter actions that names an act group gives the group's acts (the
/// group tables tried first, as ActSequence_QueueActionOrGroup does), any other the name itself. May throw (allocation):
/// callers catch.
std::vector<std::int64_t> EnteredActs(const std::uint8_t* row);

}  // namespace lss::world::state_slots
