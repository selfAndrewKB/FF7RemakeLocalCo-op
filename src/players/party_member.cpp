#include "players/party_member.h"

#include "engine_facts.h"
#include "platform/guarded.h"
#include "platform/image.h"
#include "platform/log.h"
#include "platform/name_text.h"
#include "platform/verified_code.h"
#include "players/actor_fields.h"
#include "players/ai_move_guard.h"
#include "players/field_hold.h"
#include "players/field_root.h"
#include "players/game_globals.h"
#include "players/lead_gate.h"
#include "world/actor_place.h"
#include "world/catch_up_move.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>

namespace lss::players::party_member {

namespace {

using platform::Read;
using platform::ReadPointer;

using GetPlayerActorFn = void* (*)(void* partyManager, std::uint8_t variant, std::uint8_t type, bool alternate);
using ReconcileFn      = std::int64_t (*)(void* character800);
using SetActorTypeFn   = void (*)(void* character800, std::uint8_t type);
using LinkCommandFn    = std::uint8_t (*)();  // the game's char result: nonzero while Synergy is on

constexpr std::int32_t  kRows             = 3;      // the deployed formation's rows
constexpr std::uint8_t  kStatusSlots      = 8;      // the player types with a party status (EPlayerType below MAX)
constexpr std::size_t   kSeatSlots        = 3;      // player 1 and two further seats (scopes::kMaxPlayers)

GetPlayerActorFn g_getPlayerActor = nullptr;
ReconcileFn      g_reconcile      = nullptr;
SetActorTypeFn   g_setActorType   = nullptr;
LinkCommandFn    g_linkCommand    = nullptr;  // null: Synergy reads off and no member is handed for it
void**           g_partyManager   = nullptr;
std::uint8_t**   g_data           = nullptr;
const std::uint8_t* g_savePart    = nullptr;  // null: the main game's rule (battle support never plays)

// Game thread: this tick's Synergy and Sacrifice readings (TickSonon; the take tests read them), the battle-scene bit
// last read, and the save part last logged.
bool         g_synergyOn       = false;
std::uint8_t g_sacrificeState  = 0;
bool         g_scriptDrives    = false;
std::uint8_t g_savePartLogged  = 0xFF;

/// The formation as the game keeps it, the field leader (the anchor), the statuses, and player 1's character.
struct Party
{
    std::uint8_t  types[kRows]{facts::kPlayerTypeNone, facts::kPlayerTypeNone, facts::kPlayerTypeNone};
    std::uint8_t  fieldLeader = facts::kPlayerTypeNone;
    std::uint8_t  statuses[kStatusSlots]{};
    void*         leaderOne = nullptr;  // player 1's controller's LeaderCharacter
    void*         pawnOne   = nullptr;
    std::uint8_t* manager   = nullptr;
};

bool ReadParty(void* playerOneController, Party& out) noexcept
{
    std::uint8_t* data = nullptr;
    if (!Read(g_partyManager, out.manager) || out.manager == nullptr || !Read(out.manager + facts::kPartySlotTypes, out.types) ||
        !Read(g_data, data) || data == nullptr || !Read(data + facts::kDataFieldLeaderType, out.fieldLeader) ||
        !Read(data + facts::kDataPlayerStatus, out.statuses))
    {
        return false;
    }
    out.leaderOne = actor_fields::LeaderCharacter(playerOneController);
    out.pawnOne   = ReadPointer(playerOneController, facts::kControllerPawn);
    return true;
}

void* ActorOfType(const Party& party, std::uint8_t type) noexcept
{
    void* actor = nullptr;
    return type < facts::kPlayerTypeNone &&
                   platform::CallGuarded(g_getPlayerActor, actor, static_cast<void*>(party.manager), std::uint8_t{0}, type, false)
               ? actor
               : nullptr;
}

/// The ordinal of the field leader's row (0 if its type is not in the formation).
std::int32_t Anchor(const Party& party) noexcept
{
    for (std::int32_t i = 0; i < kRows; ++i)
    {
        if (party.types[i] == party.fieldLeader)
        {
            return i;
        }
    }
    return 0;
}

/// Player 1's character by its controller's leader or pawn (during a switch the pawn may name the old one for a tick:
/// the session's grace covers it).
bool IsPlayerOne(const Party& party, const void* actor) noexcept
{
    return actor != nullptr && (actor == party.leaderOne || actor == party.pawnOne);
}

/// The loaded save is in INTERmission, where the game counts a battle-support member as a party member (its party
/// count, its command lists): there a further player takes one, as the game itself treats one. The change is logged.
/// Game thread.
bool SupportPlays() noexcept
{
    std::uint8_t part = 0;
    if (g_savePart == nullptr || !Read(g_savePart, part))
    {
        return false;
    }
    if (part != g_savePartLogged)
    {
        g_savePartLogged = part;
        platform::Log(L"party member: the loaded save is in {} (game part {}): {}",
                      part == facts::kSavePartIntermission ? L"INTERmission" : L"the main game", part,
                      part == facts::kSavePartIntermission ? L"a battle-support member is a row a further player plays, as the game counts it"
                                                           : L"battle-support members wait, as the game's switch skips them");
    }
    return part == facts::kSavePartIntermission;
}

/// The rows a further player may play, by rank: the rows after the field leader's in the formation's order, wrapping,
/// that are not battle support (outside INTERmission: SupportPlays), and player 1's only while player 1 is away from
/// the field leader (on another row's
/// member: a battle leader, a switch; that row still counts as its rank's, and the field leader's character, left by
/// player 1, is played instead, while the field leader is a deployed member of the formation).
struct FreeRows
{
    std::int32_t ordinal[kRows]{};
    bool         playerOnes[kRows]{};  // that rank's row is player 1's character now
    std::int32_t count   = 0;
    bool         support = false;      // a row was skipped for its battle-support status
};

FreeRows FreeRowsOf(const Party& party) noexcept
{
    FreeRows           rows;
    const std::int32_t anchor           = Anchor(party);
    const bool         fieldInFormation = party.fieldLeader < kStatusSlots && party.types[anchor] == party.fieldLeader &&
                                  party.statuses[party.fieldLeader] == facts::kStatusParty;
    const bool playerOneOut = fieldInFormation && !IsPlayerOne(party, ActorOfType(party, party.fieldLeader));
    const bool supportPlays = SupportPlays();
    for (std::int32_t step = 1; step < kRows; ++step)
    {
        const std::int32_t ordinal = (anchor + step) % kRows;
        const std::uint8_t type    = party.types[ordinal];
        if (type >= kStatusSlots || type == party.fieldLeader)
        {
            continue;
        }
        if (party.statuses[type] == facts::kStatusBattleSupport && !supportPlays)
        {
            rows.support = true;
            continue;
        }
        const bool ones = IsPlayerOne(party, ActorOfType(party, type));
        if (ones && !playerOneOut)
        {
            continue;
        }
        rows.ordinal[rows.count]    = ordinal;
        rows.playerOnes[rows.count] = ones;
        ++rows.count;
    }
    return rows;
}

/// The formation ordinal rank `rank` (1..rows.count) gives: its row, or the field leader's (`anchor`) when that row is
/// player 1's character now.
std::int32_t RowOfRank(const FreeRows& rows, int rank, std::int32_t anchor) noexcept
{
    return rows.playerOnes[rank - 1] ? anchor : rows.ordinal[rank - 1];
}

/// Each seat's rank (party_rank_rules.h); [0] unused. Game thread.
std::array<int, kSeatSlots> g_rank{0, 1, 2};

/// The talk that holds the field lock is player 1's own and leaves the party where it stands (SetTalkKept). Game thread.
bool g_talkKept = false;

/// Synergy is on (the game's own getter); false without it, and the last reading when it faults (one bad call must not
/// move Sonon between his player and his AI).
bool SynergyOn() noexcept
{
    std::uint8_t on = 0;
    if (g_linkCommand == nullptr)
    {
        return false;
    }
    return platform::CallGuarded(g_linkCommand, on) ? on != 0 : g_synergyOn;
}

/// The party's actor of player type `type` (null when the party has none, or unread).
void* PartyActor(std::uint8_t type) noexcept
{
    Party party;
    return Read(g_partyManager, party.manager) && party.manager != nullptr ? ActorOfType(party, type) : nullptr;
}

/// Sonon's battle AI controller (null without Sonon, or unread).
const std::uint8_t* SononAi(const void* sonon) noexcept
{
    return sonon != nullptr ? static_cast<const std::uint8_t*>(actor_fields::BattleAi(sonon)) : nullptr;
}

/// A Sacrifice is asked for or running: from the request until its heal lands.
bool SacrificeUnderway(std::uint8_t state) noexcept
{
    return state >= facts::kSacrificeAsked && state < facts::kSacrificeHealLanded;
}

/// The Synergy limit's halves this tick: Yuffie's running, Sonon's queued for his AI, Sonon's running.
struct LimitHalves
{
    bool yuffie = false, queued = false, sonon = false;

    bool Any() const noexcept { return yuffie || queued || sonon; }
    bool operator==(const LimitHalves&) const = default;
};

/// The Synergy limit's hold: Yuffie's half began and nothing of the limit has run for kLimitQuietTicks since; the
/// halves last read, the ticks the hold has lasted, and a hold that ran out (it starts again only after a tick with no
/// half). Game thread.
constexpr unsigned kLimitQuietTicks = 15;    // ticks: his half starts from his AI's queue a tick or two after it is asked
constexpr unsigned kLimitMostTicks  = 2400;  // ticks (seconds at a high frame rate): no limit lasts this long
bool          g_limitHold  = false;
bool          g_limitSpent = false;
unsigned      g_limitQuiet = 0;
unsigned      g_limitTicks = 0;
LimitHalves   g_limitSeen;
std::uint64_t g_limitNameYuffie = 0, g_limitNameSonon = 0;  // the engine's names, found once they exist

LimitHalves ReadLimitHalves(void* sonon, const std::uint8_t* ai) noexcept
{
    LimitHalves         halves;
    const std::uint64_t yuffieName = platform::FindNameOnce(g_limitNameYuffie, facts::kSynergyLimitYuffie);
    const std::uint64_t sononName  = platform::FindNameOnce(g_limitNameSonon, facts::kSynergyLimitSonon);
    if (yuffieName == 0 || sononName == 0)
    {
        return halves;
    }
    halves.yuffie = actor_fields::RunningAbility(PartyActor(facts::kPlayerTypeYuffie)) == yuffieName;
    halves.sonon  = sonon != nullptr && actor_fields::RunningAbility(sonon) == sononName;
    std::uint8_t  pending   = 0;
    std::uint64_t requested = 0;
    const auto*   flags     = ai != nullptr ? static_cast<const std::uint8_t*>(ReadPointer(ai, facts::kSononAiLinkFlags)) : nullptr;
    halves.queued = flags != nullptr && Read(flags + facts::kSononAiLinkPendingByte, pending) && pending != 0 &&
                    Read(ai + facts::kSononAiLinkRequestName, requested) && requested == sononName;
    return halves;
}

std::wstring LimitWords(const LimitHalves& halves)
{
    return std::format(L"Yuffie's half {}, Sonon's half {}", halves.yuffie ? L"running" : L"not running",
                       halves.sonon ? L"running" : halves.queued ? L"queued for his AI" : L"not asked");
}

/// The Synergy limit's hold followed for this tick; true when it began or ended. Yuffie's half beginning starts it, so his
/// AI ticks while she still runs (his AI drops a queued half once she is idle again); either half starts it too, for a
/// player who joined mid-limit. It ends once no half has run for kLimitQuietTicks, or at kLimitMostTicks (a warning).
bool FollowLimitHold(void* sonon, const std::uint8_t* ai)
{
    const LimitHalves halves = ReadLimitHalves(sonon, ai);
    if (halves != g_limitSeen && g_limitHold)
    {
        platform::LogDebug(L"Synergy limit: {}", LimitWords(halves));
    }
    if (!g_limitHold && halves.queued && !halves.yuffie && !halves.sonon && !g_limitSeen.queued && sonon != nullptr &&
        !HandedToAi(sonon))
    {
        platform::LogWarning(L"Synergy limit: Sonon's half is queued after Yuffie's ended while a player holds him; his AI "
                             L"would drop it");
    }
    g_limitSeen = halves;
    if (!g_limitHold)
    {
        if (!halves.Any())
        {
            g_limitSpent = false;
            return false;
        }
        if (g_limitSpent)
        {
            return false;  // the hold ran out on these readings: a new one waits for a tick with no half
        }
        g_limitHold  = true;
        g_limitQuiet = 0;
        g_limitTicks = 0;
        platform::Log(L"Synergy limit: {} (Synergy {}); Sonon goes to his battle AI for his half", LimitWords(halves),
                      g_synergyOn ? L"on" : L"off");
        return true;
    }
    ++g_limitTicks;
    g_limitQuiet = halves.Any() ? 0 : g_limitQuiet + 1;
    if (g_limitQuiet < kLimitQuietTicks && g_limitTicks < kLimitMostTicks)
    {
        return false;
    }
    if (g_limitTicks >= kLimitMostTicks)
    {
        g_limitSpent = true;
        platform::LogWarning(L"Synergy limit: the hold ends after {} ticks with {}; a new one waits for a tick with no half",
                             g_limitTicks, LimitWords(halves));
    }
    else
    {
        platform::Log(L"Synergy limit: over ({} ticks); Sonon goes back to his player", g_limitTicks);
    }
    g_limitHold = false;
    return true;
}

/// The field take tests (research/RE-slot-member.md) with the hold rule of field_hold.h, as a wait reason; None when
/// the member is free.
Wait FieldWait(void* member) noexcept
{
    const std::uint8_t mode = ActorMode(member);
    if (mode == facts::kActorModeFieldCinema || mode == facts::kActorModeCinema)
    {
        return Wait::Cinema;
    }
    if (mode == facts::kActorModeBattle)
    {
        // Synergy runs every one of Sonon's actions as a request to his battle AI, which runs only while it possesses
        // him: the game takes him for Synergy's length, as for a scripted moment (research/RE-sonon-synergy.md). A
        // Sacrifice his AI has in hand is never cut (a cut can leave game over held off): a Sonon with his AI stays
        // there until its heal lands. One a player holds is not handed for it; an item revives Yuffie. Yuffie's Synergy
        // limit asks his AI for his half, Synergy on or off: he goes to it for the limit's length.
        // This tick's readings (TickSonon): the actor is looked up only while one of them stands.
        if ((g_synergyOn || g_limitHold || SacrificeUnderway(g_sacrificeState)) && member == SononActor())
        {
            if (g_synergyOn)
            {
                return Wait::Synergy;
            }
            if (g_limitHold)
            {
                return Wait::SynergyLimit;
            }
            if (HandedToAi(member))
            {
                return Wait::Sacrifice;
            }
        }
        // A level act's cutscene in a battle (a boss's phase change, the battle-win scene) hands every member with the
        // game's leader, as the field's scenes do; otherwise the battle AI never runs a player-held member (the cycle's
        // own tests are player 1's).
        return !LeaderWithPlayer() && BattleSceneHolds() ? Wait::LeaderHanded : Wait::None;
    }
    // A treasure or push-button lock freezes only the interacting character, and a kept talk's lock is player 1's own
    // (LockKeepsMembers): the member is judged by its own state below (an event's listed actor is already in the cinema
    // mode above; a talk's own speaker or listener is held on a script layer). A kept talk's first hand runs before the
    // lock's bit is set: the mask still 0 with the talk kept is that moment, judged the same way.
    const std::uint32_t lock = ControlLockMask();
    if (!LockKeepsMembers(lock) && !(g_talkKept && lock == 0))
    {
        if (PushButtonLocked())
        {
            return Wait::PushButtonEvent;
        }
        // The game's own leader handed to its AI: the game is in a scene, a field action or the control lock, and it
        // hands every player's member the same way (the funnel, or its backstop in the session). A seat that landed
        // inside such a hand would play through it (seen live: Tifa taken mid-animation under lock 0x1).
        if (!LeaderWithPlayer())
        {
            return Wait::LeaderHanded;
        }
    }
    const std::uint8_t* ai = FieldAiController(member);
    field_hold::Judged  state;
    if (!JudgedState(member, state))
    {
        return Wait::NoFieldAi;
    }
    // A scene lead-in the level wrote on the member (lead_keep_rules.h kSceneLeadIns): its AI plays it through, the run and
    // the stand after it, whatever kind the state is now and whatever the lead rule would say of the run.
    if (state.layer == field_hold::kLayerLevel && lead_gate::SceneLeadIn(member))
    {
        return Wait::SceneLeadIn;
    }
    const std::uint8_t kind = state.kind;
    switch (field_hold::Of(state.layer, kind))
    {
    case field_hold::Hold::Free:
        return Wait::None;
    case field_hold::Hold::Animation:
        return Wait::Animation;
    case field_hold::Hold::Arrival:
        switch (lead_gate::Judge(member, ai, kind))
        {
        case lead_keep_rules::Verdict::Guide:
            return Wait::Guide;
        case lead_keep_rules::Verdict::AtMark:
            return Wait::AtMark;
        default:
            return Wait::None;  // staging, or kept by its player (the point marked: hud/lead_mark)
        }
    case field_hold::Hold::NoState:
        return Wait::NoFieldAi;
    default:
        return Wait::AiHeld;
    }
}

}  // namespace

std::uint8_t FieldLeaderType() noexcept
{
    std::uint8_t* data = nullptr;
    std::uint8_t  type = facts::kPlayerTypeNone;
    return Read(g_data, data) && data != nullptr && Read(data + facts::kDataFieldLeaderType, type) ? type : facts::kPlayerTypeNone;
}

bool IsFieldLeader(const void* character) noexcept
{
    Party party;
    return character != nullptr && Read(g_partyManager, party.manager) && party.manager != nullptr &&
           ActorOfType(party, FieldLeaderType()) == character;
}

std::uint8_t GameLeaderType() noexcept
{
    std::uint8_t* manager = nullptr;
    std::uint8_t  type    = facts::kPlayerTypeNone;
    return Read(g_partyManager, manager) && manager != nullptr && Read(manager + facts::kPartyLeaderType, type) ? type
                                                                                                               : facts::kPlayerTypeNone;
}

std::uint8_t* FieldAiController(const void* member) noexcept
{
    return static_cast<std::uint8_t*>(ReadPointer(member, facts::kCharacterFieldAi));
}

namespace {

/// The field AI's active request (its layer and kind); false when unread.
bool ActiveRequest(const std::uint8_t* ai, std::uint8_t& layer, std::uint8_t& kind) noexcept
{
    return ai != nullptr && Read(ai + facts::kFieldAiActiveLayer, layer) && Read(ai + facts::kFieldAiActiveKind, kind);
}

}  // namespace

bool JudgedState(const void* member, field_hold::Judged& out) noexcept
{
    const auto*  ai    = FieldAiController(member);
    std::uint8_t layer = field_hold::kNoLayer, kind = 0;
    if (!ActiveRequest(ai, layer, kind))
    {
        return false;
    }
    std::uint8_t kinds[field_hold::kLayers] = {};
    // An interest scene (its walk or its Wait) never takes a member: it is judged by the request beneath it. Only with
    // the guard: without it an interest walk could start under the player and fault, so the member is then handed.
    if (field_hold::InterestRequest(layer, kind) && ai_move_guard::Active())
    {
        static_assert(field_hold::kLayers == facts::kFieldAiLayers, "the request stack's layers");
        for (std::size_t i = 0; i < field_hold::kLayers; ++i)
        {
            if (!Read(ai + facts::kFieldAiLayerRecords + i * facts::kFieldAiLayerBytes, kinds[i]))
            {
                return false;
            }
        }
        out = field_hold::JudgedState(layer, kind, kinds);
        return true;
    }
    out = {layer, kind};
    return true;
}

bool InterestOnTop(const void* member) noexcept
{
    std::uint8_t top = field_hold::kNoLayer, kind = 0;
    return ActiveRequest(FieldAiController(member), top, kind) && field_hold::InterestRequest(top, kind);
}

Wait HoldWait(void* member) noexcept
{
    return member == nullptr ? Wait::None : FieldWait(member);
}

std::uint8_t ActorMode(const void* member) noexcept
{
    std::uint8_t mode = 0;
    Read(static_cast<const std::uint8_t*>(ReadPointer(member, facts::kCharacterActorMode)) + facts::kActorModeMode, mode);
    return mode;
}

bool Install(const platform::GameImage& image) noexcept
{
    const auto find      = platform::FindFunction(image, facts::kGetPlayerActor);
    const auto reconcile = platform::FindFunction(image, facts::kReconcileController);
    const auto setType   = platform::FindFunction(image, facts::kSetActorType);
    const auto party     = game_globals::Address(game_globals::Global::PartyManager);
    const auto data      = game_globals::Address(game_globals::Global::DataSingleton);
    if (!find || !reconcile || !setType || !party || !data || !field_root::Installed())
    {
        return false;
    }
    g_getPlayerActor = reinterpret_cast<GetPlayerActorFn>(*find);
    g_reconcile      = reinterpret_cast<ReconcileFn>(*reconcile);
    g_setActorType   = reinterpret_cast<SetActorTypeFn>(*setType);
    g_partyManager   = reinterpret_cast<void**>(party);
    g_data           = reinterpret_cast<std::uint8_t**>(data);
    // INTERmission's partner: optional, the main game needs neither. Without them battle support waits everywhere and
    // Synergy hands no member.
    const auto link = platform::FindCallable(image, facts::kSononLinkCommandMode);
    const auto part = image.Rebase(facts::kSavePartGlobal, sizeof(std::uint8_t));
    g_linkCommand   = link ? reinterpret_cast<LinkCommandFn>(*link) : nullptr;
    g_savePart      = part ? reinterpret_cast<const std::uint8_t*>(*part) : nullptr;
    if (!link || !part)
    {
        platform::LogWarning(L"party member: INTERmission's partner is not as the research read it (the Synergy getter {}, the save "
                             L"part byte {}); battle support waits and Synergy hands no member",
                      link ? L"found" : L"MISSING", part ? L"found" : L"MISSING");
    }
    return true;
}

bool TickSonon() noexcept
{
    if (!field_root::InBattle() || !SupportPlays())
    {
        const bool limitHeld = g_limitHold;
        if (g_synergyOn || g_sacrificeState != 0 || limitHeld)
        {
            platform::LogDebug(L"Synergy, Sonon's Sacrifice state and the Synergy limit read off: the battle is over (Synergy was {}, "
                               L"the Sacrifice state {}, the Synergy limit's hold {})",
                               g_synergyOn ? L"on" : L"off", g_sacrificeState, limitHeld ? L"on" : L"off");
        }
        g_synergyOn      = false;
        g_sacrificeState = 0;
        g_scriptDrives   = false;
        g_limitHold      = false;
        g_limitSpent     = false;
        g_limitSeen      = {};
        return limitHeld;
    }
    const bool on            = SynergyOn();
    const bool synergyMoved  = on != g_synergyOn;
    g_synergyOn              = on;
    if (synergyMoved)
    {
        platform::Log(L"Synergy {} (the game's Link Command)", on ? L"on: Sonon's actions run through his battle AI" : L"off");
    }
    // Read only. A read that fails keeps the last state: one bad read must not end a Sacrifice's hold.
    void* const         sonon       = SononActor();
    const std::uint8_t* ai          = SononAi(sonon);
    const bool          wasUnderway = SacrificeUnderway(g_sacrificeState);
    std::uint8_t        state       = 0;
    if (ai == nullptr || Read(ai + facts::kSononAiSacrificeState, state))
    {
        if (state != g_sacrificeState)
        {
            g_sacrificeState = state;
            platform::Log(L"Sonon's Sacrifice state {} ({}); Sonon is {}", state,
                          state == 0                              ? L"none"
                          : state < facts::kSacrificeAbilityRuns  ? L"asked: Yuffie is down"
                          : state == facts::kSacrificeAbilityRuns ? L"the ability runs"
                          : state == facts::kSacrificeHpMoves     ? L"his HP moves to Yuffie, game over held off"
                                                                  : L"the heal landed",
                          sonon == nullptr               ? L"not in the party"
                          : !SacrificeUnderway(state)    ? (HandedToAi(sonon) ? L"with his AI" : L"held by a player")
                          : HandedToAi(sonon)            ? L"with his AI (it plays the Sacrifice through)"
                                                         : L"held by a player (an item revives her)");
        }
    }
    // A battle script driving him itself (no INTERmission script does: research/RE-sonon-scripted.md).
    std::uint32_t mask    = 0;
    const bool    drives  = ai != nullptr && Read(ai + facts::kBattleAiPauseMask, mask) && (mask & facts::kBattleAiPauseBattleScene) != 0;
    if (drives != g_scriptDrives)
    {
        g_scriptDrives = drives;
        platform::LogWarning(L"a battle script {} Sonon itself (his AI's battle-scene bit); Sonon is {}",
                             drives ? L"drives" : L"no longer drives",
                             sonon == nullptr ? L"not in the party" : HandedToAi(sonon) ? L"with his AI" : L"held by a player");
    }
    const bool limitMoved = FollowLimitHold(sonon, ai);
    return synergyMoved || limitMoved || wasUnderway != SacrificeUnderway(g_sacrificeState);
}

void* SononActor() noexcept
{
    return PartyActor(facts::kPlayerTypeSonon);
}

Choice Choose(int seat, void* playerOneController, void* taker, bool log, std::uint8_t standIn) noexcept
{
    return ChooseAt(seat, Rank(seat), playerOneController, taker, log, standIn);
}

Choice ChooseAt(int seat, int rank, void* playerOneController, void* taker, bool log, std::uint8_t standIn) noexcept
{
    Choice choice;
    Party  party;
    if (seat < 1 || g_getPlayerActor == nullptr || !ReadParty(playerOneController, party))
    {
        choice.wait = Wait::Unread;
        return choice;
    }
    choice.formation = static_cast<std::uint32_t>(party.types[0]) | static_cast<std::uint32_t>(party.types[1]) << 8 |
                       static_cast<std::uint32_t>(party.types[2]) << 16 | static_cast<std::uint32_t>(party.fieldLeader) << 24;
    // A seat standing in for player 1's former character (the game's leader change took the seat's member: the
    // battle leader option, a forced switch) plays that character, wherever its row is, while it is in the deployed
    // formation and not player 1's again (the session clears the mark when the game's leader returns home).
    const std::int32_t anchor = Anchor(party);
    std::int32_t       target = -1;
    bool               stood  = false;  // the stand-in was used
    if (standIn < kStatusSlots && party.statuses[standIn] == facts::kStatusParty)
    {
        for (std::int32_t i = 0; i < kRows; ++i)
        {
            if (party.types[i] == standIn)
            {
                if (!IsPlayerOne(party, ActorOfType(party, standIn)))
                {
                    target = i;
                    stood  = true;
                }
                break;
            }
        }
    }
    // Otherwise the row at the seat's rank (FreeRowsOf; a temporary state is waited on, never stepped over). A rank
    // whose row is player 1's now (player 1 away from the field leader) gives the field leader's character instead.
    const FreeRows rows    = FreeRowsOf(party);
    const bool     support = rows.support;  // a row skipped for its battle-support status (the wait's reason with no row)
    bool           toField = false;
    if (target < 0 && rank >= 1 && rank <= rows.count)
    {
        target  = RowOfRank(rows, rank, anchor);  // the seat's row player 1's now: player 1's former character instead
        toField = rows.playerOnes[rank - 1];
    }
    if (target >= 0)
    {
        const std::uint8_t type  = party.types[target];
        void*              actor = ActorOfType(party, type);
        choice.type              = type;
        choice.ordinal           = target;
        void* holder             = actor != nullptr ? actor_fields::PlayerSlot(actor) : nullptr;
        if (actor == nullptr)
        {
            choice.wait = Wait::NotLoaded;
        }
        else if (holder != nullptr && holder != taker)
        {
            choice.wait = Wait::Held;
        }
        else
        {
            choice.wait = FieldWait(actor);
            // An action its AI runs (no player holds the member) ends the way it began: taken now, its rest would run as
            // the player's and stop where it stands (a ladder climb cut off at its foot, the walk it was part of never
            // arriving). The take waits the action out; a member the taker already holds is the player's own action.
            if (Takeable(choice.wait) && holder == nullptr && world::catch_up_move::FieldActionUnderway(actor))
            {
                choice.wait = Wait::FieldAction;
            }
            if (Takeable(choice.wait))
            {
                choice.member = actor;
            }
        }
    }
    if (choice.ordinal < 0 && support)
    {
        choice.wait = Wait::Support;  // types 0 1 9 read as a solo party (seen with Barret)
    }
    if (log)
    {
        platform::LogDebug(L"party member: formation types {} {} {}, field leader type {} at ordinal {}; seat {}'s row (rank {} of {}): "
                           L"ordinal {} type {}{}: {}",
                           party.types[0], party.types[1], party.types[2], party.fieldLeader, anchor, seat, rank, rows.count,
                           choice.ordinal, choice.type,
                           stood     ? std::format(L" (standing in for player 1's former character, type {})", standIn)
                           : toField ? std::wstring(L" (player 1 plays this seat's row: the field leader's character instead)")
                                     : std::wstring(),
                           Describe(choice.wait));
    }
    return choice;
}

int Rank(int seat) noexcept
{
    return seat >= 1 && seat < static_cast<int>(kSeatSlots) ? g_rank[static_cast<std::size_t>(seat)] : 0;
}

void SetRank(int seat, int rank) noexcept
{
    if (seat >= 1 && seat < static_cast<int>(kSeatSlots))
    {
        g_rank[static_cast<std::size_t>(seat)] = rank;
    }
}

int Ranks(void* playerOneController) noexcept
{
    Party party;
    return g_getPlayerActor != nullptr && ReadParty(playerOneController, party) ? FreeRowsOf(party).count : 0;
}

int RankTypes(void* playerOneController, std::array<std::uint8_t, party_rank_rules::kMaxRanks>& out) noexcept
{
    Party party;
    if (g_getPlayerActor == nullptr || !ReadParty(playerOneController, party))
    {
        return 0;
    }
    const FreeRows     rows   = FreeRowsOf(party);
    const int          count  = party_rank_rules::RanksOf(rows.count);
    const std::int32_t anchor = Anchor(party);
    for (int rank = 1; rank <= count; ++rank)
    {
        out[static_cast<std::size_t>(rank - 1)] = party.types[RowOfRank(rows, rank, anchor)];
    }
    return count;
}

void* RowActor(int seat, void* playerOneController, std::uint8_t standIn) noexcept
{
    Party party;
    if (!ReadParty(playerOneController, party))
    {
        return nullptr;
    }
    const Choice choice = Choose(seat, playerOneController, nullptr, false, standIn);
    return choice.type < facts::kPlayerTypeNone ? ActorOfType(party, choice.type) : nullptr;
}

std::wstring FormationReading(void* playerOneController) noexcept
try
{
    Party party;
    if (!ReadParty(playerOneController, party))
    {
        return L"unread";
    }
    std::wstring text = std::format(L"field leader type {}; ", party.fieldLeader);
    for (std::int32_t i = 0; i < kRows; ++i)
    {
        const std::uint8_t type = party.types[i];
        if (type >= facts::kPlayerTypeNone)
        {
            continue;
        }
        void* actor = ActorOfType(party, type);
        text += std::format(L"[row {} type {} status {} holder {:#x}: {}] ", i, type, party.statuses[type],
                            reinterpret_cast<std::uintptr_t>(actor_fields::PlayerSlot(actor)), AiDetail(actor));
    }
    return text;
}
catch (...)
{
    return L"unread";
}

const wchar_t* WhyNotInSlot(int seat, void* member, std::uint8_t type, void* playerOneController, std::uint8_t standIn) noexcept
{
    Party party;
    if (member == nullptr || !ReadParty(playerOneController, party))
    {
        return nullptr;  // unreadable this tick: nothing is decided on it
    }
    if (member == party.leaderOne || member == party.pawnOne)
    {
        return L"now player 1's";
    }
    if (!InFormation(type))
    {
        return L"no longer in the deployed formation";
    }
    const Choice slot = Choose(seat, playerOneController, nullptr, false, standIn);
    if (slot.wait != Wait::Unread && slot.wait != Wait::NoSlot && slot.wait != Wait::Support && slot.type != type)
    {
        return L"no longer in this seat's row of the party order";
    }
    return nullptr;
}

const wchar_t* WhyHeldByScript(void* member) noexcept
{
    switch (member == nullptr ? Wait::None : FieldWait(member))
    {
    case Wait::Cinema:
        return L"in a cutscene or event (the cinema actor mode)";
    case Wait::AiHeld:
        return L"held by a story script (a script layer of its field AI, or the unread ESCAPE_POSITION kind)";
    case Wait::Animation:
        return L"in a scripted animation (an ANIMATION or one-shot kind): its AI plays it";
    case Wait::Guide:
        return L"a guide (a lead or a run to a mark: a level step waits on its arrival, or the story's marker rides on it): its AI walks it";
    case Wait::AtMark:
        return L"brought to its move's point, or to a spot on the way only its AI may take: its AI finishes the move until the level's "
               L"next setting";
    case Wait::SceneLeadIn:
        return L"on a scene lead-in (a run and a stand a scene opens on, excluded from the lead rule by name): its AI plays it through";
    case Wait::Synergy:
        return L"in Synergy with Yuffie: his battle AI runs every Synergy action";
    case Wait::Sacrifice:
        return L"in his Sacrifice for Yuffie: his battle AI plays it through to the heal";
    case Wait::SynergyLimit:
        return L"in the Synergy limit with Yuffie: his battle AI plays his half";
    default:
        return nullptr;  // a push-button event or the game's leader handed is the game's own hand (party_events); the rest holds nothing
    }
}

std::uint8_t TypeOf(void* member) noexcept
{
    Party party;
    if (member == nullptr || !ReadParty(nullptr, party))
    {
        return facts::kPlayerTypeNone;
    }
    for (const std::uint8_t type : party.types)
    {
        if (ActorOfType(party, type) == member)
        {
            return type;
        }
    }
    return facts::kPlayerTypeNone;
}

bool InFormation(std::uint8_t type) noexcept
{
    std::uint8_t* data   = nullptr;
    std::uint8_t  status = 0;
    return type < 8 && Read(g_data, data) && data != nullptr && Read(data + facts::kDataPlayerStatus + type, status) &&
           (status == facts::kStatusParty || status == facts::kStatusBattleSupport);
}

std::uint32_t ControlLockMask() noexcept
{
    return field_root::ControlLockMask();
}

static_assert(field_hold::kLockPushButton == facts::kControlLockPushButton && field_hold::kLockTreasure == facts::kControlLockTreasure,
              "the interaction lock bits are the game's EndFieldExclusion bits");

bool PushButtonLocked() noexcept
{
    return (ControlLockMask() & facts::kControlLockPushButton) != 0;
}

void SetTalkKept(bool kept) noexcept
{
    g_talkKept = kept;
}

bool TalkKept() noexcept
{
    return g_talkKept;
}

bool LockKeepsMembers(std::uint32_t mask) noexcept
{
    return field_hold::KeepsMembers(mask, g_talkKept);
}

bool LeaderWithPlayer() noexcept
{
    void* leader = field_root::PartyLeader(facts::kLeaderCurrent);
    return leader != nullptr && actor_fields::PlayerSlot(leader) != nullptr;
}

bool BattleSceneHolds() noexcept
{
    if (!field_root::InBattle() || (ControlLockMask() & facts::kControlLockActs) == 0)
    {
        return false;
    }
    void* const   system  = field_root::BattleSystem();
    std::uint32_t setPlay = 1;  // unread counts as running: a possession would clear a set play's own suspension
    return system != nullptr && Read(static_cast<const std::uint8_t*>(system) + facts::kBattleSetPlayCount, setPlay) &&
           setPlay == 0;
}

namespace {

/// The PLAYER slot set to `controller` (null: none), then the game's reconcile, which possesses the character with
/// the slot's controller or, empty, its AI.
bool SetPlayerSlot(void* member, void* controller) noexcept
{
    std::int64_t ignored = 0;
    return member != nullptr &&
           platform::WriteGuarded(static_cast<std::uint8_t*>(member) + facts::kCharacterPlayerSlot, &controller, sizeof(controller)) &&
           platform::CallGuarded(g_reconcile, ignored, static_cast<void*>(static_cast<std::uint8_t*>(member) + facts::kCharacter800));
}

}  // namespace

bool SetActorType(void* member, std::uint8_t type) noexcept
{
    return member != nullptr &&
           platform::CallGuarded(g_setActorType, static_cast<void*>(static_cast<std::uint8_t*>(member) + facts::kCharacter800), type);
}

bool HandToAi(void* member) noexcept
{
    // As the game's give back of a leader: the actor type PARTY, then the slot emptied. A PLAYER-typed member under its
    // AI walks its scripted move to within a metre of the point and stands there, so a move that must arrive exactly
    // never signals. The slot decides the hand; a type the setter refused is logged, and a hand that failed puts the
    // type back.
    if (!SetActorType(member, facts::kActorTypeParty))
    {
        platform::Log(L"party member: the actor type PARTY was refused at the hand (the setter faulted)");
    }
    const bool handed = SetPlayerSlot(member, nullptr);
    if (!handed)
    {
        SetActorType(member, facts::kActorTypePlayer);
    }
    return handed;
}

bool ReturnTo(void* member, void* controller) noexcept
{
    // As the game's switch onto a new leader: the actor type PLAYER, then the slot naming the controller. The slot
    // decides the return; a type left PARTY is every other member's and is logged.
    if (controller == nullptr)
    {
        return false;
    }
    if (!SetActorType(member, facts::kActorTypePlayer))
    {
        platform::Log(L"party member: the actor type PLAYER was refused at the return (the setter faulted)");
    }
    return SetPlayerSlot(member, controller);
}

bool HandedToAi(void* member) noexcept
{
    return member != nullptr && actor_fields::PlayerSlot(member) == nullptr;
}

bool ReassertPlayerType(void* member) noexcept
{
    std::uint8_t type = 0xFF;
    Read(static_cast<const std::uint8_t*>(ReadPointer(member, facts::kCharacterActorMode)) + facts::kActorModeType, type);
    return member != nullptr && (type == facts::kActorTypePlayer || SetActorType(member, facts::kActorTypePlayer));
}

std::wstring MotionDetail(void* member) noexcept
try
{
    float place[3]{};
    world::actor_place::ActorLocation(member, place);
    const auto*  movement = static_cast<const std::uint8_t*>(ReadPointer(member, facts::kCharacterMovement));
    float        velocity[3]{};
    std::uint8_t mode = 0xFF;
    Read(movement + facts::kMovementVelocity, velocity);
    Read(movement + facts::kMovementMode, mode);
    const std::uint8_t* ai    = FieldAiController(member);
    std::uint8_t        armed = 0xFF;
    std::int32_t        link  = -1;
    Read(ai + facts::kFieldAiLinkArmed, armed);
    Read(ai + facts::kFieldAiLinkId, link);
    const auto*  component = actor_fields::FieldAction(member);
    std::uint8_t action = 0xFF, running = 0xFF;
    Read(component + facts::kFieldActionState, action);
    Read(component + facts::kFieldActionRunning, running);
    return std::format(L"at ({:.2f}, {:.2f}, {:.2f}) m, speed {:.2f} m/s, movement mode {}; link armed {} (id {}); field action {} "
                       L"running {}",
                       place[0] / 100, place[1] / 100, place[2] / 100, std::hypot(velocity[0], velocity[1]) / 100, mode, armed,
                       link, action, running);
}
catch (...)
{
    return L"unread";
}

std::wstring AiDetail(void* member) noexcept
try
{
    const std::uint8_t* ai    = FieldAiController(member);
    std::uint8_t        layer = 0xFF, kind = 0xFF;
    std::wstring        kinds;
    if (ai != nullptr)
    {
        Read(ai + facts::kFieldAiActiveLayer, layer);
        Read(ai + facts::kFieldAiActiveKind, kind);
        for (std::uint32_t i = 0; i < facts::kFieldAiLayers; ++i)
        {
            std::uint8_t k = 0xFF;
            Read(ai + facts::kFieldAiLayerRecords + i * facts::kFieldAiLayerBytes, k);
            kinds += std::format(L"{}{}", i == 0 ? L"" : L" ", k);
        }
    }
    return std::format(L"mode {}, field AI {}: active layer {} kind {} {}, layer kinds [{}], lock {:#x}", ActorMode(member),
                       ai == nullptr ? L"none" : L"present", layer, kind, field_hold::KindName(kind), kinds, ControlLockMask());
}
catch (...)
{
    return L"unread";
}

const wchar_t* Describe(Wait wait) noexcept
{
    switch (wait)
    {
    case Wait::None:
        return L"free to take";
    case Wait::NoSlot:
        return L"no free party member left for this player (every row past player 1's is another player's, or the party has none)";
    case Wait::Support:
        return L"the rows beyond player 1's hold only battle-support members (guests the game fights with, not deployed members)";
    case Wait::NotLoaded:
        return L"its character is not loaded";
    case Wait::Held:
        return L"another controller holds it";
    case Wait::Cinema:
        return L"in a cutscene or event (the cinema actor mode)";
    case Wait::PushButtonEvent:
        return L"a push-button event (a switch, a lever, a terminal) holds the field with another lock";
    case Wait::LeaderHanded:
        return L"the game's leader is with its AI (a scene, a field action, the control lock), or unread";
    case Wait::AiHeld:
        return L"a script holds its field AI (a script layer, or the unread ESCAPE_POSITION kind)";
    case Wait::Animation:
        return L"its AI plays a scripted animation (an ANIMATION or one-shot kind)";
    case Wait::Guide:
        return L"its AI walks a guide (a lead or a run to a mark: a level step waits on its arrival, or the story's marker rides on it)";
    case Wait::AtMark:
        return L"its player brought it to its move's point, or to a spot on the way only its AI may take: its AI finishes the move "
               L"(a lead waits for player 1 first), until the level's next setting";
    case Wait::SceneLeadIn:
        return L"the level's scene lead-in is on it (a run and a stand a scene opens on, excluded from the lead rule by name): its AI "
               L"plays it through to the scene";
    case Wait::FieldAction:
        return L"its AI is inside a field action (a ladder, a squeeze, a crawl, a step); the take waits for its end";
    case Wait::Synergy:
        return L"Sonon is in Synergy with Yuffie: his battle AI runs every Synergy action until it ends";
    case Wait::Sacrifice:
        return L"Sonon's battle AI has his Sacrifice for Yuffie in hand: it plays it through to the heal (a cut can leave game over "
               L"held off)";
    case Wait::SynergyLimit:
        return L"Yuffie's Synergy limit runs: Sonon's battle AI plays his half of it";
    case Wait::NoFieldAi:
        return L"its field AI has no state yet";
    case Wait::Unread:
        return L"the party could not be read";
    }
    return L"?";
}

}  // namespace lss::players::party_member
