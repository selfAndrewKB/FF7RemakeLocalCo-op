#pragma once

// A player's Sonon in INTERmission gets moves the game made for his Synergy (research/RE-sonon-moveset.md,
// RE-sonon-build-facts.md). The game reads a weapon's first normal attack, first aerial attack and Triangle move from
// the equipped weapon's Equipment row on each press, and chains a combo by the row names (the step number in place of
// the name's last character). While a player holds Sonon, his three staffs' rows carry:
//   - the ground combo his Synergy answers make (the game then chains three steps);
//   - the aerial combo his Synergy answers make (four steps, the last a plunge to the ground);
//   - one Triangle move, so the game's own Triangle path starts it (default: a move he has nowhere else; the console's
//     `sonon.triangle` picks another of the safe ones, facts::kSononTriangleMoves).
// His battle AI attacks through the same rows, so they are put back whenever his AI holds him (Synergy, the Synergy
// limit, a Sacrifice, a battle scene, no player in) and at removal; single player keeps his own moves. The Indurate
// Staff's buff still replaces both combos while it lasts (the game reads the buff first). A save keeps only the
// weapon's name, never a row.
// The Triangle's list is a block of the game's allocator, one per row, so a table the game tears down while it is in
// frees it as its own. Each row is known with the table slot it came from: a row whose table left its slot, or that the
// game wrote, is the game's again and its block goes with it; a row another table now covers is put back while its own
// table still holds it; a row already carrying the mod's combos is never saved as the game's. A lookup that faults
// decides nothing on that tick.
// Logging: Info at each apply and restore; Debug for each row and for each move Sonon starts while the rows are in.
// Game thread (Tick); the console's settings are atomics.

namespace lss::platform {
class GameImage;
}

namespace lss::battle::sonon_moves {

/// Finds the Equipment rows' lookup and the game's allocator, and registers the console commands.
bool Install(const platform::GameImage& image) noexcept;
/// The rows put back.
void Remove() noexcept;

/// Game thread, once per frame: the rows in while a player holds Sonon, the game's otherwise.
void Tick() noexcept;

}  // namespace lss::battle::sonon_moves
