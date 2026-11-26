#pragma once

// Whether the level is in a story stretch the game plays with player 1's character alone (players/solo_stretch_rules.h):
// the level state that marks it among the state manager's active slots. The session takes players 2 and 3 out at its
// start, holds every join while it runs and lets them join again at its end (players/session).
//
// Read every quarter second, and only while the field's location has a stretch (world/state_marks.h: one walk of the
// active list, the names looked up once the engine has them, a cut walk keeping the last answer).
// Logged: Debug when a marking name is first found; the session logs the stretch's start and end at Info.

#include "players/solo_stretch_rules.h"

#include <string_view>

namespace lss::players::solo_stretch {

/// Game thread. The stretch running now, or null; `location` the field's location text (game_state's).
const solo_stretch_rules::Stretch* Current(std::wstring_view location) noexcept;

}  // namespace lss::players::solo_stretch
