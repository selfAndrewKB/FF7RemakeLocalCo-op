#pragma once

// An NPC whose talk the story plays once is player 1's (research/RE-story-talks.md).
//
// A further player's press of an NPC sends its talk trigger as player 1's press does (the press reads no leader), so
// every talk plays whoever pressed and nothing is lost. But a talk the story plays once is written around Cloud: its
// lines name him, many move him to their marks, and the story step it starts would run on the further player's timing,
// with player 1's character brought over from wherever it stood (world/talk_gather.h). So such an NPC is player 1's while
// its talk state (the game's state slot for the object's talk attribute) is one of those talks, and every player's
// otherwise: repeatable chatter, shops and the NPC's later talks stay theirs. The talks are listed from the game's field
// tables by tools/story_talks.py (world/story_talk_table.h, the rules in its description): a press that takes the prompt
// away for good and starts a story flag, a cutscene, a step another object waits on, or Cloud's own placement.
// Judged per NPC and talk state (the state read at each ask, the verdict kept until it changes; while the object's states
// are unread its last verdict stands). Nothing when the game's slot lookup is missing (world/state_slots.h): every player
// may then start them. Logged: Info at
// install and when an NPC becomes player 1's or every player's again, Debug at an NPC first met in a talk every player
// may start; the `world.story-talks` reading lists the NPCs met. Game thread.

#include <cstdint>

namespace lss::platform {
class GameImage;
}

namespace lss::world::story_talks {

/// Registers the reading. Always true (the table is compiled in; the slot reads are state_slots').
bool Install(const platform::GameImage& image) noexcept;

/// Whether the NPC `object` (its level object name, the field target's name) is in a talk the story plays once now.
/// False when it has no talk slot or its slot is in no state; its last verdict while its states are unread.
bool Held(std::uint64_t object) noexcept;

}  // namespace lss::world::story_talks
