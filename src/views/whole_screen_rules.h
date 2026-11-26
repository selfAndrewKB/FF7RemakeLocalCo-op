#pragma once

// Whether the game shows something that takes the whole screen: the decision, pure (host-tested,
// tests/whole_screen_rules_test.cpp), over the signals views/whole_screen.cpp reads each tick (views/whole_screen.h
// names the game state behind each one). The reason is what the one-window single view collapses the split for
// (players/single_view.h; views/column_source.h Why::WholeScreen): the menus, the cutscenes, the minigames the game's
// own signals pick up, the scripted talks and events that take the game's event camera (not a free talk in the field
// camera or a field pickup, which hold the field control lock only; those play on every view), the gathering a story
// rail camera frames before its scene (views/rail_scene_rules.h), a summon's introduction, and the battle camera shots
// the game itself plays as scenes. The signals and their order:
// research/RE-lifecycle-world.md, research/RE-summon-seats.md, research/RE-scene-like-battle-shots.md.

#include <cstdint>
#include <string_view>

namespace lss::views::whole_screen {

/// The battle camera shots' modes (research/RE-scene-like-battle-shots.md): the game gives each shot one from its
/// row. Mode 3 is the scene-like kind: active on every player's camera, shown over the command menu, no summon
/// while it plays: a boss's phase change, a summon's entry or special, a boss's finish. The other modes play from a
/// player's side and stay split: 0 grabs and targeted specials, 2 limit breaks, 1 stagger shots.
inline constexpr std::uint8_t kShotModeScene = 3;
inline constexpr std::uint8_t kShotModeNone  = 4;  // no shot applied

/// The game's signals, as read this tick.
struct Signals
{
    bool         readable  = false;  // the game state was read this tick (false: nothing below is known)
    std::uint8_t gameState = 0;      // EGameState (players/game_state.h)
    std::uint8_t menuKind  = 0;      // the pause menu's kind (EEndSystemPauseMenuKind), for the log
    bool scriptMenu  = false;  // an on/off menu id is on: 72 main menu, 73 shop, 74 map journal, 75/76 tutorial
    bool arena       = false;  // on/off 78 ShowColosseumMenu: a VR simulator or colosseum session, menus and fights alike
    bool minigameBit = false;  // the controller-exclusion bit 21 (DisableController_MiniGame) of the field lock mask
    bool inBattle    = false;  // the field battle state says a battle is on
    bool shopUp      = false;  // the shop UI's own "a shop is up" byte (a shop runs in the field state)
    bool pauseWidget = false;  // the game's IsPauseMenuClosed says a pause-family menu is alive
    bool cutscene    = false;  // the cutscene manager plays a scene
    bool eventCamera = false;  // the event camera's slot (18) is active on player 1's camera manager: a scripted talk or
                               // an event
    bool sceneHeld   = false;  // a scene holds the players: the cutscene playing, or the field control lock outside
                               // player 1's own move (a talk, an event; never a rail camera)
    bool railScene   = false;  // a story rail camera runs (views/rail_scene_rules.h); a reason only with sceneHeld
    bool skippable   = false;  // on/off 12 ShowSkipPauseMenu: a skippable scene
    bool skipping    = false;  // the cutscene manager's skip byte (the scene fast-forwards under black)
    bool black       = false;  // on/off 39, 40 or 53: a held black screen
    bool loading     = false;  // on/off 41: the loading screen
    bool minigame    = false;  // on/off 36 MiniGamePlaying (an act's exclusion row or Fort Condor)
    std::uint64_t minigameAct = 0;  // who turned 36 on: the act's FName (0 while off), for the log
    bool bike        = false;  // a bike chase: the game's own test of its shared bike state
    bool title       = false;  // the field root's location is the title's
    std::uint8_t summonState = 0;  // the summon manager's state (0 without a manager; 5 a summon's call, 6 a summon present)
    std::uint8_t summonEvent = 0;  // the event lock it holds (1 the call's introduction, 2 the departing summon's cutscene)
    std::uint8_t shotMode    = kShotModeNone;  // the mode of the battle camera shot the operators applied last tick
                                               // (none also outside a battle)

    bool operator==(const Signals&) const noexcept = default;  // every field (the log's change test)
};

/// A scene-like battle shot plays, in a battle (outside one the battle system is gone and nothing is read).
constexpr bool SceneShot(const Signals& s) noexcept
{
    return s.inBattle && s.shotMode == kShotModeScene;
}

/// The summon manager's states and event lock (research/RE-summon-seats.md, the introduction's section).
inline constexpr std::uint8_t kSummonStateCall    = 5;
inline constexpr std::uint8_t kSummonStatePresent = 6;
inline constexpr std::uint8_t kSummonEventCall    = 1;

/// A summon's introduction plays: from its call (state 5, the camera started, before the event lock's first tick) while
/// the manager holds the call's event lock (state 6 with lock 1), until the summon's entry ends and the battle resumes.
/// The summon's fight (lock 0) and its departure (lock 2, a cutscene of its own) are not the introduction.
constexpr bool SummonCall(const Signals& s) noexcept
{
    return s.summonState == kSummonStateCall || (s.summonState == kSummonStatePresent && s.summonEvent == kSummonEventCall);
}

/// The first reason that holds, in this order.
enum class Reason : std::uint8_t
{
    None,
    PauseMenu,       // EGameState 8: a pause menu owns the screen (main menu, map, battle pause, game over, colosseum)
    CinemaPause,     // EGameState 7: the pause during a cutscene
    ChapterPause,    // EGameState 10: the pause during a chapter start
    ScriptMenu,      // an on/off menu id (a script-opened menu, shop, tutorial)
    Shop,            // the shop UI's own byte
    PauseWidget,     // a pause-family widget alive (a Blueprint-opened pause menu, Libra from the main menu)
    ArenaMenu,       // a VR simulator or colosseum session outside its fights (78 with bit 21, not in battle): its menus
    Minigame,        // on/off 36
    Bike,            // a bike chase (chapters 4 and 18)
    SummonCall,      // a summon's introduction (the summon manager's call and its event lock)
    SceneShot,       // a scene-like battle camera shot (mode 3)
    Cutscene,        // the cutscene manager playing
    EventCamera,     // the event camera on player 1's manager while a scene holds the players, outside a battle (a
                     // scripted talk's angles, an event)
    RailScene,       // a rail camera from views/rail_scene_rules.h while a scene holds the players, outside a battle
                     // (the walk under it stays split, as every other rail does)
    SkippableScene,  // on/off 12
    CutsceneSkip,    // the skip byte
    Black,           // a held black screen
    Loading,         // the loading screen
    Title,
};

/// EGameState's pause states (research/RE-lifecycle-world.md).
inline constexpr std::uint8_t kStateCinemaPause  = 7;
inline constexpr std::uint8_t kStatePauseMenu    = 8;
inline constexpr std::uint8_t kStateChapterPause = 10;

/// The title's location name as the field root carries it (players/game_state.h `game.location`; seen live).
inline constexpr std::wstring_view kTitleLocation = L"005-TITLB";

constexpr bool IsTitle(std::wstring_view location) noexcept
{
    return location == kTitleLocation;
}

constexpr Reason ReasonOf(const Signals& s) noexcept
{
    if (!s.readable)
    {
        return Reason::None;
    }
    if (s.gameState == kStatePauseMenu)
    {
        return Reason::PauseMenu;
    }
    if (s.gameState == kStateCinemaPause)
    {
        return Reason::CinemaPause;
    }
    if (s.gameState == kStateChapterPause)
    {
        return Reason::ChapterPause;
    }
    if (s.scriptMenu)
    {
        return Reason::ScriptMenu;
    }
    if (s.shopUp)
    {
        return Reason::Shop;
    }
    if (s.pauseWidget)
    {
        return Reason::PauseWidget;
    }
    if (s.arena && s.minigameBit && !s.inBattle)
    {
        return Reason::ArenaMenu;
    }
    if (s.minigame)
    {
        return Reason::Minigame;
    }
    if (s.bike)
    {
        return Reason::Bike;
    }
    if (SummonCall(s))
    {
        return Reason::SummonCall;
    }
    if (SceneShot(s))
    {
        return Reason::SceneShot;
    }
    if (s.cutscene)
    {
        return Reason::Cutscene;
    }
    if (s.eventCamera && s.sceneHeld && !s.inBattle)
    {
        return Reason::EventCamera;
    }
    if (s.railScene && s.sceneHeld && !s.inBattle)
    {
        return Reason::RailScene;
    }
    if (s.skippable)
    {
        return Reason::SkippableScene;
    }
    if (s.skipping)
    {
        return Reason::CutsceneSkip;
    }
    if (s.black)
    {
        return Reason::Black;
    }
    if (s.loading)
    {
        return Reason::Loading;
    }
    return s.title ? Reason::Title : Reason::None;
}

/// A menu's screen: a pause menu of any kind, a script-opened menu (a tutorial among them), a shop, a pause-family
/// widget, a VR simulator or colosseum menu. The game lays these pages out for a 16:9 picture only (a wider layout puts
/// the panels anchored to an edge apart from the centred ones), so a wider view lays them out in its centred 16:9 part,
/// as single player shows them on that monitor (hud/overlay_layout.h). The title (`title`, whatever the reason: its menu is a
/// pause-family widget) is not one: its menu stands in a 3D scene and its layout holds at any width (the list at the
/// left edge, the header at the right).
inline constexpr float kMenuPageAspect = 16.0f / 9.0f;  // the shape the game lays its menu pages out for
constexpr bool IsMenu(Reason reason, bool title) noexcept
{
    if (title)
    {
        return false;
    }
    switch (reason)
    {
        case Reason::PauseMenu:
        case Reason::CinemaPause:
        case Reason::ChapterPause:
        case Reason::ScriptMenu:
        case Reason::Shop:
        case Reason::PauseWidget:
        case Reason::ArenaMenu: return true;
        default: return false;
    }
}

/// A real-time scene's screen: a cutscene (its skip and skippable stretch with it), a scripted talk or event on the event
/// camera, a story rail camera's gathering, a summon's introduction, a scene-like battle shot. Its picture is the world
/// through the camera, with no page laid out for 16:9 over it, so one window shows it at the window's width, as a
/// monitor row's wider column does (views/main_camera_shape.h). Menus, minigames, a bike chase, black and loading
/// screens are not; nor is the title (`title`).
constexpr bool IsScene(Reason reason, bool title) noexcept
{
    if (title)
    {
        return false;
    }
    switch (reason)
    {
        case Reason::SummonCall:
        case Reason::SceneShot:
        case Reason::Cutscene:
        case Reason::EventCamera:
        case Reason::RailScene:
        case Reason::SkippableScene:
        case Reason::CutsceneSkip: return true;
        default: return false;
    }
}

/// How many ticks a minigame moment outlives on/off 36: a minigame segment runs as chained acts (the Reactor 5 lock
/// segment's phases, seen live), and 36 is off for the one tick between an act's release (its step 10) and the
/// next act's start (its step 2; research/RE-minigame-signal.md), which would flash the split for a frame. The
/// mod's own bridge over the game's gap [ASSUMPTION: three ticks cover every chain; the gap seen was one tick].
inline constexpr unsigned kMinigameGapTicks = 3;

/// The next count of ticks off: 0 on a tick whose own reason is Minigame, else one more up to kMinigameGapTicks + 1
/// (where it stays: "off for longer than the bridge").
constexpr unsigned NextTicksOff(Reason raw, unsigned ticksOff) noexcept
{
    return raw == Reason::Minigame ? 0 : ticksOff <= kMinigameGapTicks ? ticksOff + 1 : ticksOff;
}

/// This tick's reason with the bridge: `now` is this tick's by the signals, `last` the tick before's, `ticksOff` the
/// count NextTicksOff keeps (ticks since this tick's own reason was last Minigame; 1 on the first). A minigame moment
/// holds while nothing else takes the screen and the gap is within kMinigameGapTicks; any other reason, and a longer
/// gap, end it.
constexpr Reason BridgeActGap(Reason now, Reason last, unsigned ticksOff) noexcept
{
    return now == Reason::None && last == Reason::Minigame && ticksOff <= kMinigameGapTicks ? Reason::Minigame : now;
}

/// For the log.
constexpr const wchar_t* NameOf(Reason reason) noexcept
{
    switch (reason)
    {
        case Reason::None: return L"none";
        case Reason::PauseMenu: return L"a pause menu (game state 8)";
        case Reason::CinemaPause: return L"the cutscene pause (game state 7)";
        case Reason::ChapterPause: return L"the chapter-start pause (game state 10)";
        case Reason::ScriptMenu: return L"a script-opened menu (the on/off table)";
        case Reason::Shop: return L"a shop";
        case Reason::PauseWidget: return L"a pause-family menu (IsPauseMenuClosed)";
        case Reason::ArenaMenu: return L"a VR simulator or colosseum menu (on/off 78 with the minigame bit, not in battle)";
        case Reason::Minigame: return L"a minigame (on/off 36)";
        case Reason::Bike: return L"a bike chase";
        case Reason::SummonCall: return L"a summon's introduction";
        case Reason::SceneShot: return L"a scene-like battle shot (mode 3: a phase change, a summon's entry or special, a boss's finish)";
        case Reason::Cutscene: return L"a cutscene";
        case Reason::EventCamera: return L"an event camera (a scripted talk, an event; slot 18 on player 1's manager)";
        case Reason::RailScene: return L"a story rail camera while a scene holds the players (views/rail_scene_rules.h)";
        case Reason::SkippableScene: return L"a skippable scene (on/off 12)";
        case Reason::CutsceneSkip: return L"a cutscene skip";
        case Reason::Black: return L"a held black screen";
        case Reason::Loading: return L"the loading screen";
        case Reason::Title: return L"the title";
    }
    return L"?";
}

}  // namespace lss::views::whole_screen
