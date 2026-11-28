#pragma once

// A player's Sonon in INTERmission gets moves the game made for his Synergy (research/RE-sonon-moveset.md,
// RE-sonon-build-facts.md). The game reads a weapon's first normal attack, first aerial attack and Triangle move from
// the equipped weapon's Equipment row on each press, and chains a combo by the row names (the step number in place of
// the name's last character). While a player holds Sonon, his three staffs' rows carry, each picked on the console
// from facts::kSononGroundChains, kSononOpeners, kSononFinishers, kSononAerialChains and kSononTriangleMoves (the first
// the default):
//   - the ground combo (`sonon.ground`): his own combo, or the first step of a chain the game runs. His own combo is
//     his own two steps with an opener before them (`sonon.opener`) and a finisher after them (`sonon.finisher`), set a
//     step at a time: once a step has started, the first step names the chain of the step after it and the game's own
//     next-step setter gives that step's digit. The opener is named only while nothing runs or the running move admits
//     any move, as its cancel class would cut his other moves at once. Each press stays the game's (its resolver,
//     cancel windows and start; research/RE-sonon-combo-steps.md);
//   - the aerial combo's first step (`sonon.aerial`);
//   - one Triangle move (`sonon.triangle`), so the game's own Triangle path starts it. The HUD's Triangle prompt shows
//     that move's ability Name, which the game's data leaves as the placeholder "attack": while the staffs' rows are in,
//     the picked move's row carries its word from facts::kSononTriangleLabels instead (research/RE-sonon-triangle-
//     label.md), and the game's own pane shows it the next time the HUD's slot takes him up;
//   - with his own combo, a hold-Square attack (`sonon.hold`): the game starts it once per hold; when it fires, his
//     Square switches between melee (his own combo, the hold throws) and ranged (the throw, the hold lunges back). To
//     come out mid-combo as Cloud's and Tifa's holds do (`sonon.queue`), the throw's ability row is also admitted by the
//     class his combo steps open early while it is the melee hold, and by the slam's follow-up window while it is his
//     ranged step (a tap in the slam throws as he lands); every row a press resolves to (each step of his own combo, the
//     throw, and the slam's row while his flurry runs, which a press there reads) keeps a press as long as his Synergy
//     finisher's row does, so a press anywhere in a move starts the next swing as soon as the move admits one and the
//     hold runs on through it. A move that opens the slam's follow-up window gives the hold no time (it resets the combo
//     count), so in ranged mode a Square held through one names the lunge as his first step once the slam has landed:
//     the waiting press starts it there, which is the hold back to melee, and the rest of that hold fires no melee hold
//     throw.
// His Synergy hits carry no ATB in the game's data, so while a player holds him their damage-source rows earn what a
// hit of his own earns (facts::kSononHitBonusTwins, the amount read from the twin's row; `sonon.hits`); the game's own
// hit code scales and adds it.
// His battle AI attacks through the same rows, so they are put back whenever his AI holds him (Synergy, the Synergy
// limit, a Sacrifice, a battle scene, no player in) and at removal; single player keeps his own moves. The Indurate
// Staff's buff still replaces both combos while it lasts (the game reads the buff first). A save keeps only the
// weapon's name, never a row.
// The Triangle's list and the prompt's word are blocks of the game's allocator, one per row, so a table the game tears
// down while it is in frees it as its own. Each row is known with the table slot it came from: a row whose table left
// its slot, or that the game wrote, is the game's again and its block goes with it; a row another table now covers is
// put back while its own table still holds it; a row already carrying the mod's combos or word is never saved as the
// game's. A lookup that faults decides nothing on that tick.
// Logging: Info at each apply and restore and at each switch of the hold's mode; Debug for each row, each move Sonon
// starts while the rows are in (with his ATB and the digit set), each change of the chain the next press takes, each
// press and release of Square, and a hold not fired 0.65 s after its press (both with the running move, the action
// state, the combo count, the hold's timer, the open cancel classes and the press the game keeps waiting).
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
