#include "battle/command_menu.h"

#include "control/registry.h"
#include "engine_facts.h"
#include "hud/overlay_pass.h"
#include "platform/call_redirect.h"
#include "platform/entry_redirect.h"
#include "platform/guarded.h"
#include "platform/image.h"
#include "platform/log.h"
#include "platform/verified_code.h"
#include "platform/vtable_entry.h"
#include "players/game_globals.h"
#include "players/weak_object.h"
#include "players/scopes.h"
#include "players/field_hold.h"
#include "players/field_root.h"
#include "players/game_state.h"
#include "players/party_member.h"
#include "players/party_seat.h"
#include "players/seats.h"
#include "views/scene_camera.h"
#include "world/traversal_action.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <string>

namespace lss::battle::command_menu {

namespace {

using platform::Read;
using players::kSeatsBuilt;
using players::SeatBuilt;
using players::SeatName;
using players::field_root::CommandController;

using MallocFn        = void* (*)(void* allocator, std::uint64_t size, std::uint32_t alignment);
using CtorFn          = void* (*)(void* controller);
using SetupFn         = std::uint64_t (*)(void* controller, void* world);
using CtrlFn          = void (*)(void* controller);
using HudModeFn       = void (*)(void* controller, std::uint8_t mode);
using RebuildFn       = std::uint64_t (*)(void* partyList, std::uint64_t a2);
using ListsFn         = void (*)(void* commandLists, std::uint64_t a2);
using MenuAllowedFn   = double (*)(void* controller, std::uint8_t on, std::uint8_t keep, std::uint8_t a4);
using InputLiveFn     = void (*)(void* controller, std::uint8_t live, std::uint64_t a3);
using NativeTickFn    = std::int64_t (*)(void* widget, const void* geometry, float deltaTime);
using SetColorFn      = void (*)(void* widget, const float* color);

/// Every scope a call on a seat's controller runs in: its focus context, the UI slot, the primary, the leader and
/// the camera operator (menu camera flavours), the UI filters' latches.
constexpr unsigned kScopes = players::scopes::All;
/// ResetAll needs no member: its layer pop and capture removal act on the focus context, its slot write on the world.
constexpr unsigned kResetScopes = players::scopes::Focus | players::scopes::UiSlot | players::scopes::Latches | players::scopes::Primary;
/// The two roots a controller owns: the command menu and the field menu (the party panel).
constexpr std::array<std::uint32_t, 2> kRoots{facts::kCommandCtrlMenuWeak, facts::kCommandCtrlFieldMenuWeak};

// Set once at install.
void**            g_gmalloc  = nullptr;
void**            g_gameMode = nullptr;
CtorFn            g_ctor         = nullptr;
SetupFn           g_setup        = nullptr;
CtrlFn            g_resetAll     = nullptr;
CtrlFn            g_refresh      = nullptr;
InputLiveFn       g_setInputLive = nullptr;
SetColorFn        g_setColor     = nullptr;

platform::CallRedirect  g_setupCall, g_setupJump;
std::array<platform::CallRedirect, 3> g_resetAllCalls;
platform::CallRedirect  g_rebuildCall;
platform::EntryRedirect g_hudMode, g_lists, g_menuAllowed;
platform::VTableEntry   g_nativeTickSlot;
NativeTickFn            g_nativeTick = nullptr;

// Game thread. Index = seat ([0] unused): each seat's controller and what its pass and its tick keep.
struct Seat
{
    void*        ctrl        = nullptr;  // the seat's controller, once built (kept for the game's life)
    bool         plays       = false;    // the seat's player holds a member (the session's word, each tick)
    bool         buildFailed = false;    // the allocation or the constructor failed once: no retry every tick
    bool         caughtUp    = false;    // since its last Setup: panel refreshed, roots transparent (cleared at a leave)
    alignas(16) float colorOne[kRoots.size()][4]{};  // player 1's roots' colours while transparent in this seat's pass
    bool         swapped[kRoots.size()]{};           // which pair this seat's pass swapped this frame
    bool         borrowLogged = false;
    bool         menuCopyStuck = false;  // the setter left the seat's menu permission unchanged (logged once)
    std::int32_t ordinal      = -1;      // the controller's cached leader ordinal, as last seen
};
std::array<Seat, players::scopes::kMaxPlayers> g_seats;
bool          g_enabled       = true;
int           g_column        = hud::overlay_pass::kSingle;  // the column whose pass runs (hud/overlay_pass.h)
int           g_passSeat      = 0;                           // that column's seat (0: player 1's pass, or none)
bool          g_skippedLogged = false;
std::uint32_t g_skipped       = 0;  // command menu NativeTicks skipped in the further columns' passes

std::uint8_t Byte(const void* object, std::uint32_t offset) noexcept
{
    std::uint8_t value = 0;
    Read(static_cast<const std::uint8_t*>(object) + offset, value);
    return value;
}

/// The seat's controller is built and its Setup ran.
bool ReadyOf(const Seat& seat) noexcept
{
    return seat.ctrl != nullptr && Byte(seat.ctrl, facts::kCommandCtrlSetUp) != 0;
}

/// A controller's widget (Command_C at +0x300, Status_C at +0x2F8), or null.
void* Root(const void* controller, std::uint32_t weakOffset) noexcept
{
    std::int32_t pair[2]{-1, 0};
    return controller != nullptr && Read(static_cast<const std::uint8_t*>(controller) + weakOffset, pair)
               ? players::weak_object::ObjectOf(pair)
               : nullptr;
}

/// The seat whose controller's command menu `widget` is, or 0 for none (the game's, or no seat's).
int SeatOfMenu(const void* widget) noexcept
{
    for (int seat = 1; widget != nullptr && seat <= kSeatsBuilt; ++seat)
    {
        if (g_seats[seat].ctrl != nullptr && widget == Root(g_seats[seat].ctrl, facts::kCommandCtrlMenuWeak))
        {
            return seat;
        }
    }
    return 0;
}

void Tint(void* widget, const float (&color)[4]) noexcept
{
    if (widget != nullptr && !platform::CallGuarded(g_setColor, widget, static_cast<const float*>(color)))
    {
        platform::LogDebug(L"command menu: SetColorAndOpacity faulted");
    }
}

bool Colour(const void* widget, float (&out)[4]) noexcept
{
    return widget != nullptr && Read(static_cast<const std::uint8_t*>(widget) + facts::kUserWidgetColor, out);
}

/// Alpha 0, the colour kept. A widget stays transparent until a pass gives it a colour again.
void Transparent(void* widget) noexcept
{
    alignas(16) float colour[4];
    if (Colour(widget, colour) && colour[3] != 0.0f)
    {
        colour[3] = 0.0f;
        Tint(widget, colour);
    }
}

/// Setup on the seat's controller inside its scopes. False if the scopes could not open or the call faulted.
bool SetupSeat(int seat, void* world) noexcept
{
    players::scopes::Scope scope(seat, kScopes);
    std::uint64_t          result = 0;
    if (!scope.Held())
    {
        platform::LogDebug(L"command menu: Setup skipped ({}'s scopes could not open)", SeatName(seat));
        return false;
    }
    if (!platform::CallGuarded(g_setup, result, g_seats[seat].ctrl, world))
    {
        platform::Log(L"command menu: Setup on {}'s controller RAISED AN EXCEPTION", SeatName(seat));
        return false;
    }
    return true;
}

/// Builds the seat's controller with the game's three calls (the ctor registers it with the GC referencer, so it is
/// never freed; the seat's later players reuse it).
bool Build(int seat) noexcept
{
    void*    allocator = nullptr;
    void**   vtable    = nullptr;
    MallocFn malloc    = nullptr;
    void*    memory    = nullptr;
    void*    built     = nullptr;
    if (!Read(g_gmalloc, allocator) || allocator == nullptr || !Read(allocator, vtable) ||
        !Read(reinterpret_cast<std::uint8_t*>(vtable) + facts::kMallocSlotMalloc, malloc) ||
        !platform::CallGuarded(malloc, memory, allocator, std::uint64_t{facts::kCommandCtrlSize}, std::uint32_t{0}) ||
        memory == nullptr || !platform::CallGuarded(g_ctor, built, memory) || built == nullptr)
    {
        platform::Log(L"command menu: {}'s controller could not be allocated or constructed; {} has no menu", SeatName(seat),
                      SeatName(seat));
        return false;
    }
    g_seats[seat].ctrl = built;
    players::scopes::BindCommandController(seat, built);
    platform::Log(L"command menu: {}'s controller built ({:#x})", SeatName(seat), reinterpret_cast<std::uintptr_t>(built));
    return true;
}

/// `fn(seat)` for every built seat whose controller is set up (the game's call is repeated on each).
template <class Fn>
void ForEachReady(Fn&& fn) noexcept
{
    for (int seat = 1; seat <= kSeatsBuilt; ++seat)
    {
        if (ReadyOf(g_seats[seat]))
        {
            fn(seat);
        }
    }
}

/// Once per Setup of the seat's controller, whichever path ran it (the seat's own tick, the game's Setup repeated, a
/// Setup the game deferred and finished in the controller's tick): the party panel the game rebuilt while the seat was
/// out (a save load's new party) is caught up with the game's own refresh, then
/// the roots start transparent (they show only in the seat's own pass).
void CatchUp(int seat, Seat& s) noexcept
{
    const wchar_t* name = SeatName(seat);
    {
        players::scopes::Scope scope(seat, kScopes);
        if (!scope.Held())
        {
            platform::LogDebug(L"command menu: {}'s party panel not refreshed after its Setup (its scopes could not open)", name);
        }
        else if (!platform::CallGuarded(g_refresh, s.ctrl))
        {
            platform::Log(L"command menu: the party panel refresh on {}'s controller RAISED AN EXCEPTION", name);
        }
        else
        {
            platform::LogDebug(L"command menu: the party panel rebuilt on {}'s controller after its Setup", name);
        }
    }
    for (const std::uint32_t root : kRoots)
    {
        Transparent(Root(s.ctrl, root));
    }
    s.borrowLogged = false;
    s.caughtUp     = true;
    platform::Log(L"command menu: {}'s controller set up (its menu {} and panel {} in {}'s context; path set {})", name,
                  Root(s.ctrl, facts::kCommandCtrlMenuWeak) != nullptr ? L"built" : L"MISSING",
                  Root(s.ctrl, facts::kCommandCtrlFieldMenuWeak) != nullptr ? L"built" : L"MISSING", name,
                  players::scopes::FocusPathSet(seat) ? L"yes" : L"NO");
}

// --- The game's calls, each made again on every seat's controller -------------------------------------------------

/// The seats' menus are on and the game's call `what` ran on player 1's controller: `object` is that controller, or its
/// member at `field`. Inside a seat's scope the UI slot holds the seat's own controller, so player 1's is the scopes'
/// record. A call on a seat's own controller is that seat's alone: logged, never repeated on the others.
bool OnPlayerOneController(const void* object, const wchar_t* what, std::uint32_t field = 0) noexcept
{
    if (!g_enabled)
    {
        return false;
    }
    const auto* one = static_cast<const std::uint8_t*>(players::scopes::PlayerOneCommandController());
    if (one != nullptr && object == one + field)
    {
        return true;
    }
    for (int seat = 1; seat <= kSeatsBuilt; ++seat)
    {
        const auto* own = static_cast<const std::uint8_t*>(g_seats[seat].ctrl);
        if (own != nullptr && object == own + field)
        {
            platform::LogDebug(L"command menu: the game's {} on {}'s own controller, not repeated on the others", what,
                               SeatName(seat));
            return false;
        }
    }
    return false;
}

/// `repeat(seat)` for each ready seat inside that seat's scopes: the game's call `what` made again on its controller.
/// A seat whose scopes cannot open (already open, the call coming from inside them, or not bound) is logged and passed
/// over.
template <class Repeat>
void RepeatOnSeats(const wchar_t* what, Repeat repeat) noexcept
{
    ForEachReady([what, &repeat](int seat) {
        players::scopes::Scope scope(seat, kScopes);
        if (!scope.Held())
        {
            platform::LogDebug(L"command menu: the game's {} not repeated on {}'s controller: its scopes could not open",
                               what, SeatName(seat));
            return;
        }
        repeat(seat);
    });
}

std::uint64_t Setup(void* controller, void* world)
{
    const std::uint64_t result = g_setup(controller, world);
    if (OnPlayerOneController(controller, L"Setup"))
    {
        for (int seat = 1; seat <= kSeatsBuilt; ++seat)
        {
            if (g_seats[seat].ctrl != nullptr && g_seats[seat].plays)
            {
                platform::LogDebug(L"command menu: the game's Setup, repeated on {}'s controller", SeatName(seat));
                SetupSeat(seat, world);
                g_seats[seat].caughtUp = false;  // its next tick catches it up again
            }
        }
    }
    return result;
}

void ResetAll(void* controller)
{
    g_resetAll(controller);
    if (!OnPlayerOneController(controller, L"ResetAll"))
    {
        return;
    }
    for (int seat = 1; seat <= kSeatsBuilt; ++seat)
    {
        if (g_seats[seat].ctrl == nullptr)
        {
            continue;
        }
        players::scopes::Scope scope(seat, kResetScopes);
        if (scope.Held())  // unbound (the seat has no player): the controller was already reset at the leave
        {
            platform::LogDebug(L"command menu: the game's ResetAll, repeated on {}'s controller", SeatName(seat));
            platform::CallGuarded(g_resetAll, g_seats[seat].ctrl);
        }
    }
}

void SetHudMode(void* controller, std::uint8_t mode)
{
    reinterpret_cast<HudModeFn>(g_hudMode.Original())(controller, mode);
    if (!OnPlayerOneController(controller, L"battle HUD mode"))
    {
        return;
    }
    RepeatOnSeats(L"battle HUD mode", [mode](int seat) {
        platform::LogDebug(L"command menu: battle HUD mode {} on {}'s controller", mode, SeatName(seat));
        platform::CallGuarded(reinterpret_cast<HudModeFn>(g_hudMode.Original()), g_seats[seat].ctrl, mode);
    });
}

std::uint64_t Rebuild(void* partyList, std::uint64_t a2)
{
    const std::uint64_t result = reinterpret_cast<RebuildFn>(g_rebuildCall.Original())(partyList, a2);
    if (!OnPlayerOneController(partyList, L"party panel rebuild", facts::kCommandCtrlPartyList))
    {
        return result;
    }
    RepeatOnSeats(L"party panel rebuild", [](int seat) {
        platform::LogDebug(L"command menu: the party panel rebuilt on {}'s controller", SeatName(seat));
        platform::CallGuarded(g_refresh, g_seats[seat].ctrl);  // its own pass through here: a different list, the game's call only
    });
    return result;
}

void RebuildLists(void* commandLists, std::uint64_t a2)
{
    reinterpret_cast<ListsFn>(g_lists.Original())(commandLists, a2);
    if (!OnPlayerOneController(commandLists, L"command lists rebuild", facts::kCommandCtrlCommandLists))
    {
        return;
    }
    RepeatOnSeats(L"command lists rebuild", [a2](int seat) {
        platform::CallGuarded(reinterpret_cast<ListsFn>(g_lists.Original()),
                              static_cast<void*>(static_cast<std::uint8_t*>(g_seats[seat].ctrl) + facts::kCommandCtrlCommandLists), a2);
    });
}

double SetMenuAllowed(void* controller, std::uint8_t on, std::uint8_t keep, std::uint8_t a4)
{
    const double result = reinterpret_cast<MenuAllowedFn>(g_menuAllowed.Original())(controller, on, keep, a4);
    if (!OnPlayerOneController(controller, L"menu permission"))
    {
        return result;
    }
    RepeatOnSeats(L"menu permission", [on, keep, a4](int seat) {
        double ignored = 0.0;
        platform::CallGuarded(reinterpret_cast<MenuAllowedFn>(g_menuAllowed.Original()), ignored, g_seats[seat].ctrl, on, keep, a4);
    });
    return result;
}

/// UEndFieldCommandMenu::NativeTick: once per frame per command menu. The further columns' passes (the first paints)
/// are skipped for every command menu; a seat's own menu ticks inside that seat's scopes.
std::int64_t NativeTick(void* widget, const void* geometry, float deltaTime)
{
    if (g_column >= 1 && g_enabled)
    {
        ++g_skipped;
        if (!g_skippedLogged)
        {
            g_skippedLogged = true;
            platform::Log(L"command menu: a command menu's key-state advance in a further column's pass was skipped (one advance per frame)");
        }
        return 0;
    }
    if (const int seat = g_enabled ? SeatOfMenu(widget) : 0; seat != 0)
    {
        players::scopes::Scope scope(seat, kScopes);
        return g_nativeTick(widget, geometry, deltaTime);
    }
    return g_nativeTick(widget, geometry, deltaTime);
}

template <class Fn>
bool FindInto(const platform::GameImage& image, const platform::FunctionFact& fact, Fn& out) noexcept
{
    const auto address = platform::FindFunction(image, fact);
    out                = address ? reinterpret_cast<Fn>(*address) : nullptr;
    return out != nullptr;
}

/// The bytes that gate each controller's input poll (research/RE-ko-leader-input.md): menu allowed (+0x3D5), input
/// live (+0x420), the battle HUD mode (+0x348), the cached leader ordinal (+0x28); and the game state's pause counter.
std::wstring GatesReading()
{
    const auto fields = [](const void* ctrl) {
        if (ctrl == nullptr)
        {
            return std::wstring(L"none");
        }
        std::int32_t ordinal = -1;
        Read(static_cast<const std::uint8_t*>(ctrl) + facts::kCommandCtrlLeaderOrdinal, ordinal);
        return std::format(L"allowed {} shut {} live {} hud {} ordinal {}", Byte(ctrl, facts::kCommandCtrlMenuAllowed),
                           Byte(ctrl, facts::kCommandCtrlMenuShut), Byte(ctrl, facts::kCommandCtrlInputLive),
                           Byte(ctrl, facts::kCommandCtrlBattleHudMode), ordinal);
    };
    void*         gameMode = nullptr;
    std::uint8_t* state    = nullptr;
    std::int32_t  paused   = -1;
    if (Read(g_gameMode, gameMode) && gameMode != nullptr && Read(static_cast<std::uint8_t*>(gameMode) + facts::kGameModeGameState, state) &&
        state != nullptr)
    {
        Read(state + facts::kGameStatePauseCounter, paused);
    }
    std::wstring text = std::format(L"player 1 {}", fields(CommandController()));
    for (int seat = 1; seat <= kSeatsBuilt; ++seat)
    {
        text += std::format(L"; {} {}", SeatName(seat), fields(g_seats[seat].ctrl));
    }
    return text + std::format(L"; pause counter {}", paused);
}

/// Each controller's cached leader ordinal and member count, and the party's slot types.
std::wstring LeaderReading()
{
    const auto fields = [](const void* ctrl) {
        std::int32_t ordinal = -1, count = -1;
        if (ctrl != nullptr)
        {
            Read(static_cast<const std::uint8_t*>(ctrl) + facts::kCommandCtrlLeaderOrdinal, ordinal);
            Read(static_cast<const std::uint8_t*>(ctrl) + facts::kCommandCtrlMemberCount, count);
        }
        return std::format(L"ordinal {} of {}", ordinal, count);
    };
    std::uint8_t slots[3]{9, 9, 9};
    Read(reinterpret_cast<const void*>(players::scopes::PartyManagerAddress() + facts::kPartySlotTypes), slots);
    std::wstring text = std::format(L"player 1 {}", fields(CommandController()));
    for (int seat = 1; seat <= kSeatsBuilt; ++seat)
    {
        text += std::format(L", {} {}", SeatName(seat), fields(g_seats[seat].ctrl));
    }
    return text + std::format(L"; party slot types {} {} {}", slots[0], slots[1], slots[2]);
}

/// Each further player's command controller: none, built, or ready (set up).
std::wstring StateReading()
{
    std::wstring text;
    for (int seat = 1; seat <= kSeatsBuilt; ++seat)
    {
        const Seat& s = g_seats[seat];
        text += std::format(L"{}{} {}", seat == 1 ? L"" : L", ", SeatName(seat),
                            s.ctrl == nullptr ? L"none" : ReadyOf(s) ? L"ready" : L"built");
    }
    return text;
}

}  // namespace

bool Install(const platform::GameImage& image) noexcept
{
    if (g_nativeTickSlot.Active())
    {
        return false;
    }
    const auto gmalloc  = players::game_globals::Address(players::game_globals::Global::Malloc);
    const auto gameMode = players::game_globals::Address(players::game_globals::Global::GameMode);
    const auto hudMode  = platform::FindFunction(image, facts::kCommandCtrlSetHudMode);
    const auto lists    = platform::FindFunction(image, facts::kCommandListsRebuild);
    const auto allowed  = platform::FindFunction(image, facts::kCommandCtrlSetMenuAllowed);
    const auto rebuild  = platform::FindFunction(image, facts::kPartyListRebuild);
    const auto setColor = platform::FindFunction(image, facts::kSetColorAndOpacity);
    const auto setupCall = image.Rebase(facts::kCommandCtrlSetupCall, 5);
    const auto setupJump = image.Rebase(facts::kCommandCtrlSetupTailJump, 5);
    const auto rebuildCall = image.Rebase(facts::kPartyListRebuildCall, 5);
    std::array<std::optional<std::uintptr_t>, 3> resetCalls;
    for (std::size_t i = 0; i < resetCalls.size(); ++i)
    {
        resetCalls[i] = image.Rebase(facts::kCommandCtrlResetAllCalls[i], 5);
    }
    if (!gmalloc || !gameMode || !players::field_root::Installed() || !hudMode || !lists || !allowed || !rebuild ||
        !setColor || !setupCall || !setupJump || !rebuildCall || !resetCalls[0] || !resetCalls[1] || !resetCalls[2] ||
        !FindInto(image, facts::kCommandCtrlCtor, g_ctor) || !FindInto(image, facts::kCommandCtrlSetup, g_setup) ||
        !FindInto(image, facts::kCommandCtrlResetAll, g_resetAll) || !FindInto(image, facts::kCommandCtrlRefresh, g_refresh) ||
        !FindInto(image, facts::kCommandCtrlSetInputLive, g_setInputLive) ||
        !FindInto(image, facts::kCommandMenuNativeTick.target, g_nativeTick))
    {
        platform::Log(L"command menu: an engine check failed; the seats have no command menu");
        return false;
    }
    g_gmalloc  = reinterpret_cast<void**>(gmalloc);
    g_gameMode = reinterpret_cast<void**>(gameMode);
    g_setColor = reinterpret_cast<SetColorFn>(*setColor);

    const auto setupTarget = reinterpret_cast<std::uintptr_t>(g_setup);
    const auto resetTarget = reinterpret_cast<std::uintptr_t>(g_resetAll);
    const bool installed =
        g_setupCall.Install(*setupCall, setupTarget, reinterpret_cast<std::uintptr_t>(&Setup)) &&
        g_setupJump.InstallTailJump(*setupJump, setupTarget, reinterpret_cast<std::uintptr_t>(&Setup)) &&
        g_resetAllCalls[0].Install(*resetCalls[0], resetTarget, reinterpret_cast<std::uintptr_t>(&ResetAll)) &&
        g_resetAllCalls[1].Install(*resetCalls[1], resetTarget, reinterpret_cast<std::uintptr_t>(&ResetAll)) &&
        g_resetAllCalls[2].Install(*resetCalls[2], resetTarget, reinterpret_cast<std::uintptr_t>(&ResetAll)) &&
        g_rebuildCall.Install(*rebuildCall, *rebuild, reinterpret_cast<std::uintptr_t>(&Rebuild)) &&
        g_hudMode.Install(*hudMode, std::span(facts::kCommandCtrlSetHudModeEntry.data(), facts::kHomeStoreBytes),
                          reinterpret_cast<std::uintptr_t>(&SetHudMode)) &&
        g_lists.Install(*lists, std::span(facts::kCommandListsRebuildEntry.data(), facts::kHomeStoreBytes),
                        reinterpret_cast<std::uintptr_t>(&RebuildLists)) &&
        g_menuAllowed.Install(*allowed, std::span(facts::kCommandCtrlSetMenuAllowedEntry.data(), facts::kHomeStoreBytes),
                              reinterpret_cast<std::uintptr_t>(&SetMenuAllowed)) &&
        platform::ReplaceSlot(image, facts::kCommandMenuNativeTick, reinterpret_cast<std::uintptr_t>(&NativeTick), g_nativeTickSlot);
    if (!installed)
    {
        Remove();
        platform::Log(L"command menu: a redirect could not be placed; the seats have no command menu");
        return false;
    }
    control::Register({.name  = L"command-menu",
                       .shape = control::Shape::OnOff,
                       .help  = L"each seat's own command menu follows the game's (battle/command_menu.h; on)",
                       .set   = [](const control::Value& value) {
                           g_enabled = std::get<bool>(value);
                           platform::Log(L"command menu {}", g_enabled ? L"on" : L"off");
                           return control::Outcome{};
                       },
                       .get = [] { return control::Value{g_enabled}; }});
    control::Register({.name = L"command-menu.leader", .shape = control::Shape::Text,
                       .help = L"each command controller's cached leader ordinal and member count, and the party's slot types "
                               L"(the poll reads no input while the member at its ordinal is KO'd)",
                       .get  = [] { return control::Value{LeaderReading()}; }});
    control::Register({.name = L"command-menu.gates", .shape = control::Shape::Text,
                       .help = L"the bytes gating each controller's input poll (menu allowed, input live, battle HUD mode, "
                               L"cached leader ordinal) and the game state's pause counter",
                       .get  = [] { return control::Value{GatesReading()}; }});
    control::Register({.name = L"command-menu.state", .shape = control::Shape::Text,
                       .help = L"each further player's command controller: none, built, or ready (set up)",
                       .get  = [] { return control::Value{StateReading()}; }});
    platform::Log(L"command menu: installed; the game's controller calls are repeated on each seat's");
    return true;
}

void Remove() noexcept
{
    g_nativeTickSlot.Restore();
    g_menuAllowed.Restore();
    g_lists.Restore();
    g_hudMode.Restore();
    g_rebuildCall.Restore();
    for (auto& call : g_resetAllCalls)
    {
        call.Restore();
    }
    g_setupJump.Restore();
    g_setupCall.Restore();
}

void Tick(int seat, bool seatPlays) noexcept
{
    if (!SeatBuilt(seat))
    {
        return;
    }
    Seat& s = g_seats[seat];
    s.plays = seatPlays;
    if (!g_enabled || !s.plays || g_ctor == nullptr || s.buildFailed)
    {
        return;
    }
    const wchar_t* name  = SeatName(seat);
    std::uint8_t*  ctrl1 = CommandController();
    if (ctrl1 == nullptr || Byte(ctrl1, facts::kCommandCtrlSetUp) == 0)
    {
        return;  // the game's own controller is not set up yet (a load, the title): neither is the seat's
    }
    if (s.ctrl == nullptr && !Build(seat))
    {
        s.buildFailed = true;  // once: no retry every tick
        return;
    }
    if (players::scopes::CommandController(seat) == nullptr)
    {
        players::scopes::BindCommandController(seat, s.ctrl);  // the seat's new player: a fresh focus copy
    }
    if (!ReadyOf(s))
    {
        void* world = players::game_state::World();
        if (world == nullptr || !SetupSeat(seat, world))
        {
            return;
        }
        if (!ReadyOf(s))
        {
            platform::LogDebug(L"command menu: {}'s Setup deferred by the game (pending {})", name, Byte(s.ctrl, facts::kCommandCtrlSetupPending));
            return;
        }
    }
    if (!s.caughtUp)
    {
        CatchUp(seat, s);
        return;
    }
    // The ordinal the controller's own tick caches (its poll stops while that member is KO'd): a change is logged.
    std::int32_t ordinal = -1;
    if (Read(static_cast<const std::uint8_t*>(s.ctrl) + facts::kCommandCtrlLeaderOrdinal, ordinal) && ordinal != s.ordinal)
    {
        s.ordinal = ordinal;
        platform::LogDebug(L"command menu: {}'s controller now caches leader ordinal {} ({}'s member type {}, {})", name, ordinal, name,
                           players::scopes::MemberType(seat), LeaderReading());
    }
    // The battle HUD mode the game set on its controller while the seat had no member (a battle begun in a cutscene
    // that took the member): the setter's repeat needs a set-up controller, so the mode is caught up here through the
    // same setter (the skill's lesson: the second instance misses events while its player is out; replay them).
    const std::uint8_t hudMode = Byte(ctrl1, facts::kCommandCtrlBattleHudMode);
    if (Byte(s.ctrl, facts::kCommandCtrlBattleHudMode) != hudMode)
    {
        players::scopes::Scope scope(seat, kScopes);
        if (scope.Held())
        {
            platform::LogDebug(L"command menu: battle HUD mode {} caught up on {}'s controller (set while {} had no member)", hudMode, name, name);
            platform::CallGuarded(reinterpret_cast<HudModeFn>(g_hudMode.Original()), s.ctrl, hudMode);
        }
    }
    // The two bytes the game writes directly on its own controller. A lock of player 1's own crawl, squeeze or grappling
    // hook alone closes player 1's menu only (it locks only the mover, as the session keeps the seats' members theirs):
    // not copied while it holds. Nor a treasure or push-button lock alone, unless the event cut to its own shot: the
    // interacting character's own (players/field_hold.h InteractionLock), the members stay their players'. Either way
    // only while the seat's member is on its player's controller: one the event or its own hold took keeps the copy.
    const std::uint32_t lock = players::party_member::ControlLockMask();
    if ((world::traversal_action::PlayerOneMoveHolds(lock) ||
         (players::field_hold::InteractionLock(lock) && !views::scene_camera::EventShot())) &&
        !players::party_member::HandedToAi(players::party_seat::Member(seat)))
    {
        return;
    }
    const std::uint8_t allowed = Byte(ctrl1, facts::kCommandCtrlMenuAllowed);
    const std::uint8_t shut    = Byte(ctrl1, facts::kCommandCtrlMenuShut);
    const std::uint8_t live    = Byte(ctrl1, facts::kCommandCtrlInputLive);
    const std::uint8_t ownAllowed = Byte(s.ctrl, facts::kCommandCtrlMenuAllowed);
    const std::uint8_t ownShut    = Byte(s.ctrl, facts::kCommandCtrlMenuShut);
    // The seat's pair as the setter leaves it for player 1's permission (shut = !allowed).
    if (ownAllowed != allowed || ownShut != (allowed ^ 1))
    {
        // Off closes both menus' polls (one of the game's own gates, research/RE-ko-leader-input.md): a script or event
        // that closes player 1's menu closes the seat's too. The permission is a pair the menu-open request reads both
        // halves of, written by the game's setter or inline as one: copied through the setter, so a half the seat missed
        // (an inline open after a setter close, or either while the seat was out) cannot leave its menu shut. The copy
        // keeps no rows (keep 0), as every inline writer resets them all; the setter's own calls reach the seat with their
        // arguments through its repeat, and the last argument's byte alone is not compared.
        players::scopes::Scope scope(seat, kScopes);
        if (scope.Held())
        {
            double ignored = 0.0;
            platform::CallGuarded(reinterpret_cast<MenuAllowedFn>(g_menuAllowed.Original()), ignored, s.ctrl, allowed,
                                  std::uint8_t{0}, Byte(ctrl1, facts::kCommandCtrlMenuArg));
            const std::uint8_t nowAllowed = Byte(s.ctrl, facts::kCommandCtrlMenuAllowed);
            const std::uint8_t nowShut    = Byte(s.ctrl, facts::kCommandCtrlMenuShut);
            const bool         stuck      = nowAllowed == ownAllowed && nowShut == ownShut;  // the setter found no menu widget
            if (!stuck || !s.menuCopyStuck)
            {
                platform::LogDebug(L"command menu: menu allowed {} on {}'s controller (copied from the game's, whose shut byte is "
                                   L"{}; the seat's pair was allowed {} shut {}, now allowed {} shut {})",
                                   allowed, name, shut, ownAllowed, ownShut, nowAllowed, nowShut);
            }
            s.menuCopyStuck = stuck;
        }
    }
    if (Byte(s.ctrl, facts::kCommandCtrlInputLive) != live)
    {
        players::scopes::Scope scope(seat, kScopes);
        if (scope.Held())
        {
            platform::LogDebug(L"command menu: input live {} on {}'s controller", live, name);
            platform::CallGuarded(g_setInputLive, s.ctrl, live, std::uint64_t{0});
        }
    }
}

void OnLeave(int seat) noexcept
{
    if (!SeatBuilt(seat))
    {
        return;
    }
    Seat& s   = g_seats[seat];
    s.plays    = false;
    s.ordinal  = -1;     // the seat's next player's ordinal is logged afresh
    s.caughtUp = false;  // the seat's next Setup is caught up again
    if (s.ctrl == nullptr)
    {
        return;
    }
    // ResetAll inside the seat's own context pops its layers from its own copy and clears its set-up bytes, so the
    // seat's next player's Setup pushes them into a fresh context.
    if (ReadyOf(s))
    {
        players::scopes::Scope scope(seat, kResetScopes);
        if (scope.Held())
        {
            // A menu left open: ResetAll keeps the wait's tint latch (the seat's copy, dropped with the binding below)
            // and the filter's shared count, so the grey's count would stay up for good. The game's own end of the
            // wait first: its input-live switch off releases the latch and the count (stopping the grey at 1 -> 0),
            // ends the wait's sound and widget, and zeroes the wait state.
            std::int32_t wait = 0;
            if (Read(static_cast<const std::uint8_t*>(s.ctrl) + facts::kCommandCtrlWaitState, wait) && wait != 0)
            {
                platform::CallGuarded(g_setInputLive, s.ctrl, std::uint8_t{0}, std::uint64_t{0});
                platform::LogDebug(L"command menu: {}'s menu was open at the leave (wait {}); the game's end of the wait "
                                   L"released it",
                                   SeatName(seat), wait);
            }
            platform::CallGuarded(g_resetAll, s.ctrl);
        }
    }
    players::scopes::BindCommandController(seat, nullptr);
    platform::LogDebug(L"command menu: {}'s controller reset for the seat's next player", SeatName(seat));
}

void* Controller(int seat) noexcept
{
    return SeatBuilt(seat) ? g_seats[seat].ctrl : nullptr;
}

bool Ready(int seat) noexcept
{
    return SeatBuilt(seat) && ReadyOf(g_seats[seat]);
}

void BeginPass(int column) noexcept
{
    g_column = column;
    // A further column is its seat's (hud/overlay_pass.h's map): that seat's menu shows in it, the other seats' stay
    // transparent (nothing gives them a colour outside their own pass). A mirror's column (no seat, Ready false) keeps
    // player 1's menu, as player 1's pass does.
    const int seat = column >= 1 ? hud::overlay_pass::SeatOf(column) : 0;
    g_passSeat     = seat;
    if (column < 1 || !Ready(seat) || !g_enabled)
    {
        return;
    }
    // The seat's roots take player 1's roots' colours for the pass (the game's fades on player 1's carry over,
    // and a root that outlives a leave keeps no stale colour of its own); player 1's go transparent.
    Seat& s = g_seats[seat];
    for (std::size_t i = 0; i < kRoots.size(); ++i)
    {
        void* one = Root(CommandController(), kRoots[i]);
        void* own = Root(s.ctrl, kRoots[i]);
        s.swapped[i] = one != nullptr && own != nullptr && Colour(one, s.colorOne[i]);
        if (!s.swapped[i])
        {
            continue;
        }
        Tint(own, s.colorOne[i]);
        Transparent(one);
    }
    if (!s.borrowLogged && (s.swapped[0] || s.swapped[1]))
    {
        s.borrowLogged = true;
        platform::LogDebug(L"command menu: {}'s roots take player 1's colours in its pass (menu alpha {:.2f}, panel alpha {:.2f})", SeatName(seat),
                           s.swapped[0] ? s.colorOne[0][3] : -1.0f, s.swapped[1] ? s.colorOne[1][3] : -1.0f);
    }
}

void EndPass() noexcept
{
    if (SeatBuilt(g_passSeat))
    {
        Seat& s = g_seats[g_passSeat];
        for (std::size_t i = 0; i < kRoots.size(); ++i)
        {
            if (s.swapped[i])
            {
                s.swapped[i] = false;
                Tint(Root(CommandController(), kRoots[i]), s.colorOne[i]);
                Transparent(Root(s.ctrl, kRoots[i]));
            }
        }
    }
    g_column   = hud::overlay_pass::kSingle;
    g_passSeat = 0;
}

}  // namespace lss::battle::command_menu
