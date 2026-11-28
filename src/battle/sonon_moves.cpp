#include "battle/sonon_moves.h"

#include "control/registry.h"
#include "engine_facts.h"
#include "platform/game_array.h"
#include "platform/guarded.h"
#include "platform/image.h"
#include "platform/log.h"
#include "platform/name_text.h"
#include "platform/verified_code.h"
#include "players/actor_fields.h"
#include "players/party_member.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>

namespace lss::battle::sonon_moves {

namespace {

using platform::GameArray;
using platform::Read;

using FindRowFn     = std::uint8_t* (*)(const void* tables, std::uint64_t name);
using AllocFn       = void* (*)(std::uint64_t size, std::uint32_t alignment);
using FreeFn        = void (*)(void* block);
using SetComboStepFn = void (*)(void* component, std::uint8_t digit, std::uint8_t condition);

constexpr std::size_t kStaffs      = facts::kSononWeapons.size();
constexpr std::size_t kHits        = facts::kSononHitBonusTwins.size();
constexpr std::size_t kChoices     = 5;  // at most this many options per choice
constexpr std::size_t kNamePrefix  = std::wstring_view(L"PC0006_00_").size();  // the console's words drop it
constexpr unsigned    kRefindTicks = 60;  // rows that are in are looked up again this often (another table may cover them)
constexpr std::uint64_t kHoldLateMs = 650;  // the game's 0.6 s hold time and a few frames: a hold not fired by then is logged

static_assert([] {
    for (std::size_t i = 0; i < facts::kSononBufferRows.size(); ++i)
    {
        for (std::size_t j = i + 1; j < facts::kSononBufferRows.size(); ++j)
        {
            if (std::wstring_view(facts::kSononBufferRows[i]) == facts::kSononBufferRows[j])
            {
                return false;  // a second spot on one row would save the mod's value as the game's
            }
        }
        if (std::wstring_view(facts::kSononBufferRows[i]) == facts::kSononFlurryPressRow)
        {
            return false;
        }
    }
    return true;
}());

bool         g_installed    = false;
FindRowFn    g_findRow      = nullptr;
AllocFn      g_alloc        = nullptr;
FreeFn       g_free         = nullptr;
void*        g_setStep      = nullptr;  // the component's next-step setter, as its vtable slot must hold it
void* const* g_tables       = nullptr;  // the Equipment rows' three slots
void* const* g_damageTables = nullptr;  // the damage-source rows' three slots (null: his hits keep the game's values)

std::atomic<bool> g_on{true};    // the console's (any thread); the rows follow it on the game thread
std::atomic<bool> g_hold{true};  // the console's: holding Square switches between melee and ranged attacks
std::atomic<bool> g_hits{true};  // the console's: his Synergy hits earn ATB
std::atomic<bool> g_queue{true};  // the console's: the hold comes out mid-combo and a late press is queued

void* const* g_abilityTables = nullptr;  // the ability rows' three slots (null: the hold keeps the game's timing)

/// One of the console's choices (the ground combo, its opener and finisher, the aerial combo, the Triangle move): its options
/// (ability names, the first the default), the one picked (any thread), and the engine's names once found (game thread).
struct Choice
{
    const wchar_t*                      what;
    std::span<const wchar_t* const>     options;
    std::atomic<std::size_t>            picked{0};
    std::array<std::uint64_t, kChoices> names{};

    std::size_t Picked() const noexcept { return picked.load(std::memory_order_relaxed); }
    /// Option `i`'s engine name; 0 while the engine lacks it.
    std::uint64_t Name(std::size_t i) noexcept { return platform::FindNameOnce(names[i], options[i]); }
};

Choice g_ground{L"ground combo", facts::kSononGroundChains};
Choice g_opener{L"opener", facts::kSononOpeners};
Choice g_finisher{L"finisher", facts::kSononFinishers};
Choice g_aerial{L"aerial combo", facts::kSononAerialChains};
Choice g_triangle{L"Triangle", facts::kSononTriangleMoves};
static_assert(facts::kSononGroundChains.size() <= kChoices && facts::kSononOpeners.size() <= kChoices &&
              facts::kSononFinishers.size() <= kChoices && facts::kSononAerialChains.size() <= kChoices &&
              facts::kSononTriangleMoves.size() <= kChoices);

/// The step digit an ability name ends in (the next-step setter's argument), or 0 when it ends in none of 1-9.
constexpr std::uint8_t StepDigit(std::wstring_view name) noexcept
{
    return !name.empty() && name.back() >= L'1' && name.back() <= L'9' ? static_cast<std::uint8_t>(name.back() - L'0') : 0;
}
static_assert([] {
    for (const wchar_t* finisher : facts::kSononFinishers)
    {
        if (StepDigit(finisher) == 0)
        {
            return false;
        }
    }
    return StepDigit(facts::kSononOpenerFollowUp) != 0;
}());

/// This tick's picks (each read once from the console's) and the mod's values for a row. His own combo's steps are 0
/// unless the ground pick is his own combo; the opener's and the finisher's also while none is picked; the hold's while
/// the hold switch is off. `charge` is the hold-Square attack written to the rows (0: none). `valid` false: a name is
/// still missing. `throwSecondClass` is the class the throw's row is also admitted by in the hold's mode.
struct Wanted
{
    bool          valid = false;
    std::size_t   groundPick = 0, openerPick = 0, finisherPick = 0, aerialPick = 0, trianglePick = 0;
    std::uint64_t ground = 0, aerial = 0, triangle = 0, charge = 0;
    std::uint64_t ownFirst = 0, ownSecond = 0, opener = 0, followUp = 0, finisher = 0;
    std::uint64_t rangedStep = 0, meleeReturn = 0;
    std::uint8_t  followUpDigit = 0, finisherDigit = 0;
    std::uint8_t  throwSecondClass = facts::kCancelHoldEarly;
};

/// The step a press starts next in his own combo: the chain the staffs' first step names, the digit the next-step
/// setter gives it (0: no call), and why the opener may start or the mode it is in (for the log; empty otherwise).
struct Step
{
    std::uint64_t  first = 0;
    std::uint8_t   digit = 0;
    const wchar_t* why   = L"";
};

std::uint64_t g_ownSecondName   = 0;  // game thread
std::uint64_t g_followUpName    = 0;  // game thread
std::uint64_t g_rangedName      = 0;  // game thread
std::uint64_t g_meleeReturnName = 0;  // game thread
std::array<std::uint64_t, facts::kSononSlamFollowUpMoves.size()> g_slamMoveNames{};  // game thread

/// A table row the mod puts its values in: its name, where the mod's values are in (null: the game's own) with the table
/// slot and table it lives in, and a row the mod could not put its values in (logged once, tried again only at another
/// row).
struct Spot
{
    std::uint64_t name    = 0;
    std::uint8_t* row     = nullptr;
    std::size_t   slot    = 0;
    void*         table   = nullptr;
    std::uint8_t* refused = nullptr;
    bool          unfound = false;  // the last lookup found no row: looked up again only every kRefindTicks
};

/// One staff's Equipment row: what the game had there, what the mod wrote, and the mod's one-entry Triangle list (a
/// block of the game's allocator; while the row is in, the row owns it).
struct Staff : Spot
{
    std::uint64_t  normal = 0, aerial = 0, charge = 0, chargeAway = 0;
    std::uint8_t   type   = 0;
    GameArray      unique;
    std::uint64_t  wroteGround = 0, wroteAerial = 0, wroteCharge = 0;
    std::uint64_t* block = nullptr;
};

/// One Synergy hit's damage-source row, the hit of his own whose ATB it earns, the game's hit bonus and the amount the
/// mod wrote.
struct Hit : Spot
{
    std::uint64_t twin   = 0;
    std::uint8_t  type   = 0;
    std::int32_t  amount = 0, wrote = 0;
};

/// The throw's ability row with a second cancel class (the early class while it is his melee hold, the slam's follow-up
/// while it is his ranged step): its own cancel classes saved, its one class and the second written, and the mod's
/// two-class list (a block of the game's allocator; while the row is in, the row owns it).
struct HoldClasses : Spot
{
    GameArray     classes;
    std::uint8_t  own = 0, second = 0;
    std::uint8_t* block = nullptr;
};

/// An ability row a press resolves to, with a press buffer as long as his Synergy finisher's: the game's buffer and the
/// mod's.
struct PressBuffer : Spot
{
    std::uint64_t twin  = 0;
    float         saved = 0.0f, wrote = 0.0f;
};

/// The Triangle choice's ability row with the HUD prompt's word as its Name: the game's Name saved, the word written, and
/// the mod's copy of it (a block of the game's allocator; while the row is in, the row owns it).
struct PromptLabel : Spot
{
    GameArray      saved;
    const wchar_t* text  = nullptr;
    wchar_t*       block = nullptr;
};

/// Characters in a prompt label's block: the longest word and its terminating zero.
constexpr std::size_t kLabelChars = [] {
    std::size_t longest = 0;
    for (const wchar_t* label : facts::kSononTriangleLabels)
    {
        if (label != nullptr && std::wstring_view(label).size() > longest)
        {
            longest = std::wstring_view(label).size();
        }
    }
    return longest + 1;
}();
static_assert(kLabelChars >= 2, "a Triangle choice has a prompt word");

/// The Name already reads one of the mod's prompt words: a row a lost table left with the mod's block, never to be saved
/// as the game's.
bool IsPromptWord(const GameArray& name) noexcept
{
    if (name.data == nullptr || name.num < 2 || static_cast<std::size_t>(name.num) > kLabelChars)
    {
        return false;
    }
    std::array<wchar_t, kLabelChars> text{};
    if (!platform::CopyGuarded(text.data(), name.data, static_cast<std::size_t>(name.num) * sizeof(wchar_t)))
    {
        return false;
    }
    const std::wstring_view read(text.data(), static_cast<std::size_t>(name.num) - 1);
    for (const wchar_t* label : facts::kSononTriangleLabels)
    {
        if (label != nullptr && read == label)
        {
            return true;
        }
    }
    return false;
}

/// A row as the game's lookup finds it: `read` false when a lookup faulted (nothing is decided on this tick).
struct Found
{
    bool          read  = false;
    std::uint8_t* row   = nullptr;
    std::size_t   slot  = 0;
    void*         table = nullptr;
};

// Game thread.
std::array<Staff, kStaffs> g_staffs;
std::array<Hit, kHits>     g_hitRows;
HoldClasses                g_holdClasses;
std::array<PressBuffer, facts::kSononBufferRows.size()> g_pressBuffers;
PressBuffer                g_flurryBuffer;  // the row a press in his flurry resolves to, kept only while the flurry runs
PromptLabel                g_label;         // the Triangle choice's row, its Name the HUD prompt's word
bool                       g_in          = false;  // at least one staff row holds the mod's values
bool                       g_hitsIn      = false;  // at least one hit row holds the mod's values
std::uint64_t              g_heldSince   = 0;      // when Square was last pressed and held (steady-clock ms; 0 not held)
bool                       g_ranged      = false;  // the hold switched his Square to ranged attacks
bool                       g_lastHeld    = false;  // Square was held at the last tick
bool                       g_lastFired   = false;  // the hold attack had fired at the last tick
bool                       g_holdUsed    = false;  // this hold already switched the mode (until Square is let go)
bool                       g_slamReturn  = false;  // this hold was held through the slam in ranged mode (until let go)
bool                       g_holdLateSaid = false;  // this hold was logged as not fired in time (until Square is let go)
std::uint64_t              g_lastHoldRun = 0;      // the running ability the hold saw at the last tick
std::uint64_t              g_lastMove    = 0;      // Sonon's running ability last followed while the rows are in
std::uint8_t               g_lastDigit   = 0;      // and the next-step digit it was followed with
std::uint64_t              g_lastFirst   = 0;      // the chain the next press started last (logged when it changes)
const wchar_t*             g_lastWhy     = L"";    // and why (one of the step's literals)
bool                       g_namesSaid   = false;  // a missing name was logged
unsigned                   g_ticks       = 0;
Wanted                     g_lastWanted;           // the last tick's values with every name known

/// The moves followed so far forgotten, and his Square back to melee: the next move is followed afresh once a row is in
/// again.
void ForgetMoves() noexcept
{
    g_lastMove  = 0;
    g_lastDigit = 0;
    g_lastFirst = 0;
    g_lastWhy   = L"";
    g_ranged       = false;
    g_lastHeld     = false;
    g_heldSince    = 0;
    g_holdLateSaid = false;
    g_slamReturn   = false;
}

/// `running` is a move that opens the slam's follow-up window (the slam, his Synergy strike).
bool OpensSlamFollowUp(std::uint64_t running) noexcept
{
    for (std::size_t i = 0; i < g_slamMoveNames.size(); ++i)
    {
        if (running != 0 && running == platform::FindNameOnce(g_slamMoveNames[i], facts::kSononSlamFollowUpMoves[i]))
        {
            return true;
        }
    }
    return false;
}

/// This tick's picks and the names the rows need now (the staffs and the picked options), found; false while the engine
/// lacks one. Logged when one is missing, and again once all are there.
bool NamesKnown(Wanted& wanted) noexcept
{
    wanted.groundPick   = g_ground.Picked();
    wanted.openerPick   = g_opener.Picked();
    wanted.finisherPick = g_finisher.Picked();
    wanted.aerialPick   = g_aerial.Picked();
    wanted.trianglePick = g_triangle.Picked();
    wanted.ground       = g_ground.Name(wanted.groundPick);
    wanted.aerial       = g_aerial.Name(wanted.aerialPick);
    wanted.triangle     = g_triangle.Name(wanted.trianglePick);
    bool known          = wanted.ground != 0 && wanted.aerial != 0 && wanted.triangle != 0;
    // The opener, the finisher and the hold belong to his own combo only; the opener and the finisher need the setter.
    if (wanted.groundPick == facts::kSononGroundOwnSteps)
    {
        wanted.ownFirst  = wanted.ground;
        wanted.ownSecond = platform::FindNameOnce(g_ownSecondName, facts::kSononOwnSecondStep);
        known            = wanted.ownSecond != 0 && known;
        if (g_setStep == nullptr)
        {
            wanted.openerPick   = facts::kSononOpenerNone;
            wanted.finisherPick = facts::kSononFinisherNone;
        }
        if (wanted.openerPick != facts::kSononOpenerNone)
        {
            wanted.opener        = g_opener.Name(wanted.openerPick);
            wanted.followUp      = platform::FindNameOnce(g_followUpName, facts::kSononOpenerFollowUp);
            wanted.followUpDigit = StepDigit(facts::kSononOpenerFollowUp);
            known                = wanted.opener != 0 && wanted.followUp != 0 && known;
        }
        if (wanted.finisherPick != facts::kSononFinisherNone)
        {
            wanted.finisher      = g_finisher.Name(wanted.finisherPick);
            wanted.finisherDigit = StepDigit(g_finisher.options[wanted.finisherPick]);
            known                = wanted.finisher != 0 && known;
        }
        if (g_hold.load(std::memory_order_relaxed))
        {
            wanted.rangedStep  = platform::FindNameOnce(g_rangedName, facts::kSononRangedStep);
            wanted.meleeReturn = platform::FindNameOnce(g_meleeReturnName, facts::kSononMeleeReturn);
            known              = wanted.rangedStep != 0 && wanted.meleeReturn != 0 && known;
        }
    }
    for (std::size_t i = 0; i < kStaffs; ++i)
    {
        known = platform::FindNameOnce(g_staffs[i].name, facts::kSononWeapons[i]) != 0 && known;
    }
    if (known == g_namesSaid)
    {
        g_namesSaid = !known;
        if (known)
        {
            platform::Log(L"sonon moves: the staff and move names are there now");
        }
        else
        {
            platform::LogDebug(L"sonon moves: the engine does not have every staff and move name yet; the rows wait");
        }
    }
    wanted.valid = known;
    return known;
}

/// His own combo's next step while `running` runs: after the opener its follow-up, after his first step or the follow-up
/// his second (by the name rule), after his second the finisher; otherwise the combo's start, the opener only while
/// nothing runs, the running move admits any move, or the slam's follow-up window is open (its class is open from his
/// other moves' first frames). After the finisher the start takes digit 1, as the count would name his second step.
Step OwnStep(const Wanted& wanted, const void* sonon, std::uint64_t running) noexcept
{
    if (wanted.opener != 0 && running == wanted.opener)
    {
        return {wanted.followUp, wanted.followUpDigit};
    }
    if (running == wanted.ownFirst || (wanted.followUp != 0 && running == wanted.followUp))
    {
        return {wanted.ownFirst, 0};
    }
    if (wanted.finisher != 0 && running == wanted.ownSecond)
    {
        return {wanted.finisher, wanted.finisherDigit};
    }
    const std::uint8_t digit = wanted.finisher != 0 && running == wanted.finisher ? facts::kComboStepFirst : std::uint8_t{0};
    if (wanted.opener == 0)
    {
        return {wanted.ownFirst, digit};
    }
    if (running == 0)
    {
        return {wanted.opener, digit, L"nothing runs"};
    }
    const auto held = players::actor_fields::OpenCancelHeld(sonon, facts::kSononOpenerAfter);
    if (!held)
    {
        return {wanted.ownFirst, digit};
    }
    return {wanted.opener, digit, *held == facts::kCancelAny ? L"the running move admits any move" : L"the slam has landed"};
}

/// The table in slot `slot` of `tables` now (null when empty or unread).
void* TableIn(void* const* tables, std::size_t slot) noexcept
{
    void* table = nullptr;
    return Read(tables + slot, table) ? table : nullptr;
}

/// The row named `name` as the game's lookup finds it in `tables`: the first slot whose table has it.
Found Lookup(void* const* tables, std::uint64_t name) noexcept
{
    Found found{.read = true};
    for (std::size_t slot = 0; slot < facts::kTableSlots; ++slot)
    {
        void* const table = TableIn(tables, slot);
        if (table == nullptr)
        {
            continue;
        }
        void*         one[facts::kTableSlots]{};
        std::uint8_t* row = nullptr;
        one[slot]         = table;
        if (!platform::CallGuarded(g_findRow, row, static_cast<const void*>(one), name))
        {
            return Found{};
        }
        if (row != nullptr)
        {
            found.row   = row;
            found.slot  = slot;
            found.table = table;
            return found;
        }
    }
    return found;
}

/// The tables a kind of row lives in.
void* const* TablesOf(const Staff&) noexcept
{
    return g_tables;
}
void* const* TablesOf(const Hit&) noexcept
{
    return g_damageTables;
}
void* const* TablesOf(const HoldClasses&) noexcept
{
    return g_abilityTables;
}
void* const* TablesOf(const PressBuffer&) noexcept
{
    return g_abilityTables;
}
void* const* TablesOf(const PromptLabel&) noexcept
{
    return g_abilityTables;
}

/// A block of the game's allocator for what the mod puts in a row (by default one u64, enough for either list); null if
/// none.
void* GameBlock(std::uint64_t size = sizeof(std::uint64_t), std::uint32_t alignment = alignof(std::uint64_t)) noexcept
{
    void* block = nullptr;
    return platform::CallGuarded(g_alloc, block, size, alignment) ? block : nullptr;
}

/// The row the mod's values are in still lives: its table is still in its slot. A new table at the old address passes
/// this; HoldsMine then tells it apart.
template <class Row>
bool TableAlive(const Row& spot) noexcept
{
    return spot.row != nullptr && TableIn(TablesOf(spot), spot.slot) == spot.table;
}

/// The row still holds what the mod wrote (a staff's: no row of the game's points at the mod's block).
bool HoldsMine(const Staff& staff) noexcept
{
    std::uint64_t ground = 0, air = 0, hold = 0, holdAway = 0;
    GameArray     unique;
    return Read(staff.row + facts::kEquipNormalAttack, ground) && ground == staff.wroteGround &&
           Read(staff.row + facts::kEquipAerialAttack, air) && air == staff.wroteAerial &&
           Read(staff.row + facts::kEquipChargeAttack, hold) && hold == staff.wroteCharge &&
           Read(staff.row + facts::kEquipChargeAttackAway, holdAway) && holdAway == staff.wroteCharge &&
           Read(staff.row + facts::kEquipUniqueAbilities, unique) && unique.data == staff.block;
}
bool HoldsMine(const Hit& hit) noexcept
{
    std::uint8_t type   = 0;
    std::int32_t amount = 0;
    return Read(hit.row + facts::kDamageHitBonusType, type) && type == facts::kHitBonusAtb &&
           Read(hit.row + facts::kDamageHitBonusAmount, amount) && amount == hit.wrote;
}
bool HoldsMine(const HoldClasses& hold) noexcept
{
    GameArray list;
    return Read(hold.row + facts::kAbilityCancelClasses, list) && list.data == hold.block && list.num == 2;
}
bool HoldsMine(const PressBuffer& buffer) noexcept
{
    float seconds = 0.0f;
    return Read(buffer.row + facts::kAbilityInputBuffer, seconds) && seconds == buffer.wrote;
}
bool HoldsMine(const PromptLabel& label) noexcept
{
    GameArray name;
    return Read(label.row + facts::kAbilityName, name) && name.data == label.block;
}

/// The game's values written back from the saved bytes.
void WriteSaved(std::uint8_t* row, const Staff& staff) noexcept
{
    platform::WriteGuarded(row + facts::kEquipUniqueAbilities, &staff.unique, sizeof(staff.unique));
    platform::WriteGuarded(row + facts::kEquipUniqueType, &staff.type, sizeof(staff.type));
    platform::WriteGuarded(row + facts::kEquipNormalAttack, &staff.normal, sizeof(staff.normal));
    platform::WriteGuarded(row + facts::kEquipAerialAttack, &staff.aerial, sizeof(staff.aerial));
    platform::WriteGuarded(row + facts::kEquipChargeAttack, &staff.charge, sizeof(staff.charge));
    platform::WriteGuarded(row + facts::kEquipChargeAttackAway, &staff.chargeAway, sizeof(staff.chargeAway));
}
void WriteSaved(std::uint8_t* row, const Hit& hit) noexcept
{
    platform::WriteGuarded(row + facts::kDamageHitBonusAmount, &hit.amount, sizeof(hit.amount));
    platform::WriteGuarded(row + facts::kDamageHitBonusType, &hit.type, sizeof(hit.type));
}
void WriteSaved(std::uint8_t* row, const HoldClasses& hold) noexcept
{
    platform::WriteGuarded(row + facts::kAbilityCancelClasses, &hold.classes, sizeof(hold.classes));
}
void WriteSaved(std::uint8_t* row, const PressBuffer& buffer) noexcept
{
    platform::WriteGuarded(row + facts::kAbilityInputBuffer, &buffer.saved, sizeof(buffer.saved));
}
void WriteSaved(std::uint8_t* row, const PromptLabel& label) noexcept
{
    platform::WriteGuarded(row + facts::kAbilityName, &label.saved, sizeof(label.saved));
}

/// What goes with a row the mod lets go of: a block of the mod's (the game frees it as its own), nothing otherwise.
void LetGo(Staff& staff) noexcept
{
    staff.block = nullptr;
}
void LetGo(HoldClasses& hold) noexcept
{
    hold.block = nullptr;
}
void LetGo(PromptLabel& label) noexcept
{
    label.block = nullptr;
}
void LetGo(Hit&) noexcept {}
void LetGo(PressBuffer&) noexcept {}

/// The row no longer the mod's to put back: its table left its slot or the game wrote the row.
template <class Row>
void Abandon(Row& spot, const wchar_t* why) noexcept
{
    platform::LogWarning(L"sonon moves: {}'s row is the game's again ({}); whatever of the mod's values it still holds stays "
                         L"until the game builds the row anew, and the mod leaves it alone",
                         platform::NameOrBits(spot.name), why);
    LetGo(spot);
    spot.refused = spot.row;
    spot.row     = nullptr;
}

/// The row (its table alive, the mod's values in it) put back from the saved bytes.
template <class Row>
void PutBack(Row& spot) noexcept
{
    WriteSaved(spot.row, spot);
    platform::LogDebug(L"sonon moves: {} back to the game's", platform::NameOrBits(spot.name));
    spot.row = nullptr;
}

/// The row put back where it can be, abandoned where it cannot.
template <class Row>
void Release(Row& spot) noexcept
{
    if (spot.row == nullptr)
    {
        return;
    }
    if (!TableAlive(spot))
    {
        Abandon(spot, L"its table was unloaded");
    }
    else if (!HoldsMine(spot))
    {
        Abandon(spot, L"the game wrote it");
    }
    else
    {
        PutBack(spot);
    }
}

/// A row the mod could not put its values in: logged once, tried again only at another row.
void Refuse(Spot& spot, std::uint8_t* row, const wchar_t* why) noexcept
{
    spot.refused = row;
    platform::LogWarning(L"sonon moves: {}'s row stays the game's ({})", platform::NameOrBits(spot.name), why);
}

/// Where the row the mod's values went in lives.
void Settle(Spot& spot, const Found& found) noexcept
{
    spot.row   = found.row;
    spot.slot  = found.slot;
    spot.table = found.table;
}

/// The staff's row with the mod's values: the game's saved first (a row with a Triangle list is refused: the game gives
/// his staffs none, so it is the mod's, and the mod's values are never kept as the game's), the block allocated once.
void PutIn(Staff& staff, const Found& found, const Wanted& wanted) noexcept
{
    std::uint8_t* const row = found.row;
    if (!Read(row + facts::kEquipNormalAttack, staff.normal) || !Read(row + facts::kEquipAerialAttack, staff.aerial) ||
        !Read(row + facts::kEquipChargeAttack, staff.charge) || !Read(row + facts::kEquipChargeAttackAway, staff.chargeAway) ||
        !Read(row + facts::kEquipUniqueType, staff.type) || !Read(row + facts::kEquipUniqueAbilities, staff.unique))
    {
        Refuse(staff, row, L"unreadable");
        return;
    }
    if (staff.unique.num != 0)
    {
        Refuse(staff, row, L"it already has a Triangle list, which the game gives his staffs none of");
        return;
    }
    if (staff.block == nullptr)
    {
        staff.block = static_cast<std::uint64_t*>(GameBlock());
        if (staff.block == nullptr)
        {
            Refuse(staff, row, L"the game's allocator gave no block for its Triangle");
            return;
        }
    }
    const std::uint8_t type = facts::kUniqueTypeAbility;
    const GameArray    list{staff.block, 1, 1};
    if (!platform::WriteGuarded(staff.block, &wanted.triangle, sizeof(wanted.triangle)) ||
        !platform::WriteGuarded(row + facts::kEquipUniqueAbilities, &list, sizeof(list)) ||
        !platform::WriteGuarded(row + facts::kEquipUniqueType, &type, sizeof(type)) ||
        !platform::WriteGuarded(row + facts::kEquipNormalAttack, &wanted.ground, sizeof(wanted.ground)) ||
        !platform::WriteGuarded(row + facts::kEquipAerialAttack, &wanted.aerial, sizeof(wanted.aerial)) ||
        !platform::WriteGuarded(row + facts::kEquipChargeAttack, &wanted.charge, sizeof(wanted.charge)) ||
        !platform::WriteGuarded(row + facts::kEquipChargeAttackAway, &wanted.charge, sizeof(wanted.charge)))
    {
        WriteSaved(row, staff);
        Refuse(staff, row, L"a write was refused; put back as the game had it");
        return;
    }
    Settle(staff, found);
    staff.wroteGround = wanted.ground;
    staff.wroteAerial = wanted.aerial;
    staff.wroteCharge = wanted.charge;
    platform::LogDebug(L"sonon moves: {} in (ground {}, aerial {} and hold {} were the game's)", platform::NameOrBits(staff.name),
                       platform::NameOrBits(staff.normal), platform::NameOrBits(staff.aerial), platform::NameOrBits(staff.charge));
}

/// The hit's damage-source row earning what its twin's earns: the game's hit bonus saved first (a hit that already earns
/// one is left alone, so the mod's amount is never kept as the game's), the amount read from the twin's row.
void PutIn(Hit& hit, const Found& found, const Wanted&) noexcept
{
    std::uint8_t* const row = found.row;
    if (!Read(row + facts::kDamageHitBonusType, hit.type) || !Read(row + facts::kDamageHitBonusAmount, hit.amount))
    {
        Refuse(hit, row, L"unreadable");
        return;
    }
    if (hit.type != 0)
    {
        Refuse(hit, row, L"it already earns a hit bonus");
        return;
    }
    const Found twin = Lookup(g_damageTables, hit.twin);
    if (!twin.read || twin.row == nullptr)
    {
        hit.unfound = true;  // looked up again at the next refind: the twin's table may load later
        return;
    }
    std::uint8_t twinType   = 0;
    std::int32_t twinAmount = 0;
    if (!Read(twin.row + facts::kDamageHitBonusType, twinType) ||
        !Read(twin.row + facts::kDamageHitBonusAmount, twinAmount) || twinType != facts::kHitBonusAtb || twinAmount <= 0)
    {
        Refuse(hit, row, L"the hit it borrows from earns no ATB");
        return;
    }
    const std::uint8_t type = facts::kHitBonusAtb;
    if (!platform::WriteGuarded(row + facts::kDamageHitBonusAmount, &twinAmount, sizeof(twinAmount)) ||
        !platform::WriteGuarded(row + facts::kDamageHitBonusType, &type, sizeof(type)))
    {
        WriteSaved(row, hit);
        Refuse(hit, row, L"a write was refused; put back as the game had it");
        return;
    }
    Settle(hit, found);
    hit.wrote = twinAmount;
    platform::LogDebug(L"sonon moves: {} earns {} ATB a hit, as {}", platform::NameOrBits(hit.name), twinAmount,
                       platform::NameOrBits(hit.twin));
}

/// What the throw's second class is for, for the log.
const wchar_t* ThrowSecondText(std::uint8_t second) noexcept
{
    return second == facts::kCancelHoldEarly ? L"while it is the melee hold" : L"after the slam lands in ranged mode";
}

/// The throw's ability row admitted by its own class and the mode's second class: its one class saved first (a row with
/// another list is left alone), the mod's two-class list in a block allocated once.
void PutIn(HoldClasses& hold, const Found& found, const Wanted& wanted) noexcept
{
    std::uint8_t* const row = found.row;
    std::uint8_t        own = 0;
    if (!Read(row + facts::kAbilityCancelClasses, hold.classes) || hold.classes.data == nullptr || hold.classes.num != 1 ||
        !Read(static_cast<const std::uint8_t*>(hold.classes.data), own))
    {
        Refuse(hold, row, L"its cancel classes are not the one class the research read");
        return;
    }
    if (hold.block == nullptr)
    {
        hold.block = static_cast<std::uint8_t*>(GameBlock());
        if (hold.block == nullptr)
        {
            Refuse(hold, row, L"the game's allocator gave no block for its classes");
            return;
        }
    }
    const std::array<std::uint8_t, 2> both{own, wanted.throwSecondClass};
    const GameArray                   list{hold.block, 2, 2};
    if (!platform::WriteGuarded(hold.block, both.data(), both.size()) ||
        !platform::WriteGuarded(row + facts::kAbilityCancelClasses, &list, sizeof(list)))
    {
        WriteSaved(row, hold);
        Refuse(hold, row, L"a write was refused; put back as the game had it");
        return;
    }
    Settle(hold, found);
    hold.own    = own;
    hold.second = wanted.throwSecondClass;
    platform::LogDebug(L"sonon moves: {} admitted by classes {} and {} {}", platform::NameOrBits(hold.name), own, hold.second,
                       ThrowSecondText(hold.second));
}

/// An ability row with the press buffer of his Synergy finisher's row: the game's saved first (a row with a buffer of
/// its own is left alone, so the mod's value is never kept as the game's), the length read from that row.
void PutIn(PressBuffer& buffer, const Found& found, const Wanted&) noexcept
{
    std::uint8_t* const row = found.row;
    if (!Read(row + facts::kAbilityInputBuffer, buffer.saved))
    {
        Refuse(buffer, row, L"unreadable");
        return;
    }
    if (buffer.saved != 0.0f)
    {
        Refuse(buffer, row, L"it has a press buffer of its own");
        return;
    }
    const Found twin = Lookup(g_abilityTables, buffer.twin);
    if (!twin.read || twin.row == nullptr)
    {
        buffer.unfound = true;  // looked up again at the next refind: its table may load later
        return;
    }
    float seconds = 0.0f;
    if (!Read(twin.row + facts::kAbilityInputBuffer, seconds) || !(seconds > 0.0f) || !std::isfinite(seconds))
    {
        Refuse(buffer, row, L"the row it borrows from has no press buffer");
        return;
    }
    if (!platform::WriteGuarded(row + facts::kAbilityInputBuffer, &seconds, sizeof(seconds)))
    {
        Refuse(buffer, row, L"a write was refused");
        return;
    }
    Settle(buffer, found);
    buffer.wrote = seconds;
    platform::LogDebug(L"sonon moves: {} keeps a press for {:.2f} s, as {}", platform::NameOrBits(buffer.name), seconds,
                       platform::NameOrBits(buffer.twin));
}

/// The Triangle choice's ability row with the prompt's word as its Name: the game's Name saved first (one that already
/// reads a prompt word is left alone, so the mod's word is never kept as the game's), the word copied into a block
/// allocated once. The game's own Name is not freed: it is written back at release (if the game tears the table down
/// first, that buffer is lost with the row: a few bytes).
void PutIn(PromptLabel& label, const Found& found, const Wanted&) noexcept
{
    std::uint8_t* const row = found.row;
    if (label.text == nullptr || !Read(row + facts::kAbilityName, label.saved))
    {
        Refuse(label, row, L"unreadable");
        return;
    }
    if ((label.block != nullptr && label.saved.data == label.block) || IsPromptWord(label.saved))
    {
        Refuse(label, row, L"its name already reads the mod's word");
        return;
    }
    if (label.block == nullptr)
    {
        label.block = static_cast<wchar_t*>(GameBlock(kLabelChars * sizeof(wchar_t), alignof(wchar_t)));
        if (label.block == nullptr)
        {
            Refuse(label, row, L"the game's allocator gave no block for its name");
            return;
        }
    }
    const std::size_t length = std::wstring_view(label.text).size() + 1;  // with its zero, as the game counts an FString
    const GameArray   name{label.block, static_cast<std::int32_t>(length), static_cast<std::int32_t>(kLabelChars)};
    if (!platform::WriteGuarded(label.block, label.text, length * sizeof(wchar_t)) ||
        !platform::WriteGuarded(row + facts::kAbilityName, &name, sizeof(name)))
    {
        WriteSaved(row, label);
        Refuse(label, row, L"a write was refused; put back as the game had it");
        return;
    }
    Settle(label, found);
    platform::Log(L"sonon moves: his Triangle prompt reads \"{}\" ({}'s name while a player holds him)", label.text,
                  platform::NameOrBits(label.name));
}

/// A staff row that is in follows a changed pick (the console's, between ticks) or the hold's mode.
void FollowPicks(Staff& staff, const Wanted& wanted) noexcept
{
    std::uint64_t entry = 0;
    if (Read(staff.block, entry) && entry != wanted.triangle)
    {
        platform::WriteGuarded(staff.block, &wanted.triangle, sizeof(wanted.triangle));
    }
    if (staff.wroteGround != wanted.ground &&
        platform::WriteGuarded(staff.row + facts::kEquipNormalAttack, &wanted.ground, sizeof(wanted.ground)))
    {
        staff.wroteGround = wanted.ground;
    }
    if (staff.wroteAerial != wanted.aerial &&
        platform::WriteGuarded(staff.row + facts::kEquipAerialAttack, &wanted.aerial, sizeof(wanted.aerial)))
    {
        staff.wroteAerial = wanted.aerial;
    }
    if (staff.wroteCharge != wanted.charge &&
        platform::WriteGuarded(staff.row + facts::kEquipChargeAttack, &wanted.charge, sizeof(wanted.charge)) &&
        platform::WriteGuarded(staff.row + facts::kEquipChargeAttackAway, &wanted.charge, sizeof(wanted.charge)))
    {
        staff.wroteCharge = wanted.charge;
    }
}
void FollowPicks(Hit&, const Wanted&) noexcept {}
void FollowPicks(HoldClasses& hold, const Wanted& wanted) noexcept
{
    if (hold.second != wanted.throwSecondClass &&
        platform::WriteGuarded(hold.block + 1, &wanted.throwSecondClass, sizeof(wanted.throwSecondClass)))
    {
        hold.second = wanted.throwSecondClass;
        platform::LogDebug(L"sonon moves: {} admitted by classes {} and {} {}", platform::NameOrBits(hold.name), hold.own,
                           hold.second, ThrowSecondText(hold.second));
    }
}
void FollowPicks(PressBuffer&, const Wanted&) noexcept {}
void FollowPicks(PromptLabel&, const Wanted&) noexcept {}

/// One row's tick: released when lost, looked up (at once while out, every kRefindTicks while in), put back when
/// another table now covers it, put in when found, and following the picks while in. Answers whether it is in.
template <class Row>
bool KeepRow(Row& spot, const Wanted& wanted, bool refind) noexcept
{
    if (spot.row != nullptr && (!TableAlive(spot) || !HoldsMine(spot)))
    {
        Release(spot);
    }
    if (refind || (spot.row == nullptr && spot.refused == nullptr && !spot.unfound))
    {
        const Found found = Lookup(TablesOf(spot), spot.name);
        if (found.read)
        {
            spot.unfound = found.row == nullptr;
            if (spot.row != nullptr && found.row != spot.row)
            {
                PutBack(spot);  // another table covers it now; its table still holds the old row
            }
            if (spot.row == nullptr && found.row != nullptr && found.row != spot.refused)
            {
                PutIn(spot, found, wanted);
            }
        }
    }
    if (spot.row != nullptr)
    {
        FollowPicks(spot, wanted);
    }
    return spot.row != nullptr;
}

/// His hit rows put back.
void ReleaseHits(const wchar_t* why) noexcept
{
    if (!g_hitsIn)
    {
        return;
    }
    for (Hit& hit : g_hitRows)
    {
        Release(hit);
    }
    g_hitsIn = false;
    platform::Log(L"sonon moves: his Synergy hits earn the game's ATB again ({})", why);
}

void ReleaseAll(const wchar_t* why) noexcept
{
    ReleaseHits(why);
    Release(g_holdClasses);
    for (PressBuffer& buffer : g_pressBuffers)
    {
        Release(buffer);
    }
    Release(g_flurryBuffer);
    Release(g_label);
    if (!g_in)
    {
        return;
    }
    for (Staff& staff : g_staffs)
    {
        Release(staff);
    }
    g_in = false;
    ForgetMoves();
    platform::Log(L"sonon moves: his staffs' rows are the game's again ({})", why);
}

/// This tick's values: the picks' names, or the last known ones while a picked name is still missing (`valid` false then).
/// False: no values yet.
bool Values(Wanted& wanted) noexcept
{
    if (NamesKnown(wanted))
    {
        g_lastWanted = wanted;
        return true;
    }
    if (!g_lastWanted.valid)
    {
        return false;
    }
    wanted       = g_lastWanted;
    wanted.valid = false;
    return true;
}

/// His hit rows in or kept in while the console wants it (a hit whose names the engine lacks yet waits), put back
/// otherwise.
void KeepHitsIn(const Wanted& wanted, bool refind) noexcept
{
    if (g_damageTables == nullptr || !g_hits.load(std::memory_order_relaxed))
    {
        ReleaseHits(L"switched off");
        return;
    }
    bool anyIn = false;
    for (std::size_t i = 0; i < kHits; ++i)
    {
        Hit& hit = g_hitRows[i];
        if (platform::FindNameOnce(hit.name, facts::kSononHitBonusTwins[i].hit) != 0 &&
            platform::FindNameOnce(hit.twin, facts::kSononHitBonusTwins[i].twin) != 0)
        {
            anyIn = KeepRow(hit, wanted, refind) || anyIn;
        }
    }
    if (anyIn && !g_hitsIn)
    {
        platform::Log(L"sonon moves: his Synergy hits earn ATB as his own do while a player holds him");
    }
    g_hitsIn = anyIn;
}

/// A row kept in while `want`, put back otherwise.
template <class Row>
void KeepWhile(Row& spot, bool want, const Wanted& wanted, bool refind) noexcept
{
    if (want)
    {
        KeepRow(spot, wanted, refind);
    }
    else
    {
        Release(spot);
    }
}

/// The rows that make the hold come out mid-combo, while the staffs' rows are in with his own combo and the hold: the
/// throw's second class (the mode's), the press buffers throughout, and the row a press in his flurry resolves to only
/// while the flurry (`running`) runs with a finisher after it.
void KeepQueueIn(const Wanted& wanted, bool refind, bool staffsIn, std::uint64_t running) noexcept
{
    const bool queue = staffsIn && g_abilityTables != nullptr && wanted.rangedStep != 0 && g_queue.load(std::memory_order_relaxed);
    KeepWhile(g_holdClasses, queue && platform::FindNameOnce(g_holdClasses.name, facts::kSononRangedStep) != 0, wanted, refind);
    for (std::size_t i = 0; i < g_pressBuffers.size(); ++i)
    {
        PressBuffer& buffer = g_pressBuffers[i];
        KeepWhile(buffer,
                  queue && platform::FindNameOnce(buffer.name, facts::kSononBufferRows[i]) != 0 &&
                      platform::FindNameOnce(buffer.twin, facts::kSononBufferTwin) != 0,
                  wanted, refind);
    }
    KeepWhile(g_flurryBuffer,
              queue && wanted.finisher != 0 && running != 0 && running == wanted.ownSecond &&
                  platform::FindNameOnce(g_flurryBuffer.name, facts::kSononFlurryPressRow) != 0 &&
                  platform::FindNameOnce(g_flurryBuffer.twin, facts::kSononBufferTwin) != 0,
              wanted, refind);
}

/// The picked Triangle move's row with its prompt word while the staffs' rows are in and the pick has one; a changed pick
/// puts the last row back first.
void KeepLabelIn(const Wanted& wanted, bool refind, bool staffsIn) noexcept
{
    const wchar_t* const text = facts::kSononTriangleLabels[wanted.trianglePick];
    if (g_label.name != wanted.triangle || g_label.text != text)
    {
        Release(g_label);
        g_label.name    = wanted.triangle;
        g_label.text    = text;
        g_label.refused = nullptr;
        g_label.unfound = false;
    }
    KeepWhile(g_label, staffsIn && text != nullptr && wanted.triangle != 0 && g_abilityTables != nullptr, wanted, refind);
}

/// Each staff's, hit's, queue and prompt row in, kept in, or followed to another table, with this tick's values and the
/// move that runs.
void KeepIn(const Wanted& wanted, std::uint64_t running) noexcept
{
    const bool refind = g_ticks++ % kRefindTicks == 0;
    bool       anyIn  = false;
    for (Staff& staff : g_staffs)
    {
        anyIn = KeepRow(staff, wanted, refind) || anyIn;
    }
    KeepHitsIn(wanted, refind);
    KeepQueueIn(wanted, refind, anyIn, running);
    KeepLabelIn(wanted, refind, anyIn);
    if (anyIn && !g_in)
    {
        const std::wstring own =
            wanted.ownFirst != 0 ? std::format(L" (opener {}, finisher {}, hold {})", g_opener.options[wanted.openerPick],
                                               g_finisher.options[wanted.finisherPick],
                                               wanted.rangedStep != 0 ? L"switches melee and ranged" : L"none")
                                 : std::wstring{};
        platform::Log(L"sonon moves: a player holds Sonon: his staffs' ground combo {}{}, aerial {}, Triangle {}",
                      g_ground.options[wanted.groundPick], own, g_aerial.options[wanted.aerialPick],
                      g_triangle.options[wanted.trianglePick]);
    }
    if (!anyIn)
    {
        ForgetMoves();
    }
    g_in = anyIn;
}

/// Milliseconds of the steady clock, for the hold's timing in the log.
std::uint64_t SteadyMilliseconds() noexcept
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

/// The press the battle component keeps waiting, for the log.
std::wstring WaitingText(const std::uint8_t* comp)
{
    std::int32_t kind = 0;
    float        left = 0.0f;
    if (!Read(comp + facts::kBattleCompPressWaiting, kind) || !Read(comp + facts::kBattleCompPressWaitLeft, left))
    {
        return L"the waiting press unread";
    }
    switch (kind)
    {
    case 0: return L"no press waits";
    case 1: return std::format(L"a Square press waits ({:.2f} s left)", left);
    case 2:
    case 3: return std::format(L"a dodge waits ({:.2f} s left)", left);
    case 4: return std::format(L"a Triangle press waits ({:.2f} s left)", left);
    case 5: return std::format(L"a command waits ({:.2f} s left)", left);
    default: return std::format(L"a press of kind {} waits ({:.2f} s left)", kind, left);
    }
}

/// What decides whether the hold fires, for the Debug log: the running move, the action state, the combo count, the
/// hold's timer, the open cancel classes and the waiting press. Built only while Debug lines are written.
std::wstring HoldText(const void* sonon, std::uint64_t running)
{
    const auto* comp = players::actor_fields::BattleComponent(sonon);
    if (!platform::Enabled(platform::Level::Debug) || comp == nullptr)
    {
        return {};
    }
    std::uint8_t state = 0, count = 0;
    float        timer = 0.0f;
    if (!Read(comp + facts::kBattleCompActionState, state) || !Read(comp + facts::kBattleCompComboCount, count) ||
        !Read(comp + facts::kBattleCompHoldTimer, timer))
    {
        return L"the hold's fields unread";
    }
    std::wstring open;
    if (const auto classes = players::actor_fields::OpenCancels(sonon))
    {
        for (const std::uint8_t cls : classes->Held())
        {
            open += std::format(L"{}{}", open.empty() ? L"" : L" ", cls);
        }
    }
    return std::format(L"running {}, action state {}, combo count {}, hold timer {:.2f} s, open cancel classes [{}], {}",
                       platform::NameOrBits(running), state, count, timer, open, WaitingText(comp));
}

/// The hold: Square's held byte and the hold attack's fired byte, each edge logged while the rows are in, and a hold not
/// fired 0.65 s after the press logged once with what decides it. When the hold attack the mod named starts (the fired
/// byte rising, or that move starting while Square is held, as an action-state change may clear the byte before this
/// tick reads it), his Square switches between melee and ranged attacks, once per hold. Back to melee without the
/// switch.
void FollowHold(const void* sonon, const Wanted& wanted, std::uint64_t running) noexcept
{
    const auto*  comp  = players::actor_fields::BattleComponent(sonon);
    std::uint8_t held  = 0;
    std::uint8_t fired = 0;
    if (comp != nullptr)
    {
        Read(comp + facts::kBattleCompAttackHeld, held);
        Read(comp + facts::kBattleCompChargeFired, fired);
    }
    const bool          isHeld = held != 0;
    const bool          rose   = fired != 0 && !g_lastFired;
    const std::uint64_t charge = g_ranged ? wanted.meleeReturn : wanted.rangedStep;
    const bool          began  = isHeld && running != g_lastHoldRun && charge != 0 && running == charge;
    const std::uint64_t now = SteadyMilliseconds();
    if (isHeld != g_lastHeld)
    {
        g_heldSince = isHeld ? now : 0;
        if (g_in)
        {
            platform::LogDebug(L"sonon moves: Square {}{}{}", isHeld ? L"held" : L"let go", isHeld ? L": " : L"",
                               isHeld ? HoldText(sonon, running) : std::wstring{});
        }
    }
    if (!isHeld)
    {
        g_holdUsed     = false;
        g_holdLateSaid = false;
        g_slamReturn   = false;
    }
    else if (g_in && wanted.rangedStep != 0 && !g_holdUsed && !g_holdLateSaid && !rose && !began && g_heldSince != 0 &&
             now - g_heldSince >= kHoldLateMs)
    {
        g_holdLateSaid = true;
        platform::LogDebug(L"sonon moves: the hold has not fired {:.2f} s after the press: {}",
                           static_cast<double>(now - g_heldSince) / 1000.0, HoldText(sonon, running));
    }
    if (g_in && wanted.rangedStep != 0 && !g_holdUsed && (rose || began))
    {
        g_ranged   = !g_ranged;
        g_holdUsed = true;
        platform::Log(L"sonon moves: the hold switches Sonon to {} attacks, {:.2f} s after the press ({})", g_ranged ? L"ranged" : L"melee",
                      g_heldSince != 0 ? static_cast<double>(now - g_heldSince) / 1000.0 : 0.0,
                      rose          ? L"the hold attack fired"
                      : g_slamReturn ? L"the lunge started from Square held through the slam"
                                     : L"the hold attack started while Square is held");
    }
    g_lastHeld    = isHeld;
    g_lastFired   = fired != 0;
    g_lastHoldRun = running;
    if (wanted.rangedStep == 0)
    {
        g_ranged = false;
    }
}

/// The battle component's next-step setter (the game's own, condition 0: always) with `digit`, called only when the
/// component's vtable slot holds the checked function. False when it does not, or the call faulted.
bool SetNextStep(void* sonon, std::uint8_t digit) noexcept
{
    auto* const comp   = players::actor_fields::BattleComponent(sonon);
    const auto* vtable = comp != nullptr ? static_cast<void* const*>(platform::ReadPointer(comp, 0)) : nullptr;
    void*       slot   = nullptr;
    return g_setStep != nullptr && vtable != nullptr && Read(vtable + facts::kBattleCompSetComboStepSlot, slot) && slot == g_setStep &&
           platform::CallGuarded(reinterpret_cast<SetComboStepFn>(slot), static_cast<void*>(comp), digit, std::uint8_t{0});
}

/// His ATB for the Debug log ("?" when unread); read only while Debug lines are written.
std::wstring AtbText(const void* sonon)
{
    if (!platform::Enabled(platform::Level::Debug))
    {
        return {};
    }
    const auto atb = players::actor_fields::BattleAtb(sonon);
    return atb ? std::format(L"{:.0f}", *atb) : std::wstring(L"?");
}

/// While the rows are in, at each move Sonon starts (or a pick changed mid-move): the next step's digit for the setter
/// (a digit set for this move and now dropped is cleared with 0), and the move with his ATB, the next press's chain and
/// why, for the log.
void FollowMove(void* sonon, std::uint64_t running, const Step& step) noexcept
{
    if (running != g_lastMove || step.digit != g_lastDigit)
    {
        const bool clear = running == g_lastMove && g_lastDigit != 0;
        g_lastMove       = running;
        g_lastDigit      = step.digit;
        if (running != 0 && (step.digit != 0 || clear))
        {
            if (SetNextStep(sonon, step.digit))
            {
                platform::LogDebug(L"sonon moves: Sonon runs {} (ATB {}); next-step digit {}", platform::NameOrBits(running),
                                   AtbText(sonon), step.digit);
            }
            else
            {
                // Without the digit the name rule would pick another step (a finisher's chain ends in the leap).
                g_setStep = nullptr;
                platform::LogWarning(L"sonon moves: Sonon runs {}; the game's next-step setter is not the checked one or "
                                     L"faulted; his own combo runs without an opener or a finisher from now on",
                                     platform::NameOrBits(running));
            }
        }
        else if (running != 0)
        {
            platform::LogDebug(L"sonon moves: Sonon starts {} (ATB {})", platform::NameOrBits(running), AtbText(sonon));
        }
    }
    if (step.first != g_lastFirst || step.why != g_lastWhy)
    {
        g_lastFirst = step.first;
        g_lastWhy   = step.why;
        platform::LogDebug(L"sonon moves: the next press takes the chain at {}{}{}", platform::NameOrBits(step.first),
                           *step.why != L'\0' ? L": " : L"", step.why);
    }
}

std::wstring Word(const wchar_t* option)
{
    return std::wstring(option).substr(kNamePrefix);
}

/// A console command picking one of `choice`'s options by its name without the character prefix.
void RegisterChoice(const wchar_t* name, Choice& choice, const wchar_t* help)
{
    control::Entry entry{.name = name, .shape = control::Shape::Word, .help = help};
    for (const wchar_t* option : choice.options)
    {
        entry.words.push_back(Word(option));
    }
    entry.set = [&choice](const control::Value& v) {
        const auto& word = std::get<std::wstring>(v);
        for (std::size_t i = 0; i < choice.options.size(); ++i)
        {
            if (Word(choice.options[i]) == word)
            {
                choice.picked = i;
                platform::Log(L"sonon moves: {} {}", choice.what, choice.options[i]);
                return control::Outcome{true, std::format(L"{} {}", choice.what, word)};
            }
        }
        return control::Outcome{false, L"not one of the options"};
    };
    entry.get = [&choice] { return control::Value{Word(choice.options[choice.Picked()])}; };
    control::Register(std::move(entry));
}

/// A console switch over one of the module's atomics.
void RegisterSwitch(const wchar_t* name, std::atomic<bool>& value, const wchar_t* help, const wchar_t* onText,
                    const wchar_t* offText)
{
    control::Register({.name  = name,
                       .shape = control::Shape::OnOff,
                       .help  = help,
                       .set   = [name, &value, onText, offText](const control::Value& v) {
                           const bool on = std::get<bool>(v);
                           value         = on;
                           platform::Log(L"{} {}", name, on ? L"on" : L"off");
                           return control::Outcome{true, on ? onText : offText};
                       },
                       .get   = [&value] { return control::Value{value.load()}; }});
}

void RegisterCommands()
{
    RegisterSwitch(L"sonon.moves", g_on,
                   L"a player's Sonon in INTERmission uses the picked combos and a Triangle move (off: his own moves)",
                   L"the picked moves while a player holds him", L"his own moves");
    RegisterSwitch(L"sonon.hold", g_hold,
                   L"holding Square switches a player's Sonon between melee and ranged attacks; only with sonon.ground Atk001",
                   L"holding Square switches melee and ranged", L"no hold-Square attack");
    RegisterSwitch(L"sonon.hits", g_hits, L"a player's Sonon's Synergy hits earn ATB as his own hits do",
                   L"his Synergy hits earn ATB", L"his Synergy hits earn the game's (none)");
    RegisterSwitch(L"sonon.queue", g_queue,
                   L"a player's Sonon's hold comes out mid-combo and a late press is queued (with sonon.hold)",
                   L"the hold comes out mid-combo, late presses queued", L"the game's hold timing and press buffer");
    RegisterChoice(L"sonon.ground", g_ground,
                   L"a player's Sonon's ground combo: Atk001 his own combo (with sonon.opener, sonon.finisher and sonon.hold), "
                   L"else the first step of a chain the game runs");
    RegisterChoice(L"sonon.opener", g_opener,
                   L"the step before his own two (Atk001: none); only with sonon.ground Atk001");
    RegisterChoice(L"sonon.finisher", g_finisher,
                   L"the step after his own two (Atk001: none, the combo starts over); only with sonon.ground Atk001");
    RegisterChoice(L"sonon.aerial", g_aerial, L"the first step of a player's Sonon's aerial combo (the game chains the rest)");
    RegisterChoice(L"sonon.triangle", g_triangle, L"the Synergy move a player's Sonon starts with Triangle");
}

}  // namespace

bool Install(const platform::GameImage& image) noexcept
{
    const auto findRow = platform::FindFunction(image, facts::kFindRowInTables);
    const auto alloc   = platform::FindFunction(image, facts::kGameMallocChecked);
    const auto release = platform::FindFunction(image, facts::kGameFree);
    const auto tables  = image.Rebase(facts::kEquipmentTables, facts::kTableSlots * sizeof(void*));
    if (!findRow || !alloc || !release || !tables)
    {
        platform::LogWarning(L"sonon moves: the Equipment rows' lookup or the game's allocator is not what the research read; Sonon "
                             L"keeps his own moves");
        return false;
    }
    const auto setStep = platform::FindCallable(image, facts::kSetComboStep);
    if (!setStep)
    {
        platform::LogWarning(L"sonon moves: the battle component's next-step setter is not what the research read; his own "
                             L"combo runs without an opener or a finisher");
    }
    const auto damageTables = image.Rebase(facts::kDamageSourceTables, facts::kTableSlots * sizeof(void*));
    if (!damageTables)
    {
        platform::LogWarning(L"sonon moves: the damage-source rows are not where the research read; his Synergy hits earn the "
                             L"game's ATB (none)");
    }
    const auto abilityTables = image.Rebase(facts::kAbilityTables, facts::kTableSlots * sizeof(void*));
    if (!abilityTables)
    {
        platform::LogWarning(L"sonon moves: the ability rows are not where the research read; his hold keeps the game's timing");
    }
    g_abilityTables = abilityTables ? reinterpret_cast<void* const*>(*abilityTables) : nullptr;
    g_findRow      = reinterpret_cast<FindRowFn>(*findRow);
    g_alloc        = reinterpret_cast<AllocFn>(*alloc);
    g_free         = reinterpret_cast<FreeFn>(*release);
    g_setStep      = setStep ? reinterpret_cast<void*>(*setStep) : nullptr;
    g_tables       = reinterpret_cast<void* const*>(*tables);
    g_damageTables = damageTables ? reinterpret_cast<void* const*>(*damageTables) : nullptr;
    g_installed    = true;
    RegisterCommands();
    platform::Log(L"sonon moves: a player's Sonon in INTERmission: ground combo {} (opener {}, finisher {}, hold switches melee "
                  L"and ranged), aerial from {}, Triangle {}; his Synergy hits earn ATB",
                  g_ground.options[0], g_opener.options[0], g_finisher.options[0], g_aerial.options[0], g_triangle.options[0]);
    return true;
}

void Remove() noexcept
{
    ReleaseAll(L"the mod is removed");
    // Put back above (an abandoned row took its block along): no row points at a block left here, so it is the mod's to free.
    for (Staff& staff : g_staffs)
    {
        if (staff.block != nullptr)
        {
            platform::CallGuarded(g_free, static_cast<void*>(staff.block));
            staff.block = nullptr;
        }
    }
    if (g_holdClasses.block != nullptr)
    {
        platform::CallGuarded(g_free, static_cast<void*>(g_holdClasses.block));
        g_holdClasses.block = nullptr;
    }
    if (g_label.block != nullptr)
    {
        platform::CallGuarded(g_free, static_cast<void*>(g_label.block));
        g_label.block = nullptr;
    }
    g_installed = false;
}

void Tick() noexcept
{
    if (!g_installed)
    {
        return;
    }
    void* const sonon = players::party_member::SononActor();
    if (sonon == nullptr || players::party_member::HandedToAi(sonon))
    {
        ReleaseAll(sonon == nullptr ? L"Sonon is not in the party" : L"his AI holds him");
        return;
    }
    if (!g_on.load(std::memory_order_relaxed))
    {
        ReleaseAll(L"switched off");
        return;
    }
    Wanted wanted;
    if (!Values(wanted))
    {
        return;
    }
    const std::uint64_t running = players::actor_fields::RunningAbility(sonon);
    FollowHold(sonon, wanted, running);
    // In ranged mode a Square held through the slam is the hold back to melee: the press waiting for the slam's follow-up
    // window starts the lunge, which FollowHold takes as the hold's switch. The hold's timer cannot run in the slam, so
    // without this the press would throw first and the hold would count from that throw.
    if (g_ranged && g_lastHeld && !g_holdUsed && wanted.meleeReturn != 0 && OpensSlamFollowUp(running))
    {
        g_slamReturn = true;
    }
    if (wanted.rangedStep != 0)
    {
        wanted.charge = g_ranged ? wanted.meleeReturn : wanted.rangedStep;
        if (g_slamReturn && !g_ranged)
        {
            wanted.charge = 0;  // the lunge was this hold's: the rest of it fires no melee hold throw
        }
    }
    wanted.throwSecondClass = g_ranged ? facts::kCancelSlamFollowUp : facts::kCancelHoldEarly;
    Step                step{wanted.ground, 0};
    if (g_ranged)
    {
        // The lunge's own class is open from the slam's first frame, so it is named only once the slam has landed, as
        // the melee opener is (OwnStep): named earlier, the waiting press would cut the slam.
        step = g_slamReturn && players::actor_fields::OpenCancelHeld(sonon, facts::kSononOpenerAfter)
                   ? Step{wanted.meleeReturn, 0, L"Square held through the slam, which has landed: the lunge, back to melee"}
                   : Step{wanted.rangedStep, 0, L"ranged attacks"};
    }
    else if (wanted.ownFirst != 0)
    {
        step = OwnStep(wanted, sonon, running);
    }
    wanted.ground = step.first;
    KeepIn(wanted, running);
    if (g_in && wanted.valid)
    {
        FollowMove(sonon, running, step);
    }
}

}  // namespace lss::battle::sonon_moves
