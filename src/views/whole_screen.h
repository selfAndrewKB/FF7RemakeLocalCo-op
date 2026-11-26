#pragma once

// Whether the game shows something that takes the whole screen, from the game's own state: the reason the
// one-window single view collapses the split (players/single_view.h applies it; views/column_source.h decides it as
// Why::WholeScreen). In one window cutscenes, menus and minigames collapse to the engine's single view,
// and so do the scripted talks and events that take the game's event camera; the mirror look stays the monitor row's.
// No more than those: a free talk or a field pickup, which hold the field control lock only, play on every view.
// The signals are the ones the research located
// (research/RE-lifecycle-world.md; RE-pause-menu-any-pad.md; RE-shop-two.md), most of them read by
// another module already, so this one reads through them:
//   - the game state (players/game_state.h): 8 a pause menu owns the screen (the main menu, the map, battle pause,
//     game over, colosseum, the script-opened pause menus), 7 the pause during a cutscene, 10 the chapter-start
//     pause; the menu's kind names which;
//   - the on/off table (players/field_root.h OnOff; Square Enix's EndFieldOnOffTable reference counts): the
//     script-opened menus 72-76; 12 ShowSkipPauseMenu (a skippable scene); 39, 40 and 53 a held black screen;
//     41 the loading screen; 36 MiniGamePlaying with its owner, the act's name (an act's exclusion row sets it from
//     data, Fort Condor natively, research/RE-minigame-signal.md; the Reactor 5 lock segment's acts set it, seen
//     live), the moment held over the one-tick gap between a segment's chained acts (whole_screen_rules.h
//     BridgeActGap, the mod's own bridge);
//   - the shop UI's own "a shop is up" byte (players/game_state.h ShopUp: a shop runs in the field state) and the
//     game's own IsPauseMenuClosed (PauseWidgetAlive: a Blueprint-opened pause menu, Libra from the main menu);
//   - through views/scene_camera.h's read (ReadSceneNow; nothing of these is known while its globals failed their
//     check): the cutscene manager playing, its skip byte, and the lock mask's bit 21 for the arena rule below. The
//     lock itself is no reason: read as one, a talk, a shop's talk, an event, a pickup and a one-frame transition
//     (bits 0, 2, 20 and 1) would each collapse the window, where only menus, cutscenes, minigames and the event
//     camera, below, are meant to;
//   - the event camera (views/scene_camera.h SlotActive: the event camera system's slot 18 active on player 1's
//     manager, research/RE-cutscene-camera-two.md) while a scene holds the players (the field lock outside
//     player 1's own move, or the cutscene), outside a battle: a scripted talk runs on it with the game's
//     own angles and cuts, the HUD off and the speakers alone in frame, and those are shown single: they are cutscenes
//     in all but that they cannot be skipped; a free talk keeps the field
//     camera's slot 24 and stays split (live: Chadley's scripted talk on 18, the armed leader's free talk on 24; the
//     talk camera's slot 14, a look-at a shop uses, is not counted [ASSUMPTION: no free talk seen on 14]);
//   - a story rail camera (views/rail_scene.h: its camera manager's level state) while a scene holds the players,
//     outside a battle: the gathering before its scene; a rail camera writes slot 14 and holds no lock
//     (research/RE-rail-camera-collapse.md), so the walk under it, and under every other rail, stays split;
//   - a VR simulator or colosseum session (on/off 78 ShowColosseumMenu, held for the whole session; research/
//     RE-minigame-signal.md): its menus and results collapse (78 with the controller-exclusion bit 21 outside a
//     battle; the pause state covers the rest), its fights stay split (12 is not counted under 78,
//     and bit 21 counts only outside a battle);
//   - a bike chase (chapters 4 and 18): the game's own test of its shared bike state (research/RE-minigame-signal.md:
//     the chases are a mode of their own, neither a cutscene nor an act with on/off 36; Fort Condor holds the
//     controller-exclusion bit 21 for its whole act and 36 with it);
//   - a summon's introduction: the summon manager's call (its state) and the event lock it takes for the call, until
//     the summon's entry ends and the battle resumes (research/RE-summon-seats.md); a battle camera sequence the game
//     plays as one moment for the whole party, whoever called; the summon's fight stays split, and its departure is a
//     cutscene of the game's own;
//   - a scene-like battle camera shot, in a battle: the kind the game gives each shot from its row, read as the game's
//     own summon check reads it (battle/sequence_camera.h AppliedShotMode; research/RE-scene-like-battle-shots.md).
//     The scene-like kind plays on every player's camera and over the command menu: a boss's phase change, a summon's
//     entry or special, a boss's finish. Grabs and targeted specials, limit breaks and stagger shots play from a
//     player's side and stay split. Read one tick late (the operators' last apply);
//   - the title, by the field root's location name.
// Read once per engine tick before the session (Tick): logged at Info when something takes the whole screen or lets
// go, at Debug for a reason changing within a moment, for the hold over a gap between acts, and for each change of
// the signals; Shown() answers this tick's, Current() names it (the pads' share of a minigame or a bike chase reads
// it: players/menu_pads.h).
// The reads patch nothing. Reading `whole-screen`. Game thread.

#include "views/whole_screen_rules.h"

namespace lss::platform {
class GameImage;
}

namespace lss::views::whole_screen {

/// Rebases the bike state's globals and the summon manager's, and registers the reading. A global outside the image is
/// logged and its signal not read (the bike chase, a summon's introduction); the rest is another module's. Always true.
bool Install(const platform::GameImage& image) noexcept;

/// Once per engine tick, after the game state's tick: reads the signals (the event camera's slot on player 1's
/// camera manager, null when player 1 has none), logs what changed.
void Tick(const void* managerOne) noexcept;

/// The game shows something that takes the whole screen this tick.
bool Shown() noexcept;

/// This tick's reason, the hold over an act gap included (Reason::None while nothing takes the whole screen).
Reason Current() noexcept;

/// A menu's page takes the screen this tick (whole_screen_rules.h IsMenu: the title's menu not counted).
bool MenuShown() noexcept;

/// A real-time scene takes the screen this tick (whole_screen_rules.h IsScene: the title not counted).
bool SceneShown() noexcept;

}  // namespace lss::views::whole_screen
